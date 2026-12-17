"""Build original API probes for Apple's native simulator loader and libSystem."""
from collections import defaultdict
from contextlib import ExitStack
from hashlib import sha256
from pathlib import Path
import argparse
import importlib.util
import json
import re
import shutil
import subprocess
import sys
import tempfile

project = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser()
parser.add_argument('name')
parser.add_argument('--source', type=Path)
parser.add_argument('--darling-build', type=Path, required=True)
parser.add_argument('--runtime-root', type=Path, help='simulator RuntimeRoot for iOS API probes')
parser.add_argument('--host-prefix', type=Path, help='build a Darling startup helper against this staged prefix')
parser.add_argument('--library', action='store_true', help='build a loadable simulator adapter instead of a test executable')
parser.add_argument('--output', type=Path, default=project / 'out/native-runtime-2026-11-15')
args = parser.parse_args()
if not re.fullmatch(r'[a-z0-9-]+', args.name):
    parser.error('invalid probe name')
root = args.output.resolve()
root.mkdir(parents=True, exist_ok=True)
if bool(args.runtime_root) == bool(args.host_prefix):
    parser.error('specify either --runtime-root for iOS or --host-prefix for a Darling startup helper')
if args.library and args.host_prefix:
    parser.error('--library requires --runtime-root')
name = args.name if args.host_prefix else args.name + ('.dylib' if args.library else '-simulator')
build = args.darling_build.resolve(strict=True)
config = json.loads((build / 'compiler.json').read_text())
sdk = Path('Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk')
runtime = args.runtime_root.resolve(strict=True) if args.runtime_root else None


def module(name, filename):
    spec = importlib.util.spec_from_file_location(name, filename)
    value = importlib.util.module_from_spec(spec)
    sys.modules[name] = value
    spec.loader.exec_module(value)
    return value


shims = module('shims', project / 'tools/darling-simulator-shims.py')
audit = module('audit', project / 'tools/apple-cache-audit.py')
source = args.source or project / 'integration/darling/tests' / (args.name + '.c')
if not args.source and not source.is_file():
    source = source.with_suffix('.m')
source = source.resolve(strict=True)
binary = root / name
for suffix in ('', '-build.json', '-compile.log', '-link.log'):
    if (root / (name + suffix)).exists():
        parser.error(f'{name + suffix} exists, use a fresh --output for a new build')
if args.host_prefix:
    linker = build / 'src/external/cctools-port/cctools/ld64/src'
    sysroot = args.host_prefix.resolve(strict=True) / 'libexec/darling'
    shims.run([build / 'target-cc', '-target', 'arm64-apple-macos11', '-isysroot', Path(config['source']) / sdk,
               '-isystem', build / sdk / 'usr/include', '-B', linker, '-Wl,-syslibroot,' + str(sysroot),
               '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-Wpedantic', '-Wno-nullability-completeness',
               '-Wno-availability', '-Wno-gnu-include-next', source, '-o', binary], root / (name + '-compile.log'))
    subprocess.run([build / 'host-tools-build/buildtools/adhoc-sign', binary], check=True, timeout=30)
    data = binary.read_bytes()
    if int.from_bytes(data[4:8], 'little') != 0x100000c or audit.Image(data).kind != 2:
        raise ValueError('Expected an ARM64 Mach-O executable')
    record = {'name': name, 'binary': str(binary), 'sha256': sha256(data).hexdigest(),
              'source_sha256': sha256(source.read_bytes()).hexdigest(), 'architecture': 'ARM64 Mach-O',
              'executed_on_pc': False}
    (root / (name + '-build.json')).write_text(json.dumps(record, indent=2) + '\n')
    print(json.dumps(record, indent=2))
    sys.exit(0)
with tempfile.TemporaryDirectory(prefix='ios27-simulator-test-') as temporary, ExitStack() as stack:
    work = Path(temporary)
    obj = work / 'test.o'
    shims.run([build / 'target-cc', '-target', 'arm64-apple-ios17.0-simulator', '-isysroot',
               Path(config['source']) / sdk, '-isystem', build / sdk / 'usr/include',
               '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-nullability-completeness',
               '-Wno-availability', '-Wno-incompatible-sysroot', '-c', source, '-o', obj],
              root / (name + '-compile.log'))
    cache = audit.Cache(stack, runtime / 'System/Library/Caches/com.apple.dyld/dyld_sim_shared_cache_arm64')
    resolver = audit.Resolver(cache, None, {}, lambda p: audit.standalone(stack, runtime, p))
    groups = defaultdict(list)
    for symbol in shims.imports(obj):
        for provider in [*shims.PROVIDERS, '/System/Library/Frameworks/SystemConfiguration.framework/SystemConfiguration',
                         '/System/Library/Frameworks/CoreAudio.framework/CoreAudio']:
            if resolver.resolve(provider, symbol):
                groups[provider].append(symbol)
                break
        else:
            raise ValueError('unresolved simulator test import: ' + symbol)
    stubs = []
    for index, (provider, symbols) in enumerate(groups.items()):
        stub = work / (str(index) + '.tbd')
        stub.write_text('--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-ios-simulator ]\n'
                        'install-name: ' + json.dumps(provider) + '\nexports:\n'
                        '  - targets: [ arm64-ios-simulator ]\n    symbols: [ ' +
                        ', '.join(map(json.dumps, symbols)) + ' ]\n...\n')
        stubs.append(stub)
    kind = ['-dylib', '-install_name', '@rpath/' + name] if args.library else []
    shims.run([shutil.which('ld.lld'), '-flavor', 'darwin', *kind, '-arch', 'arm64', '-platform_version',
               'ios-simulator', '17.0', '27.0', '-o', binary, obj, *stubs], root / (name + '-link.log'))
    subprocess.run([str(build / 'host-tools-build/buildtools/adhoc-sign'), str(binary)], check=True, timeout=30)
    image = audit.Image(binary.read_bytes())
    if image.platform != 7 or image.kind != (6 if args.library else 2) or {d.path for d in image.dependencies} != set(groups):
        raise ValueError('Unexpected simulator binary platform, type or dependency')
record = {'name': name, 'binary': str(binary), 'sha256': sha256(binary.read_bytes()).hexdigest(),
          'source_sha256': sha256(source.read_bytes()).hexdigest(), 'platform': 7,
          'architecture': 'ARM64 iOS Simulator Mach-O', 'executed_on_pc': False,
          'verified_imports': dict(groups)}
(root / (name + '-build.json')).write_text(json.dumps(record, indent=2) + '\n')
print(json.dumps(record, indent=2))
