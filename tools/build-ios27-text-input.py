"""Cross-build the UIKit input bridge in the staged Darling environment."""

from collections import defaultdict
from contextlib import ExitStack
from hashlib import sha256
import argparse
import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]


def module(name, filename):
    spec = importlib.util.spec_from_file_location(name, ROOT / 'tools' / filename)
    result = importlib.util.module_from_spec(spec)
    sys.modules[name] = result
    spec.loader.exec_module(result)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--darling-build', type=Path, required=True)
    parser.add_argument('--runtime-root', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    build = args.darling_build.resolve(strict=True)
    runtime = args.runtime_root.resolve(strict=True)
    args.output.mkdir(parents=True, exist_ok=True)
    config = json.loads((build / 'compiler.json').read_text())
    sdk = Path('Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk')
    audit = module('audit', 'apple-cache-audit.py')
    shims = module('shims', 'darling-simulator-shims.py')
    source = ROOT / 'integration/darling/tests/guest-text-input.m'
    name = 'ios27-text-input.dylib'
    with tempfile.TemporaryDirectory() as scratch, ExitStack() as stack:
        obj = Path(scratch) / 'text-input.o'
        subprocess.run([build / 'target-cc', '-target', 'arm64-apple-ios17.0-simulator', '-isysroot',
                        Path(config['source']) / sdk, '-isystem', build / sdk / 'usr/include',
                        '-Wno-incompatible-sysroot', '-Wno-nullability-completeness', '-fblocks',
                        '-fobjc-arc', '-Wall', '-Wextra', '-Werror', '-O2', '-c', source, '-o', obj], check=True)
        cache = audit.Cache(stack, runtime / 'System/Library/Caches/com.apple.dyld/dyld_sim_shared_cache_arm64')
        resolver = audit.Resolver(cache, None, {}, lambda p: audit.standalone(stack, runtime, p))
        imports = defaultdict(list)
        for symbol in shims.imports(obj):
            for provider in shims.PROVIDERS:
                if resolver.resolve(provider, symbol):
                    imports[provider].append(symbol)
                    break
            else:
                raise ValueError('Unresolved simulator import ' + symbol)
        stubs = []
        for index, (provider, symbols) in enumerate(imports.items()):
            stub = Path(scratch) / f'{index}.tbd'
            stub.write_text('--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-ios-simulator ]\n'
                            f'install-name: {json.dumps(provider)}\nexports:\n'
                            '  - targets: [ arm64-ios-simulator ]\n'
                            f'    symbols: [ {", ".join(map(json.dumps, symbols))} ]\n...\n')
            stubs.append(stub)
        binary = Path(scratch) / name
        subprocess.run(['ld.lld', '-flavor', 'darwin', '-dylib', '-install_name', '@rpath/' + name,
                        '-arch', 'arm64', '-platform_version', 'ios-simulator', '17.0', '27.0',
                        '-o', binary, obj, *stubs], check=True)
        subprocess.run([build / 'host-tools-build/buildtools/adhoc-sign', binary], check=True)
        data = binary.read_bytes()
        image = audit.Image(data)
        if (image.platform, image.kind) != (7, 6) or {d.path for d in image.dependencies} != set(imports):
            raise ValueError('Unexpected simulator library metadata')
    digest = sha256(data).hexdigest()
    for filename, content in [(name, data), (name + '.sha256', (digest + '\n').encode())]:
        path = args.output / filename
        if path.exists() and path.read_bytes() == content:
            continue
        with path.open('xb') as dest:
            dest.write(content)
    print(name, digest)


if __name__ == '__main__':
    main()
