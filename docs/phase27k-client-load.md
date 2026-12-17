# phase 27k: loading a client image next to the live dyld cache (C)

**Result:** a standalone image can now be loaded into this process next to
the cache that [phase 27d](phase27d-cache-mapping.md) maps. The pieces from
phases 27d through 27j now run as one loader path:

1. `ios27_cache_map` maps the cache at its slid, preferred addresses, with
   no executable pages.
2. `ios27_cache_client_load` reserves one anonymous private range for the
   client, wherever the kernel chooses.
3. All of the client's chained fixups are applied at that runtime base, in
   a private copy. Imports are bound against the mapping's slide through
   re-exports and the special ordinals, TLV imports bind to their
   descriptors, arm64e authenticated binds are signed, and internal rebases
   point into the loaded client.
4. Every bound cache address is checked against the live mapping
   (`ios27_cache_bind_check_mapped`).
5. The segments are copied in and sealed with their `initprot` minus
   `PROT_EXEC`, and the result is confirmed in `/proc/self/maps`.

Any failure unmaps everything and clears the output. The client file is
never written.

The client must have host-page-aligned, non-overlapping segments within a
64 MiB span. Zero-size and no-access (`__PAGEZERO`-style) segments are
skipped.

**Not delivered, on purpose:** execution. Code segments are mapped
read-only and counted in `exec_withheld`, so nothing in the client or the
cache can run. Making the client's `__TEXT` executable would be a small
change. The reason not to is that, against a real Simulator cache, its
first calls would land in the zero-filled host libraries
([phase 27g](phase27g-host-placeholders.md)). Also not delivered: the
dyld-managed state a running image expects (initializers, TLV runtime, ObjC
registration, `dyld_all_image_infos`), loading the client's own dependency
closure, and 16 KiB-page fixtures. The test client uses 4 KiB segments and
skips on 16 KiB hosts.

## CLI

```sh
./build/ios27 cache-info dyld_shared_cache_arm64 --images 0 \
    --map --slide 0x4000000 --load-client client.dylib
# map: 4 regions, 81920 bytes at slide 0x4000000, 6 rebases, /proc/self/maps verified, no executable pages
# client-load: 3 segments, 16384 bytes at 0x7f…000 (preferred 0x100000000), 4 imports bound, exec withheld from 1 segments, /proc/self/maps verified
# client-load: client released
```

arm64e clients are signed only with hardware PAC keys. Without them the CLI
refuses.

## tests

`dyld-shared-cache`, on arm64 v2 and arm64e v5 caches at slide
`0x4000000`, checks the following on the client as loaded, reading its own
`__DATA` page:

- bound slots hold the slid cache addresses. On arm64e, the authenticated
  ones are signed at the slot's actual runtime address.
- the internal rebase points into the loaded client, not at its preferred
  base.
- a pointer read from a bound slot yields the cache's own bytes.
- `__TEXT` is read-only and faults on write; `__DATA` is writable; one
  segment had exec withheld.
- the client file is byte-identical afterwards, and unloading frees the
  range.

It also checks these refusals, each of which leaves nothing mapped:

- an arm64e client without a signer;
- a mapping with a different slide;
- a misaligned segment.

`dyld-shared-cache-crosscheck` runs the CLI path end to end on 4 KiB hosts.

Measured 2026-11-29:

- x86_64 Clang and GCC: 62/62 each.
- [qemu lane](qemu-arm64-lane.md): 46/46, with both live client loads
  running there.
- Under ASan the live cases skip, because ASan's shadow memory occupies the
  cache's fixed region at every legal slide. The loader runs only in the
  non-ASan builds.

No real Apple cache, ARM64 CI or device run yet.
