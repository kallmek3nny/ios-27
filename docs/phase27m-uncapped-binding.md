# phase 27m: binding and loading past the 256-entry plan limit (C)

**Why:** after [phase 27l](phase27l-import-census.md) the C side could
*classify* a real framework's imports but still not *bind* one.
`ios27_chained_plan` stores at most 256 imports and 256 fixups and does not
accept `DYLD_CHAINED_IMPORT_ADDEND64`, and every binder and the client loader
went through it.

**Result:**

- `ios27_chained_walk` runs the existing chained parser in visitor mode.
  The format, page, stride and ordinal checks are identical, it stores
  nothing, and it handles up to 2^26 fixups and `ADDEND64` import tables.
  `ios27_chained_parse` keeps its old behaviour and limits; it is now the
  same code path with storage on.
- The per-patch value computation (bind, addend, rebase, high8 tag, arm64e
  signing) is one function, `patch_value`, shared by the plan applier and
  the new `ios27_chained_apply_walk`. The walk applier is all-or-nothing:
  pass 1 validates every fixup without writing. Pass 2 re-walks the
  untouched bytes and writes into a staging copy, so a written slot is never
  read back as a chain link. The caller's buffer changes only after both
  passes succeed.
- `ios27_cache_bind_image` classifies every import with the census rules
  (re-exports, special ordinals, TLV, host placeholders), records each
  import's value including its own addend, and applies every fixup through
  the walk. It refuses if any import is required-missing, unsupported or a
  host placeholder. The census counts every import, used or not, so this is
  stricter than the plan binder.
- `ios27_cache_client_load` now falls back to that path when the plan
  cannot hold the image. It sets `uncapped`, fills `census` and `fixups`,
  and checks every bound cache address against the live mapping. The small
  fixtures still take the plan path, so 27k's behaviour is unchanged.

**Not delivered:**

- **Execution.** It is still withheld, as in
  [27k](phase27k-client-load.md).
- **Binding against real Simulator inputs.** It would currently be
  *refused*, correctly: SpringBoard's imports reach the zero-filled host
  libraries ([27g](phase27g-host-placeholders.md)). The census from 27l
  shows exactly how many.
- **Multi-start chained pages.** They are still refused, as before.
- **Per-import "used" tracking on the uncapped path.** Not done; see above.

## tests

`dyld-shared-cache` builds a client that the plan cannot parse:

- 3000 `ADDEND64` imports with signed addends (−8, +16, +0x10000);
- 4096 fixups across two 16 KiB `__DATA` pages: 3000 binds (one per import)
  and 1096 rebases;
- a mix of direct, two-hop re-export, TLV, absolute, weak-from-uncached,
  flat-lookup and weak-lookup imports.

It checks the following:

- `ios27_cache_bind_image` writes **all 4096 slots exactly**, at an
  arbitrary base and slide.
- A single required-missing import refuses everything, and the copy and the
  census stay cleared.
- A chain that runs off its page is refused, and the copy is unchanged.
- Next to the live cache, the loader takes the uncapped path: 4096 fixups,
  2500 imports bound, a bound slot that dereferences to the cache's bytes,
  the last rebase pointing into the loaded client, and exec withheld.

`dyld-shared-cache-crosscheck` checks that the Python chain walker finds
the same 3000 imports, 3000 bind sites and 1096 rebases. It also checks
that the CLI `--load-client` reports `4096 fixups (uncapped)`. All
pre-existing chained-fixup suites pass, including under ASan and UBSan.

Measured 2026-11-29:

- x86_64 Clang and GCC: 63/63.
- [qemu lane](qemu-arm64-lane.md): 47/47, with the live huge-client load
  running there.
- ASan: the huge client is bound in-buffer; the live load is skipped
  because of ASan's shadow memory, as in 27k.
