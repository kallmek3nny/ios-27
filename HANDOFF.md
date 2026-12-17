# ios-27 development handoff | phase 14 fallback complete -> phase 15

**Updated:** 2026-12-04 (Galaxy S25+ device test and diagnostic capture)
**Repo:** https://github.com/kallmek3nny/ios-27
**Last verified main after phase 14:** 520cec9f4d1b727dad779903e7f320ae8955060e
**Phase 13:** [PR #22](https://github.com/kallmek3nny/ios-27/pull/22), merged as 3f3a12d2b15903d085076a5649cd27cdd9f43b6b.
Exact frozen PR head aa14543c0f06675c87cf45dd0dc50f9a6d5043f3 passed **both Ubuntu 24.04 x86_64 and ARM64 CI** run 40390271857, with 14 CTest suites. Recheck current main and open PRs before coding.

## Galaxy S25+ blockers and evidence (2026-12-04)

The staged BANK-voucher build passed all 27 guest checks on the phone. That build is identified by the darlingserver SHA-256 beginning `7f1c7d87`. The results below supersede the older device status in this handoff. Patches 0034–0035 still need device verification.

| Blocker | Device evidence | Next check |
| --- | --- | --- |
| Simulator daemons fail to create a file descriptor | `runningboardd` (PID 31523) and `backboardd` (PID 31525) both hit `SIGTRAP` at `libdispatch.dylib + 0x3a890`. The trap message is `BUG IN LIBDISPATCH: Failed to create fd`. | Correlate the saved native stacks with the full darlingserver log to identify the failed descriptor operation and its error. |
| notifyd bootstrap check-in fails | The job log shows `bootstrap_check_in failed (141)`. launchd recorded exit code 1. | Match the notifyd job configuration and service registration to the corresponding launchd and darlingserver events. |
| SpringBoard publishes no framebuffer | launchd spawned SpringBoard (PID 31522), and the trace captured it alive at eight seconds. The UI boot reached the 20-second controller deadline. The Android preview stayed on its waiting screen. The device had neither `framebuffer.ring` nor `framebuffer.bgra`, and the UI run emitted no guest exit record. | Use the saved SpringBoard snapshot to locate the blocked thread and correlate it with daemon failures. Verify frame publication and touch only after the simulator produces a frame. |
| Android host trap check gets the wrong signal | Two tries reported signal 31 (`SIGSYS`) with launcher exit 5. The normal, deadline, and raw-syscall checks each passed twice. The initial deadline attempt stopped in the harness during app shutdown before a fresh run. | Inspect the bundled trap-mode instructions and determine where the observed signal originates. |

The session picker passed opening, running, returning, and reopening its result. The OneOS add-on downloaded the compatibility kit over USB, verified its SHA-256, and opened the installed runtime. Kit installation, the patched OneOS carousel, and live frame/touch behavior remain unverified.

[Device evidence ZIP](out/phone-qa-2026-12-04/device-evidence.zip) contains the full darlingserver logs, simulator job logs, dyld log, voucher output and exit record, Android fixture output, native trace, launchd log, and the smoke reports. The [capture manifest](out/phone-qa-2026-12-04/phone-diagnostics/manifest.json) records the 14 phone files verified against device SHA-256 and size, installed app versions, runtime binary hashes, and absent outputs.

## Update 2026-12-03: patches 0033-0035 (BANK vouchers, server-abort fixes, lock initialization)

Written and tested on a Linux host, **not yet deployed to the phone**. This covers next steps 1 to 4 below, except deployment.

- `integration/darling/patches/0033-bank-voucher-manager.patch` (applies in `src/external/darlingserver` after 0032) adds `duct-tape/src/bank.c` and `bank_policy.h`. It registers a stateless BANK manager for key 3. `BANK_CREATE` returns XNU's persistent default task value. Send preprocessing, receive auto-redeem and redeem follow XNU's transitions, so originator PIDs carry across processes. It also compiles XNU's `ipc_pthread_priority.c` for key 4, with `_pthread_priority_normalize_for_ipc`. The `bank_get_bank_ledger_thread_group_and_persona` stub is replaced (success, `PERSONA_ID_NONE`). `source-patches.json` lists the patch and the hashes of all 8 files it touches.
- Host evidence: the value-policy test passes 956,524 checks under ASan/UBSan (GCC and Clang). The in-process test (`tests/host/voucher_attr_test.c`, built in duct-tape's own XNU environment) passes 76 checks through XNU's voucher code, including libdispatch's exact recipe and message transfers through the real send and receive processing. The **unpatched** server fails that test at `BANK_CREATE` with `KERN_INVALID_ARGUMENT`, the same failure the phone showed. Rerun with `python3 integration/darling/tests/bank-voucher.py --fetch-pinned`; add `--source ... --darling ...` for the in-process test.
- `integration/darling/dserver-host/CMakeLists.txt` builds darlingserver alone on a Linux PC in about 10 seconds. It needs only the darlingserver, bootstrap_cmds, xnu, libpthread and architecture submodules.
- `tests/guest-voucher.c` now also checks the BANK recipe, originator and persona queries, a voucher round trip through a Mach message, and a PTHPRIORITY voucher. It compiles cleanly against Darling's SDK and has **not** run on the phone.
- **Patch 0034** (applies after 0033) fixes 41 guest-triggerable server aborts. A development probe (`integration/darling/dserver-host/probe/`) found them in `task_policy_get` (every flavor), four `host_info` flavors and `host_statistics`/`host_statistics64` (load info, expired-task info, any unknown flavor). They now return XNU's answers or `KERN_INVALID_ARGUMENT`. The probe finds 0 aborts on x86-64 and on AArch64 under qemu. A new 215-check in-process test passes; the unpatched server aborts. Run everything with `python3 integration/darling/tests/dserver-inprocess.py --darling <darling> --arm64 --probe`.
- **Patch 0035** (after 0034), from two independent reviews of 0033. `thread_set_mach_voucher` follows XNU instead of aborting. libmalloc's purgeable-memory controls and `task_purgable_info` stop aborting: memory is reported nonvolatile and never purged, after XNU's checks. Seven statically declared XNU locks that duct-tape never initialized are now initialized at load. A 94-check in-process test sends a voucher between two tasks through the real `mach_msg` trap. 0033 also gained the newer XNU BANK queries (actions 4 and 5) and now drops the bank attribute instead of failing for an unencodable pid.
- **Verified here**: the whole stack 0001-0035 applies to pristine pinned sources and all 77 registered hashes match. All three in-process tests pass on x86-64, ASan/UBSan and AArch64 under qemu. The ios-27 project's own 63 CTest suites pass.
- **Not done**: none of 0033-0035 has run on the phone. The planned stub audit of the remaining ~60 guest-reachable `dtape_stub_unsafe()` routines was stopped before it finished. My own reachability list is in SESSION-LOG.md. notifyd's `bootstrap_check_in failed (141)` was not investigated.

To deploy (from the WSL tree, with patches 0001-0032 already applied):

1. `python3 tools/darling-apply-patches.py --darling <darling>`. It finds that 0001-0032 are already applied, applies only 0033-0035 in order, then checks every source hash in `source-patches.json`. Tested here from a pristine pinned tree (all patches) and from the 0032 state (only the new ones).
2. Rebuild with `build-app-runtime.sh`, write the update plan with the old and new darlingserver hashes, and deploy with `deploy-runtime-update.py`.
3. `build-simulator-test.py guest-voucher`, `stage-guest-test.py guest-voucher-simulator`, then `run-simulator-boot.py --test-program /usr/libexec/ios27-guest-voucher-simulator --test-marker DARWIN_VOUCHER_OK`. Expect `bank=task,ipc pthpriority=ok`.
4. Rerun the UI boot (step 5 below) and decode the next fault.

## Native runtime status (2026-11-29)

This section is current. Everything below it was written for phase 14 (2026-10-27) and predates the Darling-based runtime. Where the two disagree, this section wins; in particular, on-device runs now exist.

**SpringBoard does not run yet.** Apple's `launchd_sim` boots on the phone and spawns SpringBoard, backboardd, runningboardd, notifyd and iosurfaced. runningboardd, backboardd and SpringBoard then die with SIGTRAP inside libdispatch, and notifyd exits with code 1. No frame has been rendered. The cause of the SIGTRAP is known. The fix is not written, and no Darling source was changed on 2026-11-29.

### Where the work lives

- **Path to SpringBoard:** the Darling-based runtime in `integration/darling`, run on the phone as `run-as org.ios27.host`. The phase 27 C binder/census work only loads non-executable memory and is not on this path.
- **Git repo:** `<repo-root>` (branch `codex/cpu-limit-expiry`, HEAD `d7eafea`). It holds `out\native-runtime-2026-11-15\` with every staging/boot script and per-run log, plus `android\local.properties` and the built debug APK.
- **Milestone copy:** `<milestone-root>`. Not a git repo, has the phase 27b-27n files, has no `out\`. `integration\darling\source-patches.json` and `tools\darling-android.py` are identical in both trees.
- **WSL distro `Ubuntu`:**
  - Darling source: `/var/tmp/ios27-darling-native.s5Pocg` (patches 0001-0032 applied as uncommitted changes)
  - Build: `/var/tmp/ios27-darling-android-v5`
  - Newest stage: `/var/tmp/ios27-darling-stage.gfv16dyu`
  - Runtime tar: `/var/tmp/ios27-runtime-transfer.zl6nqsue/runtime.tar.gz`
  - Extracted runtime: `/var/tmp/ios27-runtime-24A434.5vaKeW`
  - Shims: `/var/tmp/ios27-simulator-native-shims-v2`

### Phone state (SM-S936U1, serial `<redacted-device-serial>`)

- `org.ios27.host` had been uninstalled, which wiped its private storage. It was reinstalled on 2026-11-29 from the repo's 11/15 debug APK and got the same UID (10033).
- Re-staged under `files/`: `darling`, `ios27-runtime` (19 GB, 7 hashes verified), `ios27-shims-v2`, `ios27-device-ui`. Helpers and `bin/native-trace` are staged too.
- The installed darlingserver is the `namespace-tid` build (`f438f56a...`). 11/29 was its first run on the device and it behaved the same as the old one.
- About 9.6 GB free on `/data` (98% used). `files/darling/pfx`, `pfx-debug-44b1b1be` and `pfx-sim-99f3a95b` are leftover prefixes and can be deleted for space.
- No runtime processes are left running.
- `/data/local/tmp` holds unrelated boot images and KernelSU files. Leave them alone.

### Verified on 2026-11-29

- `debug-app-boot.py --custom-init --runner-v2 --guest-uid 501 --guest-gid 20 --trace` prints `DARWIN_GUEST_STARTUP_OK`.
- `boot-darling-app.py` installs the core correctly, but its stock-init guest check fails with "Timed out waiting for shellspawn in container". The same path failed in the old records, and the simulator boot does not use it.
- UI boot `pfx-sim-99f3a95b` reproduces the 11/15 result exactly: service port sent, five jobs spawned, notifyd `exit(1)`, three SIGTRAPs.

### Cause of the SIGTRAP

- The trap is `brk #1` at libdispatch + `0x3af3c`, message "BUG IN CLIENT OF LIBDISPATCH: Could not create task mach voucher".
- libdispatch calls `host_create_mach_voucher` with a recipe for key 3 (`MACH_VOUCHER_ATTR_KEY_BANK`), command 610 (`MACH_VOUCHER_ATTR_BANK_CREATE`).
- darlingserver's duct-tape layer registers only the user-data voucher manager (`user_data_attr_manager_init` in `duct-tape/src/init.c`), so the call returns `KERN_INVALID_ARGUMENT`.
- XNU's `osfmk/bank/bank.c` and `osfmk/voucher/ipc_pthread_priority.c` are in the tree but not compiled. `bank.c` needs ledgers, personas and thread groups, so it cannot simply be added to the build.
- The 11/15 voucher patches only wired Mach traps 70 and 72, and `guest-voucher.c` only tests the user-data key.
- notifyd's failure is separate: `bootstrap_check_in failed (141)`. Not investigated.

### Next steps

1. Write a minimal bank manager in `src/external/darlingserver/duct-tape/src` and register it for key 3 in `dtape_init`. `BANK_CREATE` should return the persistent default task value, as XNU does. Replace the `bank_get_bank_ledger_thread_group_and_persona` stub in `stubs.c` (called from `ipc_kmsg.c`) with one that returns success and persona 0.
2. Add `ipc_pthread_priority.c` to `duct-tape/CMakeLists.txt` and call `ipc_pthread_priority_init`. It needs `_pthread_priority_normalize_for_ipc`, which has no definition in duct-tape yet.
3. Extend `integration/darling/tests/guest-voucher.c` with the BANK recipe, then run `build-simulator-test.py guest-voucher`, `stage-guest-test.py guest-voucher-simulator`, and `run-simulator-boot.py --test-program /usr/libexec/ios27-guest-voucher-simulator --test-marker DARWIN_VOUCHER_OK`.
4. Record the change as patch 0033 and update the hashes in `source-patches.json`; `darling-android.py` refuses unlisted source changes. Rebuild with `build-app-runtime.sh`, write an update plan JSON with old and new hashes, and deploy with `deploy-runtime-update.py`.
5. Rerun the UI boot: `python run-simulator-boot.py --device-config simulator-device-ui.json --guest-uid 10033 --guest-gid 10033 --trace --snapshot-seconds 8 --seconds 20`. Decode faults with `inspect-native-fault.py <log> --pid <pid>`.
6. Once SpringBoard stays up, check `framebuffer.ring` / `framebuffer.bgra` under the UI device's `data` directory. `docs/android-runtime-host.md` says `NativeFrameActivity` reads `files/ios27-device-min`, so check which device directory the app actually reads.

### Script notes

- All scripts are in `out\native-runtime-2026-11-15\` of the git repo and hardcode the serial and package.
- Added on 11/29: `restage-ui-device.py` (re-uploads the prepared UI device after a reinstall) and `disasm-cache.py <hex address> [count] [--string]` (disassembles or dumps the simulator shared cache).
- `prepare-minimal-simulator.py` and `prepare-ui-device.py` fail if their local output directory exists; use `restage-ui-device.py` instead.
- Run WSL commands from a script file; PowerShell mangles inline bash. Give every command a timeout.

## Non-negotiable goal and current reality

Research running Apple's **actual official iOS 27 SpringBoard, UIKit/SwiftUI/CoreAnimation Liquid Glass, Control Center, lock screen and genuine iOS applications** above Android on a locked-bootloader Samsung Galaxy S25+. No imitated launcher or CPU emulation.

**No actual Apple UI or iOS app currently runs.** We have synthetic ELF/Linux host tests, compiler-produced ARM64 Darwin unlinked object files, and limited Mach-O mapping and userspace Mach-message compatibility. ARM64 CPU instructions alone are not enough to reproduce Apple's arm64e/PAC, dyld caches, code signing/entitlements, XNU/Mach/libsystem, ObjC/Swift, proprietary services, graphics and GPU integration. Real official UI feasibility on this locked Samsung remains unproven. Overall ~1% is only a speculative order-of-magnitude, not a measured progress metric.

## Hard device and legal safety

- NEVER touch or flash bootloader, boot, init_boot, vendor_boot, vbmeta, dtbo, recovery, firmware, partition table, secure boot, verified boot or antirollback.
- NEVER bypass Odin/download-mode D2 safeguards, install device exploits, modify SELinux/kernel or weaken recovery.
- DirtyFrag/KernelSU root is optional and NOT used. Do not modify persistent root state or privileged boot-time hooks. A reboot cannot undo prior persistent writes.
- Only unprivileged ordinary Linux/Android userspace, trusted reviewed fixtures. The native Mach-O runner is **NOT a sandbox**: never execute untrusted binaries.
- Do not bundle or redistribute proprietary Apple SDK, framework blobs, firmware or unauthorized decrypted executables. Review https://github.com/mitschud/DirtyFrag before making any phone-specific safety assertions.
- ARM64 Linux CI success is NOT Galaxy S25+ validation. No on-device tests have been run.

## Proven merged phases

| Phase | PR | Verified result |
| --- | --- | --- |
| 1 | #1 | thin ARM64 Mach-O parser and freestanding synthetic native runner |
| 2 | #2 | deny-by-default synthetic Darwin SVC probe |
| 3 | #3 | FAT/FAT64 ARM64 slice and dylib inventory |
| 4 | #4 | guest-virtual dyld path tokens |
| 5 | #5 | bounded Mach-O export trie |
| 6 | #6 | classic dyld bind planning and native synthetic ARM64 cross-image call |
| 7 | #8 | subset of dyld chained fixups and 4K/16K chain-page declarations |
| 8 | #10 | explicit synthetic image dependency graph, private W^X maps, cross-image native calls |
| 9 | #12, #13 | bounded synthetic Mach-like queues, send rights, atomic quota reservations |
| 10 | #15, #16 | task-local Mach port namespaces, send-once replies, bounded guest arena |
| 11 | #18 | synthetic task teardown, fixture-only register selector interface |
| 12 | #20 | genuine Clang-produced SDK-free ARM64 Darwin MH_OBJECT section/nlist inspection; native relocation-free call returns 42 |
| 13 | [#22](https://github.com/kallmek3nny/ios-27/pull/22) | two genuine Clang-produced Darwin MH_OBJECT files, real external ARM64_RELOC_BRANCH26 validation/patching; native ARM64 cross-object call returns **43** |
| 14 (fallback) | [#26](https://github.com/kallmek3nny/ios-27/pull/26) | actual compiler-produced external GOT_LOAD_PAGE21/PAGEOFF12 relocation pairs, transactional patching and native cross-object constant read returns **43**; 15 tests pass on both architectures |

## Phase 13 precise scope

- Files: include/ios27/darwin_branch26.h, src/darwin_branch26.c, tests/fixtures/arm64_darwin_consumer.c, tests/test_compiled_darwin_reloc.c, docs/phase13-clang-branch26.md, CMakeLists.txt.
- Clang independently compiles an SDK-free original provider object defining _fixture_entry (returns 42), plus a consumer calling _fixture_entry and adding 1. Compiler emits real Mach-O `ARM64_RELOC_BRANCH26` data.
- Inspector requires MH_OBJECT, ARM64_ALL subtype, macOS build version, bounded nlist and string tables, exact undefined _fixture_entry and defined _fixture_consumer, precisely one external PC-relative long BRANCH26 relocation on an unpatched BL instruction. Rejects arm64e/PAC, unsupported symbols, malformed offsets and other relocations.
- Patch routine validates alignment and signed BL branch range and updates only staged writable bytes after checks. Negative tests verify rollback and malformed metadata rejection.
- On ARM64 Linux, tests copy the **trusted** separately compiled code sections into a private mapping, patch external call, switch RW to RX (no RWX) and execute the consumer returning 43 without CPU emulation. On x86_64, only validation and displacement tests run. All 14 CTest suites passed on both CI architectures.
- **Not a real linked Darwin executable or iOS app.** A local attempt with installed Clang 17 / ld64.lld rejected macOS linkage with 'This version of lld does not support linking for platform macOS'. Do not claim a Mach-O MH_EXECUTE, a Darwin process, or Apple framework execution.

## Phase 14 fallback: verified results and limits

- Merged [PR #26](https://github.com/kallmek3nny/ios-27/pull/26) at `520cec9f4d1b727dad779903e7f320ae8955060e`: real SDK-free Clang-produced `ARM64_RELOC_GOT_LOAD_PAGE21` and `GOT_LOAD_PAGEOFF12` external relocations across separate Darwin MH_OBJECT files.
- A narrow fail-closed validator handles instruction/relocation/symbol bounds and rejects arbitrary imports, arm64e, unexpected data/relocations and out-of-range ADRP targets. The patcher modifies only a caller-owned writable text copy, with no partial changes on failure.
- A new x86_64 parsing/corruption test and ARM64 native execution test reads a separate `__TEXT,__const` value through a GOT slot. ARM64 maps text RW -> RX and the GOT/data RW -> R with host-page-sized independent protections.
- `ld64.lld` 17 in local Linux toolchain still rejects `-platform_version macos` and other platform variants. This is **not** an MH_EXECUTE, linker, iOS application or Apple SpringBoard.
- **Final CI:** [run 40491808156](https://github.com/kallmek3nny/ios-27/actions/runs/40491808156) passed **15/15 suites on both Ubuntu 24.04 x86_64 and ARM64** at frozen PR head `3086ca221f694df9bf1714744d70859bc5ca1cb1`. No device runs. Verified merge sha above, zero open PRs at handoff update.

## Phase 15 substantive next steps

1. Find/install/use a reproducible **open-source Darwin Mach-O linker** supporting AArch64 on both CI runners. Build a legitimate SDK-free freestanding MH_EXECUTE from original C/assembly; inspect actual LC_MAIN, load commands, segment protections, CPU/platform flags and entrypoint. Never fabricate a linked executable to claim success.
2. If a real ARM64 linker cannot be made available, expand fail-closed real compiler-object relocations (e.g. PAGE21/PAGEOFF12 or ABS64) and measured native cross-object data references, with tight bounds, real C fixtures and deterministic corruption tests. Do not substitute synthetic bytes.
3. Improve mapped executable loader compatibility only after analyzing actual linker output; maintain W^X, untrusted binary rejection and clean rollback. Verify actual 16K host-page behavior separately.
4. Add deterministic bounded Mach rights/teardown property tests with stale names, in-flight transfers and queue saturation.
5. Produce evidence-based feasibility review of Apple arm64e/PAC, dyld shared caches/closures, XNU services, ObjC/Swift, code signing, licensing and Metal/CoreAnimation, avoiding exaggerated claims about real Apple UI readiness.

## Workflow

- Only change kallmek3nny/ios-27. Check latest main, open PRs and concurrent changes before work.
- Every shell/build/test/clone/install/link command has **explicit hard timeout**. No indefinite polling loops.
- Keep -Wall -Wextra -Werror -Wpedantic. Do not weaken warnings/tests to pass CI.
- Push meaningful code/tests/docs, open PR, require **both x86_64 and ARM64 CI on frozen exact head**, verify main hasn't moved, then merge with expected_head_sha lease.
- Never infer Samsung on-device compatibility from ARM64 CI.

Reproduce on trusted Linux:

    timeout 120s cmake -S . -B build -DIOS27_BUILD_TESTS=ON -DCMAKE_BUILD_TYPE=Debug
    timeout 120s cmake --build build --parallel 2
    timeout 120s ctest --test-dir build --timeout 30 --output-on-failure
