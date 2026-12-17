# phase 27g: refuse binds into zero-filled simulator host code (C)

**Result:** the C resolver and binder now detect the blocker recorded in
[springboard-loading.md](springboard-loading.md). In the iOS Simulator cache,
`libsystem_kernel`, `libsystem_platform` and `libsystem_pthread` keep their
export tries but their instruction sections are zero-filled. The cache
builder expects the macOS host to supply them
(`update_dyld_sim_shared_cache.cpp`, `sMacOSHostLibs`). Until now, phase 27f
reported such imports as `resolved` and bound them. They are now classified
`host-placeholder`, counted, and refused by `ios27_cache_bind_apply`, with
the copy left unchanged.

This is the same rule as `Image.host_placeholder_ranges` and
`export_is_host_placeholder` in `tools/apple-cache-audit.py`, which the
Python bind census already applied. The C side no longer over-reports.

**Not delivered:** any replacement implementation of those libraries. This
phase only stops the binder from claiming a working binding. Code that is not
zero is reported as *unclassified*, never as verified.

## rule ([include/ios27/dyld_cache.h](../include/ios27/dyld_cache.h))

`ios27_cache_host_placeholders(index)` applies the rule to an image only when
its `LC_ID_DYLIB` is one of the three host libraries. Every non-empty
instruction section (`S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS`)
must be a regular section in an `r-x` segment, be 4-byte aligned, lie inside
its segment's VM and file spans with matching offsets, and total at most
1 MiB. A section that fails these checks is malformed (-1). If every byte is
zero, the sections are returned as placeholder ranges. Otherwise no ranges are
returned.

`ios27_cache_resolve_symbol` sets `host_placeholder` on a regular export
whose `[address, address + 4)` lies in one of the provider's ranges, after
following re-exports. Absolute and thread-local exports are never flagged.
`ios27_cache_bind_plan` gives such an import the status
`IOS27_CACHE_BIND_HOST_PLACEHOLDER`, records the address it would have
bound, and returns 1.

`ios27 cache-info --bind-image` prints `status=host-placeholder` and a
`host_placeholder=N` count, and refuses to apply.

## tests

`dyld-shared-cache` (x86_64 and AArch64, arm64 v2 and arm64e v5) rewrites
the fixture's libfixture as a zero-filled `libsystem_kernel` with one
`__text` section, and checks the following:

- the exact range is returned, and other images return no ranges;
- an export inside the range is flagged both directly and through libsub's
  re-export; one outside it and an absolute export are not;
- a client import of it is classified, counted and refused, and the copy
  stays byte-identical;
- one non-zero byte, or an install name such as `libsystem_c`, makes the
  image unclassified, and `libsystem_pthread` is classified;
- a non-regular section, a misaligned address, mismatched file and VM
  offsets, and an `rwx` `__TEXT` are refused as malformed.

The suite passes under ASan and UBSan.

`dyld-shared-cache-crosscheck` emits the same host variant. Python returns
the same single range, and the Python bind census and `ios27 cache-info
--bind-image` agree: 3 resolved, 1 host placeholder (`_sub_same` at
`0x180001180`), and 2 weak-missing.

Measured 2026-11-29: pass on x86_64 (GCC and Clang) and under the
[qemu lane](qemu-arm64-lane.md) (46/46). No real Apple cache, ARM64 CI or
device run yet.
