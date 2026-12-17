"""Restore SpringBoard's built-in controls on a simulator with an empty first page."""
import argparse
import base64
from datetime import datetime
from hashlib import sha256
import io
from pathlib import Path
import plistlib
import secrets
import shlex
import subprocess
import tarfile
import uuid

KIT = Path(__file__).resolve().parents[1] / 'out/native-runtime-2026-11-15'
MODULES = (
    ('ConnectivityModule', 'com.apple.control-center.ConnectivityModule'),
    ('MediaControlsModule', 'com.apple.mediaremote.controlcenter.nowplaying'),
    ('OrientationLockModule', 'com.apple.control-center.OrientationLockModule'),
    ('AirPlayMirroringModule', 'com.apple.mediaremote.controlcenter.airplaymirroring'),
    ('DisplayModule', 'com.apple.control-center.DisplayModule'),
    ('MediaControlsAudioModule', 'com.apple.mediaremote.controlcenter.audio'),
    ('FocusUIModule', 'com.apple.FocusUIModule'),
)


def populate(original, defaults, allowed, installed):
    state = plistlib.loads(original)
    pages = state.get('iconLists')
    if (state.get('uniqueIdentifier') != 'control-center-root' or state.get('widgetVersion') != 1000
            or not isinstance(pages, list) or not pages or not isinstance(pages[0], list)):
        raise ValueError('Unrecognized Control Center layout')
    if pages[0]:
        return original
    for bundle, key in MODULES:
        settings = defaults.get(key, {})
        if (key not in allowed or installed.get(bundle) != key or
                settings.get('containerBundleIdentifier') != 'com.apple.springboard' or
                settings.get('gridSize') not in ('medium', 'small', 'smallWide', 'smallTall')):
            raise ValueError(f'Expected a SpringBoard module with a known grid size for {key}')
        pages[0].append({
            'displayIdentifier': str(uuid.uuid4()).upper(), 'iconType': 'custom',
            'gridSize': settings['gridSize'], 'allowsSuggestions': True, 'allowsExternalSuggestions': True,
            'elements': [{'moduleIdentifier': key, 'containerBundleIdentifier': settings['containerBundleIdentifier'],
                          'dataSourceUniqueIdentifier': str(uuid.uuid4()).upper(), 'elementType': 'module'}],
        })
    return plistlib.dumps(state, fmt=plistlib.FMT_BINARY, sort_keys=False)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--serial', help='ADB device, defaults to the selected Android device')
    parser.add_argument('--kit', type=Path, default=KIT)
    args = parser.parse_args()
    adb = ['adb'] + (['-s', args.serial] if args.serial else [])
    host = ['run-as', 'org.ios27.host']
    path = 'files/ios27-device-ui/data/Library/ControlCenter/ControlsIconState.plist'
    library = 'files/ios27-runtime/System/Library'

    def shell(*command, data=None):
        return subprocess.check_output([*adb, 'shell', '-T', shlex.join([*host, *command])],
                                       input=data, timeout=45).decode().strip()

    def read(target):
        data = subprocess.check_output([*adb, 'exec-out', *host, 'cat', target], timeout=25)
        if sha256(data).hexdigest() != shell('sha256sum', target).split()[0]:
            raise RuntimeError('Device file changed while reading ' + target)
        return data

    shell('sh', '-c', 'if pidof darlingserver >/dev/null; then exit 1; fi')
    original = read(path)
    defaults = 'PrivateFrameworks/ControlCenterUI.framework/DefaultModuleSettings.plist'
    allowed = 'PrivateFrameworks/ControlCenterServices.framework/ModuleAllowedList.plist'
    infos = {bundle: f'ControlCenter/Bundles/{bundle}.bundle/Info.plist' for bundle, _ in MODULES}
    raw = subprocess.check_output([*adb, 'exec-out', *host, 'tar', '-cf', '-', '-C', library,
                                   defaults, allowed, *infos.values()], timeout=35)
    with tarfile.open(fileobj=io.BytesIO(raw)) as archive:
        def plist(name):
            entry = archive.getmember(name)
            if not entry.isfile() or entry.size > 1048576:
                raise ValueError('Unexpected module metadata')
            return plistlib.loads(archive.extractfile(entry).read())
        installed = {bundle: plist(name)['CFBundleIdentifier'] for bundle, name in infos.items()}
        updated = populate(original, plist(defaults), plist(allowed), installed)
    if original == updated:
        print('Control Center already has a first page with controls')
        return
    stamp = datetime.now().strftime('%Y%m%d-%H%M%S')
    backup = 'files/ControlsIconState.plist.bak-' + stamp
    local = args.kit / Path(backup).name
    with local.open('xb') as output:
        output.write(original)
    print('Backup saved at', local, flush=True)
    shell('test', '!', '-e', backup)
    shell('cp', '-p', path, backup)
    if read(backup) != original:
        raise RuntimeError('Control Center backup mismatch')
    print('Device backup saved at', backup, flush=True)
    staged = path + '.new-' + secrets.token_hex(4)
    shell('sh', '-c', 'set -Ce\numask 077\nbase64 -d > "$1"', 'sh', staged, data=base64.b64encode(updated))
    if read(staged) != updated:
        raise RuntimeError('Control Center staging mismatch')
    shell('sh', '-c', '''set -e
if pidof darlingserver >/dev/null; then exit 1; fi
cmp "$1" "$2"
mv "$3" "$1"''', 'sh', path, backup, staged)
    if read(path) != updated:
        raise RuntimeError('Control Center verification failed')
    print('Saved', len(MODULES), 'built-in controls to the empty first page')


if __name__ == '__main__':
    main()
