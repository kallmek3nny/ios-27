"""Sync updated Darling kernel / Metal binaries and optional Apple 24A434 SampleContent to the staged phone.

Safe and idempotent:
- Recovers any interrupted got-check-* session whose temporary-files.json still exists on device.
- Backs up every on-device binary/directory before replacing it (atomic mv after SHA-256 verification).
- Skips binaries whose on-device SHA-256 already matches the local kit checksum.
"""

import argparse
import datetime
import hashlib
import json
import pathlib
import plistlib
import shlex
import subprocess
import sys
import tempfile

TOOLS = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
from ios27_device import KIT, select_device


def sha256_file(path: pathlib.Path) -> str:
    h = hashlib.sha256()
    with path.open('rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def run_adb(serial: str, *args: str, input_text: str | None = None, check: bool = True, timeout: int = 30):
    return subprocess.run(
        ['adb', '-s', serial, *args],
        input=input_text,
        text=True,
        capture_output=True,
        check=check,
        timeout=timeout,
    )


def runas(serial: str, package: str, script: str, timeout: int = 30, check: bool = True):
    return run_adb(serial, 'shell', '-T', f'run-as {package} sh', input_text=script, check=check, timeout=timeout)


def find_pending_sessions(kit: pathlib.Path, serial: str | None = None, package: str = 'org.ios27.host') -> list[str]:
    candidates: list[tuple[str, list[str]]] = []
    for d in sorted(kit.glob('got-check-????????')):
        if not d.is_dir():
            continue
        tf = d / 'temporary-files.json'
        if not tf.is_file():
            continue
        # Only sessions that still have an unrecovered manifest or no pulled SpringBoard log
        if not (d / 'com.apple.SpringBoard.log').exists():
            try:
                manifest = json.loads(tf.read_text(encoding='utf-8'))
            except Exception:
                manifest = {}
            paths = list(manifest.keys()) if isinstance(manifest, dict) else []
            candidates.append((d.name, paths))
    if not serial or not candidates:
        return [name for name, _ in candidates]
    # Check in one fast ADB call which sessions actually still have temporary files on device
    check_lines = []
    for name, paths in candidates:
        if not paths:
            continue
        cond = ' || '.join(f'[ -e {shlex.quote(p)} ]' for p in paths[:6])
        check_lines.append(f'if {cond}; then echo {shlex.quote(name)}; fi')
    if not check_lines:
        return []
    r = runas(serial, package, '\n'.join(check_lines) + '\n', timeout=15, check=False)
    active = {l.strip() for l in r.stdout.splitlines() if l.strip()}
    return [name for name, _ in candidates if name in active]


def stop_stray_processes(serial: str, package: str, dry_run: bool) -> None:
    if dry_run:
        print('[dry-run] Would stop stray org.ios27.host guest/mtlvk processes')
        return
    run_adb(serial, 'shell', 'am', 'force-stop', package, check=False, timeout=15)
    stop_sh = r'''
me=$$
for name in darlingserver mldr mtlvk android-mtlvk android-simulator-dns timeout; do
    for pid in $(pidof "$name" 2>/dev/null); do
        [ "$pid" = "$me" ] && continue
        kill -KILL "$pid" 2>/dev/null || true
    done
done
rm -f files/darling/tmp/mtlvk-*.sock
'''
    runas(serial, package, stop_sh, timeout=20, check=False)


def recover_sessions(kit: pathlib.Path, serial: str, sessions: list[str], dry_run: bool) -> None:
    for sess in sessions:
        if dry_run:
            print(f'[dry-run] Would run tools/ios27-ui.py --recover {sess}')
            continue
        print(f'Recovering interrupted session {sess}...')
        r = subprocess.run(
            [sys.executable, str(TOOLS / 'ios27-ui.py'), '--kit', str(kit), '--serial', serial, '--recover', sess],
            capture_output=True,
            text=True,
            timeout=60,
        )
        out = (r.stdout + r.stderr).strip()
        print(f'  recover {sess}: rc={r.returncode} {out[:200]}')


def deploy_binary(serial: str, package: str, local_bin: pathlib.Path, expected_sha: str,
                  remote_targets: list[str], ts: str, dry_run: bool) -> None:
    actual_local = sha256_file(local_bin)
    if actual_local != expected_sha:
        raise SystemExit(f'Local checksum mismatch for {local_bin}: {actual_local} != {expected_sha}')

    # Check which targets need updating
    check_sh = 'for f in ' + ' '.join(shlex.quote(t) for t in remote_targets) + '; do [ -f "$f" ] && sha256sum "$f"; done\n'
    res = runas(serial, package, check_sh, timeout=20)
    current = {}
    for line in res.stdout.splitlines():
        parts = line.split(None, 1)
        if len(parts) == 2:
            current[parts[1].strip()] = parts[0].strip()

    to_update = [t for t in remote_targets if current.get(t) != expected_sha]
    if not to_update:
        print(f'Up to date: {local_bin.name} ({expected_sha[:12]}...) across {len(remote_targets)} target(s)')
        return

    print(f'Updating {local_bin.name} ({local_bin.stat().st_size} B, sha256={expected_sha[:12]}...) -> {len(to_update)} target(s)')
    if dry_run:
        for t in to_update:
            print(f'  [dry-run] {t} (current={current.get(t, "missing")[:12]})')
        return

    tmp_remote = f'/data/local/tmp/ios27-sync-{local_bin.name}-{ts}'
    run_adb(serial, 'push', str(local_bin), tmp_remote, timeout=60)
    try:
        lines = ['set -e']
        for idx, t in enumerate(to_update):
            bak = f'{t}.bak-{ts}'
            staged = f'{t}.new-{ts}'
            lines.append(f'if [ -f {shlex.quote(t)} ]; then cp -p {shlex.quote(t)} {shlex.quote(bak)}; echo "backup: {bak}"; fi')
            lines.append(f'cp {shlex.quote(tmp_remote)} {shlex.quote(staged)}')
            lines.append(f'chmod 755 {shlex.quote(staged)}')
            lines.append(f'mv -f {shlex.quote(staged)} {shlex.quote(t)}')
            lines.append(f'got=$(sha256sum {shlex.quote(t)}); test "${{got%% *}}" = {shlex.quote(expected_sha)}')
        r = runas(serial, package, '\n'.join(lines) + '\n', timeout=60)
        for line in r.stdout.splitlines():
            print(' ', line)
        print(f'  Verified {local_bin.name} SHA-256 on all {len(to_update)} target(s).')
    finally:
        run_adb(serial, 'shell', 'rm', '-f', tmp_remote, check=False, timeout=15)


def seed_sample_content(serial: str, package: str, archive: pathlib.Path, expected_sha: str,
                        ts: str, dry_run: bool) -> None:
    actual = sha256_file(archive)
    if actual != expected_sha:
        raise SystemExit(f'SampleContent checksum mismatch: {actual} != {expected_sha}')
    print(f'Seeding Apple 24A434 SampleContent ({archive.stat().st_size} B, 6 photos + AddressBook)...')
    if dry_run:
        print('  [dry-run] Would back up existing Media/PhotoData & Library/AddressBook and extract SampleContent')
        return
    tmp_remote = f'/data/local/tmp/ios27-sample-content-{ts}.tar.gz'
    run_adb(serial, 'push', str(archive), tmp_remote, timeout=90)
    try:
        sh = f'''set -e
data=files/ios27-device-ui/data
mkdir -p "$data/Media" "$data/Library"
for sub in Media/DCIM Media/PhotoData Library/AddressBook; do
    if [ -d "$data/$sub" ]; then
        mv "$data/$sub" "$data/${{sub}}.bak-{ts}"
        echo "backup: $data/${{sub}}.bak-{ts}"
    fi
done
tar -xzf {shlex.quote(tmp_remote)} -C "$data"
chmod -R u+rwX,go+rX "$data/Media/DCIM" "$data/Media/PhotoData" "$data/Library/AddressBook"
echo "Seeded $(find "$data/Media/DCIM" -type f | wc -l) sample photo(s) and AddressBook."
'''
        r = runas(serial, package, sh, timeout=90)
        for line in r.stdout.splitlines():
            print(' ', line)
    finally:
        run_adb(serial, 'shell', 'rm', '-f', tmp_remote, check=False, timeout=15)


DEFAULT_DEVICE_PREFS: dict[str, dict[str, object]] = {
    # Prevent chronod's 10 s widget descriptor watchdog from spawn-killing extensions in a loop.
    'com.apple.chrono.plist': {
        'ChronodTaskServiceMaxPoolSize': 1,
        'taskServiceWatchdogTimeoutInSeconds': 60,
    },
    # Keep headless SpringBoard awake so idle frames do not dim/lock to black.
    'com.apple.springboard.plist': {
        'SBDisableAutoDim': True,
        'SBDontLockEver': True,
        'SBDontDimOrLockOnAC': True,
    },
}


def merge_plist_defaults(raw: bytes | None, required: dict[str, object]) -> tuple[bool, bytes]:
    """Merge required keys into a binary plist; returns (changed, encoded_bytes)."""
    existing: dict[str, object] = {}
    if raw:
        loaded = plistlib.loads(raw)
        if isinstance(loaded, dict):
            existing = dict(loaded)
    changed = any(existing.get(k) != v for k, v in required.items())
    if not changed and raw:
        return False, raw
    existing.update(required)
    return True, plistlib.dumps(existing, fmt=plistlib.FMT_BINARY)


def ensure_device_preferences(serial: str, package: str, ts: str, dry_run: bool) -> None:
    """Ensure chronod and SpringBoard tuning plists are present on device."""
    prefs_dir = 'files/ios27-device-ui/data/Library/Preferences'
    for name, required in DEFAULT_DEVICE_PREFS.items():
        remote = f'{prefs_dir}/{name}'
        raw: bytes | None = None
        probe = subprocess.run(
            ['adb', '-s', serial, 'exec-out', 'run-as', package, 'cat', remote],
            capture_output=True, timeout=15,
        )
        if probe.returncode == 0 and probe.stdout:
            raw = probe.stdout
        changed, updated = merge_plist_defaults(raw, required)
        if not changed:
            print(f'Up to date: {remote}')
            continue
        if dry_run:
            print(f'  [dry-run] Would update {remote} with {sorted(required)}')
            continue
        tmp_remote = f'/data/local/tmp/ios27-pref-{ts}-{name}'
        with tempfile.NamedTemporaryFile(delete=False, suffix='.plist') as tf:
            tf.write(updated)
            local_tmp = pathlib.Path(tf.name)
        try:
            run_adb(serial, 'push', str(local_tmp), tmp_remote, timeout=30)
            sh = f'''set -e
mkdir -p {shlex.quote(prefs_dir)}
TARGET={shlex.quote(remote)}
if [ -f "$TARGET" ]; then
    cp "$TARGET" "${{TARGET}}.bak-{ts}"
    echo "backup: ${{TARGET}}.bak-{ts}"
fi
cp {shlex.quote(tmp_remote)} "$TARGET"
chmod 600 "$TARGET"
'''
            r = runas(serial, package, sh, timeout=20)
            for line in r.stdout.splitlines():
                print(' ', line)
            print(f'Updated {remote} ({len(updated)} B)')
        finally:
            local_tmp.unlink(missing_ok=True)
            run_adb(serial, 'shell', 'rm', '-f', tmp_remote, check=False, timeout=15)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--kit', type=pathlib.Path, default=KIT, help='local native-runtime kit directory')
    parser.add_argument('--serial', help='ADB device serial')
    parser.add_argument('--package', default='org.ios27.host', help='Android host package name')
    parser.add_argument('--recover', nargs='*', metavar='SESSION', help='recover specific session(s), or auto-detect if omitted')
    parser.add_argument('--skip-recover', action='store_true', help='skip checking for interrupted sessions')
    parser.add_argument('--seed-sample-content', action='store_true', help='seed Apple 24A434 sample photos & contacts')
    parser.add_argument('--install-apk', action='store_true', help='install rebuilt debug host APK in-place (adb install -r, preserves app data)')
    parser.add_argument('--clean-temp', action='store_true', help='remove stale pfx-sim-* prefixes and app-*.log files')
    parser.add_argument('--dry-run', action='store_true', help='inspect device state without modifying files')
    args = parser.parse_args()

    kit = args.kit.resolve()
    serial = select_device(args.serial)
    ts = datetime.datetime.now().strftime('%Y%m%d-%H%M%S')

    stop_stray_processes(serial, args.package, args.dry_run)

    if not args.skip_recover:
        sessions = args.recover if args.recover else find_pending_sessions(kit, serial, args.package)
        if sessions:
            recover_sessions(kit, serial, sessions, args.dry_run)

    # Ensure Android 15 APP_BACKGROUND doesn't block headless networking/DNS
    if not args.dry_run:
        run_adb(serial, 'shell', 'dumpsys', 'deviceidle', 'whitelist', '+' + args.package, check=False, timeout=10)

    # 1. Deploy libsystem_kernel.dylib to every staged Darling location on the phone
    kern_bin = kit / 'libsystem_kernel.dylib'
    kern_sha_file = kit / 'libsystem_kernel.dylib.sha256'
    if kern_bin.is_file() and kern_sha_file.is_file():
        find_res = runas(serial, args.package, 'find files/darling -maxdepth 6 -name libsystem_kernel.dylib 2>/dev/null\n', timeout=20)
        targets = [l.strip() for l in find_res.stdout.splitlines() if l.strip()]
        if targets:
            deploy_binary(serial, args.package, kern_bin, kern_sha_file.read_text().strip(), targets, ts, args.dry_run)
        else:
            print('WARNING: No existing libsystem_kernel.dylib found under files/darling')

    # 2. Deploy darlingserver to every staged Darling location on the phone
    ds_bin = kit / 'darlingserver'
    ds_sha_file = kit / 'darlingserver.sha256'
    if ds_bin.is_file() and ds_sha_file.is_file():
        find_ds = runas(serial, args.package, 'find files/darling -maxdepth 4 -name darlingserver -type f 2>/dev/null\n', timeout=20)
        ds_targets = [l.strip() for l in find_ds.stdout.splitlines() if l.strip()]
        if ds_targets:
            deploy_binary(serial, args.package, ds_bin, ds_sha_file.read_text().strip(), ds_targets, ts, args.dry_run)
        else:
            print('WARNING: No existing darlingserver found under files/darling')

    # 3. Verify/sync android-mtlvk -> files/darling/bin/mtlvk
    mtlvk_bin = kit / 'android-mtlvk'
    mtlvk_sha_file = kit / 'android-mtlvk.sha256'
    if mtlvk_bin.is_file() and mtlvk_sha_file.is_file():
        deploy_binary(serial, args.package, mtlvk_bin, mtlvk_sha_file.read_text().strip(),
                      ['files/darling/bin/mtlvk'], ts, args.dry_run)

    # 4. Ensure chronod watchdog/pool and headless SpringBoard auto-dim preferences
    ensure_device_preferences(serial, args.package, ts, args.dry_run)

    # 5. Optional Apple 24A434 SampleContent seeding (Photos + Contacts)
    if args.seed_sample_content:
        sc_tar = kit / 'sample-content-24A434.tar.gz'
        sc_sha = kit / 'sample-content-24A434.tar.gz.sha256'
        if not sc_tar.is_file() or not sc_sha.is_file():
            raise SystemExit(f'SampleContent archive missing from {kit}')
        seed_sample_content(serial, args.package, sc_tar, sc_sha.read_text().strip(), ts, args.dry_run)

    # 5. Optional in-place debug APK install (60 FPS FrameRing direct ByteBuffer host preview)
    if args.install_apk:
        apk = TOOLS.parent / 'android' / 'app' / 'build' / 'outputs' / 'apk' / 'debug' / 'app-debug.apk'
        if not apk.is_file():
            raise SystemExit(f'Debug APK missing at {apk}; run gradlew assembleDebug first')
        if args.dry_run:
            print(f'[dry-run] Would run adb install -r {apk}')
        else:
            print(f'Installing host APK in-place ({apk.stat().st_size} B, preserves app data)...')
            r = run_adb(serial, 'install', '-r', str(apk), timeout=90)
            print(' ', (r.stdout + r.stderr).strip())

    # 6. Optional stale temp cleanup (preserves user data and PRBPosterExtensionDataStore for fast warm boots)
    if args.clean_temp:
        if args.dry_run:
            print('[dry-run] Would remove files/darling/pfx-sim-* and files/ios27-device-ui/data/var/log/app-*.log')
        else:
            runas(serial, args.package, 'rm -rf files/darling/pfx-sim-* files/ios27-device-ui/data/var/log/app-*.log\n', timeout=30)
            print('Cleaned stale pfx-sim-* prefixes and app-*.log files.')

    print('Sync complete! Ready to boot with:')
    print('  python tools/ios27-ui.py --full')


if __name__ == '__main__':
    main()
