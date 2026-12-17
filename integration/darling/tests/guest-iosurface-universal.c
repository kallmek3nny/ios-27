#include <mach-o/dyld.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xpc/xpc.h>

extern const char *xpc_connection_get_name(xpc_connection_t connection);

typedef void (*transport_fn)(xpc_connection_t);
static transport_fn g_original_sim2host = NULL;

static void local_iosurface_transport(xpc_connection_t connection) {
    const char *service = xpc_connection_get_name(connection);
    if (service != NULL && strcmp(service, "com.apple.IOSurface.Remote") == 0) {
        /* Route IOSurface.Remote to local simulator launchd_sim (org.ios27.iosurfaced). */
        return;
    }
    if (g_original_sim2host) {
        g_original_sim2host(connection);
    }
}

__attribute__((constructor))
static void install_universal_iosurface_transport(void) {
    const char suffix[] = "/System/Library/Frameworks/IOSurface.framework/IOSurface";
    uint32_t count = _dyld_image_count();
    for (uint32_t i = 0; i < count; ++i) {
        const char *path = _dyld_get_image_name(i);
        if (!path) continue;
        size_t len = strlen(path);
        if (len < sizeof(suffix) - 1 || strcmp(path + len - (sizeof(suffix) - 1), suffix) != 0)
            continue;
        const struct mach_header *image = _dyld_get_image_header(i);
        if (!image || !(image->flags & MH_DYLIB_IN_CACHE)) return;

        /* 24A434 arm64 simulator cache IOSurface -> _xpc_connection_enable_sim2host_4sim slot. */
        uintptr_t slide = (uintptr_t)image - UINT64_C(0x1f5f9f000);
        const uint32_t *call = (const uint32_t *)(UINT64_C(0x1f5fa7d84) + slide);
        if (*call != UINT32_C(0x940023d9)) return;

        transport_fn *slot = (transport_fn *)(UINT64_C(0x22241bd60) + slide);
        transport_fn expected = (transport_fn)(UINT64_C(0x1c01135a8) + slide);
        if (*slot != expected) return;

        long page_size = sysconf(_SC_PAGESIZE);
        if (page_size <= 0 || (page_size & (page_size - 1))) return;
        void *page = (void *)((uintptr_t)slot & ~((uintptr_t)page_size - 1));
        if (mprotect(page, (size_t)page_size, PROT_READ | PROT_WRITE) != 0) return;

        g_original_sim2host = expected;
        *slot = local_iosurface_transport;
        mprotect(page, (size_t)page_size, PROT_READ);
        return;
    }
}
