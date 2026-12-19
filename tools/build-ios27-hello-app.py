"""Cross-build an original ARM64 iOS 27 Simulator .app bundle (iOS27Hello.app) for sideload testing."""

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


def load_tool(name: str, filename: str):
    spec = importlib.util.spec_from_file_location(name, ROOT / 'tools' / filename)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


def build_app_icon_png(size: int = 180) -> bytes:
    """Generate an original 180x180 PNG Home Screen icon (deep slate-blue gradient + cyan ring)."""
    rows = []
    cx = cy = (size - 1) / 2.0
    r_outer = size * 0.34
    r_inner = size * 0.22
    for y in range(size):
        fy = y / max(1, size - 1)
        row = bytearray(1 + size * 3)
        for x in range(size):
            fx = x / max(1, size - 1)
            # Sleek dark navy-to-indigo diagonal gradient
            r = int(14 + 18 * fx + 14 * fy)
            g = int(28 + 44 * fx + 26 * fy)
            b = int(68 + 82 * (1.0 - fy) + 46 * fx)
            dx, dy = x - cx, y - cy
            dist = math.hypot(dx, dy)
            if r_inner <= dist <= r_outer:
                # Glowing iOS 27 teal-blue emblem ring
                r, g, b = 104, 224, 212
            elif dist < r_inner * 0.52:
                r, g, b = 255, 255, 255
            o = 1 + x * 3
            row[o] = min(255, r)
            row[o + 1] = min(255, g)
            row[o + 2] = min(255, b)
        rows.append(bytes(row))
    idat = zlib.compress(b''.join(rows), 6)

    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data) & 0xFFFFFFFF)

    ihdr = struct.pack('>IIBBBBB', size, size, 8, 2, 0, 0, 0)
    return b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', ihdr) + chunk(b'IDAT', idat) + chunk(b'IEND', b'')


def build_info_plist() -> dict:
    return {
        'CFBundleDevelopmentRegion': 'en',
        'CFBundleDisplayName': 'iOS27 Hello',
        'CFBundleExecutable': 'iOS27Hello',
        'CFBundleIdentifier': 'org.ios27.hello',
        'CFBundleInfoDictionaryVersion': '6.0',
        'CFBundleName': 'iOS27 Hello',
        'CFBundlePackageType': 'APPL',
        'CFBundleShortVersionString': '1.0',
        'CFBundleVersion': '5',
        'CFBundleSupportedPlatforms': ['iPhoneSimulator'],
        'DTPlatformName': 'iphonesimulator',
        'LSRequiresIPhoneOS': True,
        'MinimumOSVersion': '26.0',
        'UIDeviceFamily': [1, 2],
        'UILaunchScreen': {},
        'UIRequiredDeviceCapabilities': ['arm64'],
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
                        'UISceneDelegateClassName': 'IOS27HelloSceneDelegate',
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
    parser.add_argument('--output', type=Path, default=ROOT / 'out/native-runtime-2026-11-15/iOS27Hello.app')
    args = parser.parse_args()

    build = args.darling_build.resolve(strict=True)
    runtime = args.runtime_root.resolve(strict=True)
    config = json.loads((build / 'compiler.json').read_text())
    sdk = Path('Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk')
    audit = load_tool('audit', 'apple-cache-audit.py')
    shims = load_tool('shims', 'darling-simulator-shims.py')
    source = ROOT / 'integration/darling/tests/ios27-hello-app.m'

    providers = [
        '/System/Library/Frameworks/UIKit.framework/UIKit',
        '/System/Library/Frameworks/Metal.framework/Metal',
        *shims.PROVIDERS,
    ]

    with tempfile.TemporaryDirectory(prefix='ios27-hello-app-') as scratch, ExitStack() as stack:
        work = Path(scratch)
        obj = work / 'hello.o'
        subprocess.run([
            str(build / 'target-cc'), '-target', 'arm64-apple-ios17.0-simulator',
            '-isysroot', str(Path(config['source']) / sdk),
            '-isystem', str(build / sdk / 'usr/include'),
            '-Wno-incompatible-sysroot', '-Wno-nullability-completeness',
            '-O2', '-Wall', '-Wextra', '-Werror', '-c', str(source), '-o', str(obj),
        ], check=True)

        cache = audit.Cache(stack, runtime / 'System/Library/Caches/com.apple.dyld/dyld_sim_shared_cache_arm64')
        resolver = audit.Resolver(cache, None, {}, lambda p: audit.standalone(stack, runtime, p))
        imports: dict[str, list[str]] = defaultdict(list)
        for symbol in shims.imports(obj):
            for provider in providers:
                if resolver.resolve(provider, symbol):
                    imports[provider].append(symbol)
                    break
            else:
                raise ValueError('Unresolved simulator import ' + symbol)

        stubs = []
        for idx, (provider, symbols) in enumerate(imports.items()):
            stub = work / f'{idx}.tbd'
            stub.write_text(
                '--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-ios-simulator ]\n'
                f'install-name: {json.dumps(provider)}\nexports:\n'
                '  - targets: [ arm64-ios-simulator ]\n'
                f'    symbols: [ {", ".join(map(json.dumps, sorted(set(symbols))))} ]\n...\n'
            )
            stubs.append(str(stub))

        binary = work / 'iOS27Hello'
        subprocess.run([
            'ld.lld', '-flavor', 'darwin', '-execute',
            '-arch', 'arm64', '-platform_version', 'ios-simulator', '26.0', '27.0',
            '-o', str(binary), str(obj), *stubs,
        ], check=True)
        subprocess.run([str(build / 'host-tools-build/buildtools/adhoc-sign'), str(binary)], check=True)
        data = binary.read_bytes()
        img = audit.Image(data)
        if (img.platform, img.kind) != (7, 2):
            raise ValueError(f'Expected ARM64 iOS Simulator executable (7, 2), got {(img.platform, img.kind)}')

        out_bundle = args.output.resolve()
        if out_bundle.exists():
            shutil.rmtree(out_bundle)
        out_bundle.mkdir(parents=True, exist_ok=True)
        exe_dst = out_bundle / 'iOS27Hello'
        exe_dst.write_bytes(data)
        exe_dst.chmod(0o755)
        (out_bundle / 'Info.plist').write_bytes(plistlib.dumps(build_info_plist(), fmt=plistlib.FMT_XML))
        (out_bundle / 'AppIcon60x60@3x.png').write_bytes(build_app_icon_png(180))

    print(json.dumps({
        'bundle': str(out_bundle),
        'executable': 'iOS27Hello',
        'size': len(data),
        'sha256': sha256(data).hexdigest(),
        'imports': {k: sorted(set(v)) for k, v in imports.items()},
    }, indent=2))


if __name__ == '__main__':
    main()
