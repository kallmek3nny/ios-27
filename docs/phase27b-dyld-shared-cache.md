# phase 27b: dyld shared cache reader and slide-info rebaser (C)

**Result:** a bounded C reader for modern split dyld shared caches
(`dyld_v1   arm64` and `dyld_v1  arm64e`) and an all-or-nothing rebaser for
slide info **v2** (arm64), **v3** (arm64e) and **v5** (arm64e). arm64e
authenticated rebases are signed through the [phase 27a](phase27a-arm64e-pac.md)
signer, so on PAC hardware they carry this process's real signatures.
`ios27 cache-info` exposes it read-only.

Until now only the Python tools (`tools/apple-cache-audit.py`,
`tools/springboard-load.py`) could read a cache. The Android runner and
the native loader are C, so they need this reader before they can map a
cache on a device.

**Remaining work** includes closures and PrebuiltLoaderSets, applying cache
patch tables, ObjC/Swift optimization headers, local symbols, code-signature
checks, slide info v1/v4, the old 24-byte subcache table and executing cache
code. Phase 27d covers fixed-address, non-executable cache mapping.
[Phase 27d](phase27d-cache-mapping.md)

## API ([include/ios27/dyld_cache.h](../include/ios27/dyld_cache.h))

| call | does |
| --- | --- |
| `ios27_cache_parse_main` | header, main mappings, 56-byte suffixed subcache table, image table; tells the caller which `.NN` files to open |
| `ios27_cache_parse` | main + every subcache: magic/platform/UUID agreement, each part's base = region start + VM offset, all mappings inside the shared region, global non-overlap, slide tables that mirror their mappings, slide version matches the cache arch |
| `ios27_cache_image` / `ios27_cache_find_image` | image table entry by index or path |
| `ios27_cache_locate` | unslid VM span → mapping and part file offset |
| `ios27_cache_inspect_image` | part, file offset and bounded Mach-O command view for one cached image |
| `ios27_inventory_parse_commands` | direct imports from a Mach-O header and commands, in ordinal order |
| `ios27_cache_inspect_patch_table` | v4 patch-table location, size and array counts |
| `ios27_cache_validate_patch_records` | patch-table summary with index, export name and GOT offset checks |
| `ios27_cache_inspect_patch_image` | patch export, client and GOT reference counts for one image-table index |
| `ios27_cache_slide_mapping` | validate every chain on every page, then rebase a writable copy; `data == NULL` validates only |

## validation rules

| area | rule |
| --- | --- |
| header | known magic; header size (`mappingOffset`) covers `imagesOffset/Count` (0x1c8) |
| region | non-empty, no overflow, `maxSlide <= sharedRegionStart` |
| mappings | 1..64 per part, ≤ 256 total; non-zero size; `initProt ⊆ maxProt ≤ rwx`; file span inside its part; first mapping at file offset 0 and the part's base address |
| subcaches | < 64 entries; suffix `.[A-Za-z0-9_-]+`, unique, NUL-terminated in 32 bytes; VM offset inside the region |
| images | 1..65,536; paths absolute, NUL-terminated within 4 KiB, unique (sorted check) |
| patch table | v4 with location version 0; pool inside the shared region and at most 128 MiB; header and each populated array inside a file-backed mapping; non-overlapping arrays; image and GOT-client counts equal the cache image count |
| slide v2 | page size 4K/16K; page starts cover the mapping exactly; contiguous delta mask with shift ≥ 0; extras indexes in bounds; reserved page attributes refused |
| slide v3/v5 | page starts 8-byte aligned; reserved bits zero; `0xffff` = no rebase |
| every chain | stays inside its page and mapping; 4-byte aligned; no location visited twice (overlap/loop refused); targets inside the shared region |
| application | slide page aligned and ≤ `maxSlide`; output must be a separate copy; authenticated rebases need a signer; address diversity uses the **slid** slot address |

Every chain is read from the original part bytes in both passes, so the
apply pass follows exactly the chains the validation pass accepted.

## tests

| CTest | covers |
| --- | --- |
| `dyld-shared-cache` | synthetic main + `.01` caches built from the documented structs for v2, v3 and v5; structure, sorting, VM→file lookup, images; exact rebased values including tagged high bytes, null pointers, extras chains and fake-signed auth slots; nothing outside the chains is written; zero slide; 14 slide refusals and 18 header refusals, each leaving output untouched; all truncations of the main header refused; 6,000-case deterministic mutation sweep with a guard band (no crash, no overrun); on FEAT_PAuth hardware, v3/v5 auth rebases equal independent `PACIA/PACDA` signatures |
| `dyld-shared-cache-crosscheck` | the C fixture builder, the existing independent Python `apple-cache-audit.py` reader and `ios27 cache-info --validate-slide` agree on parts, mappings, protections, slide versions, images and chain count; both readers refuse the same corrupted file |

Measured 2026-11-25: both pass on x86_64 and under the
[qemu lane](qemu-arm64-lane.md) (where the hardware PAC slide check ran).
No real Apple cache was available in this environment.

## try it on the real Simulator cache

```sh
./build/ios27 cache-info /path/to/dyld_shared_cache_arm64 --images 20 --validate-slide
```

The tool maps each part read-only and prints the header, parts, mappings,
the first N images and, with `--validate-slide`, a chain check per slid
mapping. [springboard-loading.md](springboard-loading.md) records that the
selected iOS 27.0 Simulator cache carries no slide records, so expect no
`slide-check` lines for it; an iPhone (arm64e) cache would exercise v3/v5.

## Inspect an embedded Mach-O

```sh
./build/ios27 cache-info /path/to/dyld_shared_cache_arm64 --images 0 --image-info /usr/lib/libSystem.B.dylib
./build/ios27 cache-info /path/to/dyld_shared_cache_arm64 --images 0 --image-deps /usr/lib/libSystem.B.dylib
```

`--image-info` looks up the install name and reports the image's cache part,
file offset, unslid address, CPU subtype, platform and command counts. The
header and command table must fit within the same file-backed mapping.
Segment offsets describe cache data that can live in other parts. The
standalone parser checks those offsets against the input file.

`--image-deps` lists direct imports in load-command order and labels load,
weak, reexport, upward and lazy dependencies. Each exact cache match includes
its image-table index. The summary counts matches and unmatched names. Path
tokens such as `@rpath` are displayed as recorded.

## Inspect patch-table metadata

```sh
./build/ios27 cache-info /path/to/dyld_shared_cache_arm64 --images 0 --patch-info
./build/ios27 cache-info /path/to/dyld_shared_cache_arm64 --images 0 --validate-patches
./build/ios27 cache-info /path/to/dyld_shared_cache_arm64 --images 0 --patch-image /usr/lib/libSystem.B.dylib
```

`--patch-info` reports the patch pool's unslid address and size, both version
fields, and counts for the image, export, client, location, name and GOT
arrays. It reports `patch-table: absent` when both patch header fields are
zero. `--validate-patches` also checks the image, client and export records'
array indices and slices, verifies that each export name is nonempty and
terminated within its pool, and checks that GOT slot offsets fit in the
declared shared region. The Python platform override planner separately
checks the contents of its selected pointer slots.
[Cache platform overrides](../tools/cache-platform-overrides.py)

`--patch-image` resolves the exact install name and reports the image's
patchable export, client and GOT export counts. The client export and GOT
location totals sum the reference counts declared by the selected records.
The option can be combined with `--validate-patches` for a whole-table check.

The cache tests put a v4 table in a subcache and exercise absent, truncated,
overlapping and unsupported metadata, as well as malformed record indices,
names and GOT offsets. The CLI cross-check compares the fixture's patch
table and selected image counts with the Python parser and exercises the
record-level rejection path.
