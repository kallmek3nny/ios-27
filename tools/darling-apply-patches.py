#!/usr/bin/env python3
"""Apply the maintained Darling patch set (integration/darling/source-patches.json)
to a pinned Darling checkout, in order, and verify the resulting source hashes.

Idempotent and incremental: patches are applied strictly in order, so a
checkout holds some prefix of the list. The first patch that applies marks where
that prefix ends (its predecessor must still reverse-apply), and only the rest
is applied, so a checkout with patches 0001-0032 gets only the newer ones. A
fully patched checkout is left alone. With --verify-only nothing is applied;
the hashes are only checked.

    python3 tools/darling-apply-patches.py --darling /path/to/pinned/darling
"""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parent.parent
MANIFEST = ROOT / "integration/darling/source-patches.json"


def git(directory, *arguments, check=True):
    return subprocess.run(["git", "-C", str(directory), *arguments], capture_output=True, text=True,
                          check=check, timeout=120)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--darling", type=Path, required=True, help="pinned Darling checkout")
    parser.add_argument("--verify-only", action="store_true", help="only check the source hashes")
    args = parser.parse_args()

    darling = args.darling.resolve(strict=True)
    manifest = json.loads(MANIFEST.read_text())
    revision = git(darling, "rev-parse", "HEAD").stdout.strip()
    if revision != manifest["base_revision"]:
        sys.exit(f"Darling checkout is at {revision}, the patch set is for {manifest['base_revision']}")

    def mismatched_files():
        bad = []
        for relative, digest in manifest["files"].items():
            path = darling / relative
            if not path.is_file() or sha256(path.read_bytes()).hexdigest() != digest:
                bad.append(relative)
        return bad

    def applies(entry, *extra):
        return git(darling / entry["directory"], "apply", "--check", *extra,
                   str(MANIFEST.parent / entry["path"]), check=False)

    patches = manifest["patches"]
    if not args.verify_only and mismatched_files():
        for entry in patches:
            if entry["directory"] != "." and not (darling / entry["directory"] / ".git").exists():
                sys.exit(f"{Path(entry['path']).name}: {entry['directory']} is not checked out")
        first = next((index for index, entry in enumerate(patches) if applies(entry).returncode == 0), None)
        if first is None:
            sys.exit("no patch in the list applies, and the sources do not match source-patches.json")
        if first > 0 and applies(patches[first - 1], "--reverse").returncode != 0:
            sys.exit(f"{Path(patches[first]['path']).name} applies, but {Path(patches[first - 1]['path']).name} "
                     "is not the last applied patch: the checkout is not a clean prefix of the patch list")
        print(f"already applied  {first} patches")
        for entry in patches[first:]:
            name = Path(entry["path"]).name
            result = applies(entry)
            if result.returncode != 0:
                sys.exit(f"{name} does not apply in {entry['directory']}:\n{result.stderr}")
            git(darling / entry["directory"], "apply", str(MANIFEST.parent / entry["path"]))
            print(f"applied          {name}")

    mismatched = mismatched_files()
    if mismatched:
        sys.exit("source hashes differ from source-patches.json:\n  " + "\n  ".join(mismatched))
    print(f"all {len(manifest['files'])} patched source files match source-patches.json")


if __name__ == "__main__":
    main()
