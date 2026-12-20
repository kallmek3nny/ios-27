"""Stage the simulator job set and restore session files for ios27-ui.py."""
import argparse
import base64
import io
import os
import re
import tarfile
from hashlib import sha256
import json
from pathlib import Path
import plistlib
import secrets
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile

from ios27_device import KIT, select_device

tools = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
parser.add_argument('--kit', type=Path, default=KIT)
parser.add_argument('--serial')
args, options = parser.parse_known_args()
root = args.kit.resolve()
serial = args.serial or select_device()
sys.argv = [sys.argv[0], *options]
adb = ['adb', '-s', serial, 'shell', '-T']
package = 'org.ios27.host'
device = json.loads((root / 'simulator-device-ui.json').read_text())
remote = device['device_directory']


def runas(*args, data=None):
    command = shlex.join(('run-as', package, *args))
    result = subprocess.run([*adb, command], input=data, capture_output=True, timeout=40)
    if result.returncode:
        print(result.stderr.decode(errors='replace'), file=sys.stderr)
        result.check_returncode()
    return result.stdout


def read_device_file(path):
    return subprocess.check_output([*adb[:3], 'exec-out',
                                    'run-as', package, 'cat', path], timeout=40)


def digest(path):
    return runas('sha256sum', path).decode().split()[0]


def collect_feature_domains(obj, domains):
    if isinstance(obj, dict):
        for cond in ('#IfFeatureFlagEnabled', '#IfFeatureFlagDisabled'):
            if cond in obj and isinstance(obj[cond], str):
                domains.add(obj[cond].partition('/')[0])
        for value in obj.values():
            collect_feature_domains(value, domains)
    elif isinstance(obj, list):
        for item in obj:
            collect_feature_domains(item, domains)


def load_feature_flags(domains):
    if not domains:
        return {}
    flags = {}
    rel_paths = [f'FeatureFlags/Domain/{dom}.plist' for dom in sorted(domains) if re.fullmatch(r'[A-Za-z0-9_.-]+', dom)]
    if not rel_paths:
        return {}
    archive = subprocess.check_output(
        [*adb[:3], 'exec-out', 'run-as', package, 'sh', '-c',
         'cd "$1" && shift; files=""; for f in "$@"; do test -f "$f" && files="$files $f"; done; '
         'test -n "$files" && tar -cf - $files || true',
         'sh', device['runtime_directory'] + '/System/Library', *rel_paths],
        timeout=40,
    )
    if not archive:
        return {}
    with tarfile.open(fileobj=io.BytesIO(archive), mode='r:') as tar:
        for member in tar.getmembers():
            if not member.isfile():
                continue
            dom = Path(member.name).stem
            try:
                flags[dom] = plistlib.loads(tar.extractfile(member).read())
            except Exception:
                pass
    return flags


def resolve_feature_flags(value, flags):
    conds = ('#IfFeatureFlagEnabled', '#IfFeatureFlagDisabled', '#IfVariant')
    def enabled(name):
        dom, _, flag = name.partition('/')
        entry = (flags.get(dom) or {}).get(flag)
        if not isinstance(entry, dict):
            return False
        if 'Enabled' in entry:
            return bool(entry['Enabled'])
        return entry.get('DevelopmentPhase') == 'FeatureComplete'
    def cond_true(node):
        if '#IfFeatureFlagEnabled' in node:
            return enabled(node['#IfFeatureFlagEnabled'])
        if '#IfFeatureFlagDisabled' in node:
            return not enabled(node['#IfFeatureFlagDisabled'])
        return False
    if isinstance(value, dict):
        if any(c in value for c in conds):
            branch = value.get('#Then' if cond_true(value) else '#Else', False)
            rest = {k: x for k, x in value.items() if not k.startswith('#')}
            if not rest:
                return resolve_feature_flags(branch, flags)
            out = resolve_feature_flags(rest, flags)
            if isinstance(branch, dict):
                out.update(resolve_feature_flags(branch, flags))
            return out
        out = {}
        for k, x in value.items():
            resolved = resolve_feature_flags(x, flags)
            if resolved is False and isinstance(x, dict) and any(c in x for c in conds):
                continue
            out[k] = resolved
        return out
    if isinstance(value, list):
        return [resolve_feature_flags(x, flags) for x in value]
    return value


def runtime_jobs(specs):
    # Read the plist versions deployed alongside the executables in one ADB trip.
    names = {}
    for folder, label in specs:
        if (folder not in ('LaunchDaemons', 'LaunchAngels') or not re.fullmatch(r'[A-Za-z0-9_.-]+', label)
                or label in device['jobs'] or label in names):
            raise ValueError('Duplicate or invalid job: ' + label)
        names[label] = folder + '/' + label + '.plist'
    # Use exec-out for binary data. The shell transport here alters some bytes.
    archive = subprocess.check_output([*adb[:3], 'exec-out', 'run-as', package, 'tar', '-cf', '-', '-C',
                                       device['runtime_directory'] + '/System/Library', *names.values()], timeout=40)
    with tarfile.open(fileobj=io.BytesIO(archive), mode='r:') as tar:
        for label, path in names.items():
            entry = tar.getmember(path)
            if not entry.isfile() or entry.size > 1024 * 1024:
                raise ValueError('Invalid runtime plist: ' + path)
            job = plistlib.loads(tar.extractfile(entry).read())
            # The filename and launchd label can differ (splashboardd vs splashboard).
            if not isinstance(job.get('Label'), str) or not job['Label']:
                raise ValueError('Missing runtime label: ' + label)
            yield label, job


def upload(path, data):
    runas('sh', '-c', 'umask 077\nset -C\nbase64 -d > ' + shlex.quote(path), data=base64.b64encode(data))
    assert digest(path) == sha256(data).hexdigest(), path


def stage_library(path, data, expected_hash, suffix):
    try:
        current_hash = digest(path)
    except subprocess.CalledProcessError:
        current_hash = None
    if current_hash == expected_hash:
        return
    if current_hash:
        backup = path + '.before-' + suffix
        runas('cp', '-p', path, backup)
        assert digest(backup) == current_hash
        print('Preserved existing diagnostic library:', backup, current_hash)
    staged = path + '.new-' + suffix
    upload(staged, data)
    runas('chmod', '755', staged)
    runas('mv', '-f', staged, path)
    assert digest(path) == expected_hash


def restore_jobs(entries):
    for target, backup, original_hash, modified_hash, original_path in reversed(entries):
        if digest(target) == modified_hash:
            try:
                assert digest(backup) == original_hash
                runas('mv', '-f', backup, target)
            except subprocess.CalledProcessError:
                staged = target + '.restore-' + secrets.token_hex(4) + '.plist'
                upload(staged, original_path.read_bytes())
                runas('mv', '-f', staged, target)
        assert digest(target) == original_hash
    print('Verified original job plists restored')


def remove_test_files(files):
    cleanup = '''set -e
while test "$#" -gt 0; do
    file=$1; hash=$2; shift 2
    if test -e "$file"; then
        actual=$(sha256sum "$file")
        test "${actual%% *}" = "$hash"
        rm "$file"
        test ! -e "$file"
    fi
done'''
    runas('sh', '-c', cleanup, 'sh', *(v for pair in reversed(files.items()) for v in pair))


def stage_group(folder, labels):
    # launchd_sim classifies UI services by their canonical path.
    runas('mkdir', '-m', '700', folder)
    archive = io.BytesIO()
    with tarfile.open(fileobj=archive, mode='w:gz', format=tarfile.USTAR_FORMAT) as tar:
        for label in labels:
            filename = label + '.plist'
            local = directory / 'LaunchDaemons' / filename
            temporary_files[folder + '/' + filename] = sha256(local.read_bytes()).hexdigest()
            tar.add(local, arcname=filename)
    temporary_manifest.write_text(json.dumps(temporary_files))
    runas('sh', '-c', 'umask 077; base64 -d | tar -xozf - -C "$1"', 'sh', folder,
          data=base64.b64encode(archive.getvalue()))


def angel_path(session):
    return device['runtime_directory'] + '/System/Library/LaunchAngels/.ios27-' + session


def stage_jobs():
    stage_group(job_directory, [name for name in device['jobs'] if name not in launch_angels])
    if launch_angels:
        device['angel_directory'] = angel_path(suffix)
        device['angels'] = launch_angels
        stage_group(device['angel_directory'], launch_angels)
    # The boot controller checks all hashes in one command immediately before launch.
    device['job_directory'] = job_directory


def cleanup_jobs(directory, files):
    remove_test_files(files)
    for folder in (remote + '/jobs-' + directory.name, angel_path(directory.name)):
        if any(path.startswith(folder + '/') for path in files):
            runas('sh', '-c', 'if test -d "$1"; then rmdir "$1"; fi', 'sh', folder)


def cleanup_dns(directory, files):
    if remote + '/data/var/run/' + directory.name + '-network.plist' not in files:
        return
    from ios27_network import recover_dns
    recover_dns(root, directory, '/data/user/0/' + package + '/files/darling', remote, runas)


def recover_syslog(session, files):
    # An interrupted cleanup can unlink the executable before stopping its reader.
    program = remote + '/android-simulator-syslog.' + session
    if program not in files:
        return
    socket = remote + '/syslog-' + session.rsplit('-', 1)[1] + '.sock'
    stop = '''for p in /proc/[0-9]*; do
    exe=$(readlink "$p/exe" 2>/dev/null) || continue
    case "$exe" in
        "$1"|"$1 (deleted)")
            test "$(tr '\\000' '\\n' < "$p/cmdline" | sed -n '2p')" = "$2" || continue
            kill "${p##*/}" || exit 1 ;;
    esac
done
if test -S "$2"; then rm "$2"; fi'''
    runas('sh', '-c', stop, 'sh', program, socket)


if len(sys.argv) == 3 and sys.argv[1] == '--recover':
    if not re.fullmatch(r'(?:transport|got|got-check|got-check-notify-queue)-[0-9a-f]{8}', sys.argv[2]):
        raise SystemExit('Expected a session directory name')
    directory = root / sys.argv[2]
    if not directory.is_dir():
        raise SystemExit('No such UI session in the selected kit')
    runas('sh', '-c', 'if pidof darlingserver >/dev/null; then echo "Guest still active" >&2; exit 1; fi')
    entries = []
    for path in directory.glob('*.original.plist'):
        label = path.name.removesuffix('.original.plist')
        assert label in device['jobs']
        relative = 'LaunchDaemons/' + label + '.plist'
        entries.append((remote + '/' + relative, remote + '/' + label + '.original-' + directory.name + '.plist',
                        sha256(path.read_bytes()).hexdigest(), sha256((directory / relative).read_bytes()).hexdigest(),
                        path))
    temporary_files = directory / 'temporary-files.json'
    assert entries or temporary_files.is_file()
    restore_jobs(entries)
    if temporary_files.is_file():
        files = json.loads(temporary_files.read_text())
        cleanup_dns(directory, files)
        recover_syslog(directory.name, files)
        cleanup_jobs(directory, files)
    raise SystemExit(0)


def collect_logs(directory, labels):
    # Missing logs are normal for jobs that were never requested. Keep them out
    # of the archive so diagnostic messages can't be mixed into the tar stream.
    names = {label + '.log' for label in labels}
    command = '''set -e
cd "$1"
shift
for file in "$@"; do
    shift
    if test -f "$file" && ! test -L "$file"; then set -- "$@" "$file"; fi
done
if test "$#" -gt 0; then exec tar -cf - "$@"; fi'''
    args = shlex.join(('run-as', package, 'sh', '-c', command, 'sh', remote + '/data/var/log', *sorted(names)))
    with tempfile.TemporaryFile() as stream:
        subprocess.run([*adb[:3], 'exec-out', args], stdout=stream, timeout=75, check=True)
        if stream.tell():
            stream.seek(0)
            with tarfile.open(fileobj=stream, mode='r:') as archive:
                for item in archive:
                    if not item.isfile() or item.name not in names:
                        raise ValueError('Unexpected simulator log in archive')
                    with archive.extractfile(item) as source, (directory / item.name).open('xb') as output:
                        shutil.copyfileobj(source, output)
                    names.remove(item.name)
    if names:
        (directory / 'absent-logs.json').write_text(json.dumps(sorted(names), indent=2) + '\n')


variant = sys.argv[1] if len(sys.argv) > 1 else 'transport'
assert variant in ('transport', 'got', 'got-check', 'got-check-notify-queue')
preview = '--preview-on-frame' in sys.argv[2:]
trace = '--trace' in sys.argv[2:]
trace_exits = '--trace-exits' in sys.argv[2:]
snapshot_argument = next((argument.split('=', 1)[1] for argument in sys.argv[2:]
                          if argument.startswith('--snapshot-seconds=')), None)
snapshot_seconds = int(snapshot_argument) if snapshot_argument is not None else 0
seconds = next((int(argument.split('=', 1)[1]) for argument in sys.argv[2:]
                if argument.startswith('--seconds=')), 75 if preview else 25)
dserver_log_bytes = next((int(argument.split('=', 1)[1]) for argument in sys.argv[2:]
                          if argument.startswith('--dserver-log-bytes=')), 2097152)
dserver_level = next((a.split('=', 1)[1] for a in sys.argv[2:] if a.startswith('--dserver-log-level=')), 'warning')
notify_barrier = '--notify-barrier' in sys.argv[2:] or '--notify-barrier-fallback' in sys.argv[2:]
use_iokitsimd = '--iokitsimd' in sys.argv[2:]
drain_syslog = '--drain-syslog' in sys.argv[2:]
expose_datamigration = '--expose-datamigration' in sys.argv[2:]
nonblocking_syslog = '--nonblocking-syslog' in sys.argv[2:]
rbs_trace = '--rbs-trace' in sys.argv[2:]
oslog_stderr = '--oslog-stderr' in sys.argv[2:]
enable_os_activity = '--enable-os-activity' in sys.argv[2:]
bb_uisensor = '--bb-uisensor' in sys.argv[2:]
universal_iosurface = '--universal-iosurface' in sys.argv[2:]
text_input = '--text-input' in sys.argv[2:]
audio = '--audio' in sys.argv[2:]
metal = '--metal' in sys.argv[2:]
simshim = '--simshim' in sys.argv[2:] or metal
fpsim2host = '--fpsim2host' in sys.argv[2:]
openurl = '--openurl' in sys.argv[2:]
fps_arg = next((argument.split('=', 1)[1] for argument in sys.argv[2:]
                if argument.startswith('--fps=')), None)
fps_hz = None if fps_arg is None else float(fps_arg)
if fps_hz is not None and not (0 <= fps_hz <= 120):
    raise SystemExit('--fps must be between 0 and 120')
on_demand_extra = '--on-demand-extra' in sys.argv[2:]
if audio and not (drain_syslog and universal_iosurface):
    raise SystemExit('--audio requires --drain-syslog and --universal-iosurface')
if text_input and not (drain_syslog and universal_iosurface):
    raise SystemExit('--text-input requires --drain-syslog and --universal-iosurface')
if metal and not universal_iosurface:
    raise SystemExit('--metal requires --universal-iosurface')
extra_daemons_arg = next((argument.split('=', 1)[1] for argument in sys.argv[2:]
                          if argument.startswith('--extra-daemons=')), '')
extra_daemons = [item.strip() for item in extra_daemons_arg.split(',') if item.strip()]
launch_angels_arg = next((argument.split('=', 1)[1] for argument in sys.argv[2:]
                          if argument.startswith('--launch-angels=')), '')
launch_angels = [item.strip() for item in launch_angels_arg.split(',') if item.strip()]
host_uid = runas('id', '-u').decode().strip()
if not host_uid.isdecimal() or int(host_uid) < 10000:
    raise SystemExit('Expected the staged host app UID')
guest_identity = next((argument.split('=', 1)[1] for argument in sys.argv[2:]
                       if argument.startswith('--guest-identity=')), host_uid)
if guest_identity not in ('0', host_uid):
    raise ValueError('Unexpected simulator UID')
runas('sh', '-c', 'if pidof darlingserver >/dev/null; then echo "Guest still active" >&2; exit 1; fi')
iokit_program = next((argument.split('=', 1)[1] for argument in sys.argv[2:]
                      if argument.startswith('--iokitsimd-launcher=')), None)
assert iokit_program in (None, 'ios27-iokitsimd-launch', 'ios27-iokit-service')
assert iokit_program is None or use_iokitsimd
assert not notify_barrier or variant.startswith('got-check')
assert 5 <= seconds <= 86400
assert not snapshot_seconds or 1 <= snapshot_seconds < seconds
assert not snapshot_seconds or trace or trace_exits
name = 'iosurface-simulator-' + variant + '.dylib'
artifact = (root / name).read_bytes()
expected = ('20c009afcee1e72ad918ae8b4c9ad6e20956730a07488fa01d292b0988e1043c' if variant == 'transport'
            else (root / (name + '.sha256')).read_text().strip())
assert sha256(artifact).hexdigest() == expected
library = remote + '/' + name
suffix = variant + '-' + secrets.token_hex(4)
job_directory = remote + '/jobs-' + suffix
print('Session:', suffix, flush=True)
stage_library(library, artifact, expected, suffix)

directory = root / suffix
original_directory = Path(device['local_directory'])
(directory / 'LaunchDaemons').mkdir(parents=True)
# Capture each exact on-device job as the baseline. The staged files can be
# older than launchd plists previously restored from another verified session.
original_jobs = {}
for label in device['jobs']:
    path = 'LaunchDaemons/' + label + '.plist'
    target = remote + '/' + path
    original = read_device_file(target)
    original_jobs[label] = original
    (directory / path).write_bytes(original)
shutil.copyfile(original_directory / 'sim.env', directory / 'sim.env')

# Validate the captured snapshot before building the session-specific launch directory.
targets = {remote + '/LaunchDaemons/' + label + '.plist': sha256(data).hexdigest()
           for label, data in original_jobs.items()}
hashes = {line.split()[-1]: line.split()[0]
          for line in runas('sha256sum', *targets).decode().splitlines()}
for target, expected_hash in targets.items():
    assert hashes.get(target) == expected_hash, (target, expected_hash, hashes.get(target))

device['local_directory'] = str(directory)
config = directory / 'device.json'
config.write_text(json.dumps(device, indent=2) + '\n')

jobs = device['jobs'] if variant.startswith('got-check') else ['com.apple.backboardd']
iokit_label = 'com.apple.iokitsimd'
temporary_files = {}
temporary_manifest = directory / 'temporary-files.json'
syslog_process = None
syslog_pid = None
syslog_socket = remote + '/syslog-' + suffix.removeprefix(variant + '-') + '.sock'
mtlvk_process = None
mtlvk_pid = None
mtlvk_program = '/data/user/0/' + package + '/files/darling/bin/mtlvk'
mtlvk_socket = '/data/user/0/' + package + '/files/darling/tmp/mtlvk-' + suffix.removeprefix(variant + '-') + '.sock'
result = None
try:
    simshim_path = None
    if simshim:
        name = 'ios27-metal-shim.dylib'
        data = (root / name).read_bytes()
        expected = (root / (name + '.sha256')).read_text().strip()
        assert sha256(data).hexdigest() == expected
        simshim_path = remote + '/' + suffix + '-' + name
        runas('test', '!', '-e', simshim_path)
        temporary_files[simshim_path] = expected
        temporary_manifest.write_text(json.dumps(temporary_files))
        upload(simshim_path, data)
    if metal:
        expected_mtlvk = (root / 'android-mtlvk.sha256').read_text().strip()
        try:
            current_mtlvk = digest(mtlvk_program)
        except subprocess.CalledProcessError:
            current_mtlvk = None
        if current_mtlvk != expected_mtlvk:
            local_mtlvk = root / 'android-mtlvk'
            if local_mtlvk.is_file() and sha256(local_mtlvk.read_bytes()).hexdigest() == expected_mtlvk:
                tmp_mtlvk = '/data/local/tmp/ios27-mtlvk-' + suffix
                subprocess.run([*adb[:3], 'push', str(local_mtlvk), tmp_mtlvk], check=True, timeout=60)
                try:
                    swap_sh = (
                        'set -e\n'
                        'if test -f "$1"; then cp -p "$1" "$1.before-$3"; fi\n'
                        'cp "$2" "$1.new-$3"\n'
                        'chmod 755 "$1.new-$3"\n'
                        'mv -f "$1.new-$3" "$1"\n'
                    )
                    runas('sh', '-c', swap_sh, 'sh', mtlvk_program, tmp_mtlvk, suffix)
                finally:
                    subprocess.run([*adb[:3], 'shell', 'rm', '-f', tmp_mtlvk], check=False, timeout=15)
                print('Updated staged android-mtlvk to', expected_mtlvk[:12], flush=True)
        assert digest(mtlvk_program) == expected_mtlvk, 'Staged android-mtlvk checksum mismatch'
        runas('mkdir', '-p', '/data/user/0/' + package + '/files/darling/tmp/mtlvk-cache')
        runas('sh', '-c', 'if test -S "$1"; then rm "$1"; fi', 'sh', mtlvk_socket)
        import os
        mtlvk_env = [
            'HOME=/data/user/0/' + package + '/files/darling/home',
            'TMPDIR=/data/user/0/' + package + '/files/darling/tmp',
            'XDG_CACHE_HOME=/data/user/0/' + package + '/files/darling/tmp/mtlvk-cache',
            'MTLVK_IDLE_EXIT=0',
            'MTLVK_VRAM_TARGETS=' + os.environ.get('IOS27_MTLVK_VRAM_TARGETS', '1'),
            *(['MTLVK_LOG=1'] if os.environ.get('IOS27_MTLVK_LOG') == '1' else []),
            *(['MTLVK_LOG_PASSES=1'] if os.environ.get('IOS27_MTLVK_LOG_PASSES') == '1' else []),
        ]
        mtlvk_cmd = shlex.join(('run-as', package, 'env', *mtlvk_env, 'timeout', '-s', 'KILL', str(seconds + 80),
                                mtlvk_program, mtlvk_socket))
        with (directory / 'mtlvk.log').open('wb') as log:
            mtlvk_process = subprocess.Popen([*adb, mtlvk_cmd], stdout=log, stderr=subprocess.STDOUT)
        wait = 'for i in 1 2 3 4 5 6 7 8 9 10; do test -S "$1" && exit 0; sleep 1; done; exit 1'
        runas('sh', '-c', wait, 'sh', mtlvk_socket)
        find_pid = '''for process in /proc/[0-9]*; do
            test "$(readlink "$process/exe" 2>/dev/null)" = "$1" && echo "${process##*/}"
        done
        exit 0'''
        mtlvk_pids = runas('sh', '-c', find_pid, 'sh', mtlvk_program).decode().split()
        mtlvk_pid = mtlvk_pids[-1] if mtlvk_pids else None
        # Stage arm64 metalhostd inside runtime
        mh_data = (root / 'ios27-metalhostd').read_bytes()
        mh_expected = (root / 'ios27-metalhostd.sha256').read_text().strip()
        assert sha256(mh_data).hexdigest() == mh_expected
        mh_program = '/usr/libexec/ios27-metalhostd.' + suffix
        mh_target = device['runtime_directory'] + mh_program
        runas('test', '!', '-e', mh_target)
        temporary_files[mh_target] = mh_expected
        temporary_manifest.write_text(json.dumps(temporary_files))
        upload(mh_target, mh_data)
        runas('chmod', '755', mh_target)
        scope = os.environ.get('IOS27_METAL_SCOPE', 'all')
        if scope == 'all':
            metal_names = [
                'com.apple.metal.simulator',
                'com.apple.metal.simulator.backboardd',
                'com.apple.metal.simulator.SpringBoard',
                'com.apple.metal.simulator.PosterBoard',
                'com.apple.metal.simulator.MercuryPosterExtension',
                'com.apple.metal.simulator.iconservicesagent',
            ]
        else:
            metal_names = ['com.apple.metal.simulator.' + p.strip() for p in scope.split(',') if p.strip()]
        mh_log = '/Volumes/SystemRoot' + remote + '/data/var/log/com.x86sim.metalhostd.log'
        mh_inserts = ['/Volumes/SystemRoot' + simshim_path] if simshim_path else []
        mh_inserts.append('/Volumes/SystemRoot' + remote + '/' + suffix + '-ios27-iosurface-universal.dylib')
        mh_job = plistlib.dumps({
            'Label': 'com.x86sim.metalhostd',
            'ProgramArguments': [mh_program],
            'MachServices': {n: True for n in metal_names},
            'EnvironmentVariables': {
                'X86SIM_METAL_NAMES': ','.join(metal_names),
                'X86SIM_MTLVK_SOCKET': mtlvk_socket,
                'OS_ACTIVITY_MODE': 'disable',
                'DYLD_INSERT_LIBRARIES': ':'.join(mh_inserts),
            },
            'RunAtLoad': True,
            'KeepAlive': True,
            'StandardOutPath': mh_log,
            'StandardErrorPath': mh_log,
        })
        (directory / 'LaunchDaemons' / 'com.x86sim.metalhostd.plist').write_bytes(mh_job)
        device['jobs'] = [*device['jobs'], 'com.x86sim.metalhostd']
    if fpsim2host:
        fp_data = (root / 'ios27-fpsim2host').read_bytes()
        fp_expected = (root / 'ios27-fpsim2host.sha256').read_text().strip()
        assert sha256(fp_data).hexdigest() == fp_expected
        fp_program = '/usr/libexec/ios27-fpsim2host.' + suffix
        fp_target = device['runtime_directory'] + fp_program
        runas('test', '!', '-e', fp_target)
        temporary_files[fp_target] = fp_expected
        temporary_manifest.write_text(json.dumps(temporary_files))
        upload(fp_target, fp_data)
        runas('chmod', '755', fp_target)
        fp_log = '/Volumes/SystemRoot' + remote + '/data/var/log/com.x86sim.fpsim2host.log'
        fp_job = plistlib.dumps({
            'Label': 'com.x86sim.fpsim2host',
            'ProgramArguments': [fp_program],
            'MachServices': {'com.apple.FileProvider.sim2host': True},
            'EnvironmentVariables': {
                'OS_ACTIVITY_MODE': 'disable',
                **({'DYLD_INSERT_LIBRARIES': '/Volumes/SystemRoot' + simshim_path} if simshim_path else {}),
            },
            'RunAtLoad': True,
            'KeepAlive': False,
            'StandardOutPath': fp_log,
            'StandardErrorPath': fp_log,
        })
        (directory / 'LaunchDaemons' / 'com.x86sim.fpsim2host.plist').write_bytes(fp_job)
        device['jobs'] = [*device['jobs'], 'com.x86sim.fpsim2host']
    if openurl:
        ou_data = (root / 'ios27-openurl').read_bytes()
        ou_expected = (root / 'ios27-openurl.sha256').read_text().strip()
        assert sha256(ou_data).hexdigest() == ou_expected
        ou_program = '/usr/libexec/ios27-openurl.' + suffix
        ou_target = device['runtime_directory'] + ou_program
        runas('test', '!', '-e', ou_target)
        temporary_files[ou_target] = ou_expected
        temporary_manifest.write_text(json.dumps(temporary_files))
        upload(ou_target, ou_data)
        runas('chmod', '755', ou_target)
        ou_log = '/Volumes/SystemRoot' + remote + '/data/var/log/com.x86sim.openurl.log'
        ou_job = plistlib.dumps({
            'Label': 'com.x86sim.openurl',
            'ProgramArguments': [ou_program],
            'MachServices': {'com.x86sim.openurl': True},
            'EnvironmentVariables': {
                'OS_ACTIVITY_MODE': 'disable',
                **({'DYLD_INSERT_LIBRARIES': '/Volumes/SystemRoot' + simshim_path} if simshim_path else {}),
            },
            'RunAtLoad': True,
            'KeepAlive': False,
            'StandardOutPath': ou_log,
            'StandardErrorPath': ou_log,
        })
        (directory / 'LaunchDaemons' / 'com.x86sim.openurl.plist').write_bytes(ou_job)
        device['jobs'] = [*device['jobs'], 'com.x86sim.openurl']
    if rbs_trace:
        name = 'ios27-rbs-handshake-trace.dylib'
        data = (root / name).read_bytes()
        expected = (root / (name + '.sha256')).read_text().strip()
        assert sha256(data).hexdigest() == expected
        rbs_path = remote + '/' + suffix + '-' + name
        runas('test', '!', '-e', rbs_path)
        temporary_files[rbs_path] = expected
        temporary_manifest.write_text(json.dumps(temporary_files))
        upload(rbs_path, data)
    oslog_path = None
    if oslog_stderr:
        name = 'ios27-oslog-stderr.dylib'
        data = (root / name).read_bytes()
        expected = (root / (name + '.sha256')).read_text().strip()
        assert sha256(data).hexdigest() == expected
        oslog_path = remote + '/' + suffix + '-' + name
        runas('test', '!', '-e', oslog_path)
        temporary_files[oslog_path] = expected
        temporary_manifest.write_text(json.dumps(temporary_files))
        upload(oslog_path, data)
    uisensor_path = None
    if bb_uisensor:
        name = 'ios27-bb-uisensor.dylib'
        data = (root / name).read_bytes()
        expected = (root / (name + '.sha256')).read_text().strip()
        assert sha256(data).hexdigest() == expected
        uisensor_path = remote + '/' + suffix + '-' + name
        runas('test', '!', '-e', uisensor_path)
        temporary_files[uisensor_path] = expected
        temporary_manifest.write_text(json.dumps(temporary_files))
        upload(uisensor_path, data)
    univ_iosurface_path = None
    if universal_iosurface:
        name = 'ios27-iosurface-universal.dylib'
        data = (root / name).read_bytes()
        expected = (root / (name + '.sha256')).read_text().strip()
        assert sha256(data).hexdigest() == expected
        univ_iosurface_path = remote + '/' + suffix + '-' + name
        runas('test', '!', '-e', univ_iosurface_path)
        temporary_files[univ_iosurface_path] = expected
        temporary_manifest.write_text(json.dumps(temporary_files))
        upload(univ_iosurface_path, data)
    catalog_path = None
    if '--control-catalog' in sys.argv:
        name = 'guest-control-catalog.dylib'
        data = (root / name).read_bytes()
        build = json.loads((root / (name + '-build.json')).read_bytes())
        if build['platform'] != 7 or build['name'] != name or sha256(data).hexdigest() != build['sha256']:
            raise ValueError('Mismatched simulator Control Center adapter')
        catalog_path = remote + '/' + suffix + '-' + name
        runas('test', '!', '-e', catalog_path)
        temporary_files[catalog_path] = build['sha256']
        temporary_manifest.write_text(json.dumps(temporary_files))
        upload(catalog_path, data)
    if audio:
        name = 'ios27-audio.dylib'
        data = (root / name).read_bytes()
        build = json.loads((root / (name + '.json')).read_bytes())
        if build['platform'] != 7 or sha256(data).hexdigest() != build['sha256']:
            raise ValueError('Mismatched simulator audio adapter')
        audio_path = remote + '/' + suffix + '-' + name
        if preview:
            device['audio_socket'] = 'audio-' + suffix.rsplit('-', 1)[1] + '.sock'
            runas('test', '!', '-e', remote + '/data/' + device['audio_socket'])
        runas('test', '!', '-e', audio_path)
        temporary_files[audio_path] = build['sha256']
        temporary_manifest.write_text(json.dumps(temporary_files))
        upload(audio_path, data)
    if use_iokitsimd:
        if iokit_program != 'ios27-iokit-service':
            binary = device['runtime_directory'] + '/usr/sbin/iokitsimd'
            assert digest(binary) == '94b3feb6aa0bd2d2bf997a4e746163eff12b61c1fcaf88016ee40e5a340f7544'
        assert iokit_label not in device['jobs']
        program = '/usr/sbin/_iokitsimd'
        if iokit_program:
            record = json.loads((root / (iokit_program + '-build.json')).read_text())
            executable = (root / iokit_program).read_bytes()
            expected = sha256(executable).hexdigest()
            assert expected == record['sha256']
            program = '/usr/libexec/' + iokit_program + '.' + suffix
            executable_target = device['runtime_directory'] + program
            runas('test', '!', '-e', executable_target)
            temporary_files[executable_target] = expected
            temporary_manifest.write_text(json.dumps(temporary_files))
            upload(executable_target, executable)
            runas('chmod', '755', executable_target)
        iokit_log = '/Volumes/SystemRoot' + remote + '/data/var/log/' + iokit_label + '.log'
        job = plistlib.dumps({
            'Label': iokit_label,
            'ProgramArguments': [program],
            'RunAtLoad': True,
            'MachServices': {iokit_label: True},
            'EnableTransactions': True,
            'StandardOutPath': iokit_log,
            'StandardErrorPath': iokit_log,
        })
        (directory / 'LaunchDaemons' / (iokit_label + '.plist')).write_bytes(job)
        device['jobs'] = [*device['jobs'], iokit_label]
    feature_domains = set()
    for original in original_jobs.values():
        collect_feature_domains(plistlib.loads(original), feature_domains)
    staged_additional = []
    if extra_daemons or launch_angels:
        staged_specs = [('LaunchDaemons', label) for label in extra_daemons] + [('LaunchAngels', label) for label in launch_angels]
        staged_additional = list(runtime_jobs(staged_specs))
        for _, job in staged_additional:
            collect_feature_domains(job, feature_domains)
    runtime_feature_flags = load_feature_flags(feature_domains)
    if extra_daemons or launch_angels:
        additional_jobs = [(label, resolve_feature_flags(job, runtime_feature_flags)) for label, job in staged_additional]
        if '--network' in sys.argv:
            from ios27_network import prepare_network
            def stage_network_file(target, payload, executable):
                runas('test', '!', '-e', target)
                temporary_files[target] = sha256(payload).hexdigest()
                temporary_manifest.write_text(json.dumps(temporary_files))
                upload(target, payload)
                if executable:
                    runas('chmod', '755', target)
            for job in prepare_network(root, adb, suffix, remote, device['runtime_directory'], stage_network_file):
                additional_jobs.append((job['Label'], job))
        eager_extra = {
            'com.apple.distnoted.xpc.daemon', 'com.apple.sleepd', 'com.apple.configd_sim',
            'org.ios27.host-configd', 'org.ios27.network',
        }
        keep_events = {
            'com.apple.distnoted.xpc.daemon', 'com.apple.tccd', 'com.apple.biomed',
            'com.apple.calaccessd', 'com.apple.contactsd', 'com.apple.spotlightknowledged.updater',
        }
        dt_log_jobs = {x.strip() for x in os.environ.get('IOS27_DT_LOG_JOBS', '').split(',') if x.strip()}
        for label, job in additional_jobs:
            for key in ('UserName', 'GroupName', 'KeepAlive', '_PanicOnCrash'):
                job.pop(key, None)
            if on_demand_extra and label not in eager_extra:
                job.pop('RunAtLoad', None)
            if on_demand_extra and label not in keep_events:
                job.pop('LaunchEvents', None)
            job['KeepAlive'] = False
            daemon_log = '/Volumes/SystemRoot' + remote + '/data/var/log/' + label + '.log'
            job['StandardOutPath'] = daemon_log
            job['StandardErrorPath'] = daemon_log
            inserts = []
            if simshim_path:
                inserts.append('/Volumes/SystemRoot' + simshim_path)
            if univ_iosurface_path:
                inserts.append('/Volumes/SystemRoot' + univ_iosurface_path)
            if oslog_path:
                inserts.append('/Volumes/SystemRoot' + oslog_path)
            if inserts or label in dt_log_jobs:
                env = job.setdefault('EnvironmentVariables', {})
                if inserts:
                    env['DYLD_INSERT_LIBRARIES'] = ':'.join(inserts)
                if label in dt_log_jobs:
                    env['OS_ACTIVITY_DT_MODE'] = '1'
                    env['OS_ACTIVITY_MODE'] = 'debug'
            blob = plistlib.dumps(job)
            (directory / 'LaunchDaemons' / (label + '.plist')).write_bytes(blob)
            device['jobs'] = [*device['jobs'], label]
    for label in jobs:
        relative = 'LaunchDaemons/' + label + '.plist'
        original = original_jobs[label]
        job = resolve_feature_flags(plistlib.loads(original), runtime_feature_flags)
        environment = job.setdefault('EnvironmentVariables', {})
        environment['DYLD_INSERT_LIBRARIES'] = '/Volumes/SystemRoot' + library
        if simshim_path:
            environment['DYLD_INSERT_LIBRARIES'] += ':/Volumes/SystemRoot' + simshim_path
        if rbs_trace and label in ('com.apple.SpringBoard', 'com.apple.runningboardd'):
            environment['DYLD_INSERT_LIBRARIES'] += ':/Volumes/SystemRoot' + rbs_path
        if oslog_path and label in ('com.apple.SpringBoard', 'com.apple.backboardd', 'com.apple.runningboardd'):
            environment['DYLD_INSERT_LIBRARIES'] += ':/Volumes/SystemRoot' + oslog_path
        if uisensor_path and label == 'com.apple.backboardd':
            environment['DYLD_INSERT_LIBRARIES'] += ':/Volumes/SystemRoot' + uisensor_path
        if univ_iosurface_path and label == 'com.apple.SpringBoard':
            environment['DYLD_INSERT_LIBRARIES'] += ':/Volumes/SystemRoot' + univ_iosurface_path
        if catalog_path and label == 'com.apple.SpringBoard':
            environment['DYLD_INSERT_LIBRARIES'] += ':/Volumes/SystemRoot' + catalog_path
        if use_iokitsimd and label in ('com.apple.backboardd', 'com.apple.SpringBoard'):
            environment['IOS_SIMULATOR_IOKITSIMD'] = '1'
        if fps_hz is not None and label == 'com.apple.backboardd':
            environment['SIMFB_HZ'] = str(int(fps_hz) if fps_hz.is_integer() else fps_hz)
        if label == 'org.ios27.iosurfaced' and not trace and os.environ.get('IOS27_IOSURFACE_LOG') != '1':
            environment.pop('X86SIM_IOSURFACE_LOG', None)
        if os.environ.get('IOS27_BACKBOARD_ENV') and label == 'com.apple.backboardd':
            for pair in os.environ['IOS27_BACKBOARD_ENV'].split(','):
                if '=' in pair:
                    ek, ev = pair.split('=', 1)
                    if ek.strip():
                        environment[ek.strip()] = ev.strip()
        if os.environ.get('IOS27_CHILD_ENV') and label in ('com.apple.backboardd', 'com.apple.SpringBoard'):
            for pair in os.environ['IOS27_CHILD_ENV'].split(','):
                if '=' in pair:
                    ek, ev = pair.split('=', 1)
                    if ek.strip():
                        environment[ek.strip()] = ev.strip()
        if variant == 'got-check-notify-queue' and label == 'com.apple.notifyd':
            environment['IOS27_NOTIFY_PUBLISHER_SERIAL'] = '1'
        if notify_barrier and label == 'com.apple.notifyd':
            if '--notify-barrier-fallback' in sys.argv[2:]:
                environment['IOS27_NOTIFY_BARRIER_FALLBACK'] = '1'
        modified = plistlib.dumps(job)
        (directory / relative).write_bytes(modified)
    stage_jobs()
    if expose_datamigration:
        name = 'ios27-datamigration-prefix'
        data = (root / name).read_bytes()
        helper_target = remote + '/' + name + '.' + suffix
        runas('test', '!', '-e', helper_target)
        temporary_files[helper_target] = sha256(data).hexdigest()
        temporary_manifest.write_text(json.dumps(temporary_files))
        upload(helper_target, data)
        runas('chmod', '755', helper_target)
        device['datamigration_prefix_helper'] = '/Volumes/SystemRoot' + helper_target
        config.write_text(json.dumps(device, indent=2) + '\n')
    syslog_args = []
    if '--runtime-paths' in sys.argv:
        syslog_args.append('--runtime-paths')
    if '--network' in sys.argv:
        syslog_args.append('--dns')
    if enable_os_activity:
        syslog_args.extend(['--sim-env', 'OS_ACTIVITY_MODE=default'])
    if nonblocking_syslog:
        name = 'ios27-nonblocking-syslog.dylib'
        data = (root / name).read_bytes()
        path = remote + '/' + suffix + '-' + name
        expected = json.loads((root / (name + '-build.json')).read_text())['sha256']
        assert sha256(data).hexdigest() == expected
        runas('test', '!', '-e', path)
        temporary_files[path] = expected
        temporary_manifest.write_text(json.dumps(temporary_files))
        upload(path, data)
        syslog_args.extend(['--sim-env', 'DYLD_INSERT_LIBRARIES=/Volumes/SystemRoot' + path])
    if drain_syslog:
        name = 'android-simulator-syslog'
        data = (root / name).read_bytes()
        syslog_program = remote + '/' + name + '.' + suffix
        runas('test', '!', '-e', syslog_program)
        runas('test', '!', '-e', syslog_socket)
        temporary_files[syslog_program] = sha256(data).hexdigest()
        temporary_manifest.write_text(json.dumps(temporary_files))
        upload(syslog_program, data)
        runas('chmod', '755', syslog_program)
        command = shlex.join(('run-as', package, 'timeout', '-s', 'KILL', str(seconds + 80),
                              syslog_program, syslog_socket))
        with (directory / 'simulator-syslog.log').open('wb') as log:
            syslog_process = subprocess.Popen([*adb, command], stdout=log, stderr=subprocess.STDOUT)
        wait = 'for i in 1 2 3 4 5; do test -S "$1" && exit 0; sleep 1; done; exit 1'
        runas('sh', '-c', wait, 'sh', syslog_socket)
        find_pid = '''for process in /proc/[0-9]*; do
            test "$(readlink "$process/exe" 2>/dev/null)" = "$1" && echo "${process##*/}"
        done
        exit 0'''
        syslog_pid, = runas('sh', '-c', find_pid, 'sh', syslog_program).decode().split()
    bootstrap = plistlib.loads(read_device_file(device['bootstrap_file'].removeprefix('/Volumes/SystemRoot')))
    # RunningBoard supplies each app's container. A forced Child setting
    # conflicts with its per-app paths, whereas ChildDefaults also covers daemons.
    for key in ('HOME', 'CFFIXED_USER_HOME', 'TMPDIR'):
        children = bootstrap['Bootstrap']['Child']
        if key in children:
            bootstrap['Bootstrap']['ChildDefaults'].setdefault(key, children.pop(key))
    bootstrap['Bootstrap']['Paths'] = ['/Volumes/SystemRoot' + job_directory]
    if launch_angels:
        bootstrap['Bootstrap']['Paths'].append('/Volumes/SystemRoot' + device['angel_directory'])
    if dserver_level in ('warning', 'error'):
        bootstrap['LogIPC'] = False
        bootstrap['LogAllBootstrapErrors'] = False
    if fps_hz is not None:
        bootstrap['Bootstrap']['ChildDefaults']['SIMFB_HZ'] = str(int(fps_hz) if fps_hz.is_integer() else fps_hz)
    if drain_syslog:
        socket_view = '/Volumes/SystemRoot' + syslog_socket
        for key in ('Self', 'Child', 'ChildDefaults'):
            bootstrap['Bootstrap'][key]['IOS_SIMULATOR_SYSLOG_SOCKET'] = socket_view
            if enable_os_activity:
                bootstrap['Bootstrap'][key].pop('OS_ACTIVITY_MODE', None)
                bootstrap['Bootstrap'][key].pop('DYLD_PRINT_LIBRARIES', None)
                bootstrap['Bootstrap'][key].pop('DYLD_PRINT_INITIALIZERS', None)
                bootstrap['Bootstrap'][key].pop('DYLD_PRINT_TO_FILE', None)
            if key == 'ChildDefaults':
                child_inserts = []
                if simshim_path:
                    child_inserts.append('/Volumes/SystemRoot' + simshim_path)
                if univ_iosurface_path:
                    child_inserts.append('/Volumes/SystemRoot' + univ_iosurface_path)
                if child_inserts:
                    bootstrap['Bootstrap'][key]['DYLD_INSERT_LIBRARIES'] = ':'.join(child_inserts)
            if use_iokitsimd and key == 'ChildDefaults':
                bootstrap['Bootstrap'][key]['IOS_SIMULATOR_IOKITSIMD'] = '1'
            if key == 'ChildDefaults':
                if os.environ.get('IOS27_STDERR_PROGS'):
                    bootstrap['Bootstrap'][key]['IOS27_STDERR_PROGS'] = os.environ['IOS27_STDERR_PROGS']
                if os.environ.get('IOS27_EXTDIAG'):
                    bootstrap['Bootstrap'][key]['IOS27_EXTDIAG'] = os.environ['IOS27_EXTDIAG']
                if os.environ.get('IOS27_SIGUSR2_BT'):
                    bootstrap['Bootstrap'][key]['IOS27_SIGUSR2_BT'] = os.environ['IOS27_SIGUSR2_BT']
                if os.environ.get('IOS27_CHILD_ENV'):
                    for pair in os.environ['IOS27_CHILD_ENV'].split(','):
                        if '=' in pair:
                            ek, ev = pair.split('=', 1)
                            if ek.strip():
                                bootstrap['Bootstrap'][key][ek.strip()] = ev.strip()
        syslog_args.extend(['--sim-env', 'IOS_SIMULATOR_SYSLOG_SOCKET=' + socket_view])
    if text_input:
        name = 'ios27-text-input.dylib'
        data = (root / name).read_bytes()
        expected = (root / (name + '.sha256')).read_text().strip()
        if sha256(data).hexdigest() != expected:
            raise ValueError('Mismatched text input library checksum')
        target = remote + '/' + suffix + '-' + name
        runas('test', '!', '-e', target)
        temporary_files[target] = expected
        temporary_manifest.write_text(json.dumps(temporary_files))
        upload(target, data)
        defaults = bootstrap['Bootstrap']['ChildDefaults']
        defaults['DYLD_INSERT_LIBRARIES'] += ':/Volumes/SystemRoot' + target
        defaults['IOS27_EXTERNAL_KEYBOARD'] = '1'
        device['text_input'] = True
        if trace:
            defaults['IOS27_TEXT_TRACE'] = '1'
    if audio:
        defaults = bootstrap['Bootstrap']['ChildDefaults']
        defaults['DYLD_INSERT_LIBRARIES'] += ':/Volumes/SystemRoot' + audio_path
        if preview:
            audio_socket = '/Volumes/SystemRoot' + remote + '/data/' + device['audio_socket']
            if len(audio_socket.encode()) >= 104:
                raise ValueError('Simulator audio socket path too long')
            defaults['X86SIM_AUDIO_SOCKET'] = audio_socket
        if trace:
            defaults['X86SIM_AUDIO_LOG'] = '1'
    data = plistlib.dumps(bootstrap)
    bootstrap_target = remote + '/data/var/run/' + suffix + '-bootstrap.plist'
    runas('test', '!', '-e', bootstrap_target)
    temporary_files[bootstrap_target] = sha256(data).hexdigest()
    temporary_manifest.write_text(json.dumps(temporary_files))
    upload(bootstrap_target, data)
    device['bootstrap_file'] = '/Volumes/SystemRoot' + bootstrap_target
    config.write_text(json.dumps(device, indent=2) + '\n')
    # Ctrl+C goes to the whole console group. Let the boot controller stop the runtime first.
    previous_handler = signal.signal(signal.SIGINT, lambda *_: None)
    result = subprocess.run([sys.executable, '-u', tools / 'ios27-boot.py', '--kit', root, '--serial', serial,
                             '--device-config', config, '--guest-uid', guest_identity, '--guest-gid', guest_identity,
                               '--bootstrap-done', '--seconds', str(seconds),
                               '--dserver-log-bytes', str(dserver_log_bytes),
                               '--dserver-log-level', dserver_level,
                              *(['--snapshot-seconds', str(snapshot_seconds)] if snapshot_seconds else []),
                              *(['--trace'] if trace else []),
                             *(['--trace-exits'] if trace_exits else []),
                              *(['--preview-on-frame'] if preview else []), *syslog_args])
    signal.signal(signal.SIGINT, previous_handler)
    collect_logs(directory, device['jobs'])
    frames = subprocess.run([*adb, shlex.join(('run-as', package, 'ls', '-l',
                            remote + '/data/framebuffer.ring', remote + '/data/framebuffer.bgra'))],
                            capture_output=True, text=True, timeout=40)
    (directory / 'frame-files.txt').write_text(frames.stdout + frames.stderr)
    print(frames.stdout + frames.stderr, end='')
    print('Diagnostic logs:', directory)
finally:
    if syslog_process is not None:
        syslog_process.terminate()
        syslog_process.wait(timeout=10)
    if mtlvk_process is not None:
        mtlvk_process.terminate()
        try:
            mtlvk_process.wait(timeout=10)
        except subprocess.TimeoutExpired:
            mtlvk_process.kill()
            mtlvk_process.wait(timeout=5)
    try:
        subprocess.run([*adb[:3], 'wait-for-device'], check=True, timeout=45)
    except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
        print('Device unavailable during cleanup:', error, file=sys.stderr)
        print('Recover with: python tools/ios27-ui.py --kit "' + str(root) + '" --recover ' + directory.name,
              file=sys.stderr)
    else:
        if syslog_pid:
            stop = 'if test "$(readlink /proc/$1/exe 2>/dev/null)" = "$2"; then kill "$1"; fi'
            runas('sh', '-c', stop, 'sh', syslog_pid, syslog_program)
        if mtlvk_pid:
            stop = 'if test "$(readlink /proc/$1/exe 2>/dev/null)" = "$2"; then kill "$1" 2>/dev/null || true; fi'
            runas('sh', '-c', stop, 'sh', mtlvk_pid, mtlvk_program)
        if result is not None and result.returncode:
            cleanup_dns(directory, temporary_files)
        cleanup_jobs(directory, temporary_files)
        if syslog_process is not None:
            runas('sh', '-c', 'if test -S "$1"; then rm "$1"; fi', 'sh', syslog_socket)
        if mtlvk_process is not None:
            runas('sh', '-c', 'if test -S "$1"; then rm "$1"; fi', 'sh', mtlvk_socket)
raise SystemExit(result.returncode if result is not None else 1)
