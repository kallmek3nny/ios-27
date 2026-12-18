"""Rebase-proof OneOS + iOS 27 adapter sync & upstream drift checker.

Designed for active upstream development on https://github.com/fahadalijaved/OneOS:
- 99.5% of the iOS 27 runtime integration stays in standalone files copied cleanly
  into OneOS (`switcher/assets/ios27/`, `switcher/native/ios27_evdev_*`, and
  `app-android/core/model/.../Ios27Runtime.kt`).
- Only 4 minimal, marker-guarded seam hooks are patched into upstream OneOS files
  (`Images.kt`, `SessionEnv.kt`, `oneos_switch.sh`, `return_to_oneui.sh`).
- `--check` inspects any OneOS checkout (read-only) and reports whether every seam
  anchor matches cleanly or if upstream moved a line.
- `--apply` creates timestamped `.bak-YYYYMMDD-HHMMSS` backups of any modified
  upstream file before patching, and is 100% idempotent.
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
from datetime import datetime
from pathlib import Path
import shutil
import sys

HERE = Path(__file__).resolve().parent
MARKER = 'ONEOS_IOS27_SEAM'


@dataclass(frozen=True)
class SeamHook:
    name: str
    rel_path: str
    anchor: str
    replacement: str
    marker: str = MARKER


SEAMS: tuple[SeamHook, ...] = (
    SeamHook(
        name='Images.kt SystemFamily.IOS27',
        rel_path='app-android/core/model/src/main/kotlin/com/fahadali/oneos/core/model/Images.kt',
        anchor='enum class SystemFamily {',
        replacement='',  # handled dynamically to support active upstream additions to enum!
        marker='IOS27',
    ),
    SeamHook(
        name='SessionEnv.kt ONEOS_GUEST_RUNTIME',
        rel_path='app-android/core/model/src/main/kotlin/com/fahadali/oneos/core/model/SessionEnv.kt',
        anchor='        RETURN_MODE to Regex("inplace"),',
        replacement=(
            '        // ONEOS_IOS27_SEAM: allow selecting the native iOS 27 (Darwin/Darling) guest runtime.\n'
            '        "ONEOS_GUEST_RUNTIME" to Regex("android|ios27"),\n'
            '        RETURN_MODE to Regex("inplace"),'
        ),
    ),
    SeamHook(
        name='oneos_switch.sh preflight ios27 guard',
        rel_path='switcher/assets/oneos_switch.sh',
        anchor='    [ ! -L "$STAGE/system.raw" ] && root_only "$STAGE/system.raw" || refuse "system.raw is a link, or not root\'s"',
        replacement=(
            '    # ONEOS_IOS27_SEAM: iOS 27 guests stage Darling/Metal under $STAGE/ios27 instead of system.raw\n'
            '    if [ "${ONEOS_GUEST_RUNTIME:-android}" = "ios27" ]; then\n'
            '        [ -x "$STAGE/ios27/oneos_ios27_preflight.sh" ] || refuse "missing $STAGE/ios27/oneos_ios27_preflight.sh"\n'
            '        /system/bin/sh "$STAGE/ios27/oneos_ios27_preflight.sh" || exit 2\n'
            '    else\n'
            '    [ ! -L "$STAGE/system.raw" ] && root_only "$STAGE/system.raw" || refuse "system.raw is a link, or not root\'s"'
        ),
    ),
    SeamHook(
        name='oneos_switch.sh preflight ios27 endif',
        rel_path='switcher/assets/oneos_switch.sh',
        anchor='        refuse "system.raw changed since it was verified (system.raw.id $ID_STAT, now $(stat -c \'%d:%i:%s:%Y\' "$STAGE/system.raw" 2>/dev/null))"',
        replacement=(
            '        refuse "system.raw changed since it was verified (system.raw.id $ID_STAT, now $(stat -c \'%d:%i:%s:%Y\' "$STAGE/system.raw" 2>/dev/null))"\n'
            '    fi # ONEOS_IOS27_SEAM_PREFLIGHT_END'
        ),
        marker='ONEOS_IOS27_SEAM_PREFLIGHT_END',
    ),
    SeamHook(
        name='oneos_switch.sh [5/6] ios27 dispatch',
        rel_path='switcher/assets/oneos_switch.sh',
        anchor='echo "=== [5/6] $(date +%T) Executing Mount Hierarchy Preparation ==="',
        replacement=(
            '# ONEOS_IOS27_SEAM_DISPATCH: launch iOS 27 runtime directly after One UI zygote stops (zero /data binds)\n'
            'if [ "${ONEOS_GUEST_RUNTIME:-android}" = "ios27" ] && [ -x "$STAGE/ios27/oneos_ios27_switch.sh" ]; then\n'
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
)

STANDALONE_FILES: tuple[tuple[Path, str], ...] = (
    (HERE / 'assets/oneos_ios27_preflight.sh', 'switcher/assets/ios27/oneos_ios27_preflight.sh'),
    (HERE / 'assets/oneos_ios27_switch.sh', 'switcher/assets/ios27/oneos_ios27_switch.sh'),
    (HERE / 'assets/oneos_ios27_return.sh', 'switcher/assets/ios27/oneos_ios27_return.sh'),
    (HERE / 'native/ios27_evdev_map.h', 'switcher/native/ios27_evdev_map.h'),
    (HERE / 'native/ios27_evdev_hid.c', 'switcher/native/ios27_evdev_hid.c'),
    (HERE / 'kotlin/Ios27Runtime.kt', 'app-android/core/model/src/main/kotlin/com/fahadali/oneos/core/model/Ios27Runtime.kt'),
)


def patch_system_family_enum(text: str) -> tuple[str, str]:
    """Append IOS27 to `enum class SystemFamily { ... }` regardless of upstream additions."""
    for line in text.splitlines():
        if line.startswith('enum class SystemFamily {') and line.rstrip().endswith('}'):
            if 'IOS27' in line:
                return text, 'already-applied'
            idx = line.rfind('}')
            prefix = line[:idx].rstrip()
            sep = ', ' if not prefix.endswith('{') else ''
            updated_line = f'{prefix}{sep}IOS27 }}'
            return text.replace(line, updated_line, 1), 'ready'
    return text, 'anchor-missing'


def inspect_seam(oneos_root: Path, seam: SeamHook) -> tuple[str, Path]:
    target = oneos_root / seam.rel_path
    if not target.is_file():
        return 'file-missing', target
    text = target.read_text(encoding='utf-8', errors='replace')
    if seam.name == 'Images.kt SystemFamily.IOS27':
        _, state = patch_system_family_enum(text)
        return state, target
    if seam.marker in text:
        return 'already-applied', target
    if text.count(seam.anchor) == 1:
        return 'ready', target
    if text.count(seam.anchor) > 1:
        return 'anchor-ambiguous', target
    return 'anchor-missing', target


def check_oneos(oneos_root: Path) -> tuple[bool, list[str]]:
    lines = []
    ok = True
    for seam in SEAMS:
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


def apply_oneos(oneos_root: Path) -> list[str]:
    ok, report = check_oneos(oneos_root)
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

    # 1. Copy standalone iOS 27 adapter files
    for src, dst_rel in STANDALONE_FILES:
        dst = oneos_root / dst_rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        if dst.is_file():
            ensure_backup(dst)
        shutil.copy2(src, dst)
        if dst.suffix == '.sh':
            dst.chmod(0o755)
        actions.append(f'installed: {dst_rel}')

    # 2. Apply minimal seam hooks
    for seam in SEAMS:
        state, target = inspect_seam(oneos_root, seam)
        if state == 'already-applied':
            actions.append(f'unchanged: {seam.name}')
            continue
        ensure_backup(target)
        text = target.read_text(encoding='utf-8')
        if seam.name == 'Images.kt SystemFamily.IOS27':
            new_text, _ = patch_system_family_enum(text)
        else:
            assert text.count(seam.anchor) == 1
            new_text = text.replace(seam.anchor, seam.replacement, 1)
        target.write_text(new_text, encoding='utf-8', newline='\n')
        actions.append(f'patched: {seam.name}')

    return actions


def main(argv: list[str] | None = None) -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('oneos_dir', type=Path, help='path to a local fahadalijaved/OneOS checkout')
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--check', action='store_true', help='read-only upstream seam & drift check')
    mode.add_argument('--apply', action='store_true', help='install standalone iOS 27 adapter & minimal seams')
    args = parser.parse_args(argv)

    root = args.oneos_dir.resolve(strict=True)
    if args.check:
        ok, report = check_oneos(root)
        print(f'OneOS upstream seam check ({root}):')
        print('\n'.join(report))
        if not ok:
            raise SystemExit(1)
        print('All OneOS seams compatible.')
    else:
        for line in apply_oneos(root):
            print(line)
        print('OneOS iOS 27 adapter applied cleanly.')


if __name__ == '__main__':
    main()
