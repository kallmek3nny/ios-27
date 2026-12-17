# phase 27f: binding chained imports against the dyld cache (C)

**Result:** a standalone image's `LC_DYLD_CHAINED_FIXUPS` imports can now be
bound to addresses inside the shared cache. Each import's two-level ordinal
picks the image's dependency, the dependency's install path is matched to a
cache image, and the symbol is resolved through the
[phase 27e](phase27e-cache-exports.md) re-export resolver. The bound value is
the unslid cache address plus the cache slide, and the existing all-or-nothing
`ios27_chained_apply` writes it into the caller's private copy. This is the
first point at which import slots hold cache addresses instead of fixture
values.

**Not delivered:** binding images that live *inside* the cache (their
fixups were already applied by the cache builder), special lookup ordinals
(≤ 0, added later by [phase 27i](phase27i-special-ordinals.md)), thread-local imports (they need a TLV descriptor, not
an address), weak-definition coalescing, calling stub resolvers, arm64e
signed binds against the cache, and any execution. A bound address is where
the symbol would sit in this process's cache mapping. It is not executable,
and its code may be a zero-filled host placeholder
([springboard-loading.md](springboard-loading.md)).

## API ([include/ios27/dyld_cache.h](../include/ios27/dyld_cache.h))

| call | does |
| --- | --- |
| `ios27_cache_bind_plan` | resolve every chained import; per-import status, provider, hops, flags, unslid address, bound value, dependency path and missing image; counts over the imports that bind sites actually use |
| `ios27_cache_bind_resolver` | an `ios27_bind_resolver` over a finished plan; only resolved imports succeed |
| `ios27_cache_bind_apply` | plan, refuse unless every used import is resolved or weak-missing, then apply through `ios27_chained_apply` |

## rules

| case | result |
| --- | --- |
| dependency is a cache image and the symbol resolves | `resolved`; value = address + slide, or the raw value for an absolute export; a resolver export binds its stub address |
| dependency not in the cache, or the resolver reports absence | `missing` (with the missing image when known); `weak-missing` if the import has the weak bit, which binds to 0 with no addend |
| ordinal ≤ 0, or a thread-local export | `unsupported` (ordinals ≤ 0 are bound since [phase 27i](phase27i-special-ordinals.md), thread-local imports since [phase 27j](phase27j-tlv-binds.md)) |
| ordinal past the dependency table, bad import name, slide over `max_slide`, slid address overflow | malformed: -1, output cleared |
| any used import `missing` or `unsupported` | plan returns 1 (complete census); apply refuses and the copy is unchanged |

Imports that no bind site references are still resolved and reported, but
they do not affect the outcome, the same as in the Python bind census.

## CLI

```sh
./build/ios27 cache-info /path/to/dyld_shared_cache_arm64 --images 0 \
    --bind-image /path/to/client.dylib --slide 0x4000000
```

Prints one `bind-import:` row per import, a `bind-plan:` summary and, when
every used import is satisfied, applies the binds to a heap copy at the
image's preferred base. The image file is only mapped read-only.

## tests

`dyld-shared-cache` builds a standalone client dylib with four dependencies
(framework, libsub, an uncached liboptional, libfixture), seven chained
imports, seven bind sites (one with an 8-byte addend) and one internal
rebase. On arm64 v2 and arm64e v5 caches, at slide 0 and `0x4000000`, it
checks a two-hop renamed re-export, a resolver stub, an absolute value that is
never slid, the libsub → framework cycle, two weak imports (uncached
dependency and missing explicit re-export target) bound to 0, an unused
import, the rebase, and that no byte outside the slots changed. Seven
refusals (required absent ×3, thread-local, ordinals 0, −1, −2) leave the copy
byte-identical; an ordinal past the dependency table and a slide over
`max_slide` are malformed. The suite passes under ASan and UBSan.

`dyld-shared-cache-crosscheck` runs `ios27 cache-info --bind-image` on the
emitted client and compares it with the Python `Resolver.bind_census`: same
import names, same used set, the same provider and slid address for every
resolved import, and the same 4 resolved / 2 weak-unresolved counts.

Measured 2026-11-29: pass on x86_64 (GCC and Clang) and under the
[qemu lane](qemu-arm64-lane.md) (46/46). No real Apple cache, ARM64 CI or
device run yet.
