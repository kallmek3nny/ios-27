"""Cross-build the native ARM64 iOS 27 app suite (App Store, Calculator, Notes, Clock, Weather, Terminal).

Uses Darling's ARM64 target-cc + ld.lld + adhoc-sign + Apple's iOS 27.0 (24A434)
dyld_sim_shared_cache_arm64 TAPI resolver, producing real ad-hoc signed ARM64 iOS
Simulator .app bundles with crisp 180x180 (@3x) Home Screen icons ready for
`tools/ios27-ctl.py install`.
"""

from __future__ import annotations

import argparse
from collections import defaultdict
from contextlib import ExitStack
from hashlib import sha256
import importlib.util
import json
import math
from pathlib import Path
import plistlib
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
APPS_SRC = ROOT / 'integration' / 'ios27-apps'

APP_SPECS = [
    {
        'key': 'appstore',
        'source': 'appstore.m',
        'bundle_name': 'AppStore.app',
        'display_name': 'App Store',
        'executable': 'IOS27AppStore',
        'bundle_id': 'org.ios27.appstore',
        'scene_delegate': 'IOS27AppStoreSceneDelegate',
        'icon': 'appstore',
    },
    {
        'key': 'calculator',
        'source': 'calculator.m',
        'bundle_name': 'Calculator.app',
        'display_name': 'Calculator',
        'executable': 'IOS27Calculator',
        'bundle_id': 'org.ios27.calculator',
        'scene_delegate': 'IOS27CalcSceneDelegate',
        'icon': 'calculator',
    },
    {
        'key': 'notes',
        'source': 'notes.m',
        'bundle_name': 'Notes.app',
        'display_name': 'Notes',
        'executable': 'IOS27Notes',
        'bundle_id': 'org.ios27.notes',
        'scene_delegate': 'IOS27NotesSceneDelegate',
        'icon': 'notes',
    },
    {
        'key': 'clock',
        'source': 'clock.m',
        'bundle_name': 'Clock.app',
        'display_name': 'Clock',
        'executable': 'IOS27Clock',
        'bundle_id': 'org.ios27.clock',
        'scene_delegate': 'IOS27ClockSceneDelegate',
        'icon': 'clock',
    },
    {
        'key': 'weather',
        'source': 'weather.m',
        'bundle_name': 'Weather.app',
        'display_name': 'Weather',
        'executable': 'IOS27Weather',
        'bundle_id': 'org.ios27.weather',
        'scene_delegate': 'IOS27WeatherSceneDelegate',
        'icon': 'weather',
    },
    {
        'key': 'terminal',
        'source': 'terminal.m',
        'bundle_name': 'Terminal.app',
        'display_name': 'Terminal',
        'executable': 'IOS27Terminal',
        'bundle_id': 'org.ios27.terminal',
        'scene_delegate': 'IOS27TerminalSceneDelegate',
        'icon': 'terminal',
    },
]


def load_tool(name: str, filename: str):
    spec = importlib.util.spec_from_file_location(name, ROOT / 'tools' / filename)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


def _seg_dist(px: float, py: float, x1: float, y1: float, x2: float, y2: float) -> float:
    vx, vy = x2 - x1, y2 - y1
    l2 = vx * vx + vy * vy
    if l2 <= 1e-9:
        return math.hypot(px - x1, py - y1)
    t = max(0.0, min(1.0, ((px - x1) * vx + (py - y1) * vy) / l2))
    return math.hypot(px - (x1 + t * vx), py - (y1 + t * vy))


def render_icon_png(kind: str, size: int = 180) -> bytes:
    """Render an authentic 180x180 (@3x) iOS 27 Home Screen PNG icon."""
    rows = []
    for y in range(size):
        fy = y / (size - 1)
        row = bytearray(1 + size * 3)
        for x in range(size):
            fx = x / (size - 1)
            r, g, b = 20, 24, 34
            if kind == 'appstore':
                # Classic iOS App Store bright sky-to-royal blue gradient + crisp white "A" easel
                r = int(22 + 12 * (1.0 - fy))
                g = int(106 + 88 * (1.0 - fy))
                b = int(242 + 12 * (1.0 - fy))
                d1 = _seg_dist(fx, fy, 0.50, 0.21, 0.26, 0.77)
                d2 = _seg_dist(fx, fy, 0.50, 0.21, 0.74, 0.77)
                d3 = _seg_dist(fx, fy, 0.22, 0.63, 0.78, 0.63)
                if min(d1, d2, d3) < 0.048:
                    r, g, b = 255, 255, 255
            elif kind == 'calculator':
                # Dark charcoal tile with authentic orange & gray circular calculator keys
                r, g, b = int(28 + 8 * (1.0 - fy)), int(30 + 8 * (1.0 - fy)), int(34 + 10 * (1.0 - fy))
                if 0.14 <= fx <= 0.86 and 0.14 <= fy <= 0.30:
                    r, g, b = 48, 52, 60
                keys = [
                    (0.24, 0.46, (105, 108, 114)), (0.50, 0.46, (105, 108, 114)), (0.76, 0.46, (255, 159, 10)),
                    (0.24, 0.66, (68, 70, 76)),    (0.50, 0.66, (68, 70, 76)),    (0.76, 0.66, (255, 159, 10)),
                    (0.24, 0.84, (68, 70, 76)),    (0.50, 0.84, (68, 70, 76)),    (0.76, 0.84, (255, 159, 10)),
                ]
                for kx, ky, col in keys:
                    if math.hypot(fx - kx, fy - ky) <= 0.088:
                        r, g, b = col
                        break
            elif kind == 'notes':
                # Classic iOS yellow header bar over clean white ruled paper
                if fy < 0.28:
                    r = int(248 - 10 * fy)
                    g = int(196 - 24 * fy)
                    b = int(34 + 8 * fy)
                else:
                    r, g, b = 248, 248, 246
                    if abs(fy - 0.29) < 0.009:
                        r, g, b = 212, 206, 192
                    for ly in (0.45, 0.60, 0.75, 0.90):
                        if abs(fy - ly) < 0.007 and 0.08 <= fx <= 0.92:
                            r, g, b = 214, 218, 224
            elif kind == 'clock':
                # Obsidian tile with crisp white round clock face, dark hands & orange second hand
                r, g, b = 20, 22, 26
                dist = math.hypot(fx - 0.5, fy - 0.5)
                if dist <= 0.41:
                    r, g, b = 248, 248, 250
                    if _seg_dist(fx, fy, 0.5, 0.5, 0.5, 0.21) < 0.024 or _seg_dist(fx, fy, 0.5, 0.5, 0.72, 0.50) < 0.028:
                        r, g, b = 24, 24, 28
                    if _seg_dist(fx, fy, 0.5, 0.5, 0.30, 0.68) < 0.013:
                        r, g, b = 255, 149, 0
                    if dist < 0.036:
                        r, g, b = 255, 149, 0
            elif kind == 'weather':
                # Sky-blue gradient with glowing yellow sun & crisp white cloud
                r = int(28 + 38 * fy)
                g = int(112 + 78 * fy)
                b = int(230 + 18 * fy)
                if math.hypot(fx - 0.64, fy - 0.36) < 0.17:
                    r, g, b = 255, 214, 24
                in_cloud = (
                    math.hypot(fx - 0.40, fy - 0.62) < 0.16
                    or math.hypot(fx - 0.56, fy - 0.58) < 0.19
                    or math.hypot(fx - 0.72, fy - 0.64) < 0.13
                    or (0.36 <= fx <= 0.74 and 0.60 <= fy <= 0.77)
                )
                if in_cloud:
                    r, g, b = 246, 250, 255
            elif kind == 'terminal':
                # Dark emerald-black obsidian with crisp green ">_" prompt
                r, g, b = int(10 + 8 * fx), int(16 + 14 * (1.0 - fy)), int(14 + 10 * fy)
                d1 = _seg_dist(fx, fy, 0.22, 0.34, 0.46, 0.50)
                d2 = _seg_dist(fx, fy, 0.46, 0.50, 0.22, 0.66)
                d3 = _seg_dist(fx, fy, 0.52, 0.66, 0.78, 0.66)
                if min(d1, d2, d3) < 0.040:
                    r, g, b = 56, 236, 142
            o = 1 + x * 3
            row[o] = max(0, min(255, r))
            row[o + 1] = max(0, min(255, g))
            row[o + 2] = max(0, min(255, b))
        rows.append(bytes(row))
    idat = zlib.compress(b''.join(rows), 6)

    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data) & 0xFFFFFFFF)

    ihdr = struct.pack('>IIBBBBB', size, size, 8, 2, 0, 0, 0)
    return b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', ihdr) + chunk(b'IDAT', idat) + chunk(b'IEND', b'')


def build_info_plist(spec: dict) -> dict:
    return {
        'CFBundleDevelopmentRegion': 'en',
        'CFBundleDisplayName': spec['display_name'],
        'CFBundleExecutable': spec['executable'],
        'CFBundleIdentifier': spec['bundle_id'],
        'CFBundleInfoDictionaryVersion': '6.0',
        'CFBundleName': spec['display_name'],
        'CFBundlePackageType': 'APPL',
        'CFBundleShortVersionString': '1.0',
        'CFBundleVersion': '1',
        'CFBundleSupportedPlatforms': ['iPhoneSimulator'],
        'DTPlatformName': 'iphonesimulator',
        'LSRequiresIPhoneOS': True,
        'MinimumOSVersion': '26.0',
        'UIDeviceFamily': [1, 2],
        'UILaunchScreen': {},
        'UIRequiredDeviceCapabilities': ['arm64'],
        'NSAppTransportSecurity': {'NSAllowsArbitraryLoads': True},
        'CFBundleIcons': {
            'CFBundlePrimaryIcon': {
                'CFBundleIconFiles': ['AppIcon60x60'],
            },
        },
        'UIApplicationSceneManifest': {
            'UIApplicationSupportsMultipleScenes': False,
            'UISceneConfigurations': {
                'UIWindowSceneSessionRoleApplication': [
                    {
                        'UISceneConfigurationName': 'Default',
                        'UISceneDelegateClassName': spec['scene_delegate'],
                    },
                ],
            },
        },
        'UISupportedInterfaceOrientations': [
            'UIInterfaceOrientationPortrait',
            'UIInterfaceOrientationLandscapeLeft',
            'UIInterfaceOrientationLandscapeRight',
        ],
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--darling-build', type=Path, required=True)
    parser.add_argument('--runtime-root', type=Path, required=True)
    parser.add_argument('--output-dir', type=Path, default=ROOT / 'out/ios27-apps')
    parser.add_argument('--only', nargs='*', help='optional subset of app keys to build')
    args = parser.parse_args()

    build = args.darling_build.resolve(strict=True)
    runtime = args.runtime_root.resolve(strict=True)
    config = json.loads((build / 'compiler.json').read_text())
    sdk = Path('Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk')
    audit = load_tool('audit', 'apple-cache-audit.py')
    shims = load_tool('shims', 'darling-simulator-shims.py')

    providers = [
        '/System/Library/Frameworks/UIKit.framework/UIKit',
        '/System/Library/Frameworks/Metal.framework/Metal',
        '/System/Library/Frameworks/WebKit.framework/WebKit',
        '/System/Library/Frameworks/Foundation.framework/Foundation',
        *shims.PROVIDERS,
    ]

    selected = [s for s in APP_SPECS if not args.only or s['key'] in args.only]
    out_root = args.output_dir.resolve()
    out_root.mkdir(parents=True, exist_ok=True)
    results = []

    with tempfile.TemporaryDirectory(prefix='ios27-apps-') as scratch, ExitStack() as stack:
        work = Path(scratch)
        cache = audit.Cache(stack, runtime / 'System/Library/Caches/com.apple.dyld/dyld_sim_shared_cache_arm64')
        resolver = audit.Resolver(cache, None, {}, lambda p: audit.standalone(stack, runtime, p))

        for spec in selected:
            src = APPS_SRC / spec['source']
            obj = work / f"{spec['key']}.o"
            subprocess.run([
                str(build / 'target-cc'), '-target', 'arm64-apple-ios17.0-simulator',
                '-isysroot', str(Path(config['source']) / sdk),
                '-isystem', str(build / sdk / 'usr/include'),
                '-I', str(APPS_SRC),
                '-Wno-incompatible-sysroot', '-Wno-nullability-completeness',
                '-O2', '-Wall', '-Wextra', '-Werror', '-c', str(src), '-o', str(obj),
            ], check=True)

            imports: dict[str, list[str]] = defaultdict(list)
            for symbol in shims.imports(obj):
                for provider in providers:
                    if resolver.resolve(provider, symbol):
                        imports[provider].append(symbol)
                        break
                else:
                    raise ValueError(f"{spec['key']}: Unresolved simulator import {symbol}")

            stubs = []
            for idx, (provider, symbols) in enumerate(imports.items()):
                stub = work / f"{spec['key']}-{idx}.tbd"
                stub.write_text(
                    '--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-ios-simulator ]\n'
                    f'install-name: {json.dumps(provider)}\nexports:\n'
                    '  - targets: [ arm64-ios-simulator ]\n'
                    f'    symbols: [ {", ".join(map(json.dumps, sorted(set(symbols))))} ]\n...\n'
                )
                stubs.append(str(stub))

            binary = work / spec['executable']
            subprocess.run([
                'ld.lld', '-flavor', 'darwin', '-execute',
                '-arch', 'arm64', '-platform_version', 'ios-simulator', '26.0', '27.0',
                '-o', str(binary), str(obj), *stubs,
            ], check=True)
            subprocess.run([str(build / 'host-tools-build/buildtools/adhoc-sign'), str(binary)], check=True)
            data = binary.read_bytes()
            img = audit.Image(data)
            if (img.platform, img.kind) != (7, 2):
                raise ValueError(f"{spec['key']}: Expected (7, 2), got {(img.platform, img.kind)}")

            out_bundle = out_root / spec['bundle_name']
            if out_bundle.exists():
                shutil.rmtree(out_bundle)
            out_bundle.mkdir(parents=True, exist_ok=True)
            exe_dst = out_bundle / spec['executable']
            exe_dst.write_bytes(data)
            exe_dst.chmod(0o755)
            (out_bundle / 'Info.plist').write_bytes(plistlib.dumps(build_info_plist(spec), fmt=plistlib.FMT_XML))
            (out_bundle / 'AppIcon60x60@3x.png').write_bytes(render_icon_png(spec['icon'], 180))

            results.append({
                'bundle': str(out_bundle),
                'bundle_id': spec['bundle_id'],
                'display_name': spec['display_name'],
                'size': len(data),
                'sha256': sha256(data).hexdigest(),
            })

    print(json.dumps(results, indent=2))


if __name__ == '__main__':
    main()
