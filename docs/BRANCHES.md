# ios-27 | live agent branch source diffs

![proportional compatibility blocks with unmerged and merged-source markers](blocks.svg)

**purple dashed = active unmerged branch; blue solid = recently merged source awaiting compatibility audit.** neither is a verified Apple ABI function or application. the verified green/amber counts remain strictly controlled by reviewed main catalogs.

candidate branches with mapped changes: **1** · audited base: `2674b2b42c0b`

### [codex/cpu-limit-expiry](https://github.com/kallmek3nny/ios-27/pull/126)

head: `f2e6d284f61a` · ci: **passing_checks** · unmerged, not credited.

- **dyld / image graph**: 3 source files, 0 test/fixture files, +722/-0 lines
  - candidate declarations: `ios27_cache_bind_apply`, `ios27_cache_bind_apply_signed`, `ios27_cache_bind_check_mapped`, `ios27_cache_bind_image`, `ios27_cache_bind_image_with`, `ios27_cache_bind_plan`, `ios27_cache_bind_plan_at`, `ios27_cache_bind_resolver`, `ios27_cache_client_load`, `ios27_cache_client_unload`, `ios27_cache_find_image`, `ios27_cache_host_placeholders`
- **libSystem guest model (not dylib)**: 1 source files, 0 test/fixture files, +4/-2 lines
- **mach-o parser and native loader**: 2 source files, 0 test/fixture files, +21/-1 lines
  - candidate declarations: `ios27_inventory_parse_commands`, `ios27_macho_parse_commands`
- **unclassified**: 7 source files, 0 test/fixture files, +394/-0 lines
  - candidate declarations: `ios27_arm64e_blend`, `ios27_arm64e_decode_object_slot`, `ios27_arm64e_hw_sign`, `ios27_arm64e_link_objects`, `ios27_arm64e_modifier`, `ios27_arm64e_pac_available`, `ios27_arm64e_sign_image`, `ios27_arm64e_sign_image_with`, `ios27_codesign_parse`, `ios27_initializers_inspect`, `ios27_service_binding_inspect`

## recently merged agent source changes · not yet compatibility-reviewed

recent merges appear here even after their purple WIP marker disappears. blue means merged code, **not** a newly verified iOS function.

recent merged PRs with source changes: **27**

### [merged PR #84](https://github.com/kallmek3nny/ios-27/pull/84)

merged: 2026-10-29T00:22:29Z · source changes awaiting function-level audit.

- **ObjC host prototype (not Apple libobjc)**: 4 source files, 4 fixtures, +1334/-0 lines

### [merged PR #75](https://github.com/kallmek3nny/ios-27/pull/75)

merged: 2026-10-28T20:14:11Z · source changes awaiting function-level audit.

- **libsystem_pthread**: 2 source files, 7 fixtures, +452/-15 lines

### [merged PR #70](https://github.com/kallmek3nny/ios-27/pull/70)

merged: 2026-10-28T19:59:38Z · source changes awaiting function-level audit.

- **libsystem_pthread**: 2 source files, 6 fixtures, +1004/-0 lines
  - added declarations: `ios27_21c_cond_broadcast`, `ios27_21c_cond_signal`, `ios27_21c_cond_timedwait`, `ios27_21c_cond_wait`, `ios27_21c_mutex_lock`, `ios27_21c_mutex_trylock`, `ios27_21c_mutex_unlock`, `ios27_21c_runtime_create`, `ios27_21c_runtime_destroy`, `ios27_21c_sync_create`, `ios27_21c_sync_destroy`, `ios27_21c_usage`

### [merged PR #67](https://github.com/kallmek3nny/ios-27/pull/67)

merged: 2026-10-28T19:24:38Z · source changes awaiting function-level audit.

- **ObjC host prototype (not Apple libobjc)**: 2 source files, 4 fixtures, +938/-0 lines
  - added declarations: `ios27_objc20c_alloc`, `ios27_objc20c_autorelease`, `ios27_objc20c_create`, `ios27_objc20c_destroy`, `ios27_objc20c_get_stats`, `ios27_objc20c_pool_pop`, `ios27_objc20c_pool_push`, `ios27_objc20c_release`, `ios27_objc20c_retain`, `ios27_objc20c_retain_count`, `ios27_objc20c_strong_store`, `ios27_objc20c_validate`

### [merged PR #64](https://github.com/kallmek3nny/ios-27/pull/64)

merged: 2026-10-28T19:20:45Z · source changes awaiting function-level audit.

- **libsystem_pthread**: 2 source files, 4 fixtures, +983/-0 lines
  - added declarations: `ios27_20d_cancel_point`, `ios27_20d_cancel_request`, `ios27_20d_cond_signal`, `ios27_20d_cond_wait`, `ios27_20d_create`, `ios27_20d_destroy`, `ios27_20d_getspecific`, `ios27_20d_key_create`, `ios27_20d_key_delete`, `ios27_20d_mutex_lock`, `ios27_20d_mutex_trylock`, `ios27_20d_mutex_unlock`

### [merged PR #62](https://github.com/kallmek3nny/ios-27/pull/62)

merged: 2026-10-28T19:22:22Z · source changes awaiting function-level audit.

- **libSystem guest model (not dylib)**: 2 source files, 3 fixtures, +558/-0 lines
  - added declarations: `ios27_20e_advance_time`, `ios27_20e_calloc`, `ios27_20e_close`, `ios27_20e_free`, `ios27_20e_getenv`, `ios27_20e_gettimeofday`, `ios27_20e_guest_ptr`, `ios27_20e_init`, `ios27_20e_lseek`, `ios27_20e_malloc`, `ios27_20e_mmap`, `ios27_20e_mprotect`

### [merged PR #81](https://github.com/kallmek3nny/ios-27/pull/81)

merged: 2026-10-28T21:16:51Z · source changes awaiting function-level audit.

- **libsystem_pthread**: 2 source files, 3 fixtures, +872/-0 lines
  - added declarations: `ios27_21g_cond_broadcast`, `ios27_21g_cond_signal`, `ios27_21g_cond_stats`, `ios27_21g_cond_timedwait`, `ios27_21g_cond_wait`, `ios27_21g_create`, `ios27_21g_destroy`, `ios27_21g_mutex_lock`, `ios27_21g_mutex_trylock`, `ios27_21g_mutex_unlock`, `ios27_21g_runtime_create`, `ios27_21g_runtime_destroy`

### [merged PR #74](https://github.com/kallmek3nny/ios-27/pull/74)

merged: 2026-10-28T20:05:34Z · source changes awaiting function-level audit.

- **libsystem_pthread**: 2 source files, 6 fixtures, +405/-22 lines

### [merged PR #72](https://github.com/kallmek3nny/ios-27/pull/72)

merged: 2026-10-28T19:56:54Z · source changes awaiting function-level audit.

- **libsystem_pthread**: 2 source files, 4 fixtures, +975/-0 lines
  - added declarations: `ios27_21e_attach`, `ios27_21e_cancel_checkpoint`, `ios27_21e_cancel_register`, `ios27_21e_cancel_request`, `ios27_21e_cancel_setstate`, `ios27_21e_cancel_unregister`, `ios27_21e_cleanup_pop`, `ios27_21e_cleanup_push`, `ios27_21e_cleanup_unwind`, `ios27_21e_create`, `ios27_21e_destroy`, `ios27_21e_getspecific`

### [merged PR #63](https://github.com/kallmek3nny/ios-27/pull/63)

merged: 2026-10-28T19:21:00Z · source changes awaiting function-level audit.

- **ObjC host prototype (not Apple libobjc)**: 3 source files, 4 fixtures, +655/-0 lines
  - added declarations: `ios27_objc20b_alloc`, `ios27_objc20b_bind`, `ios27_objc20b_create`, `ios27_objc20b_destroy`, `ios27_objc20b_register`, `ios27_objc20b_release`, `ios27_objc20b_replace`, `ios27_objc20b_resolve`, `ios27_objc20b_resolve_global`, `ios27_objc20b_resolve_super_global`, `ios27_objc20b_selector`, `ios27_objc20b_send_words`

### [merged PR #57](https://github.com/kallmek3nny/ios-27/pull/57)

merged: 2026-10-28T18:10:37Z · source changes awaiting function-level audit.

- **libSystem guest model (not dylib)**: 2 source files, 0 fixtures, +192/-0 lines
  - added declarations: `ios27_libsystem_create`, `ios27_libsystem_destroy`, `ios27_libsystem_free`, `ios27_libsystem_guest`, `ios27_libsystem_heap_state`, `ios27_libsystem_malloc`, `ios27_libsystem_output`, `ios27_libsystem_stdin`, `ios27_libsystem_syscall`
- **ObjC host prototype (not Apple libobjc)**: 6 source files, 3 fixtures, +1080/-0 lines
  - added declarations: `ios27_objc_alloc`, `ios27_objc_class_index`, `ios27_objc_counts`, `ios27_objc_lookup`, `ios27_objc_metadata_inspect`, `ios27_objc_register_classes`, `ios27_objc_register_metadata`, `ios27_objc_release`, `ios27_objc_runtime_create`, `ios27_objc_runtime_destroy`, `ios27_objc_selector`, `ios27_objc_send`

### [merged PR #56](https://github.com/kallmek3nny/ios-27/pull/56)

merged: 2026-10-28T18:01:05Z · source changes awaiting function-level audit.

- **mach ipc model**: 4 source files, 2 fixtures, +852/-22 lines
  - added declarations: `ios27_mach_v2_allocate`, `ios27_mach_v2_allocate_unlocked`, `ios27_mach_v2_destroy`, `ios27_mach_v2_destroy_unlocked`, `ios27_mach_v2_drop_send`, `ios27_mach_v2_drop_send_once`, `ios27_mach_v2_drop_send_once_unlocked`, `ios27_mach_v2_drop_send_unlocked`, `ios27_mach_v2_exception_get`, `ios27_mach_v2_exception_get_unlocked`, `ios27_mach_v2_exception_raise`, `ios27_mach_v2_exception_raise_unlocked`

### [merged PR #55](https://github.com/kallmek3nny/ios-27/pull/55)

merged: 2026-10-28T18:06:20Z · source changes awaiting function-level audit.

- **mach-o parser and native loader**: 2 source files, 2 fixtures, +1111/-9 lines
  - added declarations: `ios27_darwin_arm64_apply_batch`, `ios27_darwin_link_objects`

### [merged PR #54](https://github.com/kallmek3nny/ios-27/pull/54)

merged: 2026-10-28T18:03:44Z · source changes awaiting function-level audit.

- **mach-o parser and native loader**: 3 source files, 4 fixtures, +737/-28 lines
  - added declarations: `ios27_arm64_enter_main`, `ios27_run_executable_argv`, `ios27_run_executable_context`

### [merged PR #53](https://github.com/kallmek3nny/ios-27/pull/53)

merged: 2026-10-28T18:08:09Z · source changes awaiting function-level audit.

- **dyld / image graph**: 3 source files, 7 fixtures, +697/-72 lines
  - added declarations: `ios27_images_finalization_image`

### [merged PR #50](https://github.com/kallmek3nny/ios-27/pull/50)

merged: 2026-10-28T17:43:13Z · source changes awaiting function-level audit.

- **dyld / image graph**: 3 source files, 6 fixtures, +520/-27 lines
  - added declarations: `ios27_images_initialization_image`, `ios27_images_load`, `ios27_images_load_with_paths`

### [merged PR #49](https://github.com/kallmek3nny/ios-27/pull/49)

merged: 2026-10-28T17:45:40Z · source changes awaiting function-level audit.

- **mach ipc model**: 7 source files, 3 fixtures, +954/-43 lines
  - added declarations: `ios27_mach_v2_receive`, `ios27_mach_v2_receive_guest_ool`, `ios27_mach_v2_receive_set`, `ios27_mach_v2_receive_trailer`, `ios27_mach_v2_send`, `ios27_mach_v2_send_guest_ool`, `ios27_mach_v2_set_add`, `ios27_mach_v2_set_allocate`, `ios27_mach_v2_set_destroy`, `ios27_mach_v2_set_remove`, `ios27_mach_v2_validate_external`

### [merged PR #48](https://github.com/kallmek3nny/ios-27/pull/48)

merged: 2026-10-28T17:40:35Z · source changes awaiting function-level audit.

- **mach-o parser and native loader**: 3 source files, 4 fixtures, +529/-13 lines
  - added declarations: `ios27_arm64_enter_main`, `ios27_run_executable_argv`, `ios27_run_freestanding`

### [merged PR #43](https://github.com/kallmek3nny/ios-27/pull/43)

merged: 2026-10-28T17:07:51Z · source changes awaiting function-level audit.

- **mach-o parser and native loader**: 2 source files, 2 fixtures, +115/-2 lines

### [merged PR #42](https://github.com/kallmek3nny/ios-27/pull/42)

merged: 2026-10-28T16:53:49Z · source changes awaiting function-level audit.

- **dyld / image graph**: 3 source files, 6 fixtures, +494/-34 lines

### [merged PR #41](https://github.com/kallmek3nny/ios-27/pull/41)

merged: 2026-10-28T16:50:27Z · source changes awaiting function-level audit.

- **bsd syscall boundary**: 1 source files, 1 fixtures, +13/-1 lines
- **mach ipc model**: 4 source files, 3 fixtures, +515/-76 lines
  - added declarations: `ios27_mach_v2_poll_dead_name`, `ios27_mach_v2_watch_dead_name`

### [merged PR #40](https://github.com/kallmek3nny/ios-27/pull/40)

merged: 2026-10-28T16:55:05Z · source changes awaiting function-level audit.

- **mach-o parser and native loader**: 3 source files, 5 fixtures, +778/-17 lines

### [merged PR #39](https://github.com/kallmek3nny/ios-27/pull/39)

merged: 2026-10-28T16:27:33Z · source changes awaiting function-level audit.

- **dyld / image graph**: 3 source files, 2 fixtures, +144/-23 lines

### [merged PR #38](https://github.com/kallmek3nny/ios-27/pull/38)

merged: 2026-10-28T16:26:28Z · source changes awaiting function-level audit.

- **mach-o parser and native loader**: 1 source files, 1 fixtures, +284/-4 lines

### [merged PR #37](https://github.com/kallmek3nny/ios-27/pull/37)

merged: 2026-10-28T16:28:41Z · source changes awaiting function-level audit.

- **mach ipc model**: 4 source files, 3 fixtures, +262/-9 lines

### [merged PR #32](https://github.com/kallmek3nny/ios-27/pull/32)

merged: 2026-10-28T00:35:12Z · source changes awaiting function-level audit.

- **dyld / image graph**: 1 source files, 1 fixtures, +17/-3 lines
- **mach-o parser and native loader**: 2 source files, 1 fixtures, +78/-12 lines

### [merged PR #13](https://github.com/kallmek3nny/ios-27/pull/13)

merged: 2026-10-26T17:48:36Z · source changes awaiting function-level audit.

- **mach ipc model**: 1 source files, 1 fixtures, +74/-1 lines

## verification policy

changed paths and added declarations are parsed from GitHub PR file patches or main-vs-branch diffs, not commit messages. CI status is a hint only. staged branches may fail integration, omit needed tests, or duplicate already merged work. only separately reviewed catalog updates from merged main can change confirmed target statuses.

Refresh: `timeout 150s python3 tools/scan_branch_activity.py`, then `timeout 15s node tools/compat_blocks.cjs`. a scheduled workflow checks for new agent work at least every 15 minutes, subject to GitHub Actions scheduling delays.

