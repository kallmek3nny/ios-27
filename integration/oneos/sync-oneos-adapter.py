"""Rebase-proof OneOS + iOS 27 adapter sync & upstream drift checker.

Designed for active upstream development on https://github.com/fahadalijaved/OneOS:
- Leaves upstream OneOS's `Images.kt` and `SessionEnv.kt` 100% untouched so
  upstream's own `:core:model:test` contract tests (`ImagesTest`, `SessionEnvTest`,
  `ArtworkFramingTest`) continue passing with zero merge conflicts!
- Copies standalone iOS 27 runtime files (`switcher/assets/ios27/*`,
  `switcher/native/ios27_evdev_*`, `switcher/patches/OneOSIos27Display.java`,
  `switcher/patches/Ios27DisplayMath.java`, and standalone Kotlin descriptor
  `app-android/core/model/.../Ios27Runtime.kt`).
- Patches only 2 minimal shell seams (`oneos_switch.sh` and `return_to_oneui.sh`),
  plus optional `--with-launcher` seams for the OneOS carousel menu entry opening
  the `org.ios27.oneosaddon` Android add-on.
- `--check` inspects any OneOS checkout (read-only) for upstream drift.
- `--apply` creates timestamped `.bak-YYYYMMDD-HHMMSS` backups of any modified
  upstream file, enforces strict LF line endings, and is 100% idempotent.
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
from datetime import datetime
from pathlib import Path
import shutil

HERE = Path(__file__).resolve().parent
MARKER = 'ONEOS_IOS27_SEAM'


@dataclass(frozen=True)
class SeamHook:
    name: str
    rel_path: str
    anchor: str
    replacement: str
    marker: str = MARKER
    launcher_only: bool = False


SEAMS: tuple[SeamHook, ...] = (
    SeamHook(
        name='oneos_switch.sh preflight ios27 guard (base stage)',
        rel_path='switcher/assets/oneos_switch.sh',
        anchor='[ -f "$STAGE/system.raw" ] || refuse "the guest image ($STAGE/system.raw) is not staged"',
        replacement=(
            '# ONEOS_IOS27_SEAM: iOS 27 guests stage Darling/Metal under $STAGE/ios27 instead of Android system.raw/guards.txt\n'
            'if [ -f "$STAGE/ios27/active" ] || [ "${ONEOS_GUEST_RUNTIME:-android}" = "ios27" ]; then\n'
            '    [ -x "$STAGE/ios27/oneos_ios27_preflight.sh" ] || refuse "missing $STAGE/ios27/oneos_ios27_preflight.sh"\n'
            '    /system/bin/sh "$STAGE/ios27/oneos_ios27_preflight.sh" || exit 2\n'
            '    GUARD_JARS=""\n'
            'else\n'
            '[ -f "$STAGE/system.raw" ] || refuse "the guest image ($STAGE/system.raw) is not staged"'
        ),
    ),
    SeamHook(
        name='oneos_switch.sh preflight ios27 endif (base stage)',
        rel_path='switcher/assets/oneos_switch.sh',
        anchor='if [ "$APP" = 1 ]; then',
        replacement=(
            'fi # ONEOS_IOS27_SEAM_BASE_END\n'
            'if [ "$APP" = 1 ]; then'
        ),
        marker='ONEOS_IOS27_SEAM_BASE_END',
    ),
    SeamHook(
        name='oneos_switch.sh preflight ios27 guard (app files.sha256/system.raw.id)',
        rel_path='switcher/assets/oneos_switch.sh',
        anchor='    SUMS="$STAGE/files.sha256"',
        replacement=(
            '    # ONEOS_IOS27_SEAM_APP_GUARD: iOS 27 verifies its own $STAGE/ios27/manifest.sha256 in preflight\n'
            '    if ! [ -f "$STAGE/ios27/active" ] && [ "${ONEOS_GUEST_RUNTIME:-android}" != "ios27" ]; then\n'
            '    SUMS="$STAGE/files.sha256"'
        ),
        marker='ONEOS_IOS27_SEAM_APP_GUARD',
    ),
    SeamHook(
        name='oneos_switch.sh preflight ios27 endif (app files.sha256/system.raw.id)',
        rel_path='switcher/assets/oneos_switch.sh',
        anchor='        refuse "system.raw changed since it was verified (system.raw.id $ID_STAT, now $(stat -c \'%d:%i:%s:%Y\' "$STAGE/system.raw" 2>/dev/null))"',
        replacement=(
            '        refuse "system.raw changed since it was verified (system.raw.id $ID_STAT, now $(stat -c \'%d:%i:%s:%Y\' "$STAGE/system.raw" 2>/dev/null))"\n'
            '    fi # ONEOS_IOS27_SEAM_PREFLIGHT_END'
        ),
        marker='ONEOS_IOS27_SEAM_PREFLIGHT_END',
    ),
    SeamHook(
        name='oneos_switch.sh preflight ios27 skip Android bridges/guards',
        rel_path='switcher/assets/oneos_switch.sh',
        anchor='# The guarded framework jars (scripts/make-overlays.sh: storage, installd,',
        replacement=(
            '# ONEOS_IOS27_SEAM_BRIDGES_GUARD: iOS 27 uses isolated $STAGE/ios27 with zero Android /data bridges\n'
            'if ! [ -f "$STAGE/ios27/active" ] && [ "${ONEOS_GUEST_RUNTIME:-android}" != "ios27" ]; then\n'
            '# The guarded framework jars (scripts/make-overlays.sh: storage, installd,'
        ),
        marker='ONEOS_IOS27_SEAM_BRIDGES_GUARD',
    ),
    SeamHook(
        name='oneos_switch.sh preflight ios27 endif (bridges block)',
        rel_path='switcher/assets/oneos_switch.sh',
        anchor='        refuse "/data/${pair%%:*} is still bridged from an earlier session; return to One UI (reboot) first"\ndone',
        replacement=(
            '        refuse "/data/${pair%%:*} is still bridged from an earlier session; return to One UI (reboot) first"\n'
            'done\n'
            'fi # ONEOS_IOS27_SEAM_BRIDGES_END'
        ),
        marker='ONEOS_IOS27_SEAM_BRIDGES_END',
    ),
    SeamHook(
        name='oneos_switch.sh [5/6] ios27 dispatch',
        rel_path='switcher/assets/oneos_switch.sh',
        anchor='echo "=== [5/6] $(date +%T) Executing Mount Hierarchy Preparation ==="',
        replacement=(
            '# ONEOS_IOS27_SEAM_DISPATCH: launch iOS 27 runtime directly after One UI zygote stops (zero /data binds)\n'
            'if { [ -f "$STAGE/ios27/active" ] || [ "${ONEOS_GUEST_RUNTIME:-android}" = "ios27" ]; } && [ -x "$STAGE/ios27/oneos_ios27_switch.sh" ]; then\n'
            '    exec /system/bin/sh "$STAGE/ios27/oneos_ios27_switch.sh"\n'
            'fi\n'
            'echo "=== [5/6] $(date +%T) Executing Mount Hierarchy Preparation ==="'
        ),
        marker='ONEOS_IOS27_SEAM_DISPATCH',
    ),
    SeamHook(
        name='return_to_oneui.sh ios27 teardown hook',
        rel_path='switcher/assets/return_to_oneui.sh',
        anchor='GNS=$(cat "$S/guest_mntns" 2>/dev/null)',
        replacement=(
            '# ONEOS_IOS27_SEAM_RETURN: stop Darling/iOS 27 guest daemons cleanly before in-place One UI return\n'
            'if [ -x "$S/ios27/oneos_ios27_return.sh" ]; then\n'
            '    /system/bin/sh "$S/ios27/oneos_ios27_return.sh"\n'
            'fi\n'
            'GNS=$(cat "$S/guest_mntns" 2>/dev/null)'
        ),
        marker='ONEOS_IOS27_SEAM_RETURN',
    ),
    # Optional OneOS Android launcher add-on menu seams (--with-launcher)
    SeamHook(
        name='full/AndroidManifest.xml ios27 addon query',
        rel_path='app-android/app/src/full/AndroidManifest.xml',
        anchor='    <application android:name=".ui.OneOsApplication">',
        replacement=(
            '    <queries>\n'
            '        <package android:name="org.ios27.oneosaddon" />\n'
            '    </queries>\n\n'
            '    <application android:name=".ui.OneOsApplication">'
        ),
        marker='org.ios27.oneosaddon',
        launcher_only=True,
    ),
    SeamHook(
        name='LauncherActivity.kt import ActivityNotFoundException',
        rel_path='app-android/app/src/full/kotlin/com/fahadali/oneos/ui/LauncherActivity.kt',
        anchor='import android.content.Intent',
        replacement='import android.content.ActivityNotFoundException\nimport android.content.Intent',
        marker='ActivityNotFoundException',
        launcher_only=True,
    ),
    SeamHook(
        name='LauncherActivity.kt ios27 addon menu entry',
        rel_path='app-android/app/src/full/kotlin/com/fahadali/oneos/ui/LauncherActivity.kt',
        anchor='        return true\n    }\n    override fun onOptionsItemSelected',
        replacement=(
            '        val addon = Intent("org.ios27.oneosaddon.OPEN").setPackage("org.ios27.oneosaddon")\n'
            '        if (addon.resolveActivity(packageManager) != null) {\n'
            '            menu.add(R.string.ios27_addon).setOnMenuItemClickListener {\n'
            '                try {\n'
            '                    startActivity(addon)\n'
            '                } catch (_: ActivityNotFoundException) {\n'
            '                    invalidateOptionsMenu()\n'
            '                }\n'
            '                true\n'
            '            }\n'
            '        }\n'
            '        return true\n    }\n    override fun onOptionsItemSelected'
        ),
        marker='org.ios27.oneosaddon.OPEN',
        launcher_only=True,
    ),
    SeamHook(
        name='full/res/values/strings.xml ios27_addon string',
        rel_path='app-android/app/src/full/res/values/strings.xml',
        anchor='</resources>',
        replacement='    <string name="ios27_addon">iOS 27 Add-on</string>\n</resources>',
        marker='name="ios27_addon"',
        launcher_only=True,
    ),
)

STANDALONE_FILES: tuple[tuple[Path, str], ...] = (
    (HERE / 'assets/oneos_ios27_preflight.sh', 'switcher/assets/ios27/oneos_ios27_preflight.sh'),
    (HERE / 'assets/oneos_ios27_switch.sh', 'switcher/assets/ios27/oneos_ios27_switch.sh'),
    (HERE / 'assets/oneos_ios27_return.sh', 'switcher/assets/ios27/oneos_ios27_return.sh'),
    (HERE / 'assets/oneos_ios27_takeover.sh', 'switcher/assets/ios27/oneos_ios27_takeover.sh'),
    (HERE / 'assets/launch-guest.sh', 'switcher/assets/ios27/launch-guest.sh'),
    (HERE / 'native/ios27_evdev_map.h', 'switcher/native/ios27_evdev_map.h'),
    (HERE / 'native/ios27_evdev_hid.c', 'switcher/native/ios27_evdev_hid.c'),
    (HERE / 'native/ios27_audio_proto.h', 'switcher/native/ios27_audio_proto.h'),
    (HERE / 'native/ios27_aaudio_bridge.c', 'switcher/native/ios27_aaudio_bridge.c'),
    (HERE / 'native/ios27_neon_blit.h', 'switcher/native/ios27_neon_blit.h'),
    (HERE / 'native/ios27_neon_blit_jni.c', 'switcher/native/ios27_neon_blit_jni.c'),
    (HERE / 'display/Ios27DisplayMath.java', 'switcher/patches/Ios27DisplayMath.java'),
    (HERE / 'display/OneOSIos27Display.java', 'switcher/patches/OneOSIos27Display.java'),
    (HERE / 'kotlin/Ios27Runtime.kt', 'app-android/core/model/src/main/kotlin/com/fahadali/oneos/core/model/Ios27Runtime.kt'),
    (HERE / 'kotlin/Ios27RuntimeTest.kt', 'app-android/core/model/src/test/kotlin/com/fahadali/oneos/core/model/Ios27RuntimeTest.kt'),
)


def selected_seams(*, with_launcher: bool) -> list[SeamHook]:
    return [s for s in SEAMS if with_launcher or not s.launcher_only]


def inspect_seam(oneos_root: Path, seam: SeamHook) -> tuple[str, Path]:
    target = oneos_root / seam.rel_path
    if not target.is_file():
        return 'file-missing', target
    text = target.read_text(encoding='utf-8', errors='replace')
    if seam.marker in text:
        return 'already-applied', target
    count = text.count(seam.anchor)
    if count == 1:
        return 'ready', target
    if count > 1:
        return 'anchor-ambiguous', target
    return 'anchor-missing', target


def check_oneos(oneos_root: Path, *, with_launcher: bool = False) -> tuple[bool, list[str]]:
    lines = []
    ok = True
    for seam in selected_seams(with_launcher=with_launcher):
        state, _ = inspect_seam(oneos_root, seam)
        lines.append(f'  [{state:15s}] {seam.name} ({seam.rel_path})')
        if state not in ('ready', 'already-applied'):
            ok = False
    for src, dst_rel in STANDALONE_FILES:
        dst = oneos_root / dst_rel
        status = 'present' if dst.is_file() else 'will-install'
        lines.append(f'  [{status:15s}] standalone {dst_rel}')
        if not src.is_file():
            ok = False
    return ok, lines


def apply_oneos(oneos_root: Path, *, with_launcher: bool = False) -> list[str]:
    ok, report = check_oneos(oneos_root, with_launcher=with_launcher)
    if not ok:
        raise RuntimeError('Upstream OneOS drift detected:\n' + '\n'.join(report))

    ts = datetime.now().strftime('%Y%m%d-%H%M%S')
    backed_up: set[Path] = set()
    actions: list[str] = []

    def ensure_backup(path: Path) -> None:
        if path in backed_up or not path.is_file():
            return
        bak = path.with_name(f'{path.name}.bak-{ts}')
        shutil.copy2(path, bak)
        backed_up.add(path)
        actions.append(f'backup: {bak}')

    # 1. Copy standalone iOS 27 adapter files with LF preserved
    for src, dst_rel in STANDALONE_FILES:
        dst = oneos_root / dst_rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        if dst.is_file():
            ensure_backup(dst)
        dst.write_text(src.read_text(encoding='utf-8'), encoding='utf-8', newline='\n')
        if dst.suffix == '.sh':
            dst.chmod(0o755)
        actions.append(f'installed: {dst_rel}')

    # 2. Apply minimal seam hooks
    for seam in selected_seams(with_launcher=with_launcher):
        state, target = inspect_seam(oneos_root, seam)
        if state == 'already-applied':
            actions.append(f'unchanged: {seam.name}')
            continue
        ensure_backup(target)
        text = target.read_text(encoding='utf-8')
        assert text.count(seam.anchor) == 1
        new_text = text.replace(seam.anchor, seam.replacement, 1)
        target.write_text(new_text, encoding='utf-8', newline='\n')
        actions.append(f'patched: {seam.name}')

    return actions


def main(argv: list[str] | None = None) -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('oneos_dir', type=Path, help='path to a local fahadalijaved/OneOS checkout')
    parser.add_argument('--with-launcher', action='store_true',
                        help='also include the optional OneOS carousel add-on menu seams')
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--check', action='store_true', help='read-only upstream seam & drift check')
    mode.add_argument('--apply', action='store_true', help='install standalone iOS 27 adapter & minimal seams')
    args = parser.parse_args(argv)

    root = args.oneos_dir.resolve(strict=True)
    if args.check:
        ok, report = check_oneos(root, with_launcher=args.with_launcher)
        print(f'OneOS upstream seam check ({root}):')
        print('\n'.join(report))
        if not ok:
            raise SystemExit(1)
        print('All OneOS seams compatible.')
    else:
        for line in apply_oneos(root, with_launcher=args.with_launcher):
            print(line)
        print('OneOS iOS 27 adapter applied cleanly.')


if __name__ == '__main__':
    main()
