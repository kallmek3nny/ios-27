"""Run one ARM64 simulator session or API probe in the staged Android host."""
from pathlib import Path
from contextlib import nullcontext
import argparse
import base64
import hashlib
import io
import json
import re
import secrets
import shlex
import struct
import subprocess
import tarfile
import threading
import time

from ios27_device import KIT, select_device
from ios27_telemetry import telemetry_session

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--kit', type=Path, default=KIT)
parser.add_argument('--serial')
parser.add_argument('--seconds', type=int, default=45)
parser.add_argument('--sim-env', action='append', default=[], metavar='KEY=VALUE')
parser.add_argument('--bootstrap-done', action='store_true')
parser.add_argument('--preview-on-frame', action='store_true')
parser.add_argument('--trace', action='store_true')
parser.add_argument('--trace-exits', action='store_true')
parser.add_argument('--dserver-log-bytes', type=int, default=2097152)
parser.add_argument('--dserver-log-level', choices=['debug', 'info', 'warning', 'error'], default='debug')
parser.add_argument('--test-program')
parser.add_argument('--test-marker')
parser.add_argument('--dns', action='store_true', help='start a per-prefix Android DNS bridge')
parser.add_argument('--runtime-paths', action='store_true', help='mount resource directories in the private simulator prefix')
parser.add_argument('--snapshot-seconds', type=int, default=0)
parser.add_argument('--guest-uid', type=int, default=501)
parser.add_argument('--guest-gid', type=int, default=20)
parser.add_argument('--device-config', type=Path)
args = parser.parse_args()
root = args.kit.resolve()
if not args.device_config:
    args.device_config = root / 'simulator-device-min.json'
if args.trace_exits:
    args.trace = True
trace_binary = 'native-trace-exit' if args.trace_exits else 'native-trace'
if not 0 <= args.guest_uid < 2**32 or not 0 <= args.guest_gid < 2**32:
    parser.error('guest IDs must fit unsigned 32-bit values')
if bool(args.test_program) != bool(args.test_marker):
    parser.error('--test-program and --test-marker must be provided together')
if args.test_program and args.preview_on_frame:
    parser.error('--preview-on-frame requires a UI boot')
if not 5 <= args.seconds <= 86400:
    parser.error('--seconds must be between 5 and 86400')
if args.dserver_log_bytes < 1:
    parser.error('--dserver-log-bytes must be positive')
if args.snapshot_seconds and (not args.trace or not 1 <= args.snapshot_seconds < args.seconds):
    parser.error('--snapshot-seconds requires --trace and must precede the deadline')
overrides = {}
for entry in args.sim_env:
    key, separator, value = entry.partition('=')
    if not separator or not re.fullmatch(r'[A-Z_][A-Z0-9_]*', key) or any(c in value for c in '\r\n\x00'):
        parser.error('invalid --sim-env entry')
    if key in ('LD_LIBRARY_PATH', 'LD_PRELOAD', 'DYLD_PRINT_TO_FILE'):
        parser.error('reserved --sim-env key: ' + key)
    overrides[key] = value
device = json.loads(args.device_config.read_text())
preview_options = ['--ez', 'textInput', 'true' if device.get('text_input') else 'false']
if 'audio_socket' in device:
    if not re.fullmatch(r'audio-[0-9a-f]{8}\.sock', device['audio_socket']):
        parser.error('invalid audio socket')
    preview_options.extend(['--es', 'audioSocket', device['audio_socket']])
staged = json.loads((root / 'runtime-device-stage.json').read_text())
assert staged['completed'] and device['runtime_directory'] == staged['device_runtime_root']
package, serial = 'org.ios27.host', args.serial or select_device()
base = '/data/user/0/' + package + '/files/darling'
name = 'pfx-sim-' + secrets.token_hex(4)
prefix = base + '/' + name
view = '/Volumes/SystemRoot'


def runas(*arguments, check=True, timeout=30):
    result = subprocess.run(['adb', '-s', serial, 'shell', 'run-as', package, *arguments],
                            capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=timeout)
    if check and result.returncode:
        raise RuntimeError(result.stdout + result.stderr)
    return result


def frame_header(timeout=6):
    path = relative + '/data/framebuffer.ring'
    result = subprocess.run(['adb', '-s', serial, 'exec-out', 'run-as', package, 'head', '-c', '272', path],
                            capture_output=True, timeout=timeout)
    if result.returncode or len(result.stdout) != 272 or result.stdout[:4] != b'SFBR':
        return None
    sequence, slot = struct.unpack_from('<QI', result.stdout, 32)
    if not sequence or slot >= 4:
        return None
    slot_sequence, _, width, height, stride = struct.unpack_from('<QQIII', result.stdout, 64 + slot * 32)
    if slot_sequence != sequence or not width or not height or stride < width * 4:
        return None
    producer, = struct.unpack_from('<Q', result.stdout, 264)
    return {'producer': producer, 'sequence': sequence, 'width': width, 'height': height}


helpers = json.loads((root / 'simulator-helpers-staged.json').read_text())
if args.runtime_paths:
    helpers['ios27-guest-runtime-paths'] = json.loads((root / 'guest-runtime-paths-build.json').read_bytes())['sha256']
if args.dns:
    from ios27_network import dns_session
    helpers['ios27-guest-network-start'] = json.loads((root / 'guest-network-start-build.json').read_bytes())['sha256']
for helper, expected in helpers.items():
    assert runas('sha256sum', base + '/libexec/darling/usr/libexec/' + helper).stdout.split()[0] == expected
relative = 'files/' + Path(device['device_directory']).name
assert device['device_directory'] == '/data/user/0/' + package + '/' + relative
local = Path(device['local_directory'])
environment_hash = hashlib.sha256((local / 'sim.env').read_bytes()).hexdigest()
existing = runas('sha256sum', relative + '/sim.env', check=False)
if existing.returncode == 0:
    assert existing.stdout.split()[0] == environment_hash
else:
    runas('mkdir', relative)
    runas('chmod', '700', relative)
    memory = io.BytesIO()
    with tarfile.open(fileobj=memory, mode='w:gz') as archive:
        archive.add(local, arcname='.')
    command = 'run-as ' + package + ' sh -c ' + shlex.quote('base64 -d | tar -xozf - -C ' + relative)
    subprocess.run(['adb', '-s', serial, 'shell', '-T', command], input=base64.b64encode(memory.getvalue()),
                   check=True, timeout=60)
    assert runas('sha256sum', relative + '/sim.env').stdout.split()[0] == environment_hash

sim_log = base + '/tmp/' + name + '-simdyld.log'
sim_environment = dict(line.split('=', 1) for line in (local / 'sim.env').read_text().splitlines() if line)
sim_environment.update(overrides)
sim_environment['DYLD_PRINT_TO_FILE'] = view + sim_log
sim_bytes = ''.join(key + '=' + value + '\n' for key, value in sim_environment.items()).encode()
sim_env_host = base + '/tmp/' + name + '-sim.env'
command = 'run-as ' + package + ' sh -c ' + shlex.quote('base64 -d > ' + shlex.quote(sim_env_host))
subprocess.run(['adb', '-s', serial, 'shell', '-T', command], input=base64.b64encode(sim_bytes),
               check=True, timeout=30)
runas('chmod', '600', sim_env_host)
sim_environment_hash = hashlib.sha256(sim_bytes).hexdigest()
assert runas('sha256sum', sim_env_host).stdout.split()[0] == sim_environment_hash

username = runas('id', '-un').stdout.strip()
job_hashes = {}
for label in device.get('jobs', []):
    if not re.fullmatch(r'[A-Za-z0-9_.-]+', label):
        raise ValueError('invalid job label: ' + label)
    job_file = 'LaunchDaemons/' + label + '.plist'
    digest = hashlib.sha256((local / job_file).read_bytes()).hexdigest()
    job_hashes[label] = digest
if job_hashes:
    job_directory = device.get('job_directory', device['device_directory'] + '/LaunchDaemons')
    if not re.fullmatch(re.escape(device['device_directory']) + r'/(?:LaunchDaemons|jobs-[a-z0-9-]+)', job_directory):
        raise ValueError('Invalid device job directory')
    angels = set(device.get('angels', []))
    if angels:
        angel_directory = device['angel_directory']
        expected = device['runtime_directory'] + '/System/Library/LaunchAngels/.ios27-' + args.device_config.parent.name
        if (angel_directory != expected or not angels.issubset(job_hashes) or
                not re.fullmatch(r'[a-z0-9-]+', args.device_config.parent.name)):
            raise ValueError('Invalid session LaunchAngels directory or job list')
    targets = {(angel_directory if label in angels else job_directory) + '/' + label + '.plist': digest
               for label, digest in job_hashes.items()}
    hashes = {line.split()[1]: line.split()[0] for line in runas('sha256sum', *targets).stdout.splitlines()}
    if hashes != targets:
        raise RuntimeError('LaunchDaemons hashes differ from staged configuration')
init_program = '/usr/libexec/ios27-simhost'
init_arguments = ['/usr/libexec/ios27-sim-env-exec', view + sim_env_host,
                  device['launchd'], device['bootstrap_file']]
if 'datamigration_prefix_helper' in device:
    framework = view + device['runtime_directory'] + '/System/Library/PrivateFrameworks/DataMigration.framework'
    init_arguments[:0] = [device['datamigration_prefix_helper'], framework]
if args.test_program:
    init_program = '/usr/libexec/ios27-sim-env-exec'
    init_arguments = [view + sim_env_host, args.test_program]
if args.dns:
    init_arguments[:0] = [view + base + '/tmp/' + name + '.dns', init_program]
    init_program = '/usr/libexec/ios27-guest-network-start'
if args.runtime_paths:
    init_arguments.insert(0, init_program)
    init_program = '/usr/libexec/ios27-guest-runtime-paths'
environment = ['DARLING_NONROOT=1', 'DPREFIX=' + prefix, 'HOME=' + base + '/home',
               'TMPDIR=' + base + '/tmp', 'USER=' + username, 'LOGNAME=' + username,
                'DSERVER_LOG_LEVEL=' + args.dserver_log_level, 'DYLD_PRINT_LIBRARIES=1', 'DYLD_PRINT_INITIALIZERS=1',
               'DYLD_PRINT_TO_FILE=' + base + '/tmp/' + name + '-hostdyld.log',
               'DSERVER_INIT=/usr/libexec/ios27-init-runner-v2',
               'IOS27_INIT_UID=' + str(args.guest_uid), 'IOS27_INIT_GID=' + str(args.guest_gid),
               'IOS27_INIT_PROGRAM=' + init_program,
               'IOS27_INIT_ARGS=' + '\n'.join(init_arguments),
               'IOS27_INIT_REPORT=' + view + base + '/tmp/' + name + '-result.json',
               'IOS27_INIT_OUTPUT=' + view + base + '/tmp/' + name + '-output.log']
if args.bootstrap_done:
    environment.append('SIMHOST_BOOTSTRAP_DONE=1')
child_dyld_log = device['device_directory'] + '/data/var/log/dyld-simulator.log'
archived_logs = []
if not args.test_program:
    log_paths = [child_dyld_log] + [device['device_directory'] + '/data/var/log/' + label + '.log' for label in job_hashes]
    statements = []
    for path in log_paths:
        backup = path + '.before-' + name
        statements.append('if test -f ' + shlex.quote(path) + '; then mv ' + shlex.quote(path) + ' ' + shlex.quote(backup) + '; fi')
        archived_logs.append(backup)
    subprocess.run(['adb', '-s', serial, 'shell', '-T', f'run-as {package} sh'],
                   input=('\n'.join(statements) + '\n').encode('utf-8'), check=True, timeout=30)
if args.snapshot_seconds:
    environment.append('IOS27_TRACE_SNAPSHOT_SECONDS=' + str(args.snapshot_seconds))
record = {'prefix': prefix, 'foreground_used': False, 'helpers_sha256': helpers,
          'dserver_log_level': args.dserver_log_level,
          'bootstrap_done_requested': args.bootstrap_done,
          'previous_log_backup_candidates': archived_logs,
          'configured_jobs_sha256': job_hashes,
          'base_environment_sha256': environment_hash, 'environment_sha256': sim_environment_hash,
          'simulator_environment_overrides': overrides, 'seconds': args.seconds,
           'guest_uid': args.guest_uid, 'guest_gid': args.guest_gid,
           'springboard_started': False, 'rendered_ios_frame': False, 'native_fault_trace': args.trace}
if args.test_program:
    record.update(simulator_test_program=args.test_program, simulator_test_marker=args.test_marker)
if args.trace:
    record['native_trace_sha256'] = runas('sha256sum', base + '/bin/' + trace_binary).stdout.split()[0]
if args.snapshot_seconds:
    record['native_snapshot_seconds'] = args.snapshot_seconds
launchd_log = prefix + '/private/var/tmp/com.apple.CoreSimulator.SimDevice.' + device['udid'] + '/launchd.log'
# The guest workers create their own sessions. Match the per-boot working
# directory or init report before shutting down a runtime executable. The
# lifecycle reader is a separate toybox process with this boot's exact argv.
def session_cleanup(base, name, launchd_log):
    prefix = base + '/' + name
    alias = base.replace('/data/user/0/', '/data/data/', 1)
    return rf'''logfile={shlex.quote(launchd_log)}
for pid in $(ps -u "$(id -u)" -o PID); do
    case "$pid" in ''|*[!0-9]*) continue;; esac
    item=/proc/$pid
    exe=$(readlink "$item/exe" 2>/dev/null) || continue
    case "$exe" in
        {base}/*|{alias}/*)
            cwd=$(readlink "$item/cwd" 2>/dev/null)
            if test "$cwd" != "{prefix}" && test "$cwd" != "{alias}/{name}"; then
                tr '\000' '\n' < "$item/environ" 2>/dev/null | grep -qF "{name}" || \
                ls -l "$item/fd" 2>/dev/null | grep -qF "{name}" || continue
            fi;;
        /system/bin/toybox|/system/bin/tail)
            test "$(tr '\000' ' ' < "$item/cmdline" 2>/dev/null)" = "tail -n +1 -F $logfile " || continue;;
        *) continue;;
    esac
    test "$(readlink "$item/exe" 2>/dev/null)" = "$exe" || continue
    kill -KILL "$pid" 2>/dev/null && echo "$pid $exe"
done
exit 0'''


cleanup = session_cleanup(base, name, launchd_log)
stream = None
events = root / (name + '-lifecycle.log')
try:
    if not args.test_program:
        # Retain the first launch and any later exits even when launchd rotates its files.
        follow = '''for i in $(seq 1 45); do
            if test -f "$1"; then exec tail -n +1 -F "$1"; fi
            sleep 1
        done'''
        command = shlex.join(['run-as', package, 'timeout', '-s', 'KILL', str(args.seconds + 10), 'sh', '-c', follow, 'sh', launchd_log])
        with events.open('xb') as output:
            stream = subprocess.Popen(['adb', '-s', serial, 'shell', '-T', command], stdout=subprocess.PIPE, stderr=output)
            boot_t0 = time.monotonic()
            def capture_events():
                seen = set()
                milestones = (
                    (b'Successfully spawned SpringBoard[', 'sb', 'SpringBoard started'),
                    (b'Successfully spawned lsd[', 'lsd', 'Core services online (cfprefsd, lsd, containermanagerd)'),
                    (b'Successfully spawned PosterBoard[', 'pb', 'PosterBoard started (loading wallpaper)'),
                    (b'Successfully spawned WidgetRenderer_Default[', 'wr', 'Home Screen widgets ready'),
                    (b'Successfully spawned MobileSafari[', 'safari', 'Launched MobileSafari'),
                    (b'Successfully spawned WebContent[', 'wk_wc', 'WebKit WebContent started'),
                    (b'Successfully spawned Networking[', 'wk_net', 'WebKit Networking started'),
                    (b'Successfully spawned GPU[', 'wk_gpu', 'WebKit GPU started'),
                    (b'Successfully spawned Preferences[', 'prefs', 'Launched Settings'),
                    (b'Successfully spawned Maps[', 'maps', 'Launched Maps'),
                )
                sb_pid_tag = None
                with events.open('ab', buffering=0) as saved:
                    for line in stream.stdout:
                        if any(term in line for term in (b'Successfully spawned', b'exited due', b'has crashed', b'spawn failed')):
                            saved.write(line)
                            el = int(time.monotonic() - boot_t0)
                            if sb_pid_tag is None and b'Successfully spawned SpringBoard[' in line:
                                m_sb = re.search(rb'SpringBoard\[(\d+)\]', line)
                                if m_sb:
                                    sb_pid_tag = b'(pid/' + m_sb.group(1) + b'/com.apple.MercuryPoster.'
                            if sb_pid_tag and 'mercury_live' not in seen and sb_pid_tag in line and b'Successfully spawned MercuryPosterExtension[' in line:
                                seen.add('mercury_live')
                                print(f'[+{el:3d}s] Live 3D Mercury wallpaper active — Home Screen ready!', flush=True)
                            for needle, key, label in milestones:
                                if key not in seen and needle in line:
                                    seen.add(key)
                                    print(f'[+{el:3d}s] {label}', flush=True)
            follower = threading.Thread(target=capture_events, daemon=True)
            follower.start()
    trace = [base + '/bin/' + trace_binary] if args.trace else []
    if trace:
        command = shlex.join(['run-as', package, 'env', *environment, 'timeout', '-s', 'KILL', str(args.seconds),
                              *trace, base + '/bin/darling', 'exec', base + '/bin/guest-startup']) + ' </dev/null'
    else:
        # darling exec waits 60s for macOS shellspawn and exits 1 even while iOS launchd_sim is healthy;
        # keep the container alive for the full --seconds budget while darlingserver (.init.pid) is running.
        hold = (
            'start=$(date +%s)\n' +
            shlex.quote(base + '/bin/darling') + ' exec ' + shlex.quote(base + '/bin/guest-startup') + ' &\n'
            'sleep 3\n'
            'init_pid=$(cat ' + shlex.quote(prefix + '/.init.pid') + ' 2>/dev/null || true)\n'
            'while test -n "$init_pid" && kill -0 "$init_pid" 2>/dev/null; do\n'
            '  now=$(date +%s)\n'
            f'  if test "$((now-start))" -ge {args.seconds}; then\n'
            '    echo "ios27: phone deadline reached"\n'
            '    break\n'
            '  fi\n'
            '  sleep 1\n'
            'done\n'
            'if test -n "$init_pid"; then\n' + cleanup + '\nfi\n'
            'wait || true\n'
        )
        command = shlex.join(['run-as', package, 'env', *environment, 'timeout', '-s', 'KILL', str(args.seconds + 6),
                              'sh', '-c', hold]) + ' </dev/null'
    ui_session = args.device_config.parent if device.get('job_directory') and not args.test_program else None
    session_label = ui_session.name if ui_session else name
    resolver = dns_session(root, serial, package, base, name, args.seconds, record, ui_session) if args.dns else nullcontext()
    telemetry = telemetry_session(root, serial, session_label, interval_s=15.0, record=record) if not args.test_program else nullcontext()
    with resolver, telemetry, (root / (name + '.log')).open('w') as log:
        adb_command = ['adb', '-s', serial, 'shell', command]
        if not args.preview_on_frame:
            print(f'Starting {name} for up to {args.seconds} seconds', flush=True)
            record['controller_exit'] = subprocess.run(adb_command, stdout=log, stderr=subprocess.STDOUT,
                                                        timeout=args.seconds + 35).returncode
        else:
            try:
                original_frame = frame_header(timeout=15)
            except subprocess.TimeoutExpired:
                original_frame = frame_header(timeout=25)
            deadline = time.monotonic() + args.seconds + 35
            print(f'Starting {name} for up to {args.seconds} seconds', flush=True)
            with subprocess.Popen(adb_command, stdout=log, stderr=subprocess.STDOUT) as controller:
                try:
                    while controller.poll() is None and time.monotonic() < deadline:
                        try:
                            current_frame = frame_header()
                            if current_frame and current_frame != original_frame:
                                record['frame_ring_publication'] = current_frame
                                preview = subprocess.run(['adb', '-s', serial, 'shell', 'am', 'start', '-W',
                                                          '-n', package + '/.NativeFrameActivity', '--es', 'device',
                                                          Path(relative).name, *preview_options],
                                                         capture_output=True, text=True, timeout=15)
                                record['preview_start_output'] = preview.stdout + preview.stderr
                                record['foreground_used'] = preview.returncode == 0 and 'Error:' not in record['preview_start_output']
                                if record['foreground_used']:
                                    time.sleep(1)
                                    later_frame = frame_header()
                                    if (later_frame and later_frame['producer'] == current_frame['producer']
                                            and later_frame['sequence'] > current_frame['sequence']):
                                        record['frame_ring_advanced'] = later_frame
                                        record['frame_stream_live'] = True
                                    screenshot = subprocess.run(['adb', '-s', serial, 'exec-out', 'screencap', '-p'],
                                                                capture_output=True, timeout=8)
                                    if screenshot.stdout.startswith(b'\x89PNG\r\n\x1a\n'):
                                        screenshot_path = root / (name + '-android-screen.png')
                                        screenshot_path.write_bytes(screenshot.stdout)
                                        record['preview_screenshot'] = str(screenshot_path)
                                break
                        except subprocess.TimeoutExpired:
                            pass
                        time.sleep(2)
                    record['controller_exit'] = controller.wait(timeout=max(1, deadline - time.monotonic()))
                except KeyboardInterrupt:
                    record['interrupted'] = True
                    controller.terminate()
                    record['controller_exit'] = controller.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    controller.kill()
                    record['controller_exit'] = controller.wait(timeout=10)
                    record['controller_timed_out'] = True
finally:
    stopped = subprocess.run(['adb', '-s', serial, 'shell', 'run-as ' + package + ' sh -c ' + shlex.quote(cleanup)],
                             capture_output=True, text=True, timeout=30)
    if stream is not None:
        try:
            record['lifecycle_exit'] = stream.wait(timeout=3)
        except subprocess.TimeoutExpired:
            stream.terminate()
            record['lifecycle_exit'] = stream.wait(timeout=10)
        follower.join(timeout=5)
        record['lifecycle_log'] = str(events)
    record['cleanup_exit'] = stopped.returncode
    if stopped.returncode:
        record['cleanup_error'] = stopped.stderr
    record['leftovers_killed'] = stopped.stdout.splitlines()
    for label, path in [('dserver', prefix + '/private/var/log/dserver.log'),
                         ('hostdyld', base + '/tmp/' + name + '-hostdyld.log'),
                         ('simdyld', sim_log),
                         ('childdyld', child_dyld_log),
                          ('launchd', launchd_log),
                         ('output', base + '/tmp/' + name + '-output.log')]:
        log_bytes = args.dserver_log_bytes if label == 'dserver' else 2097152
        result = runas('tail', '-c', str(log_bytes), path, check=False, timeout=60)
        record[label + '_log_read_exit'] = result.returncode
        (root / (name + '-' + label + '.log')).write_text(result.stdout + result.stderr, encoding='utf-8')
        if label == 'launchd':
            # The tail often rolls past the first launch during interactive sessions.
            lookup = 'grep -qF "Successfully spawned SpringBoard[" "$1"*'
            record['springboard_started'] = ((events.exists() and b'Successfully spawned SpringBoard[' in events.read_bytes()) or
                                             runas('sh', '-c', shlex.quote(lookup), 'sh', path, check=False).returncode == 0)
        if label == 'output':
            record['guest_output'] = result.stdout
            record['simulator_service_port_received'] = bool(re.search(
                r'^simhost: sent service port 0x[0-9a-f]+: 0$', result.stdout, re.MULTILINE))
    result = runas('cat', base + '/tmp/' + name + '-result.json', check=False)
    if result.returncode == 0:
        record['guest_exit'] = json.loads(result.stdout)
    if args.test_program:
        status = record.get('guest_exit', {})
        record['simulator_test_passed'] = bool(status.get('waited') and status.get('exited') and
            status.get('exit_code') == 0 and args.test_marker in record.get('guest_output', ''))
    if record.get('frame_stream_live') and record['springboard_started']:
        record['rendered_ios_frame'] = True
    with (root / (name + '.json')).open('x') as output:
        json.dump(record, output, indent=2)
        output.write('\n')
    latest = root / 'simulator-boot-latest.json'
    if latest.exists():
        backup = latest.with_name(latest.name + time.strftime('.bak-%Y%m%d-%H%M%S'))
        with backup.open('xb') as saved:
            saved.write(latest.read_bytes())
        print('Boot record backup saved at', backup, flush=True)
    latest.write_text(json.dumps(record, indent=2) + '\n')
print(json.dumps(record, indent=2))
raise SystemExit(0 if record.get('simulator_test_passed' if args.test_program else 'simulator_service_port_received') else 1)
