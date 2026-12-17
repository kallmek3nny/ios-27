# phase 27e: cached-image export lookup and re-export resolution (C)

**Result:** the C cache reader can now answer "which cached image defines
this symbol, and at what unslid address?" the way dyld does for a
two-level-namespace lookup. `ios27_cache_lookup_export` reads one image's
export trie in place from the cache's shared `LINKEDIT`;
`ios27_cache_resolve_symbol` follows explicit re-export entries and
`LC_REEXPORT_DYLIB` dependencies across cache images. Until now only the
Python `Resolver` in `tools/apple-cache-audit.py` could do this, so the C
runner (and the Android host that cannot run Python) had no way to resolve a
framework import against a mapped cache.

**Not delivered:** binding any slot to the result, slid or signed pointers,
calling a stub resolver, weak-definition coalescing, flat-namespace lookup,
`dyld_info` classic binds against the cache, standalone images outside the
cache, closures, or any execution. A resolved export is metadata: it does not
prove the implementation exists (the simulator host libraries contain
zero-filled placeholder code; see [springboard-loading.md](springboard-loading.md)).

## API ([include/ios27/dyld_cache.h](../include/ios27/dyld_cache.h))

| call | does |
| --- | --- |
| `ios27_cache_lookup_export` | find one name in one cached image's trie; returns flags, value, resolver offset, or the borrowed re-export name |
| `ios27_cache_resolve_symbol` | resolve a name as seen by clients of an image: provider index and path, defined name, hop count, unslid address and resolver address; on absence, the first explicit re-export target missing from the cache |

## rules

| area | rule |
| --- | --- |
| trie location | `LC_DYLD_EXPORTS_TRIE` (preferred) or `LC_DYLD_INFO(_ONLY)` export span, each at most once; the span must lie inside the image's single `__LINKEDIT` segment and is translated to `linkedit.vmaddr + off - linkedit.fileoff`, then must fit in one file-backed cache mapping; at most 64 MiB |
| walk | only the path spelled by the requested name is walked, so cost is bounded by the name length regardless of trie size, and a child offset that loops back cannot spin; zero or out-of-trie child offsets, empty edges, two matching edges and truncated ULEBs are refused |
| terminal | unknown flag bits, kind 3, re-export or resolver combined with a non-regular kind, re-export with resolver, ordinal 0, unterminated or over-long re-export names and trailing bytes are refused |
| explicit re-export | follows the 1-based ordinal over all five dependency kinds in load-command order, using the new name if one is given; an ordinal past the table is malformed; no fallback search when the target lacks the name, matching dyld |
| implicit re-export | when the image does not export the name, each `LC_REEXPORT_DYLIB` dependency is searched depth-first in load-command order; the first hit wins |
| cycles and bounds | an `(image, name)` pair already on the current path ends that branch; depth ≤ 128, total image visits ≤ 4096 |
| targets | regular, thread-local and resolver addresses (`image address + offset`) must fall inside one of the provider's segments; absolute values are reported as-is |
| results | 0 resolved, 1 absent (with `missing_image` when an explicit target is not a cache image), -1 malformed; the output is cleared on every non-success path |

## CLI

```sh
./build/ios27 cache-info /path/to/dyld_shared_cache_arm64 --images 0 \
    --resolve /usr/lib/system/libsub.dylib _sub_alias
# symbol: status=resolved from=2 provider=0 hops=1 kind=regular address=0x180001100 defined_as=_fixture_value provider_path=/usr/lib/libfixture.dylib
```

## tests

`dyld-shared-cache` (x86_64 and AArch64) gives the synthetic fixture a
shared `__LINKEDIT` with radix-encoded tries for all three images, and a
framework that re-exports both dylibs while one dylib re-exports the
framework back (a cycle). It checks 20 resolutions across arm64 v2 and
arm64e v5 caches: regular, thread-local, absolute and resolver exports;
prefix and overshoot misses; implicit one-hop and explicit two-hop
re-exports, renamed and same-name; load-order precedence; the cycle; an
explicit target outside the cache reported by path; an explicit target that
lacks the name (no fallback); an out-of-range ordinal and an export outside
every segment (refused). Direct corruptions cover a trie outside
`__LINKEDIT`, an oversize span, an empty span and a child pointing at the
root. A deterministic sweep flips bits in all three tries over 3,000
fixtures (9,000 resolutions) with no crash; the suite also passes under
ASan and UBSan.

`dyld-shared-cache-crosscheck` resolves ten queries with
`ios27 cache-info --resolve` and with the independent Python `Resolver`;
provider, kind and address agree for all eight resolvable ones, both report
the two absent ones as absent, and both refuse the out-of-range ordinal.

Measured 2026-11-29: pass on x86_64 and under the
[qemu lane](qemu-arm64-lane.md) (46/46). No real Apple cache, ARM64 CI or
device run yet.
