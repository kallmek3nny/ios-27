# ios-27

[capability progress and realistic ceiling](docs/PROGRESS.md) · [audited technical ceilings](docs/CEILINGS.md) · [live main/branch status](docs/repo-status.json)

## merged engineering workstreams (automatic)

![phase 20–22 merged PR delivery percentage](docs/phase-delivery.svg)

<sub>This percentage counts source-bearing agent workstreams **merged into main** out of a fixed 20-workstream phase 20–22 plan. Purple means open PRs. It does **not** measure how much of real iOS works. [Evidence and per-phase details](docs/DELIVERY.md).</sub>

## recent development

![live engineering progress from merged and active agent code](docs/engineering.svg)

<sub>the activity chart reads real merged PR source diffs and unmerged branches. these are engineering changes, not verified Apple API coverage. [source details](docs/BRANCHES.md).</sub>

## sampled compatibility blocks

![system library and runtime capability blocks](docs/blocks.svg)

[api block explorer and technical ceilings](docs/BLOCKS.md) · [live agent branch diffs](docs/BRANCHES.md) · [interactive detailed breakdown](docs/blocks.html)

![evidence-backed subsystem progress](docs/progress.svg)

**Development status:** check [verified capability progress](docs/PROGRESS.md), [live main provenance](docs/repo-status.json), and [technical ceilings](docs/CEILINGS.md). The legacy [HANDOFF.md](HANDOFF.md) may describe older phases; verify against the latest merged main.

The [Android runtime host](docs/android-runtime-host.md) builds an installable
APK (`org.ios27.host`) and runs real Apple iOS 27.0 (`24A434`) ARM64 simulator
processes natively in unrooted userspace on a Samsung Galaxy S25+ (Snapdragon 8
Elite / Adreno 830 Vulkan 1.4) via Darling + `mtlvk` (`metal2vulkan`). Build the
host APK with `android/gradlew.bat -p android :app:assembleDebug` on Windows or
`bash android/gradlew -p android :app:assembleDebug` on Linux.

**Verified on Samsung Galaxy S25+ (`SM-S936U1`, unrooted Android userspace):**
- Full `launchd_sim` + `backboardd` + `SpringBoard` + `PosterBoard` + `chronod` + `runningboardd` boot to the real iOS 27 Home Screen.
- **Adreno 830 Vulkan Metal GPU acceleration** via `mtlvk` (lazy VRAM render-target promotion) + universal `com.apple.metal.simulator.*` routing (`metalhostd`).
- **Live 3D Liquid Glass Mercury wallpaper** (`MercuryPosterExtension`), refractive Liquid Glass dock/Search pill, Dynamic Island, live `CalendarWidgetExtension`, Control Center, Settings, and MobileSafari/WebKit extension processes (`WebContent`, `Networking`, `GPU`).
- **Native networking & DNS** via Android-safe `PF_ROUTE`, `Network.framework` socket options/ioctls (`SIOCGCONNINFO64`, `TCP_INFO`, `SIOCGIFFUNCTIONALTYPE`, LQM), and the Android DNS bridge (`A`, `AAAA`, and `HTTPS`/`SVCB` handling).
- **60 FPS triple-buffered touch, keyboard, and audio** in `NativeFrameActivity` (`FrameRing`, `TouchStream`, `GuestKeyboard`, `GuestAudio`).

Experimental ARM64 Darwin/iOS **userspace compatibility research** on Android/Linux, with the Samsung Galaxy S25+ as a target. This project does not install iOS, bypass Android verified boot, or alter the device boot chain.

## Phase 27c: arm64e chained fixups

`ios27_chained_parse_arm64e` and `ios27_chained_apply_signed` handle the
`DYLD_CHAINED_PTR_ARM64E`, `_USERLAND` and `_USERLAND24` formats:
authenticated rebases and binds are signed with this process's PAC keys,
and hand-assembled arm64e code (`braaz`, `braa`, `autda`, `autdb`)
authenticates them natively under the emulated lane. The fixture is
synthetic because no available linker emits arm64e chained fixups. See
[docs/phase27c-arm64e-chained-fixups.md](docs/phase27c-arm64e-chained-fixups.md).

## Phase 27b: dyld shared cache reader (C)

`ios27 cache-info <dyld_shared_cache_arm64> [--images N] [--validate-slide]`
reads a modern split cache (main + `.NN` subcaches) read-only, and the
library validates and applies slide info v2/v3/v5 to a private copy, signing
arm64e auth rebases with the phase 27a PAC signer. It agrees with
`tools/apple-cache-audit.py` on a shared fixture. `--map [--slide ADDR]` (phase 27d) maps the cache at its preferred
addresses with `MAP_FIXED_NOREPLACE`, rebases in place, seals it without
`PROT_EXEC`, verifies `/proc/self/maps` and releases it. Use `--image-info PATH`
to locate an embedded Mach-O by install name, and `--image-deps PATH` to report
its direct dependencies and exact cache matches. Add `--patch-info`
to validate the v4 patch-table header and array spans and report their counts.
`--validate-patches` also checks the records' array indices, export names
and GOT offsets. Use `--patch-image PATH` to inspect counts for one image by
its install name. `--resolve PATH SYMBOL` (phase 27e) looks a symbol up the way
dyld would for a client of that image, through explicit and implicit
re-exports, and prints the provider and unslid address. `--bind-image FILE
[--slide ADDR]` (phase 27f) binds a standalone image's chained imports to
cache addresses in a private copy; nothing is executed. Imports that land in
the Simulator's zero-filled host libraries are reported as `host-placeholder`
and refused (phase 27g). arm64e clients get their authenticated binds signed
with this process's PAC keys, and `--bind-image FILE --map` also checks the
bound addresses against the live mapping (phase 27h). Self, main-executable,
flat and weak-lookup ordinals are bound too, searching the client and its
direct dependencies (phase 27i). Thread-local imports bind to their provider's
TLV descriptor; the TLV runtime itself is not implemented (phase 27j).
`--map --load-client FILE` (phase 27k) loads the client next to the live cache
with every fixup applied and no executable pages. `--census FILE` (phase 27l)
classifies every import of a real-sized image; `tools/cache-import-census.py`
compares it with the Python resolver on your Simulator inputs. Images past
the old 256-import/256-fixup plan limit now bind and load through an uncapped
chain walk (phase 27m). Host-placeholder imports can be bound to explicit
replacements, such as the platform-memory bridge's routines;
`--override-names` probes how much a list would cover (phase 27n).
[Cache reader and patch-table inspection](docs/phase27b-dyld-shared-cache.md) ·
[Native cache mapping](docs/phase27d-cache-mapping.md) ·
[Cached export resolution](docs/phase27e-cache-exports.md) ·
[Binding against the cache](docs/phase27f-cache-binding.md) ·
[Host placeholders](docs/phase27g-host-placeholders.md) ·
[Signed and live binding](docs/phase27h-signed-live-binding.md) ·
[Special ordinals](docs/phase27i-special-ordinals.md) ·
[TLV binds](docs/phase27j-tlv-binds.md) ·
[Client load](docs/phase27k-client-load.md) ·
[Import census](docs/phase27l-import-census.md) ·
[Uncapped binding](docs/phase27m-uncapped-binding.md) ·
[Placeholder overrides](docs/phase27n-placeholder-overrides.md)

## Phase 27a: arm64e pointer authentication

Genuine Clang 20 **arm64e** objects are linked with their
`ARM64_RELOC_AUTHENTICATED_POINTER` slots signed by the running process's own
PAC keys (`PACIA/PACIB/PACDA/PACDB`); the arm64e code then authenticates them
natively and forged signatures fault. Passed under the emulated
`-cpu max` lane; real PAC hardware CI and device runs are still pending.
arm64e chained fixups and Apple-built arm64e binaries are not supported.
See [docs/phase27a-arm64e-pac.md](docs/phase27a-arm64e-pac.md).

## Emulated ARM64 lane for x86_64 developers

`tools/qemu-arm64-ctest.sh` cross-builds for AArch64 Linux and runs CTest
under qemu-user (`-cpu max`, emulated pointer authentication). It is a
pre-push convenience, **not** ARM64 CI or device evidence; see
[docs/qemu-arm64-lane.md](docs/qemu-arm64-lane.md) for the measured result
and the seccomp/exec-dependent tests it must exclude.

## Device safety first

This is a **userspace-only** experiment. On modern Samsung firmware, DirtyFrag documents an Odin/download-mode **D2** restriction in some lock-screen configurations. No step here depends on DirtyFrag, root, bootloader access, a boot-chain change, or partition writes. Root is never required.

**Do not attempt a system/bootloader flash** as part of this project. Read [the safety and architecture notes](docs/architecture.md).

## Milestones

Phase 2 adds a tiny Darwin ARM64 syscall probe. It recognizes a handful of instructions and can interpret carefully constructed Mach-O fixtures that invoke getpid/getuid or virtual exit. It denies filesystem and Mach operations, has a strict instruction limit, and cannot run real iOS frameworks. This is a test harness, not an iOS 27 port.

## Phase 6: classic dyld pointer bindings

The `binds` command inventories regular classic dyld **pointer** binds in
a thin or universal ARM64 Mach-O image without modifying it:

```sh
./build/ios27 binds /path/to/arm64-macho
```

A separate library API parses classic regular dyld bind opcodes, validates
segment protection and file offsets, and resolves exports from an explicitly
provided resolver. It only applies pointer fixes to a **caller-owned in-memory
copy**, staging all writes to avoid partial updates.

On ARM64 Linux CI, a **synthetic** Mach-O consumer branches through a
resolved pointer to a **separate native ARM64 synthetic library function**,
returning 42 without CPU emulation. This does not execute an actual iOS app.

Not supported: dyld chained fixups, rebase streams, weak and lazy binding,
dyld shared caches, ARM64e pointer authentication, Mach/XNU dependencies,
UIKit, CoreAnimation, Liquid Glass or SpringBoard. The project neither reads
nor flashes Android boot partitions.

## Phase 5: dyld export trie / symbol discovery

New `symbols` support decodes the on-disk dyld export trie for thin or
universal ARM64 Mach-O files. It lists exported names and image-relative
offsets, identifies re-exports by dependent dylib ordinal, and tracks
stub/resolver exports.

```sh
./build/ios27 symbols /path/to/legitimate-unencrypted-arm64-macho
```

Decoding symbol metadata does **not** perform rebases, bind fixups, map dyld
shared caches, authenticate `arm64e` pointers, load Apple frameworks or run
official SpringBoard. Next up: native synthetic dylib image loading and
binding with executable tests, isolated from Android files.

## Phase 4: native dyld path groundwork

A new dependency-free resolver maps Apple's `@loader_path`,
`@executable_path`, and `@rpath` install-name expressions into guest-virtual
candidate paths. This is pure string processing: it never accesses host
filesystems or interprets/emulates CPU instructions.

```sh
./build/ios27 resolve-dyld '@rpath/UIKit.framework/UIKit' \
  '/Applications/Demo.app/Demo' '/Applications/Demo.app/Demo' \
  '/System/Library/Frameworks'
```

Only path resolution is implemented, not dyld loading, rebases, chained binds,
imports, exports, shared-cache mapping, code-signature validation, or actual
iOS framework execution.

## Phase 3: audit real framework dependencies

The new `audit-ios` command accepts thin ARM64 and universal FAT/FAT64
Mach-O files and lists direct dynamic-library imports such as UIKit and
private frameworks. It is read-only and runs without root. It does **not**
execute Apple binaries or make their libraries available.

```sh
./build/ios27 audit-ios /path/to/legitimately-obtained-unencrypted-Mach-O
```

The official iOS system UI needs a real dyld, Mach/XNU services, runtime
frameworks, CoreAnimation/Metal graphics bridging and SpringBoard services.
See [the official UI roadmap](docs/official-ios-ui-roadmap.md).

## First milestone

Build a native, dependency-free **Mach-O 64-bit ARM64 inspector** with strict bounds checks, then a deliberately restricted **freestanding execution proof of concept** for hand-written ARM64 test images with no iOS frameworks, dyld, system calls, or runtime dependencies.

A functioning iOS 27 SpringBoard, Apple services, App Store apps, and graphics framework are **not** implemented. Root is not needed for inspection and should not be assumed to make iOS binaries compatible.

## Build

Requires CMake 3.16+ and a C11 compiler. On Android, use an ARM64 native toolchain (such as Termux clang); on other platforms, inspection and parser tests work, but execution is ARM64-only.

```sh
cmake -S . -B build -DIOS27_BUILD_TESTS=ON
cmake --build build
ctest --test-dir build --output-on-failure
./build/ios27 inspect path/to/arm64-binary
./build/ios27 probe-darwin path/to/synthetic-test-macho
./build/ios27 audit-ios path/to/arm64-or-fat-macho
```

On Linux/Android, CMake also builds the SDK-free startup fixtures before
CTest runs. The tests use absolute fixture paths, so the build directory may
be outside the checkout and may contain spaces. For example, on Linux:

```sh
cmake -S . -B "/tmp/ios27 external build" -DCMAKE_BUILD_TYPE=Debug -DIOS27_BUILD_TESTS=ON
cmake --build "/tmp/ios27 external build" --parallel 2
ctest --test-dir "/tmp/ios27 external build" --timeout 30 --output-on-failure
```

For trusted freestanding fixtures on ARM64 Linux, `run-contained` adds a
supervised child with a one-second deadline:

```sh
./build/ios27 run-contained ./build/phase15a-executable --unsafe
```

The exec variant starts the trusted helper in a fresh address space:

```sh
./build/ios27 run-exec ./build/ios27-loader ./build/contained-phase19a-process --unsafe
```

Both commands require native ARM64 Linux and reviewed SDK-free fixtures.
The helper path must name this project's own trusted `ios27-loader` build.
Optional `--timeout-ms`, `--arg`, `--env` and `--apple` pairs after `--unsafe`
configure the deadline and explicit guest startup vectors. See the
[exec CLI example](docs/exec-guest-loader.md#api) for the full startup workload.

See [contained native process execution](docs/contained-native-process.md)
for the API, syscall restrictions, outcomes, and host requirements. The
[exec guest loader](docs/exec-guest-loader.md) variant runs the same
fixtures in a fresh address space instead of a fork.

The separate [native service bridge](docs/native-service-bridge.md) helper
connects an SDK-free compiler-produced Mach-O fixture to bounded virtual
file, memory and Darwin-numbered userspace services:

```sh
./build/ios27 run-exec ./build/ios27-services-loader ./build/service-bridge-executable --unsafe
```

This uses an explicit research callback table, not Apple's libSystem ABI
or Darwin syscall translation. The regular helper does not expose the table.

The [named service shim](docs/named-service-shim.md) also lets a separately
compiled four-argument client call fourteen declared Darwin-named functions with
ordinary C buffers. The services helper binds a validated private data record;
that client uses no fifth entry argument:

```sh
./build/ios27 run-exec ./build/ios27-services-loader ./build/service-shim-executable --unsafe
```

See [docs/architecture.md](docs/architecture.md) for design and limitations. Avoid running untrusted Mach-O code: execution is intended only for deliberately constructed local test fixtures. Child supervision contains faults and loops but does not provide an untrusted-code sandbox.
