#!/usr/bin/env python3
"""Run Darling's guarded file adapters on Linux temporary files under ASan/UBSan."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from hashlib import sha256
import json
from pathlib import Path
import re
import subprocess
import tempfile
from urllib.request import urlopen

HERE = Path(__file__).resolve().parent
EMULATION = Path('darling/src/libsystem_kernel/emulation')
IMPL = 'src/xnu_syscall/bsd/impl/'
FILES = ['include/common/guarded/table.h', 'include/common/guarded/guard_args.h',
         'src/common/guarded/table.c', *(IMPL + 'guarded/' + name + '.c' for name in
         ('change_fdguard_np', 'guarded_close_np', 'guarded_kqueue_np', 'guarded_open_np', 'guarded_write_np')),
         *(IMPL + 'unistd/' + name + '.c' for name in ('close', 'dup', 'dup2', 'write', 'pwrite', 'writev', 'pwritev'))]


def fetch_pinned(root):
    inputs = json.loads((HERE / 'kevent-workqueue-inputs.json').read_text())
    manifest = json.loads((HERE.parent / 'source-patches.json').read_text())
    if inputs['darling_revision'] != manifest['base_revision']:
        raise ValueError('Pinned XNU revision does not match the Darling base')
    xnu = inputs['source']
    paths = [str(EMULATION / file) for file in FILES]

    def fetch(path):
        if path.endswith('/guarded_write_np.c'):
            return  # Added by the local patches.
        url = 'https://raw.githubusercontent.com/' + '/'.join((xnu['repository'], xnu['revision'], path))
        target = root / path
        target.parent.mkdir(parents=True, exist_ok=True)
        with urlopen(url, timeout=30) as response:
            target.write_bytes(response.read(1024 * 1024))

    with ThreadPoolExecutor(max_workers=4) as pool:
        list(pool.map(fetch, paths))
    for entry in manifest['patches']:
        if entry['directory'] != 'src/external/xnu':
            continue
        patch = HERE.parent / entry['path']
        if set(paths).intersection(re.findall(r'^\+\+\+ b/(.+)$', patch.read_text(), re.MULTILINE)):
            subprocess.run(['git', '-C', root, 'apply', *['--include=' + p for p in paths], patch],
                           check=True, timeout=15)
    for path in paths:
        if sha256((root / path).read_bytes()).hexdigest() != manifest['files']['src/external/xnu/' + path]:
            raise ValueError('Patched file hash mismatch: ' + path)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument('--source', type=Path, help='Patched XNU checkout')
    source.add_argument('--fetch-pinned', action='store_true')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='ios27-guarded-io-') as temp:
        work = Path(temp)
        root = args.source or work / 'xnu'
        if args.fetch_pinned:
            fetch_pinned(root)
        # Replace Darwin headers with the Linux harness, retaining the actual
        # guard table, syscall implementations and descriptor cleanup paths.
        with (work / 'adapter.inc').open('w') as out:
            for file in FILES:
                text = (root / EMULATION / file).read_text()
                out.write(f'#line 1 "{file}"\n' + re.sub(r'^#include[^\n]*', '', text, flags=re.MULTILINE) + '\n')
        binary = work / 'test'
        subprocess.run(['clang', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
                        '-Wno-unused-parameter', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                        '-pthread', '-I', work, HERE / 'guarded-io.c', '-o', binary], check=True, timeout=60)
        subprocess.run([binary], cwd=work, check=True, timeout=30)


if __name__ == '__main__':
    main()
