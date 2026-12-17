"""Cross-build the pinned x86Sim CoreAudio adapter for the iOS 27 ARM64 simulator."""
import argparse
from contextlib import ExitStack
from hashlib import sha256
import json
from pathlib import Path
import runpy
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE_HASH = '18ff11484d237bb696f781efae9663556c3e7ec0c7e47938bd516b10ee525bb1'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--x86sim', type=Path, required=True, help='checkout matching integration/darling/shims/sources.json')
    parser.add_argument('--darling-build', type=Path, required=True)
    parser.add_argument('--runtime-root', type=Path, required=True)
    parser.add_argument('--output', type=Path, default=ROOT / 'out/native-runtime-2026-11-15')
    args = parser.parse_args()
    pins = json.loads((ROOT / 'integration/darling/shims/sources.json').read_bytes())
    source = args.x86sim / 'host/simaudio/simaudio.c'
    license_text = (args.x86sim / 'LICENSE').read_bytes()
    if sha256(source.read_bytes()).hexdigest() != SOURCE_HASH or sha256(license_text).hexdigest() != pins['files']['LICENSE']:
        raise ValueError('Audio source or license differs from x86Sim ' + pins['revision'])
    tools = ROOT / 'tools'
    build = args.darling_build.resolve(strict=True)
    runtime = args.runtime_root.resolve(strict=True)
    config = json.loads((build / 'compiler.json').read_bytes())
    sdk = Path('Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk')
    audit = runpy.run_path(str(tools / 'apple-cache-audit.py'))
    shims = runpy.run_path(str(tools / 'darling-simulator-shims.py'))
    name = 'ios27-audio.dylib'
    with tempfile.TemporaryDirectory(prefix='ios27-audio-') as temp, ExitStack() as stack:
        work = Path(temp)
        obj = work / 'audio.o'
        subprocess.run([build / 'target-cc', '-target', 'arm64-apple-ios17.0-simulator', '-isysroot',
                        Path(config['source']) / sdk, '-isystem', build / sdk / 'usr/include',
                        '-Wno-incompatible-sysroot', '-Wno-nullability-completeness', '-Wno-availability',
                        '-fblocks', '-O2', '-c', source, '-o', obj], check=True, timeout=60)
        cache = audit['Cache'](stack, runtime / 'System/Library/Caches/com.apple.dyld/dyld_sim_shared_cache_arm64')
        resolver = audit['Resolver'](cache, None, {}, lambda path: audit['standalone'](stack, runtime, path))
        providers = ['/usr/lib/libSystem.B.dylib', '/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation']
        coreaudio = '/System/Library/Frameworks/CoreAudio.framework/CoreAudio'
        groups = {name: [] for name in providers}
        symbols = shims['imports'](obj)
        for symbol in symbols:
            # Keep the shim's CoreAudio references weak, so a process that never
            # uses audio doesn't have to load CoreAudio during initialization.
            if symbol.startswith('_Audio') and resolver.resolve(coreaudio, symbol):
                continue
            for path in providers:
                if resolver.resolve(path, symbol):
                    groups[path].append(symbol)
                    break
            else:
                raise ValueError('Unresolved simulator audio symbol ' + symbol)
        stubs = []
        for number, (provider, names) in enumerate(groups.items()):
            stub = work / f'{number}.tbd'
            stub.write_text('--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-ios-simulator ]\n'
                            f'install-name: {json.dumps(provider)}\nexports:\n'
                            '  - targets: [ arm64-ios-simulator ]\n'
                            f'    symbols: {json.dumps(names)}\n...\n')
            stubs.append(stub)
        binary = work / name
        subprocess.run(['ld.lld', '-flavor', 'darwin', '-dylib', '-install_name', '@rpath/' + name,
                        '-arch', 'arm64', '-platform_version', 'ios-simulator', '17.0', '27.0',
                        '-flat_namespace', '-undefined', 'dynamic_lookup', '-o', binary, obj, *stubs],
                       check=True, timeout=60)
        subprocess.run([build / 'host-tools-build/buildtools/adhoc-sign', binary], check=True, timeout=30)
        data = binary.read_bytes()
        image = audit['Image'](data)
        if (image.platform, image.kind) != (7, 6) or {d.path for d in image.dependencies} != set(providers):
            raise ValueError('Unexpected audio adapter platform, type or dependencies')
        if not any(s.name == b'__interpose' and s.size == 23 * 16 for s in image.sections):
            raise ValueError('Missing CoreAudio interpositions')
    args.output.mkdir(parents=True, exist_ok=True)
    record = {'upstream_revision': pins['revision'], 'source_sha256': SOURCE_HASH,
              'sha256': sha256(data).hexdigest(), 'imports_verified': len(symbols), 'platform': 7}
    for filename, content in [(name, data), (name + '.json', (json.dumps(record, indent=2) + '\n').encode()),
                              ('LICENSE.simaudio', license_text)]:
        path = args.output / filename
        if path.exists() and path.read_bytes() == content:
            continue
        with path.open('xb') as stream:
            stream.write(content)
    print(name, record)


if __name__ == '__main__':
    main()
