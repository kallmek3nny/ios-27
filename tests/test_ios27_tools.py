"""Offline regression tests for ios27 simulator tooling."""

import ast
import importlib.util
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / 'tools'
sys.path.insert(0, str(TOOLS))


def load_module(name: str, filename: str):
    spec = importlib.util.spec_from_file_location(name, TOOLS / filename)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


def load_function_from_script(filename: str, func_name: str):
    """Extract and compile a pure helper from a top-level script without executing main side effects."""
    src = (TOOLS / filename).read_text(encoding='utf-8')
    tree = ast.parse(src, filename=filename)
    fn_node = next(n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name == func_name)
    mod_ast = ast.Module(body=[fn_node], type_ignores=[])
    ns = {}
    exec(compile(mod_ast, filename, 'exec'), ns)
    return ns[func_name]


class TestFeatureFlagResolution(unittest.TestCase):
    def setUp(self):
        self.resolve = load_function_from_script('ios27-transport.py', 'resolve_feature_flags')

    def test_enabled_and_disabled_branches(self):
        flags = {
            'PosterBoard': {
                'LiveMercury': {'Enabled': True},
                'LegacyMode': {'Enabled': False},
                'PhaseComplete': {'DevelopmentPhase': 'FeatureComplete'},
                'PhaseWIP': {'DevelopmentPhase': 'UnderDevelopment'},
            }
        }
        plist = {
            'Label': 'com.apple.PosterBoard',
            'MachServices': {
                'com.apple.posterboard.live': {
                    '#IfFeatureFlagEnabled': 'PosterBoard/LiveMercury',
                    '#Then': True,
                    '#Else': False,
                },
                'com.apple.posterboard.legacy': {
                    '#IfFeatureFlagEnabled': 'PosterBoard/LegacyMode',
                    '#Then': True,
                    '#Else': False,
                },
                'com.apple.posterboard.fallback': {
                    '#IfFeatureFlagDisabled': 'PosterBoard/LegacyMode',
                    '#Then': True,
                    '#Else': False,
                },
                'com.apple.posterboard.complete': {
                    '#IfFeatureFlagEnabled': 'PosterBoard/PhaseComplete',
                    '#Then': True,
                    '#Else': False,
                },
                'com.apple.posterboard.wip': {
                    '#IfFeatureFlagEnabled': 'PosterBoard/PhaseWIP',
                    '#Then': True,
                    '#Else': False,
                },
            },
        }
        resolved = self.resolve(plist, flags)
        self.assertEqual(resolved['MachServices'], {
            'com.apple.posterboard.live': True,
            'com.apple.posterboard.fallback': True,
            'com.apple.posterboard.complete': True,
        })

    def test_inline_dict_merge_with_sibling_keys(self):
        flags = {'UIKit': {'Modern': {'Enabled': True}}}
        node = {
            'KeepKey': 'yes',
            '#IfFeatureFlagEnabled': 'UIKit/Modern',
            '#Then': {'ExtraKey': 42},
            '#Else': {'OldKey': 7},
        }
        self.assertEqual(self.resolve(node, flags), {'KeepKey': 'yes', 'ExtraKey': 42})


class TestUiServiceHygiene(unittest.TestCase):
    def test_deadlocking_and_broken_daemons_excluded(self):
        ui = load_module('ios27_ui_testmod', 'ios27-ui.py')
        all_services = set(ui.SERVICES) | set(ui.APP_SERVICES) | set(ui.SEARCH_SERVICES) | set(ui.SYSTEM_SERVICES) | set(ui.FULL_EXTRA_SERVICES)
        # appprotectiond deadlocks chronod + SpringBoard on boot; profiled hits unimplemented syscall 284
        # and corrupts DesiredIconState.plist.
        self.assertNotIn('com.apple.appprotectiond', all_services)
        self.assertNotIn('com.apple.managedconfiguration.profiled', all_services)
        # syncdefaultsd traps with SIGTRAP on EndToEndEncryptionAllPlatforms and stalls Preview on com.apple.kvsd.
        self.assertNotIn('com.apple.syncdefaultsd', all_services)
        # Core services required for Home Screen, live 3D wallpaper, widgets, and Safari
        self.assertIn('com.apple.chronod', ui.SYSTEM_SERVICES)
        self.assertIn('com.apple.PosterBoard', ui.SYSTEM_ANGELS)
        self.assertIn('com.apple.Safari.History', ui.APP_SERVICES)


class TestNetworkLinkParser(unittest.TestCase):
    def test_android15_wifi_connectivity_parsing(self):
        net = load_module('ios27_network_testmod', 'ios27_network.py')
        sample = (
            'Active default network: 112\n'
            '  NetworkAgentInfo{network{112}  handle{484442034189}  ni{WIFI CONNECTED extra: } '
            'lp{{InterfaceName: wlan0 '
            'LinkAddresses: [ fe80::1/64,2001:db8::10/64,192.0.2.42/24 ] '
            'DnsAddresses: [ /2001:4860:4860::8888,/8.8.8.8 ] '
            'Routes: [ fe80::/64 -> :: wlan0 mtu 0,::/0 -> fe80::1 wlan0 mtu 0,0.0.0.0/0 -> 192.0.2.1 wlan0 mtu 0 ]}}}\n'
        )
        keys = net.android_link(sample)
        service = keys['Setup:/Network/Global/IPv4']['ServiceOrder'][0]
        self.assertEqual(keys[f'State:/Network/Service/{service}/IPv4']['Addresses'], ['192.0.2.42'])
        self.assertEqual(keys[f'State:/Network/Service/{service}/IPv4']['Router'], '192.0.2.1')
        self.assertEqual(keys[f'State:/Network/Service/{service}/DNS']['ServerAddresses'], ['2001:4860:4860::8888', '8.8.8.8'])
        self.assertEqual(keys[f'State:/Network/Service/{service}/IPv6']['Addresses'], ['2001:db8::10'])
        self.assertTrue(keys['State:/Network/Interface/wlan0/Link']['Active'])


class TestSyncPhoneHelpers(unittest.TestCase):
    def test_pending_session_detection_and_sha256(self):
        sync = load_module('ios27_sync_testmod', 'ios27-sync-phone.py')
        with tempfile.TemporaryDirectory() as td:
            kit = Path(td)
            # Completed session (has SpringBoard log) -> not pending
            done = kit / 'got-check-aaaaaaaa'
            done.mkdir()
            (done / 'temporary-files.json').write_text('{}')
            (done / 'com.apple.SpringBoard.log').write_text('ok')
            # Interrupted session (manifest present, no SpringBoard log) -> pending
            interrupted = kit / 'got-check-bbbbbbbb'
            interrupted.mkdir()
            (interrupted / 'temporary-files.json').write_text('{}')
            self.assertEqual(sync.find_pending_sessions(kit), ['got-check-bbbbbbbb'])
            sample = kit / 'payload.bin'
            sample.write_bytes(b'ios27-test')
            self.assertEqual(len(sync.sha256_file(sample)), 64)


class TestBatteryCpuTelemetry(unittest.TestCase):
    def test_parse_summarize_and_markdown_index(self):
        tel = load_module('ios27_telemetry_testmod', 'ios27_telemetry.py')
        raw = (
            'Current Battery Service state:\n'
            '  AC powered: false\n'
            '  USB powered: true\n'
            '  Max charging current: 0\n'
            '  Max charging voltage: 0\n'
            '  status: 2\n'
            '  health: 2\n'
            '  level: 48\n'
            '  voltage: 3857\n'
            '  temperature: 396\n'
            '  current now: -450000\n'
            '12-17 17:12:01  Sending ACTION_BATTERY_CHANGED: level:48, status:2, health:2, voltage:3857, temperature:396, current_avg:-420000\n'
            '---LOAD---\n'
            '8.25 9.10 10.05 4/8200 12345\n'
            '---CPU---\n'
            'cpu0 3072000 3072000\n'
            'cpu6 2841600 3513600\n'
            '---THERM---\n'
            'cpu-1-0-1=62400\n'
            'gpuss-0=51200\n'
        )
        s1 = tel.parse_sample(raw, session='got-check-12345678', elapsed_s=0.0, ts='2026-12-17T17:12:01')
        self.assertEqual(s1['battery_pct'], 48)
        self.assertEqual(s1['voltage_mv'], 3857)
        self.assertAlmostEqual(s1['temp_c'], 39.6)
        self.assertAlmostEqual(s1['current_ma'], -450.0)
        self.assertEqual(s1['plug'], 'usb')
        self.assertEqual(s1['cpu0_mhz'], 3072)
        self.assertEqual(s1['cpu6_mhz'], 2841)
        self.assertAlmostEqual(s1['soc_cpu_temp_c'], 62.4)
        self.assertAlmostEqual(s1['soc_gpu_temp_c'], 51.2)

        s2 = dict(s1, elapsed_s=120.0, battery_pct=46, temp_c=43.2, current_ma=-820.0, load_1m=14.5, ts='2026-12-17T17:14:01')
        summary = tel.summarize_samples([s1, s2], 'got-check-12345678')
        self.assertEqual(summary['battery_delta_pct'], -2)
        self.assertAlmostEqual(summary['temp_peak_c'], 43.2)
        self.assertFalse(summary['thermal_cutoff'])
        line = tel.format_summary_line(summary)
        self.assertIn('48%->46% (-2%)', line)
        self.assertIn('peak 43.2°C', line)

        with tempfile.TemporaryDirectory() as td:
            md = tel.update_index(Path(td), latest=s2, summary=summary)
            text = md.read_text(encoding='utf-8')
            self.assertIn('got-check-12345678', text)
            self.assertIn('48% -> 46% (-2%)', text)
            self.assertTrue((Path(td) / 'battery-cpu-latest.json').is_file())
            self.assertTrue((Path(td) / 'battery-cpu-sessions.jsonl').is_file())


class TestCtlModule(unittest.TestCase):
    def test_ctl_imports_and_helpers(self):
        ctl = load_module('ios27_ctl_testmod', 'ios27-ctl.py')
        self.assertTrue(callable(ctl.send_openurl_line))
        self.assertTrue(callable(ctl.send_openurl_req))
        self.assertTrue(callable(ctl.openurl_request))
        self.assertTrue(callable(ctl.query_frontmost))
        self.assertTrue(callable(ctl.capture_png))
        self.assertTrue(callable(ctl.send_text))
        payload = ctl.build_push_payload('iOS 27', 'Hello S25+', subtitle='Native', badge=3, sound='default')
        self.assertEqual(payload, {
            'aps': {
                'alert': {'title': 'iOS 27', 'subtitle': 'Native', 'body': 'Hello S25+'},
                'badge': 3,
                'sound': 'default',
            }
        })
        table = ctl.format_apps_table({
            'com.apple.Maps': {'CFBundleDisplayName': 'Maps', 'ApplicationType': 'System'},
            'com.apple.DocumentsApp': {'CFBundleDisplayName': 'Files', 'ApplicationType': 'System'},
        })
        self.assertIn('com.apple.DocumentsApp', table)
        self.assertIn('com.apple.Maps', table)
        self.assertLess(table.index('DocumentsApp'), table.index('Maps'))
        swipe = ctl.build_swipe_lines(0.5, 0.99, 0.5, 0.45, steps=4, edge='bottom')
        self.assertEqual(len(swipe), 6)
        self.assertEqual(swipe[0], 'touch down 0.500000 0.990000 bottom')
        self.assertEqual(swipe[-1], 'touch up 0.500000 0.450000 bottom')
        self.assertIn('control-center', ctl.NAMED_GESTURES)
        self.assertIn('home', ctl.NAMED_GESTURES)

    def test_hello_app_builder_plist(self):
        builder = load_module('ios27_hello_builder_testmod', 'build-ios27-hello-app.py')
        pl = builder.build_info_plist()
        self.assertEqual(pl['CFBundleIdentifier'], 'org.ios27.hello')
        self.assertEqual(pl['CFBundleExecutable'], 'iOS27Hello')
        self.assertEqual(pl['DTPlatformName'], 'iphonesimulator')
        self.assertTrue(pl['LSRequiresIPhoneOS'])
        self.assertIn('UIApplicationSceneManifest', pl)
        icon = builder.build_app_icon_png(60)
        self.assertTrue(icon.startswith(b'\x89PNG\r\n\x1a\n'))

    def test_ctl_sfbr_ring_and_png_orientation(self):
        import struct
        ctl = load_module('ios27_ctl_ring_testmod', 'ios27-ctl.py')
        # Build a valid 272-byte SFBR v2 header for slot 2 (4x2 image, stride=16)
        hdr = bytearray(272)
        hdr[0:4] = b'SFBR'
        struct.pack_into('<III', hdr, 4, 2, 4, 4096)
        struct.pack_into('<QI', hdr, 32, 77, 2)
        struct.pack_into('<QQIIII', hdr, 64 + 2 * 32, 77, 123456, 4, 2, 16, 500)
        struct.pack_into('<Q', hdr, 264, 9999)
        parsed = ctl.parse_sfbr_header(bytes(hdr))
        self.assertIsNotNone(parsed)
        self.assertEqual(parsed['seq'], 77)
        self.assertEqual(parsed['latest'], 2)
        self.assertEqual((parsed['width'], parsed['height'], parsed['stride']), (4, 2, 16))
        self.assertIsNone(ctl.parse_sfbr_header(b'NOPE' + bytes(268)))

        # Test portrait + landscapeRight + landscapeLeft PNG encoding dimensions
        bgra = bytes([10, 20, 30, 255] * 8)
        png_p = ctl.encode_bgra_png(bgra, 4, 2, 16, orientation='portrait')
        self.assertEqual(struct.unpack('>II', png_p[16:24]), (4, 2))
        png_r = ctl.encode_bgra_png(bgra, 4, 2, 16, orientation='landscapeRight')
        self.assertEqual(struct.unpack('>II', png_r[16:24]), (2, 4))
        png_l = ctl.encode_bgra_png(bgra, 4, 2, 16, orientation='landscapeLeft')
        self.assertEqual(struct.unpack('>II', png_l[16:24]), (2, 4))
        png_u = ctl.encode_bgra_png(bgra, 4, 2, 16, orientation='portraitUpsideDown')
        self.assertEqual(struct.unpack('>II', png_u[16:24]), (4, 2))
        self.assertEqual(ctl.unrotate_point(0.25, 0.75, 'portrait'), (0.25, 0.75))
        self.assertEqual(ctl.unrotate_point(0.25, 0.75, 'portraitUpsideDown'), (0.75, 0.25))
        rx, ry = ctl.unrotate_point(0.97, 0.50, 'landscapeRight')
        self.assertAlmostEqual(rx, 0.50, places=6)
        self.assertAlmostEqual(ry, 0.03, places=6)
        lx, ly = ctl.unrotate_point(0.03, 0.50, 'landscapeLeft')
        self.assertAlmostEqual(lx, 0.50, places=6)
        self.assertAlmostEqual(ly, 0.03, places=6)
        self.assertEqual(
            ctl.build_hid_type_lines('Hi!', submit=True),
            [
                'key down 225', 'key down 11', 'key up 11', 'key up 225',
                'key down 12', 'key up 12',
                'key down 225', 'key down 30', 'key up 30', 'key up 225',
                'key down 40', 'key up 40',
            ],
        )

    def test_boot_session_cleanup_matches_orphan_environ_and_fd(self):
        boot_src = (ROOT / 'tools' / 'ios27-boot.py').read_text(encoding='utf-8')
        self.assertIn('grep -qF "{name}"', boot_src)
        self.assertIn('ls -l "$item/fd"', boot_src)
        self.assertTrue((ROOT / 'integration/darling/patches/2026-12-18-ios27-kernel-access-extended.patch').is_file())
        self.assertTrue((ROOT / 'integration/darling/tests/guest-access-extended.c').is_file())
        self.assertTrue((ROOT / 'integration/darling/patches/2026-12-19-ios27-dserver-preserve-task-name-port-exec.patch').is_file())
        self.assertTrue((ROOT / 'integration/darling/tests/guest-task-name-exec.c').is_file())
        kqueue_patch = (ROOT / 'integration/darling/patches/2026-12-19-ios27-libkqueue-proc-udata-specific.patch').read_text(encoding='utf-8')
        self.assertIn('EVFILT_PROC', kqueue_patch)
        self.assertIn('knote_udata_specific', kqueue_patch)
        self.assertIn('wait_rv', kqueue_patch)
        self.assertTrue((ROOT / 'integration/darling/tests/guest-kqueue-proc-udata.c').is_file())
        workq_patch = (ROOT / 'integration/darling/patches/2026-12-19-ios27-kernel-kevent-workq-no-poison.patch').read_text(encoding='utf-8')
        self.assertIn('proc_errors', workq_patch)
        self.assertIn('EINPROGRESS', workq_patch)
        self.assertTrue((ROOT / 'integration/darling/tests/guest-kevent-workq-enoent.c').is_file())
        mem_patch = (ROOT / 'integration/darling/patches/2026-12-19-ios27-dserver-memory-entry-stale-va-fix.patch').read_text(encoding='utf-8')
        self.assertIn('dtape_map_remove_shared_range_locked', mem_patch)
        self.assertIn('MAP_MEM_4K_DATA_ADDR', mem_patch)
        self.assertIn('region_info.shared', mem_patch)
        self.assertTrue((ROOT / 'integration/darling/tests/guest-memory-entry-reuse.c').is_file())
        vmp_patch = (ROOT / 'integration/darling/patches/2026-12-19-ios27-vm-protect-4k-and-set-max.patch').read_text(encoding='utf-8')
        self.assertIn('clamped_prot', vmp_patch)
        self.assertIn('vm_page_size - 1', vmp_patch)
        self.assertIn('VM_PROT_COPY', vmp_patch)
        self.assertTrue((ROOT / 'integration/darling/tests/guest-vm-protect-4k.c').is_file())
        pidpath_patch = (ROOT / 'integration/darling/patches/2026-12-19-ios27-proc-pidpathinfo-return-zero.patch').read_text(encoding='utf-8')
        self.assertIn('PROC_PIDPATHINFO_SIZE', pidpath_patch)
        self.assertIn('return 0;', pidpath_patch)
        self.assertTrue((ROOT / 'integration/darling/tests/guest-proc-pidpath.c').is_file())
        note_exec_patch = (ROOT / 'integration/darling/patches/2026-12-19-ios27-dserver-note-exec-after-set-executable-path.patch').read_text(encoding='utf-8')
        self.assertIn('_pendingExecNotify', note_exec_patch)
        self.assertIn('setExecutablePath', note_exec_patch)
        self.assertTrue((ROOT / 'integration/darling/tests/guest-exec-pidpath-xpcbundle.m').is_file())
        shim_src = (ROOT / 'integration/darling/tests/guest-metal-shim.m').read_text(encoding='utf-8')
        self.assertIn('ios27_rb_is_transient_xpc_props', shim_src)
        self.assertIn('removePropertiesForIdentifier:', shim_src)
        vt_patch = (ROOT / 'integration/darling/patches/2026-12-19-ios27-dserver-thread-sched-timeshare-info.patch').read_text(encoding='utf-8')
        self.assertIn('POLICY_TIMESHARE', vt_patch)
        self.assertIn('THREAD_SCHED_TIMESHARE_INFO', vt_patch)
        self.assertIn('KERN_INVALID_POLICY', vt_patch)
        self.assertTrue((ROOT / 'integration/darling/tests/guest-videotoolbox.m').is_file())
        self.assertTrue((ROOT / 'integration/darling/tests/guest-frameworks-parity.m').is_file())
        gpu_probe = (ROOT / 'integration/darling/tests/guest-gpu-ml-audio-parity.m').read_text(encoding='utf-8')
        self.assertIn('DARWIN_GPU_ML_AUDIO_PARITY_OK', gpu_probe)
        self.assertIn('VNClassifyImageRequest', gpu_probe)
        self.assertIn('AudioQueueNewOutput', gpu_probe)
        web_probe = (ROOT / 'integration/darling/tests/guest-web-net-pdf-nl-parity.m').read_text(encoding='utf-8')
        self.assertIn('DARWIN_WEB_NET_PDF_NL_OK', web_probe)
        self.assertIn('WebAssembly.Module', web_probe)
        self.assertIn('nw_listener_create', web_probe)
        self.assertIn('PDFDocument', web_probe)
        iokit_src = (ROOT / 'integration/darling/tests/guest-iokit-service.c').read_text(encoding='utf-8')
        self.assertIn('is_io_service_get_matching_service_bin', iokit_src)
        self.assertIn('is_io_service_get_matching_services_bin', iokit_src)
        self.assertIn('is_io_service_add_notification_bin_64', iokit_src)

    def test_headless_full_enables_simaudio_hal_shim(self):
        ui_src = (ROOT / 'tools' / 'ios27-ui.py').read_text(encoding='utf-8')
        tr_src = (ROOT / 'tools' / 'ios27-transport.py').read_text(encoding='utf-8')
        self.assertNotIn('--audio requires the foreground Android preview', ui_src)
        self.assertNotIn('--audio requires the interactive preview', tr_src)
        self.assertIn('if preview:\n            audio_socket =', tr_src)
        self.assertIn("environment.pop('X86SIM_IOSURFACE_LOG', None)", tr_src)

    def test_sync_phone_plist_defaults_merge(self):
        import plistlib
        sync = load_module('ios27_sync_testmod', 'ios27-sync-phone.py')
        self.assertEqual(sync.DEFAULT_DEVICE_PREFS['com.apple.chrono.plist']['ChronodTaskServiceMaxPoolSize'], 1)
        self.assertEqual(sync.DEFAULT_DEVICE_PREFS['com.apple.chrono.plist']['taskServiceWatchdogTimeoutInSeconds'], 60)
        self.assertTrue(sync.DEFAULT_DEVICE_PREFS['com.apple.springboard.plist']['SBDisableAutoDim'])
        changed, raw = sync.merge_plist_defaults(None, {'a': 1, 'b': True})
        self.assertTrue(changed)
        self.assertEqual(plistlib.loads(raw), {'a': 1, 'b': True})
        changed2, raw2 = sync.merge_plist_defaults(raw, {'a': 1, 'b': True})
        self.assertFalse(changed2)
        self.assertEqual(raw2, raw)
        changed3, raw3 = sync.merge_plist_defaults(raw, {'b': True, 'c': 60})
        self.assertTrue(changed3)
        self.assertEqual(plistlib.loads(raw3), {'a': 1, 'b': True, 'c': 60})


if __name__ == '__main__':
    unittest.main()
