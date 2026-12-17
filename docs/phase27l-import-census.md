# phase 27l: an import census for real images, and a real-input check

**Why:** phases 27e–27k were proven only on synthetic fixtures. Their
binding path uses `ios27_chained_plan`, which holds at most 256 imports and
256 fixups. That is enough for fixtures, but real frameworks have thousands
of each (SpringBoard.framework's standalone fixups alone run to hundreds of
thousands; see [springboard-loading.md](springboard-loading.md)). So the C
resolver had never been pointed at a real Simulator image. (Binding past that
limit followed in [phase 27m](phase27m-uncapped-binding.md).)

**Result:** `ios27_cache_import_census` reads an image's
`LC_DYLD_CHAINED_FIXUPS` import table directly. It handles
`DYLD_CHAINED_IMPORT`, `_ADDEND` and `_ADDEND64`, uncompressed names, and up
to 2^20 entries. It classifies every import with exactly the rules of the
binder (`resolve_import`, now shared by both):

- re-exports and the special ordinals ([27i](phase27i-special-ordinals.md));
- TLV descriptors ([27j](phase27j-tlv-binds.md));
- host placeholders ([27g](phase27g-host-placeholders.md));
- weak and required misses.

It binds nothing. Memory stays constant beyond the resolver's own state.
The dependency table limit was also raised from 257 to 4096 entries.

- `ios27 cache-info <cache> --census FILE [--census-rows N]` prints each
  unresolved import and one summary line.
- `tools/cache-import-census.py` runs that census and, independently,
  `apple-cache-audit.py`'s chained-import decoder and `Resolver` on the same
  images. It checks that both leave exactly the same positive-ordinal
  imports unresolved, and prints a JSON report with the C counts and up to
  eight disagreements each way.
- CTest `cache-import-census-real` runs the tool on
  `$IOS27_RUNTIME_INPUTS/binaries/SpringBoard.framework/SpringBoard` and
  `SpringBoard.app/SpringBoard` against the cache in the same directory. It
  skips (77) when the variable is unset.

## How to run it on your machine

```sh
export IOS27_RUNTIME_INPUTS=/mnt/c/Users/user/Downloads/ios27-runtime-inputs
ctest --test-dir build -R cache-import-census-real --output-on-failure
# or, for any images:
python3 tools/cache-import-census.py --ios27 build/ios27 \
    --cache "$IOS27_RUNTIME_INPUTS/dyld-cache/dyld_sim_shared_cache_arm64" \
    "$IOS27_RUNTIME_INPUTS/binaries/SpringBoard.framework/SpringBoard"
```

**Not run here:** this sandbox has no Apple inputs, so there is no
real-input result yet. Until that test passes on your inputs, the C binder's
behaviour on real images is unverified. The expected
`host_placeholder` count is non-zero, because SpringBoard's graph reaches
libsystem_kernel, libsystem_pthread and libsystem_platform. Since
[phase 27n](phase27n-placeholder-overrides.md) the JSON also has
`platform_memory_probe`: how many of those imports the existing
platform-memory bridge would cover.

**Census limits:**

- Every import is counted, used or not. Finding bind sites needs a full
  chain walk, which the Python census does and the C census does not.
- A classic `LC_DYLD_INFO` bind stream is reported only as a byte count.
- Flat and weak lookups search only the client and its direct dependencies
  ([27i](phase27i-special-ordinals.md)). For special ordinals the Python
  side reports `special_ordinal` rather than a resolution, so the tool
  compares positive ordinals only.

## tests

`dyld-shared-cache` builds 3000-import dylibs in all three import formats,
cycling through these cases:

- a two-hop re-export;
- a TLV import;
- an absolute import;
- a weak import from an uncached dependency;
- a required miss;
- a flat lookup;
- a weak lookup;
- a main-executable ordinal in a dylib.

It checks the exact counts: 1875 resolved (375 TLV), 375 weak-missing, 375
missing, 375 unsupported, and 1125 special ordinals. It also checks that the
bounded chained plan refuses the same table, and that a corrupt name offset
is malformed.

`dyld-shared-cache-crosscheck` compares the `ADDEND64` table with Python's
own decoder and `Resolver`. Both agree on all 3000 ordinals and on the same
750 unresolved positive-ordinal imports. `tools/cache-import-census.py`
agrees on all three emitted fixtures.

Measured 2026-11-29:

- x86_64 Clang and GCC: 63/63, with `cache-import-census-real` skipped.
- [qemu lane](qemu-arm64-lane.md): 47/47.
- ASan and UBSan: clean.
