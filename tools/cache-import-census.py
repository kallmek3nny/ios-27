#!/usr/bin/env python3
"""Phase 27l: compare the C import census with the Python resolver on real inputs.

Runs `ios27 cache-info <cache> --census <image>` and, independently,
tools/apple-cache-audit.py's chained-import decoder and Resolver, then checks
that both leave exactly the same positive-ordinal imports unresolved. Images
and the cache are read-only; nothing is bound, mapped executable or run.

  tools/cache-import-census.py --ios27 build/ios27 \\
      --cache <inputs>/dyld-cache/dyld_sim_shared_cache_arm64 \\
      <inputs>/binaries/SpringBoard.framework/SpringBoard ...

Exit status: 0 agreement, 1 disagreement or error, 77 when --inputs-env names
an unset variable (so CTest can skip on machines without Apple inputs).
"""
import argparse
from contextlib import ExitStack
import importlib.util
import json
import os
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]


def load_audit():
    spec = importlib.util.spec_from_file_location("apple_cache_audit", ROOT / "tools/apple-cache-audit.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def c_census(ios27, cache, image, timeout, override_names=None):
    argv = [ios27, "cache-info", str(cache), "--images", "0", "--census", str(image),
            "--census-rows", "1000000"]
    if override_names:
        argv += ["--override-names", str(override_names)]
    out = subprocess.run(argv, check=True, capture_output=True, text=True, timeout=timeout).stdout
    rows = {int(m.group(1)): (int(m.group(2)), m.group(3), m.group(4)) for m in re.finditer(
        r"^census-import: index=(\d+) ordinal=(-?\d+) weak=\d status=(\S+) .*?name=(\S+)$", out, re.M)}
    summary = re.search(r"^census: (.+)$", out, re.M)
    if not summary:
        raise RuntimeError(f"no census summary for {image}")
    probe = re.search(r"^override-probe: entries=(\d+) covered_imports=(\d+) unused_entries=(\d+) "
                      r"remaining_placeholders=(\d+)", out, re.M)
    fields = {k: int(v) for k, v in (f.split("=", 1) for f in summary.group(1).split())}
    if probe:
        fields["probe"] = dict(zip(("entries", "covered_imports", "unused_entries",
                                    "remaining_placeholders"), map(int, probe.groups())))
    return rows, fields


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ios27", required=True)
    ap.add_argument("--cache")
    ap.add_argument("--inputs-env", help="variable naming an ios27-runtime-inputs directory")
    ap.add_argument("--timeout", type=int, default=600)
    ap.add_argument("images", nargs="*")
    args = ap.parse_args()
    cache, images = args.cache, [Path(p) for p in args.images]
    if args.inputs_env:
        root = os.environ.get(args.inputs_env)
        if not root:
            print(f"cache-import-census: {args.inputs_env} is not set; no real-input claim", flush=True)
            return 77
        root = Path(root)
        cache = cache or root / "dyld-cache/dyld_sim_shared_cache_arm64"
        images = images or [root / "binaries/SpringBoard.framework/SpringBoard",
                            root / "binaries/SpringBoard.app/SpringBoard"]
    if not cache or not images:
        ap.error("--cache and at least one image (or --inputs-env) are required")
    audit = load_audit()
    report, ok = [], True
    with ExitStack() as stack:
        cached = audit.Cache(stack, Path(cache))
        for image_path in images:
            image = audit.Image(audit.mapped_file(stack, image_path))
            resolver = audit.Resolver(cached, image, {})
            imports = image.chained_imports()
            py_unresolved = {i for i, (ordinal, _, name, _) in enumerate(imports)
                             if ordinal > 0 and resolver.resolve(image.dependencies[ordinal - 1].path,
                                                                name) is None}
            rows, summary = c_census(args.ios27, cache, image_path, args.timeout)
            c_unresolved = {i for i, (ordinal, _, _) in rows.items() if ordinal > 0 and
                            rows[i][1] in ("missing", "weak-missing")}
            agree = (summary["imports"] == len(imports) and c_unresolved == py_unresolved and
                     all(rows[i][0] == imports[i][0] for i in rows))
            ok &= agree
            # Phase 27n: how much of the placeholder load the existing
            # platform-memory bridge's twelve routines would cover (probe only).
            _, probed = c_census(args.ios27, cache, image_path, args.timeout,
                                 ROOT / "data/platform-memory-overrides.txt")
            report.append({
                "platform_memory_probe": probed.get("probe"),
                "image": image_path.name, "imports": len(imports), "agree": agree,
                "c": summary, "python_unresolved_positive_ordinal": len(py_unresolved),
                "only_c": sorted(c_unresolved - py_unresolved)[:8],
                "only_python": sorted(py_unresolved - c_unresolved)[:8],
                "host_placeholder_examples": sorted({rows[i][2] for i in rows
                                                     if rows[i][1] == "host-placeholder"})[:8],
            })
    print(json.dumps({"scope": "read-only import census; no binding or execution claim",
                      "results": report}, indent=2))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
