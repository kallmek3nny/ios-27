"""Build the Android half of the simulator DNS bridge using the host NDK."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import platform
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--ndk', type=Path, required=True)
    parser.add_argument('--output', type=Path, default=ROOT / 'out/native-runtime-2026-11-15')
    args = parser.parse_args()
    system = platform.system().lower()
    clang = args.ndk / 'toolchains/llvm/prebuilt' / (system + '-x86_64') / 'bin' / (
        'clang.exe' if system == 'windows' else 'clang')
    source = ROOT / 'integration/darling/android-simulator-dns.c'
    binary = args.output / 'android-simulator-dns'
    args.output.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory() as temp:
        path = Path(temp) / binary.name
        subprocess.run([clang, '--target=aarch64-linux-android30', '-std=c11', '-O2', '-Wall', '-Wextra',
                        '-Werror', '-fPIE', '-pie', '-pthread', '-Wl,-z,max-page-size=16384', source,
                        '-o', path], check=True, timeout=60)
        data = path.read_bytes()
    if data[:6] != b'\x7fELF\x02\x01' or int.from_bytes(data[18:20], 'little') != 183:
        raise ValueError('Expected an ARM64 ELF executable')
    record = {'source_sha256': sha256(source.read_bytes()).hexdigest(), 'sha256': sha256(data).hexdigest()}
    for target, content in ((binary, data), (binary.with_suffix('.json'), (json.dumps(record, indent=2) + '\n').encode())):
        if target.is_file() and target.read_bytes() == content:
            continue
        with target.open('xb') as stream:
            stream.write(content)
    print(binary, record['sha256'])


if __name__ == '__main__':
    main()
