"""Offline tests for the OneOS + iOS 27 rebase-proof integration adapter."""

from __future__ import annotations

import importlib.util
from pathlib import Path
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
    """Create a minimal synthetic OneOS tree with upstream anchor files."""
    model = base / 'app-android/core/model/src/main/kotlin/com/fahadali/oneos/core/model'
    assets = base / 'switcher/assets'
    full_dir = base / 'app-android/app/src/full'
    ui_dir = full_dir / 'kotlin/com/fahadali/oneos/ui'
    res_dir = full_dir / 'res/values'
    for d in (model, assets, ui_dir, res_dir):
        d.mkdir(parents=True)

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
        '[ -f "$STAGE/system.raw" ] || refuse "the guest image ($STAGE/system.raw) is not staged"\n'
        'if [ "$APP" = 1 ]; then\n'
        '    SUMS="$STAGE/files.sha256"\n'
        '    [ ! -L "$STAGE/system.raw" ] && root_only "$STAGE/system.raw" || refuse "system.raw is a link, or not root\'s"\n'
        '    [ "$(stat -c \'%d:%i:%s:%Y\' "$STAGE/system.raw" 2>/dev/null)" = "$ID_STAT" ] ||\n'
        '        refuse "system.raw changed since it was verified (system.raw.id $ID_STAT, now $(stat -c \'%d:%i:%s:%Y\' "$STAGE/system.raw" 2>/dev/null))"\n'
        'fi\n'
        '# The guarded framework jars (scripts/make-overlays.sh: storage, installd,\n'
        'for pair in $BRIDGES; do\n'
        '    awk -v p="/data/${pair%%:*}" \'$5 == p\' /proc/self/mountinfo | grep -q . &&\n'
        '        refuse "/data/${pair%%:*} is still bridged from an earlier session; return to One UI (reboot) first"\n'
        'done\n'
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
    (full_dir / 'AndroidManifest.xml').write_text(
        '<manifest xmlns:android="http://schemas.android.com/apk/res/android">\n'
        '    <uses-permission android:name="android.permission.QUERY_ALL_PACKAGES" />\n'
        '    <application android:name=".ui.OneOsApplication">\n'
        '    </application>\n'
        '</manifest>\n',
        encoding='utf-8',
    )
    (ui_dir / 'LauncherActivity.kt').write_text(
        'package com.fahadali.oneos.ui\n'
        'import android.content.Intent\n'
        'class LauncherActivity {\n'
        '    override fun onCreateOptionsMenu(menu: Menu): Boolean {\n'
        '        return true\n'
        '    }\n'
        '    override fun onOptionsItemSelected(item: MenuItem): Boolean = false\n'
        '}\n',
        encoding='utf-8',
    )
    (res_dir / 'strings.xml').write_text(
        '<resources>\n'
        '    <string name="environment_what_stops">What stops the switch</string>\n'
        '</resources>\n',
        encoding='utf-8',
    )


class TestOneOsSyncAdapter(unittest.TestCase):
    def test_default_apply_leaves_oneos_kotlin_models_untouched_and_is_idempotent(self):
        sync = load_sync_module()
        with tempfile.TemporaryDirectory() as td:
            repo = Path(td) / 'OneOS'
            make_mock_oneos_repo(repo)
            images_before = (repo / 'app-android/core/model/src/main/kotlin/com/fahadali/oneos/core/model/Images.kt').read_text(encoding='utf-8')
            senv_before = (repo / 'app-android/core/model/src/main/kotlin/com/fahadali/oneos/core/model/SessionEnv.kt').read_text(encoding='utf-8')

            ok, report = sync.check_oneos(repo)
            self.assertTrue(ok, '\n'.join(report))

            actions = sync.apply_oneos(repo)
            self.assertTrue(any(a.startswith('installed: switcher/assets/ios27/oneos_ios27_preflight.sh') for a in actions))
            self.assertTrue(any(a.startswith('installed: switcher/patches/OneOSIos27Display.java') for a in actions))
            self.assertTrue(any(a.startswith('backup: ') for a in actions))

            # Upstream Images.kt & SessionEnv.kt must remain 100% untouched so OneOS core:model tests never break
            self.assertEqual(
                (repo / 'app-android/core/model/src/main/kotlin/com/fahadali/oneos/core/model/Images.kt').read_text(encoding='utf-8'),
                images_before,
            )
            self.assertEqual(
                (repo / 'app-android/core/model/src/main/kotlin/com/fahadali/oneos/core/model/SessionEnv.kt').read_text(encoding='utf-8'),
                senv_before,
            )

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

    def test_with_launcher_option_patches_carousel_addon_entry(self):
        sync = load_sync_module()
        with tempfile.TemporaryDirectory() as td:
            repo = Path(td) / 'OneOS'
            make_mock_oneos_repo(repo)
            ok, report = sync.check_oneos(repo, with_launcher=True)
            self.assertTrue(ok, '\n'.join(report))

            actions = sync.apply_oneos(repo, with_launcher=True)
            self.assertTrue(any('LauncherActivity.kt' in a for a in actions))
            manifest = (repo / 'app-android/app/src/full/AndroidManifest.xml').read_text(encoding='utf-8')
            self.assertIn('org.ios27.oneosaddon', manifest)
            launcher = (repo / 'app-android/app/src/full/kotlin/com/fahadali/oneos/ui/LauncherActivity.kt').read_text(encoding='utf-8')
            self.assertIn('org.ios27.oneosaddon.OPEN', launcher)
            strings = (repo / 'app-android/app/src/full/res/values/strings.xml').read_text(encoding='utf-8')
            self.assertIn('name="ios27_addon"', strings)

            # Idempotent re-apply
            actions2 = sync.apply_oneos(repo, with_launcher=True)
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
        for name in (
            'oneos_ios27_preflight.sh',
            'oneos_ios27_switch.sh',
            'oneos_ios27_return.sh',
            'oneos_ios27_takeover.sh',
            'launch-guest.sh',
        ):
            p = ONEOS_DIR / 'assets' / name
            raw = p.read_bytes()
            self.assertNotIn(b'\r\n', raw, f'{name} must use LF line endings for Android /system/bin/sh')
        pre = (ONEOS_DIR / 'assets/oneos_ios27_preflight.sh').read_text(encoding='utf-8')
        self.assertIn('ONEOS_RETURN_KEYS', pre)
        self.assertIn('/data/user/0', pre)
        self.assertIn('android-userspace', pre)
        sw = (ONEOS_DIR / 'assets/oneos_ios27_switch.sh').read_text(encoding='utf-8')
        self.assertIn('start_softdog_feeder', sw)
        self.assertIn('ensure_host_surfaceflinger', sw)
        self.assertIn('OneOSIos27Display', sw)
        self.assertIn('ios27-aaudio-bridge', sw)
        tk = (ONEOS_DIR / 'assets/oneos_ios27_takeover.sh').read_text(encoding='utf-8')
        tk_code = '\n'.join(l for l in tk.splitlines() if not l.lstrip().startswith('#'))
        self.assertIn('ONEOS_RETURN_KEYS', tk_code)
        self.assertIn('ONEOS_PREPARE_ONLY', tk_code)
        self.assertIn('libios27_neon_blit.so', tk_code)
        self.assertIn("trap '' INT TERM", tk_code)
        self.assertIn('setsid /system/bin/sh -c', tk_code)
        self.assertIn('-G 3003', tk_code)
        self.assertIn('bootstrap-tmpfs.plist', tk_code)
        self.assertIn('SIMFB_RING_IDLE_MS=0', tk_code)
        self.assertIn('SIMFB_HZ=0', tk_code)
        self.assertIn('SIMHID_LOG=/Volumes/SystemRoot/dev/null', tk_code)
        self.assertIn('scaling_min_freq', tk_code)
        self.assertIn('ios27-metalhostd', tk_code)
        self.assertIn('kick_surfaceflinger_120hz', tk_code)
        self.assertIn('SurfaceFlinger 1035', tk_code)
        self.assertIn('table 4242', tk_code)
        self.assertIn('priority 14999', tk_code)
        self.assertIn('IOS27_DNS_SERVERS', tk_code)
        self.assertNotIn('resetprop', tk_code)
        self.assertNotIn('persist.', tk_code)
        jni = (ONEOS_DIR / 'native/ios27_neon_blit_jni.c').read_text(encoding='utf-8')
        self.assertIn('FUTEX_WAIT', jni)
        self.assertIn('nativeWaitFrame', jni)
        self.assertIn('nativeDrawSplash', jni)
        self.assertIn('blit_parallel_rgba', jni)
        self.assertIn('ANativeWindow_setFrameRateWithChangeStrategy', jni)
        lg = (ONEOS_DIR / 'assets/launch-guest.sh').read_text(encoding='utf-8')
        self.assertIn('DSERVER_INIT="/usr/libexec/ios27-init-runner-v2"', lg)
        self.assertIn('.init.pid', lg)
        ret = (ONEOS_DIR / 'assets/oneos_ios27_return.sh').read_text(encoding='utf-8')
        self.assertIn('ios27-aaudio-bridge', ret)
        self.assertIn('readlink "$item/exe"', ret)

    def test_stage_builder_feature_flag_resolution_omits_false_conditionals(self):
        spec = importlib.util.spec_from_file_location('stage_oneos_ios27', ONEOS_DIR / 'stage-oneos-ios27.py')
        mod = importlib.util.module_from_spec(spec)
        sys.modules['stage_oneos_ios27'] = mod
        spec.loader.exec_module(mod)
        plist = {
            'MachServices': {
                'com.apple.kept': True,
                'com.apple.systemstatus': {'#IfFeatureFlagEnabled': 'SystemStatus/Legacy', '#Then': True},
                'com.apple.enabled': {'#IfFeatureFlagEnabled': 'SpringBoard/NewUI', '#Then': True},
            }
        }
        flags = {'SpringBoard': {'NewUI': {'Enabled': True}}}
        resolved = mod.resolve_feature_flags(plist, flags)
        self.assertEqual(resolved['MachServices'], {'com.apple.kept': True, 'com.apple.enabled': True})
        self.assertNotIn('com.apple.systemstatus', resolved['MachServices'])


if __name__ == '__main__':
    unittest.main()
