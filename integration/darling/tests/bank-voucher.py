#!/usr/bin/env python3
"""Run the BANK voucher attribute manager contracts (patch 0033).

Always runs the value-policy test (tests/host/bank_policy_test.c) under
ASan/UBSan. With --darling, also builds darlingserver's duct-tape layer on the
host and runs the in-process test (tests/host/voucher_attr_test.c), which
drives the manager through XNU's own voucher code."""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
PATCH_DIRECTORY = 'src/external/darlingserver'
POLICY_FILES = ('duct-tape/src/bank_policy.h', 'tests/host/bank_policy_test.c')

parser = argparse.ArgumentParser(description=__doc__)
sources = parser.add_mutually_exclusive_group(required=True)
sources.add_argument('--source', type=Path, help='patched darlingserver root')
sources.add_argument('--fetch-pinned', action='store_true',
                     help='take the policy files from the maintained patch set')
parser.add_argument('--darling', type=Path,
                    help='pinned Darling checkout with the patch set applied; builds the in-process test')
parser.add_argument('--build', type=Path, help='build directory for --darling (default: temporary)')
parser.add_argument('--full-server', action='store_true',
                    help='with --darling, also build and link darlingserver itself (needs OpenSSL 3 and libxml2)')
args = parser.parse_args()


def compilers():
    """C compilers to use, each with the sanitizers it can link."""
    found = []
    for name in ('clang', 'cc', 'gcc'):
        path = shutil.which(name)
        if path and path not in (entry[0] for entry in found):
            found.append((path, None))
    return found


def sanitizer_flags(compiler, work):
    probe = work / 'probe.c'
    probe.write_text('int main(void) { return 0; }\n')
    flags = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    result = subprocess.run([compiler, *flags, str(probe), '-o', str(work / 'probe')],
                            capture_output=True, timeout=60)
    return flags if result.returncode == 0 else []


with tempfile.TemporaryDirectory(prefix='ios27-bank-voucher-') as temporary:
    work = Path(temporary)
    manifest = json.loads((HERE.parent / 'source-patches.json').read_text())
    if args.fetch_pinned:
        source = work / 'source'
        source.mkdir()
        for entry in manifest['patches']:
            if entry['directory'] != PATCH_DIRECTORY:
                continue
            patch = HERE.parent / entry['path']
            touched = set(re.findall(r'^\+\+\+ b/(.+)$', patch.read_text(), re.MULTILINE))
            for relative in POLICY_FILES:
                if relative in touched:
                    subprocess.run(['git', '-C', str(source), 'apply', '--include=' + relative, str(patch)],
                                   check=True, timeout=30)
    else:
        source = args.source.resolve(strict=True)
    for relative in POLICY_FILES:
        expected = manifest['files'][PATCH_DIRECTORY + '/' + relative]
        if sha256((source / relative).read_bytes()).hexdigest() != expected:
            raise ValueError(f'{relative} does not match source-patches.json')

    ran = 0
    for compiler, _ in compilers():
        flags = sanitizer_flags(compiler, work)
        binary = work / ('policy-' + Path(compiler).name)
        subprocess.run([compiler, '-std=c11', '-g', '-Wall', '-Wextra', '-Wpedantic', '-Werror', *flags,
                        '-I' + str(source / 'duct-tape/src'), str(source / 'tests/host/bank_policy_test.c'),
                        '-o', str(binary)], check=True, timeout=120)
        subprocess.run([str(binary)], check=True, timeout=120)
        print(f'policy test passed with {Path(compiler).name}' + (' (ASan/UBSan)' if flags else ''))
        ran += 1
    if not ran:
        raise ValueError('no C compiler found')

    if args.darling:
        darling = args.darling.resolve(strict=True)
        build = args.build.resolve() if args.build else work / 'build'
        clang = shutil.which('clang')
        clangxx = shutil.which('clang++')
        if not clang or not clangxx:
            raise ValueError('the in-process test needs clang and clang++ (duct-tape uses blocks)')
        generator = ['-G', 'Ninja'] if shutil.which('ninja') else []
        subprocess.run(['cmake', '-S', str(HERE.parent / 'dserver-host'), '-B', str(build), *generator,
                        '-DCMAKE_C_COMPILER=' + clang, '-DCMAKE_CXX_COMPILER=' + clangxx,
                        '-DCMAKE_BUILD_TYPE=Debug', '-DDARLING_ROOT=' + str(darling),
                        '-DDSERVER_DUCT_TAPE_ONLY=' + ('OFF' if args.full_server else 'ON')],
                       check=True, timeout=600)
        targets = ['dtape_voucher_attr_test'] + (['darlingserver'] if args.full_server else [])
        subprocess.run(['cmake', '--build', str(build), '--parallel', str(os.cpu_count() or 2),
                        '--target', *targets], check=True, timeout=3600)
        subprocess.run([str(build / 'darlingserver/duct-tape/dtape_voucher_attr_test')], check=True, timeout=120)
        print('in-process voucher test passed')
