# phase 27i: self, main-executable, flat and weak-lookup binds (C)

**Result:** chained imports with the special two-level ordinals
(`BIND_SPECIAL_DYLIB_*`) are now bound instead of being refused as
`unsupported`. Linkers emit these for real binaries: `-undefined
dynamic_lookup` produces flat lookups, C++ inline functions and templates
produce weak lookups, and some imports point back at the image itself. The
Python bind census still counts flat and weak lookups only as
`special_ordinal`, so this is the first reader in the project that resolves
them.

| ordinal | meaning | lookup |
| --- | --- | --- |
| 0 | self | the client's own export trie |
| −1 | main executable | as self when the client is `MH_EXECUTE`; otherwise `unsupported` (no main executable here) |
| −2 | flat lookup | first definition in search order: the client, then each direct dependency in load-command order (each through its cache re-exports) |
| −3 | weak lookup | same order, but the first strong definition wins over earlier weak ones, which is weak-definition coalescing; with only weak definitions the first one wins |

A self-bound value is `load_base + offset`. `ios27_cache_bind_plan` uses the
client's preferred base, `ios27_cache_bind_plan_at` takes an explicit one,
and the apply calls plan at their own `load_base`, so self binds always
match the rebased image. The client's trie goes through the same
path-bounded walker as cached images (see
[phase 27e](phase27e-cache-exports.md)). The client's `__TEXT` must be its
lowest file-backed segment.

**Approximation, stated plainly:** dyld's flat and weak lookups walk the
whole load order (inserted libraries, every loaded image). Here the search
covers only the client and its direct dependencies, so it can choose a
different definition when an indirect dependency would win in dyld.
**Still refused:** self re-exports and self stub resolvers. Thread-local
definitions are bound since [phase 27j](phase27j-tlv-binds.md). Live-mapping checks
skip self-bound values because those point into the client, not the cache.

## tests

`dyld-shared-cache` gives the client its own trie: a local, a weak local, a
weak `_sub_same` and an absolute value. It then checks the following:

- self binds and an unused self absolute value;
- a flat lookup that stops at the client's weak definition;
- a weak lookup that skips it for libfixture's strong `_sub_same`;
- a flat lookup found in dependency 1;
- a weak lookup with only a weak definition;
- a flat weak import missing everywhere, which binds to 0;
- the exact slot values at an explicit load base, and the preferred base by
  default;
- ordinal −1 through an `MH_EXECUTE` client, and as unsupported in a dylib;
- self re-export and thread-local self or flat definitions refused, with
  the copy unchanged.

The earlier refusal cases for ordinals 0 and −2 now expect `missing`,
because that client exports nothing. They no longer expect `unsupported`.

`dyld-shared-cache-crosscheck` checks the following against the Python
census on the same emitted client:

- the decoded ordinals (0, −2, −3, −2, −3, −2, 0) agree;
- the self binds agree;
- Python reports the 5 flat and weak lookups as `special_ordinal`;
- C reports 5 resolved and 1 weak-missing, with the providers shown above.

Measured 2026-11-29: pass on x86_64 (GCC and Clang, clean under ASan and
UBSan) and under the [qemu lane](qemu-arm64-lane.md) (46/46). No real Apple
cache, ARM64 CI or device run yet.
