# phase 27c: arm64e chained fixups with process-key signing

**Result:** the chained-fixup engine now decodes Apple's three userland
arm64e pointer formats and applies them through the
[phase 27a](phase27a-arm64e-pac.md) signer, so authenticated rebases and
binds carry real signatures from this process's keys. A loaded arm64e
image's own `braaz`, `braa`, `autda` and `autdb` instructions accept them,
and forgeries fault.

| format | value | rebase target | bind ordinal |
| --- | ---: | --- | --- |
| `DYLD_CHAINED_PTR_ARM64E` | 1 | preferred VM address (43 bits) | 16 bits |
| `DYLD_CHAINED_PTR_ARM64E_USERLAND` | 9 | runtime offset | 16 bits |
| `DYLD_CHAINED_PTR_ARM64E_USERLAND24` | 12 | runtime offset | 24 bits |

All three use an 11-bit `next` with an 8-byte stride. Bit 62 marks a bind
and bit 63 an authenticated pointer. Authenticated targets are always
32-bit runtime offsets. Plain rebases keep their `high8` tag in bits
56..63, and plain binds carry a signed 19-bit addend on top of the import's
`DYLD_CHAINED_IMPORT_ADDEND` addend.

**Not delivered:** `ARM64E_KERNEL` (7), `ARM64E_FIRMWARE` (10),
`ARM64E_SHARED_CACHE` (13) and the 32-bit formats; Apple-linked arm64e
images; and any real device or ARM64 CI evidence. The fixture is
synthetic: no linker available to this project emits arm64e chained
fixups. LLVM `ld64.lld` 20 refuses `-fixup_chains` for arm64e, and building
Apple's open-source ld64 was not possible in this environment.

## API ([include/ios27/chained.h](../include/ios27/chained.h))

| call | contract |
| --- | --- |
| `ios27_chained_parse_arm64e` | requires an arm64e image (`cpusubtype & 0xff == 2`); accepts only formats 1/9/12; 8-byte-aligned page starts; bind zero bits clear and ordinals in range; every rebase inside the image; plan cleared on failure |
| `ios27_chained_apply_signed` | `ios27_chained_apply` plus signing: modifier uses the slot's runtime address `load_base + (segment vmaddr − image base) + offset`; a missing weak authenticated import stays an unsigned NULL; tagged rebases must leave the top byte free; all-or-nothing |
| `ios27_chained_parse` / `ios27_chained_apply` | unchanged arm64 contract: every arm64e format and every authenticated patch is still refused |

`ios27_chained_patch` gained `is_auth`, `format`, `bind_addend`, `high8`
and `auth`. Arm64 plans leave them zero.

## tests

| CTest | runs on | covers |
| --- | --- | --- |
| `dyld-chained-arm64e` | x86_64 and AArch64 | for each of the formats 1, 9 and 12: six fixups across two DATA pages (IA auth bind, address-blended IA auth rebase, `high8`-tagged plain rebase, plain bind with −4 addend over a +16 import addend, DA auth rebase, address-blended DB auth bind) decoded field by field; exact applied values under a deterministic signer; only those six slots change; the arm64 parser and unsigned applier refuse; a strong-import resolver failure rolls back; 10 refusals (arm64 image, `PTR_64_OFFSET`, `ARM64E_KERNEL`, format 1 given an offset, zero bits for 16- and 24-bit ordinals, ordinal range, auth rebase outside the image, `next` escaping the page, 4-byte page start) |
| `dyld-chained-arm64e-native` | AArch64 Linux with FEAT_PAuth, else skip (77) | for all three formats: map, sign with the process keys, seal and call six hand-assembled arm64e entries (`braaz` into a host function through a signed bind, `braa` with an address-blended modifier, `autda`, `autdb` with a blend, a plain bind, and a TBI-tagged load); five forgeries must fault in a child: wrong discriminator, unsigned pointer, missing address blend, wrong key, wrong blended discriminator |

Each forgery is checked to differ from the correct signature in that
process, so a PAC collision cannot hide the fault.

## measured evidence (2026-11-25)

| environment | `dyld-chained-arm64e` | `dyld-chained-arm64e-native` |
| --- | --- | --- |
| Ubuntu 24.04 x86_64 | pass | skip |
| [qemu-user lane](qemu-arm64-lane.md) `-cpu max` | pass | **pass**: 3 formats × 6 entries correct; 5/5 forgeries killed by SIGILL |
| `ubuntu-24.04-arm` CI / Galaxy S25+ | not run | not run |
