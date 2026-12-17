# ios-27 | capability progress

snapshot: 2026-10-29 · baseline: `d324a591aa92`

![capability gate dashboard](progress.svg)

**counting rule:** these are individually declared, curated research milestones, **not percentages of full iOS compatibility**. A green gate means there is documented source/test-fixture evidence in this repository, not that Apple code works or that the Galaxy S25+ has been tested. The numerator can change only after evidence-backed review; adding code files alone never completes a gate.

| capability | documented gates | gate coverage |
| --- | ---: | ---: |
| mach-o and native arm64 | 6/8 | 75.0% |
| dyld and image loading | 20/24 | 83.3% |
| mach ipc and darwin calls | 5/8 | 62.5% |
| objective-c swift and system libraries | 10/14 | 71.4% |
| apple graphics and liquid glass | 0/4 | 0.0% |
| official system ui and apps | 0/4 | 0.0% |
| android deployment and isolation | 0/4 | 0.0% |

## realistic technical ceiling

- **demonstrated:** SDK-free, reviewed, linked ARM64 Darwin executable and dylib fixtures can be parsed, mapped and executed under narrow native ABI conditions; synthetic Mach IPC works in bounded in-process tests.
- **plausible research direction, not delivered:** a progressively wider compatibility environment for selected native Darwin software, requiring a real process boundary, more dyld and ABI support, trustworthy isolation and on-device validation.
- **unproven full target:** Apple's genuine iOS 27 SpringBoard, UIKit/SwiftUI, Liquid Glass, frameworks and apps over Android. No complete Apple system UI, Apple services, arm64e environment or graphics pipeline has been shown to run. No honest overall percentage or guaranteed upper limit can be inferred.

## milestone ledger

### mach-o and native arm64

- [x] bounded arm64 macho parsing ([evidence](../docs/architecture.md))
- [x] fat binaries and dylib inventory ([evidence](../docs/architecture.md))
- [x] compiler-linked mh_execute fixture ([evidence](../docs/phase16a-linked-native-execution.md))
- [x] multisegment pc-relative native execution ([evidence](../docs/phase17a-native-multisegment-execution.md))
- [ ] general darwin process startup and stack abi
- [ ] native device validation on 4k/16k hardware
- [x] transactional ARM64 multi-object relocations and native cross-object calls ([evidence](../docs/phase19d-relocation-linker.md))
- [x] bounded compiler-produced ARM64 LC_MAIN argv/envp/apple stack and guard-page fixture ([evidence](../docs/phase19a-startup.md))

### dyld and image loading

- [x] guest-virtual dyld install paths ([evidence](../docs/phase8-native-images.md))
- [x] bounded export trie parsing ([evidence](../docs/phase14c-dyld-symbols.md))
- [x] classic bind planning ([evidence](../docs/architecture.md))
- [x] limited unauthenticated chained fixups ([evidence](../docs/phase16b-chained-import-addend-validation.md))
- [x] linked cross-image dylib fixture ([evidence](../docs/phase17b-linked-multiimage.md))
- [ ] dyld shared cache and closures
- [x] bounded C dyld shared cache reader and slide-info v2/v3/v5 rebasing, cross-checked against the Python audit (phase27b) ([evidence](../docs/phase27b-dyld-shared-cache.md))
- [x] native C dyld cache mapping at fixed addresses with in-place slide, no executable pages, /proc/self/maps verified (phase27d) ([evidence](../docs/phase27d-cache-mapping.md))
- [x] C export-trie lookup and dyld-style re-export symbol resolution across cached images, cross-checked against the Python resolver (phase27e) ([evidence](../docs/phase27e-cache-exports.md))
- [x] standalone image chained imports bound to slid dyld cache addresses through cached reexports, all-or-nothing, cross-checked against the Python bind census (phase27f) ([evidence](../docs/phase27f-cache-binding.md))
- [x] C binder detects and refuses imports resolving into zero-filled simulator host-library code, matching the Python audit classification (phase27g) ([evidence](../docs/phase27g-host-placeholders.md))
- [x] arm64e authenticated chained binds against the dyld cache signed with process keys, and bound addresses verified inside the live non-executable cache mapping (phase27h) ([evidence](../docs/phase27h-signed-live-binding.md))
- [x] self, main-executable, flat and weak-coalesced lookup ordinals bound against the client and its cached dependencies (phase27i) ([evidence](../docs/phase27i-special-ordinals.md))
- [x] thread-local chained imports bound to slid __thread_vars TLV descriptors, descriptor placement enforced; TLV runtime not implemented (phase27j) ([evidence](../docs/phase27j-tlv-binds.md))
- [x] standalone client loaded beside the live dyld cache mapping with all chained fixups applied at its runtime base, exec withheld, /proc/self/maps verified (phase27k) ([evidence](../docs/phase27k-client-load.md))
- [x] uncapped C import census sharing the binder's resolution rules, cross-checked against the Python resolver; real-input comparison tool and opt-in CTest (phase27l) ([evidence](../docs/phase27l-import-census.md))
- [x] uncapped chained fixup walk and all-or-nothing apply; cache binding and client loading for images past the 256-entry plan, ADDEND64 imports (phase27m) ([evidence](../docs/phase27m-uncapped-binding.md))
- [x] explicit, validated replacements for host-placeholder imports in the C census and uncapped binder, called through bound slots; CLI coverage probe (phase27n) ([evidence](../docs/phase27n-placeholder-overrides.md))
- [ ] C import census agrees with the Python resolver on real Simulator SpringBoard inputs
- [ ] arm64e authenticated fixups and abi
- [x] compiler-produced arm64e authenticated pointer relocations with transactional process-key signing (phase27a) ([evidence](../docs/phase27a-arm64e-pac.md))
- [x] arm64e chained fixup formats ARM64E/USERLAND/USERLAND24 decoded and applied with process-key signing on synthetic images (phase27c) ([evidence](../docs/phase27c-arm64e-chained-fixups.md))
- [ ] general real ios framework loading
- [x] special ordinal bindings and dependency finalization plan ([evidence](../src/images.c))

### mach ipc and darwin calls

- [x] task-local mach port rights and send-once ([evidence](../docs/phase16c-send-once-forwarding.md))
- [x] complex messages with bounded descriptors ([evidence](../docs/phase17c-mach-lifecycle.md))
- [x] synthetic dead-name observation and teardown ([evidence](../docs/phase17c-mach-lifecycle.md))
- [x] bounded OOL descriptor and receive sequence trailers ([evidence](../docs/phase18c-mach-sets-and-trailers.md))
- [ ] mach interface generator service parity
- [ ] real darwin syscall and libsystem compatibility
- [ ] concurrent service lifecycle under real processes
- [x] task-local threads, exception messages and bounded guest VM copy ([evidence](../docs/phase19c-mach-compat.md))

### objective-c swift and system libraries

- [ ] libobjc dispatch and runtime lifecycle
- [ ] swift runtime and metadata interoperability
- [ ] libsystem pthread workqueue and signals
- [ ] foundation and app bootstrap
- [x] standalone compiler-produced ObjC2 metadata parsing ([evidence](../docs/phase19e-architecture.md))
- [x] standalone host class registration, lookup, initialization and dispatch ([evidence](../docs/phase19e-architecture.md))
- [x] bounded host-only Darwin libSystem guest trap model ([evidence](../docs/phase19e-architecture.md))
- [x] standalone Clang-generated ObjC2 metadata graphs and transactional registration (phase20a) ([evidence](../docs/phase20a-objective-c-metadata.md))
- [x] bounded native host ObjC message dispatch and compiled ARM64 Darwin entrypoints (phase20b) ([evidence](../docs/phase20b-dispatch.md))
- [x] host-only Objective-C retain, weak and autorelease ownership with compiled fixtures (phase20c) ([evidence](../docs/phase20c-ownership.md))
- [x] bounded host-native threading, synchronization and TLS with Darwin callsite fixture (phase20d) ([evidence](../docs/phase20d-threading.md))
- [x] bounded Darwin-numbered userspace calls and capability-backed guest file descriptors (phase20e) ([evidence](../docs/phase20e-services.md))
- [x] host-backed FIFO condition-variable semantics with compiled stress fixtures (phase21g) ([evidence](../docs/phase21g-design.md))
- [x] generation-safe host synchronization-object teardown under cancellation (phase21h) ([evidence](../docs/phase21h-lifecycle.md))

### apple graphics and liquid glass

- [ ] metal to android gpu api integration
- [ ] iosurface sharing and display integration
- [ ] coreanimation compositor bridge
- [ ] real liquid glass framework rendering

### official system ui and apps

- [ ] launchd backboardd and frontboard services
- [ ] genuine springboard launch
- [ ] apple lock screen and control center
- [ ] genuine ios application lifecycle

### android deployment and isolation

- [ ] galaxy s25+ physical on-device test
- [ ] untrusted guest process isolation
- [ ] android input audio and permission integration
- [ ] stable system ui overlay without boot modification

## maintenance and verification

Edit `docs/progress.json` only when adding/removing a specifically defined gate or when new evidence establishes completion. Completed gates need a real repository evidence path; registered CTest names are checked where specified. Run `timeout 15s python3 tools/progress.py` to regenerate this page and the SVG. Run `timeout 15s python3 tools/progress.py --check` to reject stale results. A passing generator check does not execute native code; the existing x86_64 and ARM64 CTest workflows remain necessary.

The baseline starts on 2026-10-28; no earlier percentages have been invented. The status table is a declared-gate ledger, not an extrapolation of how long the final project will take.
