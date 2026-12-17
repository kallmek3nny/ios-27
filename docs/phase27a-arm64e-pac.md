# phase 27a: arm64e authenticated pointers from compiler objects

**Result:** genuine upstream Clang 20 arm64e MH_OBJECTs are linked, every
`ARM64_RELOC_AUTHENTICATED_POINTER` slot is signed with the running
process's own pointer-authentication keys, and the arm64e code then
authenticates those pointers natively (`pacibsp`/`retab`, `blraaz`,
`autib`, `autda`, `autdb`). Forged signatures fault.

**Not delivered:** arm64e chained fixups (`DYLD_CHAINED_PTR_ARM64E*`), the
shared cache's `AUTH`/`AUTH_CONST` mappings, Apple-built arm64e binaries,
C++/ObjC/Swift discrimination policy, Apple's kernel key management, or any
Apple framework execution. The iOS 27.0 Simulator runtime this project
inventories is plain arm64, so this phase does not unblock it directly.

## why this works on Linux

arm64e's pointer authentication is an Armv8.3 architectural feature
(FEAT_PAuth), not an Apple-only mechanism. Linux enables the APIA, APIB,
APDA and APDB keys for every AArch64 user process and randomizes them at
`exec`. A loader running in that process can therefore sign pointers with
`PACIA/PACIB/PACDA/PACDB` and the arm64e code's `AUT*`/`BLRA*` instructions
verify them with the same keys. No key is read, chosen or exported, and a
signed image is only valid inside the process (and its forks) that signed
it.

## pipeline

| step | API | guarantee |
| --- | --- | --- |
| decode | `ios27_arm64e_decode_object_slot` | object slot encoding: bit 63 = 1, bits 62..51 = 0, key 50..49, address diversity 48, discriminator 47..32, signed addend 31..0; anything else is refused |
| link | `ios27_arm64e_link_objects` | phase 19d linker in arm64e mode: requires `cpusubtype == 0x80000002` (ARM64E + ptrauth ABI v0) on every object, also accepts `__DATA,__const`, writes each auth slot as its UNSIGNED resolved address and records a signing request; all-or-nothing |
| sign | `ios27_arm64e_sign_image` | preflights every slot (aligned, in bounds, distinct, holds exactly its planned target, target inside the image), computes the modifier (`discriminator`, or `ptrauth_blend_discriminator(slot address, discriminator)`), then writes all signatures or none |
| seal | caller | RX text, R constants, RW data, i-cache flush, then call the entry |

`ios27_arm64e_sign_image_with` takes an injectable signer so the
transaction rules are tested on x86_64 with a deterministic fake signer.
The hardware signer uses `.inst` encodings with fixed x16/x17 operands, and
refuses to run unless `AT_HWCAP` reports `HWCAP_PACA`.

The arm64-only `ios27_darwin_link_objects` contract is unchanged: it still
refuses arm64e objects and every authenticated relocation.

## fixtures

`tests/fixtures/phase27a-arm64e-consumer.c` and `-provider.c` are original
SDK-free C compiled with `--target=arm64e-apple-macos14 -fptrauth-calls
-fptrauth-returns -fptrauth-intrinsics`. The consumer's eight initializers
produce eight distinct relocation encodings:

| slot | key | discriminator | address diversity | addend | target |
| --- | --- | --- | --- | --- | --- |
| `plain_table[0]` | IA | 0 | no | 0 | `provider_add` |
| `plain_table[1]` | IA | 0 | no | 0 | `provider_mul` |
| `custom_ib` | IB | 0x5a5a | no | 0 | `provider_mul` |
| `custom_ia_addr` | IA | 0x42 | yes | 0 | `provider_add` |
| `custom_da` | DA | 0x1234 | no | 0 | `provider_seed` |
| `custom_db_addr` | DB | 0x77 | yes | 0 | `provider_seed` |
| `custom_da_addend` | DA | 0x0bad | no | 8 | `provider_values + 8` |
| `const_table[0]` (`__DATA,__const`) | IA | 0 | no | 0 | `provider_sub` |

The entry returns `0x2740` only if every pointer authenticated.

## tests

| CTest | runs on | covers |
| --- | --- | --- |
| `arm64e-auth-relocations` | x86_64 and AArch64 | encoding decode, both 4K and 16K layouts, exact plan contents and cross-object target identities, arm64 linker still refuses arm64e, arm64/arm64e mixtures refused, seven object mutations (auth bit, reserved bit, `r_length`, `r_pcrel`, misalignment, ptrauth ABI v1, missing ABI flag) leave output and plan untouched, ten signer-transaction failures roll back, re-signing refused |
| `arm64e-pac-native` | AArch64 Linux with FEAT_PAuth, else skip (77) | link into a real mapping, sign with process keys, seal, execute; a second mapping re-signs address-diverse slots; four forged cases must fault in a child: wrong discriminator, unsigned pointer, IB pointer signed with IA, DB pointer signed without address blend |

Forged cases are chosen so the forged signature is provably different from
the correct one in that process, so the expected fault cannot be masked by
a PAC collision.

## measured evidence (2026-11-25)

| environment | `arm64e-auth-relocations` | `arm64e-pac-native` |
| --- | --- | --- |
| Ubuntu 24.04 x86_64, Clang 20.1.2 fixtures | pass | skip (not AArch64) |
| [qemu-user lane](qemu-arm64-lane.md), `-cpu max` (emulated FEAT_PAuth + FEAT_FPAC) | pass | **pass**: entry `0x2740`, 8/8 slots carried non-zero PACs, all 4 forgeries killed by SIGILL |
| `ubuntu-24.04-arm` CI | not yet run | not yet run; requires a PAC-capable runner CPU |
| Galaxy S25+ | not run | not run |

The qemu result is emulation. Real PAC hardware evidence must come from the
ARM64 CI workflow `.github/workflows/phase27a-arm64e-pac.yml` or a device.

## reproduce

```sh
sudo apt-get install clang-20 lld-20      # Clang >= 19 is required for -fptrauth-calls
cmake -S . -B build -DIOS27_BUILD_TESTS=ON -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel 2
ctest --test-dir build -R arm64e --output-on-failure
tools/qemu-arm64-ctest.sh                 # emulated AArch64 with PAC
```

Without a PAC-capable Clang, CMake prints `Phase27a: skipped` and neither
test is registered.
