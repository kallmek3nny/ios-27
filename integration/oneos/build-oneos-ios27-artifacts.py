"""Build standalone ARM64 Android + DEX artifacts for the OneOS + iOS 27 runtime adapter.

Outputs into <output> (default out/native-runtime-2026-11-15/oneos-ios27):
- OneOSIos27Display.dex   (SurfaceFlinger BLAST-layer fullscreen 60 FPS presenter)
- ios27-evdev-hid         (ARM64 Android ELF /dev/input/event* -> simhid.sock + 3s VolUp+VolDown bridge)
- manifest.sha256         (SHA-256 integrity manifest verified by oneos_ios27_preflight.sh)
"""

from __future__ import annotations

import argparse
from hashlib import sha256
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]


def find_android_sdk() -> Path:
    for env in ('ANDROID_HOME', 'ANDROID_SDK_ROOT'):
        v = os.environ.get(env)
        if v and Path(v).is_dir():
            return Path(v)
    for cand in (
        Path.home() / 'AppData/Local/Android/Sdk',
        Path.home() / 'Android/Sdk',
    ):
        if cand.is_dir():
            return cand
    raise FileNotFoundError('Android SDK not found (set ANDROID_HOME)')


def newest_tool(sdk: Path, pattern: str) -> Path:
    matches = sorted(sdk.glob(pattern))
    if not matches:
        raise FileNotFoundError(f'Missing SDK artifact matching {pattern} under {sdk}')
    return matches[-1]


def build_display_dex(sdk: Path, out_dex: Path) -> None:
    android_jar = newest_tool(sdk, 'platforms/android-3[567]*/android.jar')
    d8_pat = 'build-tools/3[567]*/d8.bat' if os.name == 'nt' else 'build-tools/3[567]*/d8'
    d8 = newest_tool(sdk, d8_pat)
    sources = [
        HERE / 'display/Ios27DisplayMath.java',
        HERE / 'display/OneOSIos27Display.java',
    ]
    with tempfile.TemporaryDirectory(prefix='ios27-oneos-dex-') as td:
        tmp = Path(td)
        classes = tmp / 'classes'
        dex_out = tmp / 'dex'
        classes.mkdir()
        dex_out.mkdir()
        subprocess.run([
            'javac', '--release', '17', '-Xlint:all', '-Werror',
            '-cp', str(android_jar), '-d', str(classes), *map(str, sources),
        ], check=True, timeout=60)
        class_files = sorted(classes.rglob('*.class'))
        subprocess.run([
            str(d8), '--min-api', '30', '--lib', str(android_jar),
            '--output', str(dex_out), *map(str, class_files),
        ], check=True, timeout=60)
        built = dex_out / 'classes.dex'
        if not built.is_file():
            raise FileNotFoundError('d8 did not produce classes.dex')
        out_dex.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(built, out_dex)


def build_evdev_hid(sdk: Path, out_bin: Path) -> None:
    host_tag = 'windows-x86_64' if os.name == 'nt' else 'linux-x86_64'
    suffix = '.cmd' if os.name == 'nt' else ''
    cc = newest_tool(
        sdk, f'ndk/*/toolchains/llvm/prebuilt/{host_tag}/bin/aarch64-linux-android30-clang{suffix}'
    )
    out_bin.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run([
        str(cc), '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
        str(HERE / 'native/ios27_evdev_hid.c'), '-o', str(out_bin),
    ], check=True, timeout=60)
    if os.name != 'nt':
        out_bin.chmod(0o755)


def build_aaudio_bridge(sdk: Path, out_bin: Path) -> None:
    host_tag = 'windows-x86_64' if os.name == 'nt' else 'linux-x86_64'
    suffix = '.cmd' if os.name == 'nt' else ''
    cc = newest_tool(
        sdk, f'ndk/*/toolchains/llvm/prebuilt/{host_tag}/bin/aarch64-linux-android30-clang{suffix}'
    )
    out_bin.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run([
        str(cc), '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
        str(HERE / 'native/ios27_aaudio_bridge.c'), '-ldl', '-lm', '-o', str(out_bin),
    ], check=True, timeout=60)
    if os.name != 'nt':
        out_bin.chmod(0o755)


def build_neon_blit(sdk: Path, out_so: Path) -> None:
    host_tag = 'windows-x86_64' if os.name == 'nt' else 'linux-x86_64'
    suffix = '.cmd' if os.name == 'nt' else ''
    cc = newest_tool(
        sdk, f'ndk/*/toolchains/llvm/prebuilt/{host_tag}/bin/aarch64-linux-android30-clang{suffix}'
    )
    out_so.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run([
        str(cc), '-shared', '-fPIC', '-std=c11', '-O3', '-Wall', '-Wextra', '-Werror',
        str(HERE / 'native/ios27_neon_blit_jni.c'), '-landroid', '-o', str(out_so),
    ], check=True, timeout=60)


def main(argv: list[str] | None = None) -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sdk', type=Path, help='Android SDK path (defaults to ANDROID_HOME)')
    parser.add_argument('--output', type=Path, default=ROOT / 'out/native-runtime-2026-11-15/oneos-ios27')
    args = parser.parse_args(argv)

    sdk = args.sdk.resolve(strict=True) if args.sdk else find_android_sdk()
    out_dir = args.output.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    dex_path = out_dir / 'OneOSIos27Display.dex'
    hid_path = out_dir / 'ios27-evdev-hid'
    audio_path = out_dir / 'ios27-aaudio-bridge'
    neon_path = out_dir / 'libios27_neon_blit.so'

    build_display_dex(sdk, dex_path)
    build_evdev_hid(sdk, hid_path)
    build_aaudio_bridge(sdk, audio_path)
    build_neon_blit(sdk, neon_path)

    manifest_lines = []
    for p in (dex_path, hid_path, audio_path, neon_path):
        digest = sha256(p.read_bytes()).hexdigest()
        manifest_lines.append(f'{digest}  {p.name}')
        print(f'Built {p.name}: {p.stat().st_size:,} B  sha256={digest}')
    (out_dir / 'oneos-ios27-artifacts.sha256').write_text('\n'.join(manifest_lines) + '\n', encoding='utf-8', newline='\n')


if __name__ == '__main__':
    main()
