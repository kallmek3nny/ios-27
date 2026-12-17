# phase 27h: arm64e signed binds and binding against the live cache mapping (C)

**Result:** the phase 27f binder now covers arm64e clients and the
in-process cache mapping from [phase 27d](phase27d-cache-mapping.md).

- An arm64e client (`DYLD_CHAINED_PTR_ARM64E_USERLAND` and the other
  [phase 27c](phase27c-arm64e-chained-fixups.md) formats) is bound with
  `ios27_cache_bind_apply_signed`. Each authenticated bind slot gets the slid
  cache address signed with its own key, address diversity and
  discriminator, using the slot's runtime address. A weak import that is
  missing stays an unsigned 0, and the unsigned entry point refuses
  authenticated slots.
- An arm64e client is refused against an arm64 cache. An arm64 client may
  bind against either.
- `ios27_cache_bind_check_mapped` confirms a plan against a live
  `ios27_cache_map` result. The slide must match, and every used,
  resolved, non-absolute address must fall inside a mapped region.

**Not delivered:** calling anything at a bound address (the cache pages stay
non-executable), loading the client itself into memory (added in phase 27k), TLV or
special-ordinal binds (added later in phases 27j and 27i), and any real Apple cache or device. The CLI only signs
with this process's hardware PAC keys. Without `FEAT_PAuth` it reports the
plan and refuses to apply, and it never uses a substitute signer.

## CLI

```sh
./build/ios27 cache-info dyld_shared_cache_arm64 --images 0 \
    --bind-image client.dylib --map --slide 0x4000000
# bind-plan: imports=7 used=6 resolved=4 weak_missing=2 missing=0 unsupported=0 host_placeholder=0 slide=0x4000000
# bind-apply: 8 chained slots in a private copy ...
# map: 4 regions, 81920 bytes at slide 0x4000000, 6 rebases, /proc/self/maps verified, no executable pages
# bind-live: 3 bound addresses inside the live mapping
```

## tests

`dyld-shared-cache` covers the following.

- **arm64e signing:** an arm64e build of the phase 27f client has four
  authenticated binds (IA with address diversity, IB, DA blended, and DB on a
  weak import that is missing), three plain binds, one with an addend, and a
  rebase. The arm64 parser refuses it, the unsigned apply and a missing
  signer leave the copy unchanged, and the signed apply writes exactly the
  expected values. With the deterministic signer it makes exactly 3 signer
  calls, which shows the weak slot is not signed. With hardware PAC it
  matches independent `PACIA`/`PACIB`/`PACDA` signatures.
- **live mapping:** on arm64 v2 and arm64e v5 caches mapped at slide
  `0x4000000`, the binder checks the following.
  - 3 bound addresses are inside the mapping.
  - The 16 bytes at each one in the live mapping match the cache file at the
    unslid offset.
  - A write to a bound target faults.
  - A plan for slide 0 is refused against the mapping.
  - Once unmapped, the plan no longer validates.
- **refusals:** an arm64e client against an arm64 cache.

`dyld-shared-cache-crosscheck` runs `--bind-image … --map --slide` end to
end through the CLI.

Measured 2026-11-29 on x86_64 with GCC and Clang. There the hardware PAC
case is skipped (no PAuth). Under ASan the live-mapping case is skipped,
because ASan's shadow memory occupies the preferred region, and the rest
passes clean. Under the [qemu lane](qemu-arm64-lane.md) (46/46) qemu
emulates PAuth, so the hardware-signer case runs there. That is emulated
evidence, not PAC hardware evidence. No ARM64 CI or device run yet.
