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


if __name__ == '__main__':
    unittest.main()
