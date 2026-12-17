# phase 27n: explicit replacements for host-placeholder imports (C)

**Why:** since [27g](phase27g-host-placeholders.md) the C binder correctly
refuses any image whose imports land in the Simulator's zero-filled
`libsystem_kernel`, `libsystem_platform` or `libsystem_pthread`. On real
SpringBoard inputs that refusal is certain, so the C path could never bind a
real framework. The project already has real replacement code for part of
that surface: the original platform-memory bridge's twelve routines
([platform-memory-bridge.md](platform-memory-bridge.md)). Until now, only
the Python staging tool could retarget to it.

**Result:** callers can pass an override table to the census and to the
uncapped binder. The table lists entries of the form (provider install
name, defined symbol, replacement address), plus the regions those
addresses must lie in.

- **Scope.** An override applies only to an import that resolves to a
  *host placeholder*, after re-exports, special ordinals and every 27e–27j
  rule. The provider must be the one named, matched by `LC_ID_DYLIB`, which
  is the key 27g classifies on. The symbol must be exactly the name the
  provider defines. An import of the same name that resolves to real code is
  never retargeted.
- **Status.** A matching import becomes `IOS27_CACHE_BIND_OVERRIDDEN` and
  binds to the replacement address, which is never slid. The census counts
  these imports in `overridden`, and per-entry hit counts show which
  overrides were used.
- **Validation, before use.** The provider must be one of the three host
  libraries. Names must be non-empty and bounded. There must be no duplicate
  (provider, symbol) pairs, every address must fall inside a declared
  region, and the table may hold at most 1024 entries and 16 regions.
- **Unmatched placeholders.** A placeholder with no matching override still
  refuses binding, so partial coverage cannot slip through. The copy stays
  unchanged.

**CLI probe:** `--census FILE --override-names LIST` reads lines of the
form `provider symbol` and gives each pair an address in a reserved range
that is never mapped. It reports how many placeholder imports the list
would cover, which entries go unused, and how many placeholders remain.
Nothing is bound. `data/platform-memory-overrides.txt` lists the bridge's
twelve routines. `tools/cache-import-census.py`, and so CTest
`cache-import-census-real`, now runs that probe on each real image and
reports `platform_memory_probe` in its JSON.

**Not delivered:**

- Loading the replacement dylib through the C client loader. The tests use
  replacement code linked into the test process, and the CLI only probes.
- Replacements for `libsystem_kernel` or `libsystem_pthread`, which are
  syscalls, Mach traps and threads. That is real runtime work, not plumbing.
- Shared-cache pointer overrides, which the Python
  `--cache-platform-patches` path plans.

## tests

`dyld-shared-cache` rewrites libfixture as a zero-filled
`libsystem_platform` exporting `_memcpy`, `_strlen` and `_sub_same` inside
its placeholder code. A 3000-import `ADDEND64` client cycles through those
three names and `_fixture_value`, which is real code. The test checks:

- **No overrides:** 2250 placeholders and 750 resolved.
- **Overriding `_memcpy` and `_strlen`**, using the project's own
  `ios27_platform_memcpy` and `ios27_platform_strlen`: 1500 overridden, 750
  placeholders left, and exact per-entry hit counts, with the unused entry
  at 0. Binding is still refused because of `_sub_same`, and the copy is
  unchanged.
- **Adding `_sub_same` → `ios27_platform_memmove`:** all 4096 fixups apply.
  Every slot holds exactly the replacement or the cache address. **Calling
  `strlen` and `memcpy` through the bound slots returns the right results.**
- **Validation refusals:** a duplicate entry, a non-host provider and an
  address outside every region. An out-of-region table also refuses
  binding, with the copy unchanged.
- **Scope:** an override for a non-placeholder import (`_fixture_value`)
  retargets nothing.

`dyld-shared-cache-crosscheck` checks the CLI probe on a platform-host
fixture:

- one covered import, shown as `status=overridden`;
- one unused entry, reported as unused;
- the bundled list covering 0 of 1;
- a non-host provider refused.

Measured 2026-11-29:

- x86_64 Clang and GCC: 63/63.
- [qemu lane](qemu-arm64-lane.md): 47/47, with the override calls running
  there too.
- ASan and UBSan: clean.

No real Apple cache, ARM64 CI or device run yet.
