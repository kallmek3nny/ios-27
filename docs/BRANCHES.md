# ios-27 | live agent branch source diffs

![proportional compatibility blocks with unmerged and merged-source markers](blocks.svg)

**purple dashed = active unmerged branch; blue solid = recently merged source awaiting compatibility audit.** neither is a verified Apple ABI function or application. the verified green/amber counts remain strictly controlled by reviewed main catalogs.

candidate branches with mapped changes: **15** · audited base: `2674b2b42c0b`

### [codex/cpu-limit-expiry](https://github.com/kallmek3nny/ios-27/pull/126)

head: `12876c0cefc9` · ci: **passing_checks** · unmerged, not credited.

- **dyld / image graph**: 3 source files, 0 test/fixture files, +722/-0 lines
  - candidate declarations: `ios27_cache_bind_apply`, `ios27_cache_bind_apply_signed`, `ios27_cache_bind_check_mapped`, `ios27_cache_bind_image`, `ios27_cache_bind_image_with`, `ios27_cache_bind_plan`, `ios27_cache_bind_plan_at`, `ios27_cache_bind_resolver`, `ios27_cache_client_load`, `ios27_cache_client_unload`, `ios27_cache_find_image`, `ios27_cache_host_placeholders`
- **libSystem guest model (not dylib)**: 1 source files, 0 test/fixture files, +4/-2 lines
- **mach-o parser and native loader**: 2 source files, 0 test/fixture files, +21/-1 lines
  - candidate declarations: `ios27_inventory_parse_commands`, `ios27_macho_parse_commands`
- **unclassified**: 7 source files, 0 test/fixture files, +394/-0 lines
  - candidate declarations: `ios27_arm64e_blend`, `ios27_arm64e_decode_object_slot`, `ios27_arm64e_hw_sign`, `ios27_arm64e_link_objects`, `ios27_arm64e_modifier`, `ios27_arm64e_pac_available`, `ios27_arm64e_sign_image`, `ios27_arm64e_sign_image_with`, `ios27_codesign_parse`, `ios27_initializers_inspect`, `ios27_service_binding_inspect`

### [phase23c-objc-native-bridge](https://github.com/kallmek3nny/ios-27/pull/94)

head: `f6c0ee963e39` · ci: **passing_checks** · unmerged, not credited.

- **ObjC host prototype (not Apple libobjc)**: 2 source files, 6 test/fixture files, +771/-0 lines

### [phase23d-syscall-mach-bridge-20261029](https://github.com/kallmek3nny/ios-27/pull/95)

head: `72e3f24e5f81` · ci: **passing_checks** · unmerged, not credited.

- **bsd syscall boundary**: 2 source files, 7 test/fixture files, +1021/-0 lines
  - candidate declarations: `ios27_23d_free`, `ios27_23d_get_stats`, `ios27_23d_memory_protect`, `ios27_23d_memory_read`, `ios27_23d_memory_write`, `ios27_23d_new`, `ios27_23d_process_create`, `ios27_23d_process_destroy`, `ios27_23d_seed`, `ios27_23d_service_destroy`, `ios27_23d_service_grant`, `ios27_23d_service_register`

### [phase23e/native-app-integration-harness](https://github.com/kallmek3nny/ios-27/pull/93)

head: `77cb73c4836c` · ci: **passing_checks** · unmerged, not credited.

- **mach-o parser and native loader**: 2 source files, 3 test/fixture files, +961/-0 lines
  - candidate declarations: `ios27_23e_application_probe`, `ios27_23e_library_stress`

### [phase23a-incremental-dyld-namespaces](https://github.com/kallmek3nny/ios-27/pull/92)

head: `280b1daed6f8` · ci: **passing_checks** · unmerged, not credited.

- **dyld / image graph**: 2 source files, 2 test/fixture files, +991/-0 lines
  - candidate declarations: `ios27_phase23a_close`, `ios27_phase23a_create`, `ios27_phase23a_destroy`, `ios27_phase23a_diagnostics_read`, `ios27_phase23a_flat_symbol`, `ios27_phase23a_open`, `ios27_phase23a_reference_count`, `ios27_phase23a_symbol`

### [phase22e-mach-ipc-mig](https://github.com/kallmek3nny/ios-27/pull/87)

head: `ad180562e914` · ci: **passing_checks** · unmerged, not credited.

- **mach ipc model**: 2 source files, 7 test/fixture files, +1448/-0 lines

### [agent/phase22c-transactional-dyld-graph](https://github.com/kallmek3nny/ios-27/pull/83)

head: `1a277ef5e829` · ci: **passing_checks** · unmerged, not credited.

- **dyld / image graph**: 2 source files, 5 test/fixture files, +1302/-0 lines
  - candidate declarations: `ios27_22c_acquire`, `ios27_22c_create`, `ios27_22c_create_with_paths`, `ios27_22c_destroy`, `ios27_22c_initialize`, `ios27_22c_load`, `ios27_22c_order`, `ios27_22c_pins`, `ios27_22c_release`, `ios27_22c_resolve`, `ios27_22c_symbol`, `ios27_22c_unload`

### [phase22a-guest-address-spaces](https://github.com/kallmek3nny/ios-27/pull/85)

head: `7e29a48f2fd6` · ci: **passing_checks** · unmerged, not credited.

- **guest security / isolation**: 3 source files, 9 test/fixture files, +1109/-0 lines
  - candidate declarations: `ios27_22a_close`, `ios27_22a_copyin`, `ios27_22a_copyout`, `ios27_22a_create`, `ios27_22a_destroy`, `ios27_22a_fail_map_after`, `ios27_22a_fail_stage`, `ios27_22a_map`, `ios27_22a_map_stack`, `ios27_22a_pin`, `ios27_22a_probe`, `ios27_22a_protect`

### [phase22b-darwin-bsd-capability-20261028](https://github.com/kallmek3nny/ios-27/pull/86)

head: `e909e8faed23` · ci: **passing_checks** · unmerged, not credited.

- **bsd syscall boundary**: 2 source files, 3 test/fixture files, +642/-0 lines
  - candidate declarations: `ios27_22b_advance`, `ios27_22b_capture`, `ios27_22b_create`, `ios27_22b_destroy`, `ios27_22b_dispatch`, `ios27_22b_errno`, `ios27_22b_interrupt`, `ios27_22b_metadata_fd`, `ios27_22b_preopen`, `ios27_22b_set_clock`, `ios27_22b_stdin`

### [phase21j-deterministic-sync-diagnostics](https://github.com/kallmek3nny/ios-27/pull/77)

head: `9e15234388e2` · ci: **passing_checks** · unmerged, not credited.

- **libsystem_pthread**: 6 source files, 27 test/fixture files, +4440/-0 lines
  - candidate declarations: `ios27_21j_acquire`, `ios27_21j_acquire_injected`, `ios27_21j_audit`, `ios27_21j_create`, `ios27_21j_destroy`, `ios27_21j_export`, `ios27_21j_lockorder_acquire`, `ios27_21j_lockorder_audit`, `ios27_21j_lockorder_cancel_wait`, `ios27_21j_lockorder_create`, `ios27_21j_lockorder_destroy`, `ios27_21j_lockorder_edge`

### [phase21f-fifo-mutex-20261028](https://github.com/kallmek3nny/ios-27/pull/78)

head: `6acea7b2995c` · ci: **passing_checks** · unmerged, not credited.

- **libsystem_pthread**: 2 source files, 20 test/fixture files, +2127/-0 lines
  - candidate declarations: `ios27_21f_mutex_create`, `ios27_21f_mutex_destroy`, `ios27_21f_mutex_info`, `ios27_21f_mutex_lock`, `ios27_21f_mutex_trylock`, `ios27_21f_mutex_unlock`, `ios27_21f_runtime_create`, `ios27_21f_runtime_destroy`, `ios27_21f_runtime_stats`

### [agent/phase21i-darwin-pthread-abi](https://github.com/kallmek3nny/ios-27/pull/80)

head: `b552d8499416` · ci: **passing_checks** · unmerged, not credited.

- **libsystem_pthread**: 6 source files, 17 test/fixture files, +2688/-0 lines
  - candidate declarations: `ios27_21i_create`, `ios27_21i_create_apple_lp64_attrs`, `ios27_21i_create_checked`, `ios27_21i_destroy`, `ios27_21i_dispatch`, `ios27_21i_dispatch_arm64`, `ios27_21i_dispatch_arm64_n`, `ios27_21i_errno_to_darwin`, `ios27_21i_get_stats`, `ios27_21i_lookup`, `ios27_21i_verify`

### [feat/phase21d-fair-rwlock-once](https://github.com/kallmek3nny/ios-27/pull/73)

head: `9ef58a1bf4cc` · ci: **passing_checks** · unmerged, not credited.

- **libsystem_pthread**: 2 source files, 13 test/fixture files, +2534/-0 lines
  - candidate declarations: `ios27_21d_create`, `ios27_21d_destroy`, `ios27_21d_once`, `ios27_21d_rdlock`, `ios27_21d_runtime_create`, `ios27_21d_runtime_destroy`, `ios27_21d_timedrdlock`, `ios27_21d_timedwrlock`, `ios27_21d_tryrdlock`, `ios27_21d_trywrlock`, `ios27_21d_unlock`, `ios27_21d_usage`

### [phase21a/darwin-pthread-abi-bridge](https://github.com/kallmek3nny/ios-27/pull/69)

head: `9da58aba0436` · ci: **passing_checks** · unmerged, not credited.

- **libsystem_pthread**: 2 source files, 20 test/fixture files, +3007/-0 lines
  - candidate declarations: `ios27_21a_attach_thread`, `ios27_21a_call`, `ios27_21a_create`, `ios27_21a_create_regions`, `ios27_21a_destroy`, `ios27_21a_detach_thread`, `ios27_21a_register_once`, `ios27_21a_release_once`, `ios27_21a_validate`, `ios27_21a_validate_access`

### [phase21e-exit-cancellation-20261028](https://github.com/kallmek3nny/ios-27/pull/76)

head: `298e5e8bcf28` · ci: **passing_checks** · unmerged, not credited.

- **libsystem_pthread**: 1 source files, 5 test/fixture files, +358/-11 lines

## recently merged agent source changes · not yet compatibility-reviewed

recent merges appear here even after their purple WIP marker disappears. blue means merged code, **not** a newly verified iOS function.

recent merged PRs with source changes: **21**

### [merged PR #125](https://github.com/kallmek3nny/ios-27/pull/125)

merged: 2026-11-01T21:07:54Z · source changes awaiting function-level audit.

- **unclassified**: 1 source files, 1 fixtures, +160/-45 lines

### [merged PR #124](https://github.com/kallmek3nny/ios-27/pull/124)

merged: 2026-11-01T20:43:20Z · source changes awaiting function-level audit.

- **unclassified**: 3 source files, 1 fixtures, +166/-17 lines

### [merged PR #123](https://github.com/kallmek3nny/ios-27/pull/123)

merged: 2026-11-01T20:08:28Z · source changes awaiting function-level audit.

- **unclassified**: 3 source files, 1 fixtures, +169/-16 lines
  - added declarations: `ios27_process_fair_policy`

### [merged PR #122](https://github.com/kallmek3nny/ios-27/pull/122)

merged: 2026-11-01T19:26:52Z · source changes awaiting function-level audit.

- **unclassified**: 3 source files, 1 fixtures, +136/-13 lines

### [merged PR #121](https://github.com/kallmek3nny/ios-27/pull/121)

merged: 2026-11-01T18:35:26Z · source changes awaiting function-level audit.

- **unclassified**: 2 source files, 1 fixtures, +101/-13 lines

### [merged PR #120](https://github.com/kallmek3nny/ios-27/pull/120)

merged: 2026-11-01T17:58:30Z · source changes awaiting function-level audit.

- **unclassified**: 1 source files, 1 fixtures, +44/-12 lines

### [merged PR #119](https://github.com/kallmek3nny/ios-27/pull/119)

merged: 2026-11-01T17:33:13Z · source changes awaiting function-level audit.

- **unclassified**: 1 source files, 1 fixtures, +189/-14 lines

### [merged PR #118](https://github.com/kallmek3nny/ios-27/pull/118)

merged: 2026-11-01T17:00:58Z · source changes awaiting function-level audit.

- **unclassified**: 1 source files, 1 fixtures, +64/-11 lines

### [merged PR #117](https://github.com/kallmek3nny/ios-27/pull/117)

merged: 2026-11-01T16:03:20Z · source changes awaiting function-level audit.

- **unclassified**: 3 source files, 1 fixtures, +265/-5 lines
  - added declarations: `ios27_process_install_loader_filter`

### [merged PR #116](https://github.com/kallmek3nny/ios-27/pull/116)

merged: 2026-11-01T14:31:29Z · source changes awaiting function-level audit.

- **unclassified**: 1 source files, 1 fixtures, +185/-4 lines

### [merged PR #115](https://github.com/kallmek3nny/ios-27/pull/115)

merged: 2026-10-31T21:43:46Z · source changes awaiting function-level audit.

- **mach-o parser and native loader**: 1 source files, 0 fixtures, +40/-3 lines
  - added declarations: `ios27_native_handoff`
- **unclassified**: 4 source files, 2 fixtures, +1213/-146 lines
  - added declarations: `ios27_launch_payload_close`, `ios27_launch_payload_create`, `ios27_launch_payload_open`, `ios27_native_handoff`, `ios27_process_close_outside`, `ios27_process_install_filter`, `ios27_process_report`, `ios27_process_supervise`, `ios27_process_supervise_exec`, `ios27_run_executable_exec`

### [merged PR #114](https://github.com/kallmek3nny/ios-27/pull/114)

merged: 2026-10-31T19:28:16Z · source changes awaiting function-level audit.

- **mach-o parser and native loader**: 1 source files, 0 fixtures, +56/-9 lines
  - added declarations: `ios27_run_executable_contained`, `ios27_run_executable_context`
- **unclassified**: 4 source files, 2 fixtures, +911/-3 lines
  - added declarations: `ios27_process_supervise`, `ios27_run_executable_contained`

### [merged PR #91](https://github.com/kallmek3nny/ios-27/pull/91)

merged: 2026-10-29T10:41:02Z · source changes awaiting function-level audit.

- **libSystem guest model (not dylib)**: 2 source files, 2 fixtures, +4/-4 lines

### [merged PR #84](https://github.com/kallmek3nny/ios-27/pull/84)

merged: 2026-10-29T00:22:29Z · source changes awaiting function-level audit.

- **ObjC host prototype (not Apple libobjc)**: 4 source files, 4 fixtures, +1334/-0 lines

### [merged PR #81](https://github.com/kallmek3nny/ios-27/pull/81)

merged: 2026-10-28T21:16:51Z · source changes awaiting function-level audit.

- **libsystem_pthread**: 2 source files, 3 fixtures, +872/-0 lines
  - added declarations: `ios27_21g_cond_broadcast`, `ios27_21g_cond_signal`, `ios27_21g_cond_stats`, `ios27_21g_cond_timedwait`, `ios27_21g_cond_wait`, `ios27_21g_create`, `ios27_21g_destroy`, `ios27_21g_mutex_lock`, `ios27_21g_mutex_trylock`, `ios27_21g_mutex_unlock`, `ios27_21g_runtime_create`, `ios27_21g_runtime_destroy`

### [merged PR #79](https://github.com/kallmek3nny/ios-27/pull/79)

merged: 2026-10-28T21:15:49Z · source changes awaiting function-level audit.

- **libsystem_pthread**: 2 source files, 7 fixtures, +672/-0 lines
  - added declarations: `ios27_21h_get_stats`, `ios27_21h_lock`, `ios27_21h_object_close`, `ios27_21h_object_create`, `ios27_21h_object_destroy`, `ios27_21h_runtime_create`, `ios27_21h_runtime_destroy`, `ios27_21h_trylock`, `ios27_21h_unlock`

### [merged PR #75](https://github.com/kallmek3nny/ios-27/pull/75)

merged: 2026-10-28T20:14:11Z · source changes awaiting function-level audit.

- **libsystem_pthread**: 2 source files, 7 fixtures, +452/-15 lines

### [merged PR #74](https://github.com/kallmek3nny/ios-27/pull/74)

merged: 2026-10-28T20:05:34Z · source changes awaiting function-level audit.

- **libsystem_pthread**: 2 source files, 6 fixtures, +405/-22 lines

### [merged PR #70](https://github.com/kallmek3nny/ios-27/pull/70)

merged: 2026-10-28T19:59:38Z · source changes awaiting function-level audit.

- **libsystem_pthread**: 2 source files, 6 fixtures, +1004/-0 lines
  - added declarations: `ios27_21c_cond_broadcast`, `ios27_21c_cond_signal`, `ios27_21c_cond_timedwait`, `ios27_21c_cond_wait`, `ios27_21c_mutex_lock`, `ios27_21c_mutex_trylock`, `ios27_21c_mutex_unlock`, `ios27_21c_runtime_create`, `ios27_21c_runtime_destroy`, `ios27_21c_sync_create`, `ios27_21c_sync_destroy`, `ios27_21c_usage`

### [merged PR #72](https://github.com/kallmek3nny/ios-27/pull/72)

merged: 2026-10-28T19:56:54Z · source changes awaiting function-level audit.

- **libsystem_pthread**: 2 source files, 4 fixtures, +975/-0 lines
  - added declarations: `ios27_21e_attach`, `ios27_21e_cancel_checkpoint`, `ios27_21e_cancel_register`, `ios27_21e_cancel_request`, `ios27_21e_cancel_setstate`, `ios27_21e_cancel_unregister`, `ios27_21e_cleanup_pop`, `ios27_21e_cleanup_push`, `ios27_21e_cleanup_unwind`, `ios27_21e_create`, `ios27_21e_destroy`, `ios27_21e_getspecific`

### [merged PR #71](https://github.com/kallmek3nny/ios-27/pull/71)

merged: 2026-10-28T19:54:07Z · source changes awaiting function-level audit.

- **libsystem_pthread**: 2 source files, 3 fixtures, +774/-0 lines
  - added declarations: `ios27_21b_attr_init`, `ios27_21b_attr_validate`, `ios27_21b_runtime_create`, `ios27_21b_runtime_destroy`, `ios27_21b_runtime_usage`, `ios27_21b_runtime_wait_idle`, `ios27_21b_thread_create`, `ios27_21b_thread_detach`, `ios27_21b_thread_equal`, `ios27_21b_thread_info`, `ios27_21b_thread_join`, `ios27_21b_thread_self`

## verification policy

changed paths and added declarations are parsed from GitHub PR file patches or main-vs-branch diffs, not commit messages. CI status is a hint only. staged branches may fail integration, omit needed tests, or duplicate already merged work. only separately reviewed catalog updates from merged main can change confirmed target statuses.

Refresh: `timeout 150s python3 tools/scan_branch_activity.py`, then `timeout 15s node tools/compat_blocks.cjs`. a scheduled workflow checks for new agent work at least every 15 minutes, subject to GitHub Actions scheduling delays.

