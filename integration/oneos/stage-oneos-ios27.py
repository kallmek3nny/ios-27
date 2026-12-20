"""Stage a self-contained OneOS + iOS 27 runtime tree (zero PC/Python required on boot).

Pre-resolves Apple's iOS 27 FeatureFlag LaunchDaemons & LaunchAngels, wires fixed
OneOS socket paths (mtlvk-oneos.sock, dns-oneos.sock, syslog-oneos.sock,
audio-oneos.sock), packages OneOSIos27Display.dex + ios27-evdev-hid +
ios27-aaudio-bridge + launch-guest.sh + oneos_ios27_{preflight,switch,return}.sh,
and emits manifest.sha256 verified by oneos_ios27_preflight.sh.

Modes:
  1. Local OneOS container bundle:
     python integration/oneos/stage-oneos-ios27.py --runtime-root /path/to/RuntimeRoot --output out/oneos-stage

  2. Live unrooted Android userspace stage on a connected Galaxy (safe non-root test):
     python integration/oneos/stage-oneos-ios27.py --serial R5CY326JZ8X --adb-userspace-stage
"""

from __future__ import annotations

import argparse
from hashlib import sha256
import io
import json
from pathlib import Path
import plistlib
import re
import shlex
import shutil
import subprocess
import sys
import tarfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
TOOLS = ROOT / 'tools'
sys.path.insert(0, str(TOOLS))

from ios27_device import KIT, select_device  # noqa: E402
from ios27_network import android_link  # noqa: E402

PACKAGE = 'org.ios27.host'

# Matches the verified full iOS 27 stack in tools/ios27-ui.py (excluding trapping
# syncdefaultsd, appprotectiond, and managedconfiguration.profiled).
EXTRA_DAEMONS: tuple[str, ...] = (
    'com.apple.diagnosticd', 'com.apple.cfprefsd.xpc.daemon',
    'com.apple.cfprefsd.xpc.daemon.system', 'com.apple.distnoted.xpc.daemon',
    'com.apple.containermanagerd.system', 'com.apple.containermanagerd',
    'com.apple.mobile.installd', 'com.apple.lsd', 'com.apple.iconservices.iconservicesagent',
    'com.apple.pluginkit.pkd', 'com.apple.systemstatusd',
    'com.apple.calaccessd', 'com.apple.TextInput.kbd', 'com.apple.splashboardd',
    'com.apple.pasteboard.pasted', 'com.apple.Safari.History',
    'com.apple.searchd', 'com.apple.corespotlightservice', 'com.apple.spotlightknowledged.updater',
    'com.apple.sleepd',
    'com.apple.chronod', 'com.apple.replicatord', 'com.apple.liveactivitiesd',
    'com.apple.biomed', 'com.apple.FileCoordination',
    'com.apple.contactsd', 'com.apple.assetsd', 'com.apple.FileProvider',
    'com.apple.DesktopServicesHelper', 'com.apple.assistant_cdmd', 'com.apple.usernotificationsd',
    'com.apple.tccd', 'com.apple.mobilegestalt.xpc', 'com.apple.fontservicesd',
    'com.apple.geod', 'com.apple.navd', 'com.apple.Maps.mapssyncd', 'com.apple.nanoregistryd',
    'com.apple.remindd', 'com.apple.medialibraryd', 'com.apple.donotdisturbd', 'com.apple.mediaremoted',
    'com.apple.installcoordinationd', 'com.apple.mobiletimerd', 'com.apple.locationd',
    'com.apple.financed', 'com.apple.passd', 'com.apple.finhealthd', 'com.apple.healthd', 'com.apple.healthappd',
    'com.apple.StatusKitAgent', 'com.apple.sharingd',
    'com.apple.CoreAuthentication.daemon', 'com.apple.storekitd', 'com.apple.quicklook.ThumbnailsAgent',
    'com.apple.midiserver-sim', 'com.apple.wcd', 'com.apple.voiced',
    'com.apple.GameController.gamecontrollerd', 'com.apple.PointerUI.pointeruid', 'com.apple.DragUI.druid',
    'com.apple.nanotimekitcompaniond', 'com.apple.accountsd', 'com.apple.ctkd',
    'com.apple.configd_sim', 'com.apple.cfnetwork.cfnetworkagent',
    'com.apple.nsurlsessiond', 'com.apple.webprivacyd', 'com.apple.trustd',
    'com.apple.securityd', 'com.apple.cloudd', 'com.apple.browserkitd',
    'com.apple.SafariBookmarksSyncAgent',
)

LAUNCH_ANGELS: tuple[str, ...] = (
    'com.apple.InputUI', 'com.apple.UIKit.OverlayUI',
    'com.apple.PosterBoard', 'com.apple.PhotosViewService',
    'com.apple.sharinguiservice', 'com.apple.LocalAuthenticationUIService',
)

CORE_JOBS: tuple[str, ...] = (
    'com.apple.notifyd', 'com.apple.runningboardd', 'com.apple.backboardd',
    'com.apple.SpringBoard', 'org.ios27.iosurfaced',
)

EAGER_EXTRA = {
    'com.apple.distnoted.xpc.daemon', 'com.apple.sleepd', 'com.apple.configd_sim',
    'org.ios27.host-configd', 'org.ios27.network',
}

KEEP_EVENTS = {
    'com.apple.distnoted.xpc.daemon', 'com.apple.tccd', 'com.apple.biomed',
    'com.apple.calaccessd', 'com.apple.contactsd', 'com.apple.spotlightknowledged.updater',
}

METAL_SERVICE_NAMES = (
    'com.apple.metal.simulator',
    'com.apple.metal.simulator.backboardd',
    'com.apple.metal.simulator.SpringBoard',
    'com.apple.metal.simulator.PosterBoard',
    'com.apple.metal.simulator.MercuryPosterExtension',
    'com.apple.metal.simulator.iconservicesagent',
)


def collect_feature_domains(obj: object, domains: set[str]) -> None:
    if isinstance(obj, dict):
        for cond in ('#IfFeatureFlagEnabled', '#IfFeatureFlagDisabled'):
            if cond in obj and isinstance(obj[cond], str):
                domains.add(obj[cond].partition('/')[0])
        for value in obj.values():
            collect_feature_domains(value, domains)
    elif isinstance(obj, list):
        for item in obj:
            collect_feature_domains(item, domains)


def resolve_feature_flags(value: object, flags: dict[str, dict]) -> object:
    conds = ('#IfFeatureFlagEnabled', '#IfFeatureFlagDisabled', '#IfVariant')

    def enabled(name: str) -> bool:
        dom, _, flag = name.partition('/')
        entry = (flags.get(dom) or {}).get(flag)
        if not isinstance(entry, dict):
            return False
        if 'Enabled' in entry:
            return bool(entry['Enabled'])
        return entry.get('DevelopmentPhase') == 'FeatureComplete'

    def cond_true(node: dict) -> bool:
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
            assert isinstance(out, dict)
            if isinstance(branch, dict):
                out.update(resolve_feature_flags(branch, flags))
            return out
        out = {}
        for k, v in value.items():
            resolved = resolve_feature_flags(v, flags)
            if resolved is False and isinstance(v, dict) and any(c in v for c in conds):
                continue
            out[k] = resolved
        return out
    if isinstance(value, list):
        return [resolve_feature_flags(item, flags) for item in value]
    return value


def _tar_read_from_device(serial: str, cwd: str, rel_paths: list[str]) -> dict[str, bytes]:
    if not rel_paths:
        return {}
    archive = subprocess.check_output(
        ['adb', '-s', serial, 'exec-out', 'run-as', PACKAGE, 'sh', '-c',
         'cd "$1" && shift; files=""; for f in "$@"; do test -f "$f" && files="$files $f"; done; '
         'test -n "$files" && tar -cf - $files || true',
         'sh', cwd, *rel_paths],
        timeout=60,
    )
    out: dict[str, bytes] = {}
    if not archive:
        return out
    with tarfile.open(fileobj=io.BytesIO(archive), mode='r:') as tar:
        for member in tar.getmembers():
            if member.isfile():
                extracted = tar.extractfile(member)
                if extracted is not None:
                    out[member.name.lstrip('./')] = extracted.read()
    return out


def _read_local_files(base: Path, rel_paths: list[str]) -> dict[str, bytes]:
    out: dict[str, bytes] = {}
    for rel in rel_paths:
        p = base / rel
        if p.is_file():
            out[rel] = p.read_bytes()
    return out


def _write_lf(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(text.replace('\r\n', '\n').encode('utf-8'))


def _push_runas(serial: str, local_path: Path, remote_path: str, mode: str = '644') -> None:
    tmp = f'/data/local/tmp/oneos-ios27-{local_path.name}'
    subprocess.run(['adb', '-s', serial, 'push', str(local_path), tmp],
                   check=True, capture_output=True, timeout=120)
    try:
        subprocess.run(
            ['adb', '-s', serial, 'shell',
             f'run-as {PACKAGE} sh -c {shlex.quote(f"mkdir -p $(dirname {shlex.quote(remote_path)}) && cp {shlex.quote(tmp)} {shlex.quote(remote_path)} && chmod {mode} {shlex.quote(remote_path)}")}'],
            check=True, capture_output=True, timeout=60,
        )
    finally:
        subprocess.run(['adb', '-s', serial, 'shell', f'rm -f {shlex.quote(tmp)}'],
                       check=False, timeout=15)


def build_stage(
    *,
    kit: Path,
    target_root: str,
    darling_dir: str,
    device_dir: str,
    runtime_dir: str,
    local_out: Path,
    fps: int,
    serial: str | None = None,
    local_runtime: Path | None = None,
    include_network: bool = True,
) -> dict[str, object]:
    """Generate all pre-resolved plists, scripts, shims, and manifest into local_out."""
    artifacts_dir = kit / 'oneos-ios27'
    for req in ('OneOSIos27Display.dex', 'ios27-evdev-hid', 'ios27-aaudio-bridge', 'libios27_neon_blit.so'):
        if not (artifacts_dir / req).is_file():
            raise FileNotFoundError(
                f'Missing {artifacts_dir / req}; run python integration/oneos/build-oneos-ios27-artifacts.py first'
            )

    if local_out.exists():
        shutil.rmtree(local_out)
    ld_out = local_out / 'LaunchDaemons'
    la_out = local_out / 'LaunchAngels'
    shims_out = local_out / 'shims'
    helpers_out = local_out / 'runtime-libexec'
    for d in (ld_out, la_out, shims_out, helpers_out):
        d.mkdir(parents=True, exist_ok=True)

    # 1. Load baseline core plists + bootstrap.plist + sim.env
    device_meta = json.loads((kit / 'simulator-device-ui.json').read_text(encoding='utf-8'))
    local_dev_dir = Path(device_meta['local_directory'])
    core_originals: dict[str, bytes] = {}
    if serial:
        dev_rel = [f'LaunchDaemons/{lbl}.plist' for lbl in CORE_JOBS]
        fetched = _tar_read_from_device(serial, device_meta['device_directory'], dev_rel)
        for lbl in CORE_JOBS:
            key = f'LaunchDaemons/{lbl}.plist'
            if key not in fetched:
                raise RuntimeError(f'Missing baseline {key} on device')
            core_originals[lbl] = fetched[key]
        orig_bootstrap = subprocess.check_output(
            ['adb', '-s', serial, 'exec-out', 'run-as', PACKAGE, 'cat',
             device_meta['bootstrap_file'].removeprefix('/Volumes/SystemRoot')],
            timeout=30,
        )
    else:
        for lbl in CORE_JOBS:
            core_originals[lbl] = (local_dev_dir / 'LaunchDaemons' / f'{lbl}.plist').read_bytes()
        orig_bootstrap = (local_dev_dir / 'launchd_bootstrap.plist').read_bytes()

    # 2. Load runtime extra LaunchDaemons + LaunchAngels + FeatureFlags
    spec_paths = (
        [f'LaunchDaemons/{lbl}.plist' for lbl in EXTRA_DAEMONS]
        + [f'LaunchAngels/{lbl}.plist' for lbl in LAUNCH_ANGELS]
    )
    if serial:
        rt_plists = _tar_read_from_device(serial, device_meta['runtime_directory'] + '/System/Library', spec_paths)
    elif local_runtime:
        rt_plists = _read_local_files(local_runtime / 'System/Library', spec_paths)
    else:
        raise ValueError('Either --serial or --runtime-root is required to read runtime plists')

    domains: set[str] = set()
    parsed_core = {lbl: plistlib.loads(raw) for lbl, raw in core_originals.items()}
    for obj in parsed_core.values():
        collect_feature_domains(obj, domains)
    parsed_rt: list[tuple[str, str, dict]] = []
    for rel, raw in rt_plists.items():
        kind, fname = rel.split('/', 1)
        obj = plistlib.loads(raw)
        collect_feature_domains(obj, domains)
        parsed_rt.append((kind, fname[:-6], obj))

    ff_paths = [f'FeatureFlags/Domain/{d}.plist' for d in sorted(domains) if re.fullmatch(r'[A-Za-z0-9_.-]+', d)]
    ff_blobs = (
        _tar_read_from_device(serial, device_meta['runtime_directory'] + '/System/Library', ff_paths)
        if serial else _read_local_files(local_runtime / 'System/Library', ff_paths)
    )
    flags: dict[str, dict] = {}
    for rel, raw in ff_blobs.items():
        try:
            flags[Path(rel).stem] = plistlib.loads(raw)
        except Exception:
            pass

    # 3. Copy shims & helper executables into stage
    shim_files = (
        'iosurface-simulator-got-check.dylib',
        'ios27-metal-shim.dylib',
        'ios27-iosurface-universal.dylib',
        'ios27-audio.dylib',
        'ios27-nonblocking-syslog.dylib',
        'guest-control-catalog.dylib',
        'ios27-bb-uisensor.dylib',
    )
    present_shims: dict[str, str] = {}
    for sf in shim_files:
        src = kit / sf
        if src.is_file():
            shutil.copy2(src, shims_out / sf)
            present_shims[sf] = f'{target_root}/shims/{sf}'

    helper_bins = (
        ('ios27-metalhostd', 'ios27-metalhostd'),
        ('ios27-iokit-service', 'ios27-iokit-service'),
        ('ios27-openurl', 'ios27-openurl'),
        ('ios27-fpsim2host', 'ios27-fpsim2host'),
        ('guest-network-store-simulator', 'ios27-network'),
    )
    present_helpers: dict[str, str] = {}
    for src_name, dst_name in helper_bins:
        src = kit / src_name
        if src.is_file():
            shutil.copy2(src, helpers_out / dst_name)
            present_helpers[dst_name] = f'/usr/libexec/oneos-ios27/{dst_name}'

    dm_helper_src = kit / 'ios27-datamigration-prefix'
    dm_helper_remote = ''
    if dm_helper_src.is_file():
        shutil.copy2(dm_helper_src, shims_out / 'ios27-datamigration-prefix')
        dm_helper_remote = f'{target_root}/shims/ios27-datamigration-prefix'

    darling_tmp = f'{darling_dir}/tmp'
    mtlvk_sock = f'{darling_tmp}/mtlvk-oneos.sock'
    syslog_sock = f'{darling_tmp}/syslog-oneos.sock'
    audio_sock = f'{darling_tmp}/audio-oneos.sock'
    data_log_dir = f'/Volumes/SystemRoot{device_dir}/data/var/log'
    view = '/Volumes/SystemRoot'

    def vpath(p: str) -> str:
        return view + p

    simshim_v = vpath(present_shims['ios27-metal-shim.dylib'])
    univ_v = vpath(present_shims['ios27-iosurface-universal.dylib'])
    gotcheck_v = vpath(present_shims['iosurface-simulator-got-check.dylib'])
    audio_v = vpath(present_shims['ios27-audio.dylib']) if 'ios27-audio.dylib' in present_shims else ''
    catalog_v = vpath(present_shims['guest-control-catalog.dylib']) if 'guest-control-catalog.dylib' in present_shims else ''
    uisensor_v = vpath(present_shims['ios27-bb-uisensor.dylib']) if 'ios27-bb-uisensor.dylib' in present_shims else ''
    nbsyslog_v = vpath(present_shims['ios27-nonblocking-syslog.dylib']) if 'ios27-nonblocking-syslog.dylib' in present_shims else ''

    # 4. Write resolved core LaunchDaemons
    for lbl in CORE_JOBS:
        job = resolve_feature_flags(parsed_core[lbl], flags)
        assert isinstance(job, dict)
        env = job.setdefault('EnvironmentVariables', {})
        inserts = [gotcheck_v, simshim_v]
        if uisensor_v and lbl == 'com.apple.backboardd':
            inserts.append(uisensor_v)
        if univ_v and lbl == 'com.apple.SpringBoard':
            inserts.append(univ_v)
        if catalog_v and lbl == 'com.apple.SpringBoard':
            inserts.append(catalog_v)
        env['DYLD_INSERT_LIBRARIES'] = ':'.join(inserts)
        env['OS_ACTIVITY_MODE'] = 'disable'
        if lbl in ('com.apple.backboardd', 'com.apple.SpringBoard'):
            env['IOS_SIMULATOR_IOKITSIMD'] = '1'
        if lbl == 'com.apple.backboardd':
            # Let bootstrap.plist / bootstrap-tmpfs.plist control SIMFB_HZ (0 in OneOS takeover) and SIMHID_LOG.
            env.pop('SIMFB_HZ', None)
        if lbl == 'org.ios27.iosurfaced':
            env.pop('X86SIM_IOSURFACE_LOG', None)
        (ld_out / f'{lbl}.plist').write_bytes(plistlib.dumps(job))

    # 5. Write OneOS helper LaunchDaemons (metalhostd, iokitsimd, openurl, fpsim2host, network)
    if 'ios27-metalhostd' in present_helpers:
        mh_log = f'{data_log_dir}/com.x86sim.metalhostd.log'
        (ld_out / 'com.x86sim.metalhostd.plist').write_bytes(plistlib.dumps({
            'Label': 'com.x86sim.metalhostd',
            'ProgramArguments': [present_helpers['ios27-metalhostd']],
            'MachServices': {n: True for n in METAL_SERVICE_NAMES},
            'EnvironmentVariables': {
                'X86SIM_METAL_NAMES': ','.join(METAL_SERVICE_NAMES),
                'X86SIM_MTLVK_SOCKET': mtlvk_sock,
                'OS_ACTIVITY_MODE': 'disable',
                'DYLD_INSERT_LIBRARIES': f'{simshim_v}:{univ_v}',
            },
            'RunAtLoad': True,
            'KeepAlive': True,
            'StandardOutPath': mh_log,
            'StandardErrorPath': mh_log,
        }))

    if 'ios27-iokit-service' in present_helpers:
        iok_log = f'{data_log_dir}/com.apple.iokitsimd.log'
        (ld_out / 'com.apple.iokitsimd.plist').write_bytes(plistlib.dumps({
            'Label': 'com.apple.iokitsimd',
            'ProgramArguments': [present_helpers['ios27-iokit-service']],
            'RunAtLoad': True,
            'MachServices': {'com.apple.iokitsimd': True},
            'EnableTransactions': True,
            'StandardOutPath': iok_log,
            'StandardErrorPath': iok_log,
        }))

    if 'ios27-openurl' in present_helpers:
        ou_log = f'{data_log_dir}/com.x86sim.openurl.log'
        (ld_out / 'com.x86sim.openurl.plist').write_bytes(plistlib.dumps({
            'Label': 'com.x86sim.openurl',
            'ProgramArguments': [present_helpers['ios27-openurl']],
            'MachServices': {'com.x86sim.openurl': True},
            'EnvironmentVariables': {'OS_ACTIVITY_MODE': 'disable', 'DYLD_INSERT_LIBRARIES': simshim_v},
            'RunAtLoad': True,
            'KeepAlive': False,
            'StandardOutPath': ou_log,
            'StandardErrorPath': ou_log,
        }))

    if 'ios27-fpsim2host' in present_helpers:
        fp_log = f'{data_log_dir}/com.x86sim.fpsim2host.log'
        (ld_out / 'com.x86sim.fpsim2host.plist').write_bytes(plistlib.dumps({
            'Label': 'com.x86sim.fpsim2host',
            'ProgramArguments': [present_helpers['ios27-fpsim2host']],
            'MachServices': {'com.apple.FileProvider.sim2host': True},
            'EnvironmentVariables': {'OS_ACTIVITY_MODE': 'disable', 'DYLD_INSERT_LIBRARIES': simshim_v},
            'RunAtLoad': True,
            'KeepAlive': False,
            'StandardOutPath': fp_log,
            'StandardErrorPath': fp_log,
        }))

    # Optional Android link snapshot for org.ios27.network
    net_cfg_staged = False
    if include_network and serial and 'ios27-network' in present_helpers:
        try:
            report = subprocess.check_output(
                ['adb', '-s', serial, 'shell', 'dumpsys', 'connectivity'],
                text=True, errors='replace', timeout=15,
            )
            net_plist = plistlib.dumps(android_link(report), fmt=plistlib.FMT_BINARY)
            (local_out / 'network.plist').write_bytes(net_plist)
            net_cfg_staged = True
            svc = 'com.apple.SystemConfiguration.configd'
            (ld_out / 'org.ios27.host-configd.plist').write_bytes(plistlib.dumps({
                'Label': 'org.ios27.host-configd',
                'ProgramArguments': ['/usr/libexec/configd_sim', '-b'],
                'EnvironmentVariables': {'SCD_SERVER': svc, 'DYLD_INSERT_LIBRARIES': f'{simshim_v}:{univ_v}'},
                'MachServices': {svc: True},
                'KeepAlive': False,
                'StandardOutPath': f'{data_log_dir}/org.ios27.host-configd.log',
                'StandardErrorPath': f'{data_log_dir}/org.ios27.host-configd.log',
            }))
            (ld_out / 'org.ios27.network.plist').write_bytes(plistlib.dumps({
                'Label': 'org.ios27.network',
                'ProgramArguments': [present_helpers['ios27-network'], vpath(f'{target_root}/network.plist')],
                'EnvironmentVariables': {'DYLD_INSERT_LIBRARIES': f'{simshim_v}:{univ_v}'},
                'RunAtLoad': True,
                'KeepAlive': False,
                'StandardOutPath': f'{data_log_dir}/org.ios27.network.log',
                'StandardErrorPath': f'{data_log_dir}/org.ios27.network.log',
            }))
        except Exception as err:
            print(f'Warning: skipped Android link snapshot ({err})', file=sys.stderr)

    # 6. Write resolved runtime extra LaunchDaemons & LaunchAngels
    for kind, lbl, obj in parsed_rt:
        job = resolve_feature_flags(obj, flags)
        assert isinstance(job, dict)
        for key in ('UserName', 'GroupName', 'KeepAlive', '_PanicOnCrash'):
            job.pop(key, None)
        if lbl not in EAGER_EXTRA:
            job.pop('RunAtLoad', None)
        if lbl not in KEEP_EVENTS:
            job.pop('LaunchEvents', None)
        job['KeepAlive'] = False
        dlog = f'{data_log_dir}/{lbl}.log'
        job['StandardOutPath'] = dlog
        job['StandardErrorPath'] = dlog
        env = job.setdefault('EnvironmentVariables', {})
        env['DYLD_INSERT_LIBRARIES'] = f'{simshim_v}:{univ_v}'
        dest = la_out if kind == 'LaunchAngels' else ld_out
        (dest / f'{lbl}.plist').write_bytes(plistlib.dumps(job))

    # 7. Write bootstrap.plist
    bootstrap = plistlib.loads(orig_bootstrap)
    for key in ('HOME', 'CFFIXED_USER_HOME', 'TMPDIR'):
        children = bootstrap['Bootstrap']['Child']
        if key in children:
            bootstrap['Bootstrap']['ChildDefaults'].setdefault(key, children.pop(key))
    angel_dir = f'{runtime_dir}/System/Library/LaunchAngels/.oneos-ios27'
    bootstrap['Bootstrap']['Paths'] = [vpath(f'{target_root}/LaunchDaemons'), vpath(angel_dir)]
    bootstrap['LogIPC'] = False
    bootstrap['LogAllBootstrapErrors'] = False
    bootstrap['Bootstrap']['ChildDefaults']['SIMFB_HZ'] = str(fps)
    bootstrap['Bootstrap']['ChildDefaults']['IOS_SIMULATOR_IOKITSIMD'] = '1'
    bootstrap['Bootstrap']['ChildDefaults']['OS_ACTIVITY_MODE'] = 'disable'
    for key in ('Self', 'Child', 'ChildDefaults'):
        bootstrap['Bootstrap'][key]['IOS_SIMULATOR_SYSLOG_SOCKET'] = vpath(syslog_sock)
        bootstrap['Bootstrap'][key]['OS_ACTIVITY_MODE'] = 'disable'
        bootstrap['Bootstrap'][key].pop('DYLD_PRINT_LIBRARIES', None)
        bootstrap['Bootstrap'][key].pop('DYLD_PRINT_INITIALIZERS', None)
        bootstrap['Bootstrap'][key].pop('DYLD_PRINT_TO_FILE', None)
    child_inserts = [simshim_v, univ_v]
    if audio_v:
        child_inserts.append(audio_v)
        if len(vpath(audio_sock).encode()) < 104:
            bootstrap['Bootstrap']['ChildDefaults']['X86SIM_AUDIO_SOCKET'] = vpath(audio_sock)
    bootstrap['Bootstrap']['ChildDefaults']['DYLD_INSERT_LIBRARIES'] = ':'.join(child_inserts)
    (local_out / 'bootstrap.plist').write_bytes(plistlib.dumps(bootstrap))

    # 7b. Write bootstrap-tmpfs.plist for rooted OneOS takeover (puts framebuffer.ring in /tmp tmpfs RAM,
    #     disables SimFramebuffer software vsync timer so SurfaceFlinger HW VSync paces directly, and
    #     mutes simhid flash logging while keeping unrooted preview untouched).
    bootstrap_tmpfs = plistlib.loads(plistlib.dumps(bootstrap))
    tmpfs_ring = vpath('/tmp/ios27-fb/framebuffer.ring')
    tmpfs_out = vpath('/dev/null')
    for key in ('Self', 'Child', 'ChildDefaults'):
        bootstrap_tmpfs['Bootstrap'][key]['SIMFB_RING'] = tmpfs_ring
        bootstrap_tmpfs['Bootstrap'][key]['SIMFB_OUT'] = tmpfs_out
        bootstrap_tmpfs['Bootstrap'][key]['SIMFB_RING_IDLE_MS'] = '0'
        bootstrap_tmpfs['Bootstrap'][key]['SIMFB_HZ'] = '0'
        bootstrap_tmpfs['Bootstrap'][key]['SIMHID_LOG'] = tmpfs_out
    (local_out / 'bootstrap-tmpfs.plist').write_bytes(plistlib.dumps(bootstrap_tmpfs))

    # 8. Write sim.env
    sim_env = dict(
        line.split('=', 1)
        for line in (local_dev_dir / 'sim.env').read_text(encoding='utf-8').splitlines()
        if '=' in line
    )
    for noisy in ('DYLD_PRINT_LIBRARIES', 'DYLD_PRINT_INITIALIZERS', 'DYLD_PRINT_TO_FILE'):
        sim_env.pop(noisy, None)
    sim_env['OS_ACTIVITY_MODE'] = 'disable'
    sim_env['IOS_SIMULATOR_SYSLOG_SOCKET'] = vpath(syslog_sock)
    if nbsyslog_v:
        sim_env['DYLD_INSERT_LIBRARIES'] = nbsyslog_v
    _write_lf(local_out / 'sim.env', ''.join(f'{k}={v}\n' for k, v in sim_env.items()))

    # 9. Copy OneOS scripts & ARM64/DEX artifacts
    for script_name in (
        'oneos_ios27_preflight.sh',
        'oneos_ios27_switch.sh',
        'oneos_ios27_return.sh',
        'oneos_ios27_takeover.sh',
        'launch-guest.sh',
    ):
        _write_lf(local_out / script_name, (HERE / 'assets' / script_name).read_text(encoding='utf-8'))

    for art in ('OneOSIos27Display.dex', 'ios27-evdev-hid', 'ios27-aaudio-bridge', 'libios27_neon_blit.so'):
        shutil.copy2(artifacts_dir / art, local_out / art)

    # Host bridge binaries (dns + syslog) staged alongside OneOS scripts for darling/bin
    host_bin_out = local_out / 'host-bin'
    host_bin_out.mkdir(exist_ok=True)
    for hbin in ('android-simulator-dns', 'android-simulator-syslog'):
        if (kit / hbin).is_file():
            shutil.copy2(kit / hbin, host_bin_out / hbin)

    # 10. Write session-config.env & SHA-256 integrity manifest verified by oneos_ios27_preflight.sh
    cfg_lines = [
        f'ONEOS_IOS27_ROOT={target_root}',
        f'ONEOS_IOS27_DARLING_DIR={darling_dir}',
        f'ONEOS_IOS27_DEVICE_DIR={device_dir}',
        f'ONEOS_IOS27_RUNTIME_DIR={runtime_dir}',
        f'ONEOS_IOS27_SIM_ENV={target_root}/sim.env',
        f'ONEOS_IOS27_BOOTSTRAP_PLIST={target_root}/bootstrap.plist',
        f'ONEOS_IOS27_DISPLAY_DEX={target_root}/OneOSIos27Display.dex',
        f'ONEOS_IOS27_FPS={fps}',
    ]
    if dm_helper_remote:
        cfg_lines.append(f'ONEOS_IOS27_DM_HELPER={dm_helper_remote}')
    _write_lf(local_out / 'session-config.env', '\n'.join(cfg_lines) + '\n')

    manifest_items = [
        'oneos_ios27_preflight.sh', 'oneos_ios27_switch.sh', 'oneos_ios27_return.sh',
        'oneos_ios27_takeover.sh', 'launch-guest.sh',
        'OneOSIos27Display.dex', 'ios27-evdev-hid', 'ios27-aaudio-bridge', 'libios27_neon_blit.so',
        'bootstrap.plist', 'bootstrap-tmpfs.plist', 'sim.env', 'session-config.env',
    ]
    manifest_lines = []
    for rel in manifest_items:
        p = local_out / rel
        manifest_lines.append(f'{sha256(p.read_bytes()).hexdigest()}  {rel}')
    _write_lf(local_out / 'manifest.sha256', '\n'.join(manifest_lines) + '\n')

    return {
        'target_root': target_root,
        'daemons': len(list(ld_out.glob('*.plist'))),
        'angels': len(list(la_out.glob('*.plist'))),
        'shims': len(present_shims),
        'helpers': len(present_helpers),
        'network_configured': net_cfg_staged,
        'manifest_entries': len(manifest_lines),
    }


def deploy_adb_userspace(serial: str, local_out: Path, stage_remote: str, runtime_remote: str, darling_remote: str, device_remote: str) -> None:
    """Deploy the built stage into org.ios27.host/files/oneos-ios27-stage via ADB (safe non-root)."""
    # Pack local_out into a tar.gz, push via /data/local/tmp, unpack inside run-as org.ios27.host.
    tar_local = local_out.parent / (local_out.name + '.tar.gz')
    with tarfile.open(tar_local, 'w:gz') as tar:
        for item in sorted(local_out.rglob('*')):
            info = tar.gettarinfo(str(item), arcname=item.relative_to(local_out).as_posix())
            info.mode = 0o755 if item.is_dir() else 0o644
            if item.is_file():
                with item.open('rb') as f:
                    tar.addfile(info, f)
            else:
                tar.addfile(info)
    try:
        tmp_tar = '/data/local/tmp/oneos-ios27-stage.tar.gz'
        subprocess.run(['adb', '-s', serial, 'push', str(tar_local), tmp_tar],
                       check=True, capture_output=True, timeout=120)
        install_sh = f'''set -e
umask 022
rm -rf {shlex.quote(stage_remote)}
mkdir -p {shlex.quote(stage_remote)}
tar -xzf {shlex.quote(tmp_tar)} -C {shlex.quote(stage_remote)}
chmod 755 {shlex.quote(stage_remote)} {shlex.quote(stage_remote)}/LaunchDaemons {shlex.quote(stage_remote)}/LaunchAngels {shlex.quote(stage_remote)}/shims
chmod 644 {shlex.quote(stage_remote)}/LaunchDaemons/*.plist {shlex.quote(stage_remote)}/LaunchAngels/*.plist {shlex.quote(stage_remote)}/bootstrap.plist
chmod 755 {shlex.quote(stage_remote)}/*.sh {shlex.quote(stage_remote)}/ios27-evdev-hid {shlex.quote(stage_remote)}/ios27-aaudio-bridge
if [ -f {shlex.quote(stage_remote)}/shims/ios27-datamigration-prefix ]; then
    chmod 755 {shlex.quote(stage_remote)}/shims/ios27-datamigration-prefix
fi
# Place helper binaries inside runtime/usr/libexec/oneos-ios27 and angels inside runtime/System/Library/LaunchAngels/.oneos-ios27
rm -rf {shlex.quote(runtime_remote + '/usr/libexec/oneos-ios27')} {shlex.quote(runtime_remote + '/System/Library/LaunchAngels/.oneos-ios27')}
mkdir -p {shlex.quote(runtime_remote + '/usr/libexec/oneos-ios27')} {shlex.quote(runtime_remote + '/System/Library/LaunchAngels/.oneos-ios27')}
chmod 755 {shlex.quote(runtime_remote + '/usr/libexec/oneos-ios27')} {shlex.quote(runtime_remote + '/System/Library/LaunchAngels/.oneos-ios27')}
cp {shlex.quote(stage_remote)}/runtime-libexec/* {shlex.quote(runtime_remote + '/usr/libexec/oneos-ios27')}/
chmod 755 {shlex.quote(runtime_remote + '/usr/libexec/oneos-ios27')}/*
cp {shlex.quote(stage_remote)}/LaunchAngels/*.plist {shlex.quote(runtime_remote + '/System/Library/LaunchAngels/.oneos-ios27')}/
chmod 644 {shlex.quote(runtime_remote + '/System/Library/LaunchAngels/.oneos-ios27')}/*.plist
# Ensure host dns/syslog/aaudio bridges exist in darling/bin
for b in android-simulator-dns android-simulator-syslog; do
    if [ -f {shlex.quote(stage_remote)}/host-bin/"$b" ]; then
        cp {shlex.quote(stage_remote)}/host-bin/"$b" {shlex.quote(darling_remote)}/bin/"$b"
        chmod 755 {shlex.quote(darling_remote)}/bin/"$b"
    fi
done
cp {shlex.quote(stage_remote)}/ios27-aaudio-bridge {shlex.quote(darling_remote)}/bin/ios27-aaudio-bridge
chmod 755 {shlex.quote(darling_remote)}/bin/ios27-aaudio-bridge
# Symlink heavy trees so zero extra GB are duplicated in userspace test mode
ln -sfn {shlex.quote(darling_remote)} {shlex.quote(stage_remote)}/darling
ln -sfn {shlex.quote(runtime_remote)} {shlex.quote(stage_remote)}/ios27-runtime
ln -sfn {shlex.quote(device_remote)} {shlex.quote(stage_remote)}/ios27-device-ui
'''
        subprocess.run(['adb', '-s', serial, 'shell', '-T', f'run-as {PACKAGE} sh'],
                       input=install_sh, text=True, check=True, timeout=60)
    finally:
        subprocess.run(['adb', '-s', serial, 'shell', 'rm -f /data/local/tmp/oneos-ios27-stage.tar.gz'],
                       check=False, timeout=15)
        if tar_local.exists():
            tar_local.unlink()


def main(argv: list[str] | None = None) -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--kit', type=Path, default=KIT)
    parser.add_argument('--serial', help='ADB device serial')
    parser.add_argument('--runtime-root', type=Path, help='Local RuntimeRoot (for offline OneOS bundle generation)')
    parser.add_argument('--target-root', default='/data/local/tmp/oneos/ios27',
                        help='Target on-device iOS 27 stage root path')
    parser.add_argument('--output', type=Path, default=KIT / 'oneos-ios27-stage')
    parser.add_argument('--fps', type=int, default=60)
    parser.add_argument('--adb-userspace-stage', action='store_true',
                        help='Deploy safely into org.ios27.host/files/oneos-ios27-stage for non-root ADB live boot')
    args = parser.parse_args(argv)

    kit = args.kit.resolve()
    serial = select_device(args.serial) if (args.adb_userspace_stage or args.serial or not args.runtime_root) else None

    if args.adb_userspace_stage:
        assert serial is not None
        base = f'/data/user/0/{PACKAGE}/files'
        target_root = f'{base}/oneos-ios27-stage'
        darling_dir = f'{base}/darling'
        device_dir = f'{base}/ios27-device-ui'
        runtime_dir = f'{base}/ios27-runtime'
    else:
        target_root = args.target_root
        darling_dir = f'{target_root}/darling'
        device_dir = f'{target_root}/ios27-device-ui'
        runtime_dir = f'{target_root}/ios27-runtime'

    summary = build_stage(
        kit=kit,
        target_root=target_root,
        darling_dir=darling_dir,
        device_dir=device_dir,
        runtime_dir=runtime_dir,
        local_out=args.output.resolve(),
        fps=args.fps,
        serial=serial,
        local_runtime=args.runtime_root.resolve() if args.runtime_root else None,
    )
    print(json.dumps(summary, indent=2))

    if args.adb_userspace_stage:
        assert serial is not None
        deploy_adb_userspace(serial, args.output.resolve(), target_root, runtime_dir, darling_dir, device_dir)
        print(f'\nStaged standalone OneOS iOS 27 runtime on {serial} at {target_root}')
        print('Boot on-device (safe non-root userspace mode):')
        print(f'  adb -s {serial} shell "run-as {PACKAGE} env ONEOS_IOS27_EXEC_MODE=android-userspace '
              f'ONEOS_STAGE={target_root} ONEOS_IOS27_ROOT={target_root} '
              f'ONEOS_IOS27_DARLING_DIR={darling_dir} ONEOS_IOS27_DEVICE_DIR={device_dir} '
              f'ONEOS_IOS27_RUNTIME_DIR={runtime_dir} ONEOS_RETURN_MAX=300 '
              f'/system/bin/sh {target_root}/oneos_ios27_switch.sh"')


if __name__ == '__main__':
    main()
