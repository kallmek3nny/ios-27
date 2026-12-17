#!/usr/bin/env python3
"""Build darlingserver's duct-tape layer on the host and run its in-process tests.

The in-process tests (darlingserver tests/host/*_test.c that include
dtape_test_harness.h) boot XNU's IPC layer inside a test program, with stub
hooks, and call the server's routines the way guest requests reach them. They
need a pinned Darling checkout with the maintained patch set applied (see
../README.md); the build uses ../dserver-host and needs only the darlingserver,
bootstrap_cmds, xnu, libpthread and architecture submodules.

--arm64 also cross-builds for AArch64 Linux and runs the tests under qemu-user
(CPU emulation: useful for architecture-specific code, not device evidence).
--asan builds the host variant with AddressSanitizer and UBSan."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
HOST = HERE.parent / 'dserver-host'
# Tests in the pinned server checkout, oldest patch first.
ALL_TESTS = ['voucher_attr', 'host_task_policy', 'thread_vm_ipc', 'android_host_page_size']

parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
parser.add_argument('--darling', type=Path, required=True, help='patched, pinned Darling checkout')
parser.add_argument('--source', type=Path, help='darlingserver tree (default: the checkout\'s submodule)')
parser.add_argument('--build', type=Path, help='build root (default: temporary)')
parser.add_argument('--arm64', action='store_true', help='also run an AArch64 build under qemu-user')
parser.add_argument('--asan', action='store_true', help='build the host variant with ASan and UBSan')
parser.add_argument('--probe', action='store_true', help='also run the surface probe (reports server-aborting routines)')
args = parser.parse_args()

darling = args.darling.resolve(strict=True)
source = (args.source or darling / 'src/external/darlingserver').resolve(strict=True)
clang, clangxx = shutil.which('clang'), shutil.which('clang++')
if not clang or not clangxx:
    raise SystemExit('clang and clang++ are required (duct-tape uses blocks)')
generator = ['-G', 'Ninja'] if shutil.which('ninja') else []
jobs = str(os.cpu_count() or 2)
TESTS = [name for name in ALL_TESTS if (source / f'tests/host/{name}_test.c').is_file()]
if (source / 'tests/host/dtape_test_harness.h').is_file():
    # The host project supplies these probes for server trees with the matching APIs.
    definitions = source / 'duct-tape/xnu/osfmk/mach/mach_exc.defs'
    if definitions.is_file() and 'mach_exception_raise_identity_protected(' in definitions.read_text():
        TESTS.append('protected_identity')
    api = source / 'duct-tape/include/darlingserver/duct-tape.h'
    if api.is_file() and 'dtape_spawn_ports_copy(' in api.read_text():
        TESTS.append('spawn_ports')
if not TESTS:
    raise SystemExit('no in-process tests in ' + str(source))


def run_variant(build, extra, label):
    subprocess.run(['cmake', '-S', str(HOST), '-B', str(build), *generator, '-DCMAKE_BUILD_TYPE=Debug',
                    '-DDARLING_ROOT=' + str(darling), '-DDSERVER_SOURCE=' + str(source),
                    '-DDSERVER_DUCT_TAPE_ONLY=ON', *extra], check=True, timeout=600)
    targets = [f'dtape_{name}_test' for name in TESTS]
    if args.probe:
        targets.append('dtape_surface_probe')
    subprocess.run(['cmake', '--build', str(build), '--parallel', jobs, '--target', *targets],
                   check=True, timeout=3600)
    environment = dict(os.environ, ASAN_OPTIONS='detect_leaks=0')
    if args.asan and label.startswith('host'):
        # duct-tape otherwise recovers from UBSan errors and CTest reports a pass.
        environment['UBSAN_OPTIONS'] = (environment.get('UBSAN_OPTIONS', '') + ':halt_on_error=1').lstrip(':')
    subprocess.run(['ctest', '--test-dir', str(build), '--output-on-failure', '--timeout', '600',
                    '-R', 'darlingserver_(' + '|'.join(TESTS) + ')$'], check=True, timeout=3600, env=environment)
    if args.probe:
        emulator = []
        if label == 'aarch64':
            cache = dict(line.split('=', 1) for line in (build / 'CMakeCache.txt').read_text().splitlines()
                         if line.startswith(('DSERVER_QEMU_AARCH64:FILEPATH=', 'DSERVER_CROSS_SYSROOT:PATH=')))
            emulator = [cache['DSERVER_QEMU_AARCH64:FILEPATH'], '-L', cache['DSERVER_CROSS_SYSROOT:PATH']]
        subprocess.run([*emulator, str(build / 'probe/dtape_surface_probe')], check=True, timeout=3600)
    print(f'in-process tests passed ({label})')


with tempfile.TemporaryDirectory(prefix='ios27-dserver-') as temporary:
    root = args.build.resolve() if args.build else Path(temporary)
    host_extra = ['-DCMAKE_C_COMPILER=' + clang, '-DCMAKE_CXX_COMPILER=' + clangxx]
    sanitize = 'ON' if args.asan else 'OFF'
    host_extra += ['-DDSERVER_ASAN=' + sanitize, '-DDSERVER_UBSAN=' + sanitize]
    run_variant(root / 'host', host_extra, 'host' + (' ASan/UBSan' if args.asan else ''))
    if args.arm64:
        run_variant(root / 'aarch64', ['-DCMAKE_TOOLCHAIN_FILE=' + str(HOST / 'aarch64-linux-gnu-clang.cmake')], 'aarch64')
