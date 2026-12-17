# phase 27j: thread-local imports bound to TLV descriptors (C), and a portable CPU-expiry test

## TLV binds

**Result:** thread-local chained imports are no longer refused. A
thread-local export's value is the offset of a 24-byte TLV descriptor
(`{thunk, key, offset}`). dyld binds the client's import slot to that
descriptor's address, and compiled code calls the descriptor's thunk
through it. The binder now does the same. The import is resolved like any
other: direct, through explicit or implicit re-exports, or by self, flat or
weak lookup ([phase 27i](phase27i-special-ordinals.md)). It is then checked
and bound as follows:

- the descriptor `[address, address + 24)` must lie inside one
  `S_THREAD_LOCAL_VARIABLES` section of the provider, whether that is a cache
  image or the client itself; otherwise the resolution is malformed (-1);
- the slot gets the descriptor address, slid for cache images or at
  `load_base` for the client, plus the usual addends;
- `bindings.tlv` counts these imports.

**Not delivered:** the TLV runtime. The descriptors' thunk and key are
initialized by dyld (`tlv_get_addr`, pthread keys, per-thread allocation),
and nothing here does that. A bound TLV import is an address, never usable
thread storage. In a real Simulator cache the thunk lives in libdyld, and
pthread keys are in libsystem_pthread, which is one of the zero-filled host
libraries from [phase 27g](phase27g-host-placeholders.md).

`ios27_cache_resolve_symbol` now also rejects a thread-local export whose
value is not a descriptor. Previously its address only had to lie inside
some segment.

### tests

`dyld-shared-cache` adds a `__DATA,__thread_vars` section to libfixture and
checks the following on arm64 v2 and arm64e v5 caches:

- the export resolves to the descriptor directly and through the
  framework's re-export;
- a client binds it directly (with and without an 8-byte addend), through
  the framework, and by flat lookup, at slide `0x4000000`;
- three TLV imports are counted, and the other imports are unaffected;
- a descriptor in an `S_REGULAR` section, a section shorter than one
  descriptor, and a client's own TLV export outside any TLV section are all
  refused as malformed.

The earlier refusal cases for thread-local imports
([27f](phase27f-cache-binding.md)) and self TLV definitions
([27i](phase27i-special-ordinals.md)) are replaced: the first is now a
bind, and the second is now a self stub-resolver refusal.

## contained-process-cpu-expiry on kernels without CONFIG_PROC_CHILDREN

`contained-process-cpu-expiry` had failed on this development sandbox since
before milestone 06. The fork-callback case passed; then `child > 0`
failed with `ENOENT`. The test found the guest through
`/proc/PID/task/TID/children`, which exists only with
`CONFIG_PROC_CHILDREN`. This Kata Containers guest kernel (Linux 6.18) is
built without it. The test now falls back to scanning `/proc/N/stat` for
the launcher's single child, parsing after the last `)` so a `comm` with
spaces cannot confuse it. The supervisor, the limits checked and the
signals required are unchanged. Only the test's way of finding the guest
changed. It passed 4 runs out of 4 here.

## measured 2026-11-29

- x86_64 Clang: **62/62**, the first fully green run here.
- x86_64 GCC: 62/62.
- [qemu lane](qemu-arm64-lane.md): 46/46.
- ASan and UBSan: clean on the cache tests.

No real Apple cache, ARM64 CI or device run yet.
