# phase 27d: native C dyld cache mapping (no execution)

**Result:** `ios27_cache_map` places a parsed cache (main + subcaches) into
the current Linux/Android process at its preferred addresses plus an
optional slide, rebases slid mappings in place, and seals every mapping
**without `PROT_EXEC`**. It then confirms the result against
`/proc/self/maps`. This is the C counterpart of the Python mapping backend
in [springboard-loading.md](springboard-loading.md), which the Android
runner cannot use.

**Not delivered:** executable cache pages, running any cache code,
overriding or patching cache images, closures, or loading standalone
images against the mapped cache.

## contract ([include/ios27/dyld_cache.h](../include/ios27/dyld_cache.h))

| step | rule |
| --- | --- |
| preflight | slide host-page aligned and ≤ `maxSlide`; mapping ranges fit in the host address space and their files; every mapping address, file offset and size host-page aligned; a non-zero slide requires slide info; each descriptor is a regular file with the parsed part's size, matching header bytes and UUID |
| place | `MAP_PRIVATE \| MAP_FIXED_NOREPLACE` from the part's descriptor; `EEXIST` means an occupied range, reported, never replaced; an address the kernel did not honour (pre-4.17 hint semantics) is refused |
| rebase | mappings with slide info are mapped RW and rebased by `ios27_cache_slide_mapping`, which validates every chain against the caller's read-only view of the file before writing; arm64e auth rebases need a signer |
| seal | `init_prot & (PROT_READ \| PROT_WRITE)`: text becomes `r--`, never `r-x` |
| verify | every region must appear in `/proc/self/maps` with exactly those r/w bits and no `x` |
| failure | everything created by the call is unmapped; pre-existing mappings are untouched |

## CLI

```sh
./build/ios27 cache-info /path/to/dyld_shared_cache_arm64 --images 0 --map
./build/ios27 cache-info /path/to/dyld_shared_cache_arm64 --map --slide 0x4000000   # needs slide info
```

`--map` passes no PAC signer, so an arm64e cache with authenticated
rebases is refused rather than mapped with forged pointers.

## tests

`dyld-shared-cache` (Linux) writes the synthetic fixtures to a private
temporary directory and checks:

- maps at slide 0 and slide `0x4000000`, comparing text and subcache bytes with the files and checking every rebased slot;
- a child process faults when it writes to text or `LINKEDIT`, and can write to `DATA`;
- the region is free again after unmapping;
- an occupied `DATA` range is refused, and the earlier mappings from that attempt are gone while the blocker's contents survive;
- swapped descriptors and same-size subcaches with a different UUID are refused;
- an overflowing host address range, an unaligned slide, a slide past `maxSlide` and a non-zero slide on a cache without slide info are refused;
- arm64e v3/v5 caches are refused without a signer and mapped with the deterministic signer;
- on FEAT_PAuth hardware, auth rebases are signed in place and equal independent hardware signatures.

`dyld-shared-cache-crosscheck` also runs `ios27 cache-info --map --slide`
on the shared fixture.

Measured 2026-11-25: pass on x86_64 and under the
[qemu lane](qemu-arm64-lane.md), where the hardware PAC branch also ran.
No real Apple cache, ARM64 CI or device run yet.
