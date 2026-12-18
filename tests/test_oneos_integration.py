"""Offline tests for the OneOS + iOS 27 rebase-proof integration adapter."""

from __future__ import annotations

import importlib.util
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
ONEOS_DIR = ROOT / 'integration' / 'oneos'


def load_sync_module():
    spec = importlib.util.spec_from_file_location('sync_oneos_adapter', ONEOS_DIR / 'sync-oneos-adapter.py')
    mod = importlib.util.module_from_spec(spec)
    sys.modules['sync_oneos_adapter'] = mod
    spec.loader.exec_module(mod)
    return mod


def make_mock_oneos_repo(base: Path) -> None:
    """Create a minimal synthetic OneOS tree with the 4 upstream anchor files."""
    model = base / 'app-android/core/model/src/main/kotlin/com/fahadali/oneos/core/model'
    assets = base / 'switcher/assets'
    model.mkdir(parents=True)
    assets.mkdir(parents=True)

    (model / 'Images.kt').write_text(
        'package com.fahadali.oneos.core.model\n'
        'enum class SystemFamily { COLOROS, PIXEL, HYPEROS, FUTURE_OS }\n',
        encoding='utf-8',
    )
    (model / 'SessionEnv.kt').write_text(
        'package com.fahadali.oneos.core.model\n'
        'object SessionEnv {\n'
        '    val ALLOWED = linkedMapOf(\n'
        '        RETURN_MODE to Regex("inplace"),\n'
        '    )\n'
        '}\n',
        encoding='utf-8',
    )
    (assets / 'oneos_switch.sh').write_text(
        '#!/system/bin/sh\n'
        'if [ "$APP" = 1 ]; then\n'
        '    [ ! -L "$STAGE/system.raw" ] && root_only "$STAGE/system.raw" || refuse "system.raw is a link, or not root\'s"\n'
        '    [ "$(stat -c \'%d:%i:%s:%Y\' "$STAGE/system.raw" 2>/dev/null)" = "$ID_STAT" ] ||\n'
        '        refuse "system.raw changed since it was verified (system.raw.id $ID_STAT, now $(stat -c \'%d:%i:%s:%Y\' "$STAGE/system.raw" 2>/dev/null))"\n'
        'fi\n'
        'echo "=== [5/6] $(date +%T) Executing Mount Hierarchy Preparation ==="\n'
        '/system/bin/sh "$STAGE/guest_prepare.sh"\n',
        encoding='utf-8',
    )
    (assets / 'return_to_oneui.sh').write_text(
        '#!/system/bin/sh\n'
        'S=/data/local/tmp/oneos\n'
        'GNS=$(cat "$S/guest_mntns" 2>/dev/null)\n',
        encoding='utf-8',
    )


class TestOneOsSyncAdapter(unittest.TestCase):
    def test_check_apply_idempotent_and_backups(self):
        sync = load_sync_module()
        with tempfile.TemporaryDirectory() as td:
            repo = Path(td) / 'OneOS'
            make_mock_oneos_repo(repo)

            ok, report = sync.check_oneos(repo)
            self.assertTrue(ok, '\n'.join(report))

            actions = sync.apply_oneos(repo)
            self.assertTrue(any(a.startswith('installed: switcher/assets/ios27/oneos_ios27_preflight.sh') for a in actions))
            self.assertTrue(any(a.startswith('patched: Images.kt SystemFamily.IOS27') for a in actions))
            self.assertTrue(any(a.startswith('backup: ') for a in actions))

            images_txt = (repo / 'app-android/core/model/src/main/kotlin/com/fahadali/oneos/core/model/Images.kt').read_text(encoding='utf-8')
            self.assertIn('FUTURE_OS, IOS27 }', images_txt)

            senv_txt = (repo / 'app-android/core/model/src/main/kotlin/com/fahadali/oneos/core/model/SessionEnv.kt').read_text(encoding='utf-8')
            self.assertIn('"ONEOS_GUEST_RUNTIME" to Regex("android|ios27")', senv_txt)

            sw_txt = (repo / 'switcher/assets/oneos_switch.sh').read_text(encoding='utf-8')
            self.assertIn('oneos_ios27_preflight.sh', sw_txt)
            self.assertIn('oneos_ios27_switch.sh', sw_txt)
            self.assertNotIn(b'\r\n', (repo / 'switcher/assets/oneos_switch.sh').read_bytes())

            ret_txt = (repo / 'switcher/assets/return_to_oneui.sh').read_text(encoding='utf-8')
            self.assertIn('oneos_ios27_return.sh', ret_txt)
            self.assertNotIn(b'\r\n', (repo / 'switcher/assets/return_to_oneui.sh').read_bytes())

            # Second apply must be completely idempotent (all seams unchanged)
            actions2 = sync.apply_oneos(repo)
            self.assertTrue(all(not a.startswith('patched:') for a in actions2), actions2)

    def test_drift_detection_catches_missing_anchor(self):
        sync = load_sync_module()
        with tempfile.TemporaryDirectory() as td:
            repo = Path(td) / 'OneOS'
            make_mock_oneos_repo(repo)
            (repo / 'switcher/assets/return_to_oneui.sh').write_text('#!/system/bin/sh\necho rewritten\n', encoding='utf-8')
            ok, report = sync.check_oneos(repo)
            self.assertFalse(ok)
            self.assertTrue(any('anchor-missing' in line for line in report), report)

    def test_shell_scripts_use_lf_and_strict_safety_guards(self):
        for name in ('oneos_ios27_preflight.sh', 'oneos_ios27_switch.sh', 'oneos_ios27_return.sh'):
            p = ONEOS_DIR / 'assets' / name
            raw = p.read_bytes()
            self.assertNotIn(b'\r\n', raw, f'{name} must use LF line endings for Android /system/bin/sh')
        pre = (ONEOS_DIR / 'assets/oneos_ios27_preflight.sh').read_text(encoding='utf-8')
        self.assertIn('ONEOS_RETURN_KEYS', pre)
        self.assertIn('/data/user/0', pre)
        self.assertIn('android-userspace', pre)


if __name__ == '__main__':
    unittest.main()
