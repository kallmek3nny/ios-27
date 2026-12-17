#!/usr/bin/env python3
"""Phase 27b: three-way agreement on one synthetic dyld cache fixture.

1. tests/test_dyld_cache.c --emit builds the cache (C fixture builder),
2. tools/apple-cache-audit.py's independent Python Cache reader parses it,
3. `ios27 cache-info --validate-slide` (the new C reader) parses it.

The readers agree on parts, mappings, protections, slide versions, images
and v4 patch-table counts. No Apple bytes are involved.
"""
import argparse
from contextlib import ExitStack
import importlib.util
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


def run(runner, argv):
    return subprocess.run(runner + argv, check=True, capture_output=True,
                          text=True, timeout=60).stdout


def load_tool(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runner", default="", help="semicolon-separated emulator prefix")
    ap.add_argument("--fixture-tool", required=True)
    ap.add_argument("--ios27", required=True)
    ap.add_argument("--audit", required=True)
    args = ap.parse_args()
    runner = [x for x in args.runner.split(";") if x]

    audit = load_tool("apple_cache_audit", args.audit)
    patch_tool = load_tool("cache_platform_overrides",
                           Path(__file__).resolve().parents[1] / "tools/cache-platform-overrides.py")

    with tempfile.TemporaryDirectory(prefix="ios27-cache-") as tmp:
        run(runner, [args.fixture_tool, "--emit", tmp])
        main_path = Path(tmp) / "dyld_shared_cache_arm64"
        provider = "/usr/lib/libfixture.dylib"
        embedded = "/usr/lib/system/libsub.dylib"

        with ExitStack() as stack:
            cache = audit.Cache(stack, main_path)
            py_mappings = sorted((m.address, m.size, m.part, m.offset, m.protection)
                                 for m in cache.mappings)
            py_images = sorted(cache.paths.items())
            py_parts = cache.parts
            py_slides = dict(cache.slide_versions)
            embedded_address = cache.paths[embedded]
            embedded_image = cache.image(embedded_address)
            mapping = next(item for item in cache.mappings
                           if item.address <= embedded_address < item.address + item.size)
            raw, offset = mapping.locate(embedded_address, audit.MACH_HEADER.size)
            header = audit.MACH_HEADER.unpack_from(raw, offset)
            py_embedded = dict(index=cache.image_addresses.index(embedded_address),
                               address=embedded_address, part=mapping.part, fileoff=offset,
                               header_bytes=audit.MACH_HEADER.size + header[5],
                               commands=header[4], filetype=embedded_image.kind,
                               subtype=header[2], platform=embedded_image.platform,
                               segments=len(embedded_image.segments))
            py_deps = []
            deps_cached = 0
            for ordinal, dep in enumerate(embedded_image.dependencies, 1):
                if dep.path in cache.paths:
                    index = cache.image_addresses.index(cache.paths[dep.path])
                    match = f"present index={index}"
                    deps_cached += 1
                else:
                    match = "unmatched"
                py_deps.append(f"image-dep: ordinal={ordinal} kind={dep.kind} cache={match} path={dep.path}")
            patch = patch_tool.PatchTable(cache)
            py_patch = {name: count for name, (_, count, _) in patch.tables.items()}
            py_patch["name_bytes"] = py_patch.pop("names")
            py_patch.update(version=4, location_version=0, address=patch.base, size=patch.size)
            provider_index = cache.image_addresses.index(cache.paths[provider])
            first, clients, _, exports = patch.item("images", provider_index, "4I")
            got_first, got_exports = patch.item("got_clients", provider_index, "2I")
            py_image_patch = dict(index=provider_index, exports=exports, clients=clients,
                                  got_exports=got_exports)
            py_image_patch["client_export_refs"] = sum(
                patch.item("clients", i, "3I")[2] for i in patch.indices("clients", first, clients))
            py_image_patch["got_location_refs"] = sum(
                patch.item("got_exports", i, "3I")[2]
                for i in patch.indices("got_exports", got_first, got_exports))

        out = run(runner, [args.ios27, "cache-info", str(main_path),
                           "--images", "100", "--validate-slide", "--validate-patches",
                           "--patch-image", provider, "--image-info", embedded, "--image-deps", embedded])
        head = re.search(r"^cache: (\S+) platform=(\d+) simulator=(\d+) format=\d+ "
                         r"parts=(\d+) mappings=(\d+) images=(\d+)$", out, re.M)
        assert head, out
        c_parts = int(head.group(4))
        prot_bits = lambda s: (s[0] == "r") | ((s[1] == "w") << 1) | ((s[2] == "x") << 2)
        c_mappings = sorted(
            (int(a, 16), int(n, 16), int(part), int(off, 16), prot_bits(init))
            for a, n, part, off, init in re.findall(
                r"^mapping (0x[0-9a-f]+) (0x[0-9a-f]+) part=(\d+) fileoff=(0x[0-9a-f]+) "
                r"prot=([r-][w-][x-])/[r-][w-][x-] ", out, re.M))
        c_images = sorted((p, int(a, 16)) for a, p in
                          re.findall(r"^image (0x[0-9a-f]+) (\S+)$", out, re.M))
        c_slides = {}
        for version in re.findall(r"^mapping .* slide=v(\d+)$", out, re.M):
            if version != "0":
                c_slides[int(version)] = c_slides.get(int(version), 0) + 1
        checks = re.findall(r"^slide-check mapping 0x[0-9a-f]+: v(\d+) chains valid, "
                            r"(\d+) rebase locations$", out, re.M)
        patch_lines = re.findall(r"^patch-table: (.+)$", out, re.M)
        assert len(patch_lines) == 1, out
        c_patch = {key: int(value, 0) for key, value in
                   (field.split("=", 1) for field in patch_lines[0].split())}

        assert head.group(1) == "arm64" and head.group(2) == "7" and head.group(3) == "1", out
        assert c_parts == py_parts == 2, (c_parts, py_parts)
        assert c_mappings == py_mappings and len(c_mappings) == 4, (c_mappings, py_mappings)
        assert c_images == py_images and len(c_images) == 3, (c_images, py_images)
        assert c_slides == py_slides == {2: 1}, (c_slides, py_slides)
        assert checks == [("2", "6")], checks
        assert c_patch == py_patch, (c_patch, py_patch)
        assert "patch-records: array references, export names and GOT offsets valid" in out, out
        image_line = re.search(r"^patch-image: (.+) path=(.+)$", out, re.M)
        assert image_line and image_line.group(2) == provider, out
        c_image_patch = {key: int(value) for key, value in
                         (field.split("=", 1) for field in image_line.group(1).split())}
        assert c_image_patch == py_image_patch, (c_image_patch, py_image_patch)
        embedded_line = re.search(r"^image-info: (.+) path=(.+)$", out, re.M)
        assert embedded_line and embedded_line.group(2) == embedded, out
        c_embedded = {key: int(value, 0) for key, value in
                      (field.split("=", 1) for field in embedded_line.group(1).split())}
        assert c_embedded == py_embedded, (c_embedded, py_embedded)
        c_deps = [line for line in out.splitlines() if line.startswith("image-dep: ")]
        assert c_deps == py_deps and len(c_deps) == 5 and deps_cached == 2, (c_deps, py_deps)
        summary = (f"image-deps: index={py_embedded['index']} total={len(py_deps)} "
                   f"cached={deps_cached} unmatched={len(py_deps) - deps_cached} path={embedded}")
        assert summary in out.splitlines(), out
        without_imports = run(runner, [args.ios27, "cache-info", str(main_path),
                                       "--images", "0", "--image-deps", provider])
        assert f"image-deps: index={provider_index} total=0 cached=0 unmatched=0 path={provider}" in without_imports

        # Phase 27e: C and Python resolve the same symbols to the same provider,
        # flags and address through explicit and implicit reexports.
        with ExitStack() as stack:
            cache = audit.Cache(stack, main_path)
            resolver = audit.Resolver(cache, None, {})
            queries = [(embedded, "_sub_alias"), (embedded, "_sub_same"),
                       (embedded, "_framework_entry"), (embedded, "_fixture_resolved"),
                       (embedded, "_sub_local"), (embedded, "_sub_optional"),
                       (embedded, "_nowhere"), (provider, "_fixture_abs"),
                       (provider, "_fixture_tls"),
                       ("/System/Library/Frameworks/Fixture.framework/Fixture", "_sub_alias")]
            kinds = {0: "regular", 1: "thread-local", 2: "absolute"}
            resolved = 0
            for image_path, symbol in queries:
                line = run(runner, [args.ios27, "cache-info", str(main_path), "--images", "0",
                                    "--resolve", image_path, symbol])
                found = re.search(r"^symbol: (.+)$", line, re.M)
                assert found, line
                fields = dict(field.split("=", 1) for field in found.group(1).split())
                expected = resolver.resolve(image_path, symbol)
                if expected is None:
                    assert fields["status"] == "absent", (symbol, fields)
                    continue
                path, image, flags, value = expected
                base = cache.paths[path]
                kind = "resolver" if flags & 0x10 else kinds[flags & 3]
                address = value if flags & 3 == 2 else base + value
                assert fields["status"] == "resolved", (symbol, fields)
                assert fields["provider_path"] == path, (symbol, fields, path)
                assert fields["kind"] == kind and int(fields["address"], 16) == address, (symbol, fields)
                resolved += 1
            assert resolved == 8, resolved
            refused = subprocess.run(runner + [args.ios27, "cache-info", str(main_path), "--images", "0",
                                               "--resolve", embedded, "_sub_bad_ordinal"],
                                     capture_output=True, text=True, timeout=60)
            assert refused.returncode == 1 and "ordinal outside dylib table" in refused.stderr, refused
            try:
                resolver.resolve(embedded, "_sub_bad_ordinal")
                raise AssertionError("Python resolver accepted an out-of-range reexport ordinal")
            except audit.AuditError:
                pass

        # Phase 27f: the C binder and the Python bind census agree on every
        # used import of a standalone client bound against the cache.
        client_path = Path(tmp) / "client.dylib"
        with ExitStack() as stack:
            cache = audit.Cache(stack, main_path)
            client = audit.Image(audit.mapped_file(stack, client_path))
            resolver = audit.Resolver(cache, client, {})
            census, py_imports, py_binds, py_resolved = resolver.bind_census("<app>", client)
            slide = 0x4000000
            out = run(runner, [args.ios27, "cache-info", str(main_path), "--images", "0",
                               "--bind-image", str(client_path), "--slide", hex(slide)])
            rows = {}
            for line in re.findall(r"^bind-import: (.+)$", out, re.M):
                fields = dict(field.split("=", 1) for field in line.split())
                rows[int(fields["index"])] = fields
            assert len(rows) == len(py_imports) == 7, (rows, py_imports)
            used = {index for _, index, _ in py_binds}
            for index, fields in rows.items():
                assert fields["name"] == py_imports[index][2], (fields, py_imports[index])
                assert (fields["used"] == "1") == (index in used), (index, fields)
                if index not in used:
                    continue
                if index in py_resolved:
                    path, image, flags, value = py_resolved[index]
                    address = value if flags & 3 == 2 else cache.paths[path] + value + slide
                    assert fields["status"] == "resolved", fields
                    assert int(fields["value"], 16) == address, (fields, hex(address))
                    assert int(fields["provider"]) == cache.image_addresses.index(cache.paths[path])
                else:
                    assert fields["status"] == "weak-missing" and py_imports[index][1], fields
            counts = census["import_entries_by_result"]
            assert counts.get("resolved") == 4 and counts.get("unresolved_weak") == 2, counts
            assert re.search(r"^bind-plan: imports=7 used=6 resolved=4 weak_missing=2 missing=0 "
                             r"unsupported=0 host_placeholder=0 slide=0x4000000$", out, re.M), out
            assert "image file unchanged" in out, out

        # Phase 27i: special ordinals. Python's census binds ordinal 0 (self)
        # and reports flat/weak lookups as special_ordinal; C binds those too.
        special = Path(tmp) / "special.dylib"
        with ExitStack() as stack:
            cache = audit.Cache(stack, main_path)
            client = audit.Image(audit.mapped_file(stack, special))
            census, py_imports, py_binds, py_resolved = audit.Resolver(cache, client, {}).bind_census(
                "<app>", client)
            out = run(runner, [args.ios27, "cache-info", str(main_path), "--images", "0",
                               "--bind-image", str(special)])
            rows = {int(f["index"]): f for f in
                    (dict(x.split("=", 1) for x in line.split())
                     for line in re.findall(r"^bind-import: (.+)$", out, re.M))}
            path, image, flags, value = py_resolved[0]
            assert path == "<app>" and rows[0]["provider"] == "self", (path, rows[0])
            assert int(rows[0]["value"], 16) == 0x100000000 + value, rows[0]
            assert [o for o, _, _, _ in py_imports] == [0, -2, -3, -2, -3, -2, 0], py_imports
            assert census["import_entries_by_result"].get("special_ordinal") == 5, census
            assert rows[2]["provider"] == "0" and rows[3]["provider"] == "1", rows
            assert rows[1]["provider"] == rows[4]["provider"] == "self", rows
            assert rows[5]["status"] == "weak-missing", rows[5]
            assert re.search(r"^bind-plan: imports=7 used=6 resolved=5 weak_missing=1 missing=0 ", out, re.M), out

        # Phase 27l: a 3000-import ADDEND64 table. Python's own chained-import
        # decoder and Resolver classify every positive-ordinal import; the C
        # census must leave exactly the same ones unresolved.
        big = Path(tmp) / "big.dylib"
        with ExitStack() as stack:
            cache = audit.Cache(stack, main_path)
            client = audit.Image(audit.mapped_file(stack, big))
            resolver = audit.Resolver(cache, client, {})
            py_imports = client.chained_imports()
            assert len(py_imports) == 3000, len(py_imports)
            py_unresolved = set()
            for index, (ordinal, weak, name, _) in enumerate(py_imports):
                if ordinal > 0 and resolver.resolve(client.dependencies[ordinal - 1].path, name) is None:
                    py_unresolved.add(index)
            out = run(runner, [args.ios27, "cache-info", str(main_path), "--images", "0",
                               "--census", str(big), "--census-rows", "100000"])
            rows = {int(m.group(1)): (int(m.group(2)), m.group(3)) for m in re.finditer(
                r"^census-import: index=(\d+) ordinal=(-?\d+) weak=\d status=(\S+)", out, re.M)}
            c_unresolved = {i for i, (ordinal, _) in rows.items() if ordinal > 0}
            assert c_unresolved == py_unresolved and len(py_unresolved) == 750, (
                len(c_unresolved), len(py_unresolved))
            for i, (ordinal, status) in rows.items():
                assert ordinal == py_imports[i][0], (i, ordinal, py_imports[i])
            assert re.search(r"^census: imports=3000 resolved=1875 tlv=375 weak_missing=375 missing=375 "
                             r"unsupported=375 host_placeholder=0 special_ordinals=1125 ", out, re.M), out

        # Phase 27m: a client past every plan limit, loaded through the
        # uncapped path. Python decodes the same ADDEND64 table and chains.
        huge = Path(tmp) / "huge.dylib"
        with ExitStack() as stack:
            cache = audit.Cache(stack, main_path)
            client = audit.Image(audit.mapped_file(stack, huge))
            imports = client.chained_imports()
            formats, binds, rebases = client.chain_sites(len(imports))
            assert len(imports) == 3000 and len(binds) == 3000 and rebases == 1096, (
                len(imports), len(binds), rebases)
        if sys.platform.startswith("linux") and os.sysconf("SC_PAGE_SIZE") <= 16384:
            out = run(runner, [args.ios27, "cache-info", str(main_path), "--images", "0",
                               "--map", "--slide", "0x4000000", "--load-client", str(huge)])
            assert re.search(r"^client-load: 3 segments, \d+ bytes at 0x[0-9a-f]+ \(preferred "
                             r"0x100000000\), 2500 imports bound, 4096 fixups \(uncapped\), "
                             r"exec withheld from 1 segments, /proc/self/maps verified$", out, re.M), out

        # Phase 27g: a zero-filled host library. Python and C classify the same
        # code range and the same import as a host placeholder.
        host_dir = Path(tmp) / "host"
        host_dir.mkdir()
        run(runner, [args.fixture_tool, "--emit-host", str(host_dir)])
        host_main = host_dir / "dyld_shared_cache_arm64"
        with ExitStack() as stack:
            cache = audit.Cache(stack, host_main)
            kernel = "/usr/lib/system/libsystem_kernel.dylib"
            image = cache.image(cache.image_addresses[0])
            assert image.install_name == kernel, image.install_name
            ranges = image.host_placeholder_ranges
            assert ranges == ((0x180001180, 0x180001200),), ranges
            client = audit.Image(audit.mapped_file(stack, host_dir / "client.dylib"))
            census, py_imports, _, _ = audit.Resolver(cache, client, {}).bind_census("<app>", client)
            counts = census["import_entries_by_result"]
            assert counts.get("host_placeholder") == 1 and counts.get("resolved") == 3, counts
            out = run(runner, [args.ios27, "cache-info", str(host_main), "--images", "0",
                               "--bind-image", str(host_dir / "client.dylib")])
            row = re.search(r"^bind-import: index=3 used=1 status=host-placeholder .* "
                            r"value=0x180001180 name=_sub_same$", out, re.M)
            assert row, out
            assert re.search(r"^bind-plan: .* resolved=3 weak_missing=2 missing=0 unsupported=0 "
                             r"host_placeholder=1 ", out, re.M), out
            assert "imports resolve into zero-filled simulator host code" in out, out
            placeholder_rows = [r for r in census["unresolved_by_provider"] if r["result"] == "host_placeholder"]
            # The audit names the provider by its cache image-table path; the
            # classification itself keys on LC_ID_DYLIB (checked above).
            assert placeholder_rows == [{"result": "host_placeholder", "provider": provider,
                                         "count": 1, "examples": ["_sub_same"]}], placeholder_rows

        # Phase 27n: an override probe. _sub_same in a zero-filled
        # libsystem_platform is covered by a listed name; an unrelated name is
        # reported unused, and the bundled platform-memory list covers none here.
        platform_dir = Path(tmp) / "platform"
        platform_dir.mkdir()
        run(runner, [args.fixture_tool, "--emit-platform-host", str(platform_dir)])
        names = platform_dir / "names.txt"
        names.write_text("# probe\n/usr/lib/system/libsystem_platform.dylib _sub_same\n"
                         "/usr/lib/system/libsystem_platform.dylib _memcpy\n")
        probe_args = [args.ios27, "cache-info", str(platform_dir / "dyld_shared_cache_arm64"),
                      "--images", "0", "--census", str(platform_dir / "client.dylib")]
        probed = run(runner, probe_args + ["--override-names", str(names)])
        assert "census-import: index=3 ordinal=2 weak=0 status=overridden name=_sub_same" in probed, probed
        assert re.search(r"^census: .* host_placeholder=0 .* overridden=1$", probed, re.M), probed
        assert ("override-probe: entries=2 covered_imports=1 unused_entries=1 remaining_placeholders=0 "
                "(probe only: nothing bound)") in probed, probed
        assert "override-unused: provider=/usr/lib/system/libsystem_platform.dylib symbol=_memcpy" in probed
        bundled = Path(args.audit).resolve().parents[1] / "data/platform-memory-overrides.txt"
        listed = run(runner, probe_args + ["--override-names", str(bundled)])
        assert "override-probe: entries=12 covered_imports=0 unused_entries=12 remaining_placeholders=1" in listed
        bad = platform_dir / "bad.txt"
        bad.write_text("/usr/lib/system/libsystem_c.dylib _memcpy\n")
        refused = subprocess.run(runner + probe_args + ["--override-names", str(bad)],
                                 capture_output=True, text=True, timeout=60)
        assert refused.returncode == 1 and "not a simulator host library" in refused.stderr, refused

        # Native mapping of the same files (Linux): read-only, verified, released.
        if sys.platform.startswith("linux"):
            mapped = run(runner, [args.ios27, "cache-info", str(main_path), "--images", "0",
                                  "--map", "--slide", "0x4000000"])
            live = run(runner, [args.ios27, "cache-info", str(main_path), "--images", "0",
                                "--bind-image", str(client_path), "--map", "--slide", "0x4000000"])
            assert "bind-live: 3 bound addresses inside the live mapping" in live, live
            loaded = run(runner, [args.ios27, "cache-info", str(main_path), "--images", "0",
                                  "--map", "--slide", "0x4000000", "--load-client", str(client_path)])
            if os.sysconf("SC_PAGE_SIZE") == 4096:
                assert re.search(r"^client-load: 3 segments, 16384 bytes at 0x[0-9a-f]+ \(preferred "
                                 r"0x100000000\), 4 imports bound, 8 fixups, exec withheld from 1 segments, "
                                 r"/proc/self/maps verified$", loaded, re.M), loaded
                assert "client-load: client released" in loaded, loaded
            assert "map: all cache regions released" in live, live
            assert re.search(r"^map: 4 regions, 81920 bytes at slide 0x4000000, 6 rebases, "
                             r"/proc/self/maps verified, no executable pages$", mapped, re.M), mapped
            assert "map: all cache regions released" in mapped, mapped

        sub_path = main_path.with_suffix(".01")
        sub_bytes = sub_path.read_bytes()
        invalid_names = bytearray(sub_bytes)
        invalid_names[0x10ff] = ord("x")  # remove the export's name terminator
        sub_path.write_bytes(invalid_names)
        patch_args = [args.ios27, "cache-info", str(main_path), "--images", "0"]
        inspected = run(runner, patch_args + ["--patch-info"])
        assert "patch-table: version=4" in inspected, inspected
        refused = subprocess.run(runner + patch_args + ["--validate-patches"],
                                 capture_output=True, text=True, timeout=60)
        assert refused.returncode == 1 and "export name is empty or out of bounds" in refused.stderr, refused
        sub_path.write_bytes(sub_bytes)
        unknown = subprocess.run(runner + patch_args + ["--patch-image", "/usr/lib/missing.dylib"],
                                 capture_output=True, text=True, timeout=60)
        assert unknown.returncode == 1 and "cache image not found" in unknown.stderr, unknown

        data = bytearray(main_path.read_bytes())
        without_patch_table = bytearray(data)
        without_patch_table[0x98:0xa8] = bytes(16)
        main_path.write_bytes(without_patch_table)
        absent = run(runner, patch_args + ["--validate-patches", "--patch-image", provider])
        assert "patch-table: absent" in absent, absent
        assert f"patch-image: index={provider_index} table=absent path={provider}" in absent, absent

        # The C reader must refuse what the Python reader refuses.
        data[0x350 + 32 + 24:0x350 + 32 + 28] = data[0x350 + 24:0x350 + 28]
        main_path.write_bytes(bytes(data))
        with ExitStack() as stack:
            try:
                audit.Cache(stack, main_path)
            except audit.AuditError:
                pass
            else:
                raise AssertionError("python audit accepted duplicate image paths")
        refused = subprocess.run(runner + [args.ios27, "cache-info", str(main_path)],
                                 capture_output=True, text=True, timeout=60)
        assert refused.returncode == 1 and "duplicate cache image path" in refused.stderr, refused

    print("dyld cache cross-check: C builder, Python audit and C reader agree "
          f"on {len(c_mappings)} mappings, {len(c_images)} images, slide v2, image dependencies and patch records")
    return 0


if __name__ == "__main__":
    sys.exit(main())
