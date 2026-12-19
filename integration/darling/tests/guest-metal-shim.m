/* Native Android simulator compatibility interposer for iOS 27 (24A434):
 * - Metal / IOSurface / FileProvider XPC transport (sim2host bypass for in-guest stand-ins)
 * - Dummy sandbox extensions (Darling has no __mac_syscall("Sandbox") -> ENOSYS; needed by
 *   PosterBoard/MercuryPoster, BrowserEngineKit/WebKit, chronod/WidgetKit, and ExtensionKit)
 * - System power dead-name ports (prevents geod/NSURLSession IOServiceClose deadlocks)
 * - os_state_add_handler dummy handles (prevents BaseBoard/PaperBoardUI nil crashes with os_log off)
 * - BRButtonResolverController 2s ready fallback (prevents lock/unlock hang without button haptics)
 * - iconservicesagent "_iconservices" owner hook (preserves icon & Metal shader cache)
 * - IFConcreteImage ICRIconLayer CGImage fallback (full-color Home Screen icons on cache miss)
 * - RunningBoard supportsBackgroundAudio site hook (allows suspending background audio apps)
 * - Opt-in per-app stderr/os_log capture and BrowserEngineKit extension launch tracing.
 */
#import <CoreFoundation/CoreFoundation.h>
#import <Foundation/Foundation.h>
#include <IOKit/IOKitLib.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <errno.h>
#include <execinfo.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <mach/mach.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include <xpc/xpc.h>

#define DYLD_INTERPOSE(_replacement, _replacee) \
    __attribute__((used)) static struct { const void *replacement; const void *replacee; } _interpose_##_replacee \
    __attribute__((section("__DATA,__interpose"))) = { (const void *)(uintptr_t)&_replacement, (const void *)(uintptr_t)&_replacee };

/* --------------------------------------------------------------------------
 * 1. Sim-to-host XPC transport bypass for in-guest Metal / IOSurface / FP
 * -------------------------------------------------------------------------- */
extern const char *xpc_connection_get_name(xpc_connection_t connection);
extern void xpc_connection_enable_sim2host_4sim(xpc_connection_t connection);

static void ios27_xpc_enable_sim2host(xpc_connection_t connection) {
    const char *name = connection ? xpc_connection_get_name(connection) : NULL;
    if (!name ||
        strncmp(name, "com.apple.metal.simulator", 25) == 0 ||
        strcmp(name, "com.apple.IOSurface.Remote") == 0 ||
        strcmp(name, "com.apple.FileProvider.sim2host") == 0) {
        return;
    }
    xpc_connection_enable_sim2host_4sim(connection);
}
DYLD_INTERPOSE(ios27_xpc_enable_sim2host, xpc_connection_enable_sim2host_4sim)

/* Route every process's per-process Metal simulator service lookup
 * ("com.apple.metal.simulator.<prog>") to the shared in-guest metalhostd
 * listener ("com.apple.metal.simulator"), giving WebKit.GPU, Maps, Widgets,
 * Posters, and all apps full Adreno 830 Vulkan Metal acceleration without
 * launchd failed-lookup warnings. */
extern kern_return_t bootstrap_look_up(mach_port_t bp, const char *service_name, mach_port_t *sp);

static kern_return_t ios27_bootstrap_look_up(mach_port_t bp, const char *service_name, mach_port_t *sp) {
    if (service_name && strncmp(service_name, "com.apple.metal.simulator.", 26) == 0) {
        const char *prog = getprogname();
        if (!prog || strcmp(prog, "metalhostd") != 0) {
            service_name = "com.apple.metal.simulator";
        }
    }
    return bootstrap_look_up(bp, service_name, sp);
}
DYLD_INTERPOSE(ios27_bootstrap_look_up, bootstrap_look_up)

static xpc_connection_t ios27_xpc_create_mach_service(const char *name, dispatch_queue_t targetq, uint64_t flags) {
    if (name && !(flags & XPC_CONNECTION_MACH_SERVICE_LISTENER) &&
        strncmp(name, "com.apple.metal.simulator.", 26) == 0) {
        name = "com.apple.metal.simulator";
    }
    return xpc_connection_create_mach_service(name, targetq, flags);
}
DYLD_INTERPOSE(ios27_xpc_create_mach_service, xpc_connection_create_mach_service)

/* --------------------------------------------------------------------------
 * 1b. csops / csops_audittoken entitlement blob routing via Darling syscall 169
 *     libsystem_sim_kernel returns ENOENT instead of ERANGE on short buffers
 *     (< actual size, e.g. libxpc's initial 0x408 guess), causing SpringBoard,
 *     PosterBoard, MobileSafari, lsd, pkd, chronod, and runningboardd to lose
 *     their entitlements. Darling's upgraded sys_csops reads __TEXT,__entitlements
 *     & __TEXT,__ents_der and returns ERANGE + length per XNU.
 * -------------------------------------------------------------------------- */
extern int ios27_raw_syscall(int, ...) __asm("_syscall");
extern int csops_audittoken(pid_t pid, unsigned int ops, void *useraddr, size_t usersize, audit_token_t *token);
extern int csops(pid_t pid, unsigned int ops, void *useraddr, size_t usersize);

static int ios27_is_entitlements_op(unsigned int ops) {
    return ops == 7 /* CS_OPS_ENTITLEMENTS_BLOB */ || ops == 16 /* CS_OPS_DER_ENTITLEMENTS_BLOB */;
}

static int shim_csops_audittoken(pid_t pid, unsigned int ops, void *useraddr, size_t usersize, audit_token_t *token) {
    if (ios27_is_entitlements_op(ops)) {
        return ios27_raw_syscall(169 /* SYS_csops */, pid, ops, useraddr, usersize);
    }
    return csops_audittoken(pid, ops, useraddr, usersize, token);
}
DYLD_INTERPOSE(shim_csops_audittoken, csops_audittoken)

static int shim_csops(pid_t pid, unsigned int ops, void *useraddr, size_t usersize) {
    if (ios27_is_entitlements_op(ops)) {
        return ios27_raw_syscall(169 /* SYS_csops */, pid, ops, useraddr, usersize);
    }
    return csops(pid, ops, useraddr, usersize);
}
DYLD_INTERPOSE(shim_csops, csops)

/* --------------------------------------------------------------------------
 * 2. Sandbox extensions (Darling has no MACF Sandbox syscall -> ENOSYS)
 * -------------------------------------------------------------------------- */
extern char *sandbox_extension_issue_file(const char *, const char *, uint32_t);
extern char *sandbox_extension_issue_file_to_process(const char *, const char *, uint32_t, audit_token_t);
extern char *sandbox_extension_issue_file_to_process_by_pid(const char *, const char *, uint32_t, pid_t);
extern char *sandbox_extension_issue_file_to_self(const char *, const char *, uint32_t);
extern char *sandbox_extension_issue_generic(const char *, uint32_t);
extern char *sandbox_extension_issue_generic_to_process(const char *, uint32_t, audit_token_t);
extern char *sandbox_extension_issue_generic_to_process_by_pid(const char *, uint32_t, pid_t);
extern char *sandbox_extension_issue_mach(const char *, const char *, uint32_t);
extern char *sandbox_extension_issue_mach_to_process(const char *, const char *, uint32_t, audit_token_t);
extern char *sandbox_extension_issue_mach_to_process_by_pid(const char *, const char *, uint32_t, pid_t);
extern char *sandbox_extension_issue_iokit_registry_entry_class(const char *, const char *, uint32_t);
extern char *sandbox_extension_issue_iokit_registry_entry_class_to_process(const char *, const char *, uint32_t, audit_token_t);
extern char *sandbox_extension_issue_iokit_registry_entry_class_to_process_by_pid(const char *, const char *, uint32_t, pid_t);
extern int64_t sandbox_extension_consume(const char *);
extern int sandbox_extension_release(int64_t);

static char *ios27_fake_sandbox_token(const char *cls, const char *what) {
    char buf[1200];
    snprintf(buf, sizeof(buf), "ios27-sandbox-extension;%s;%s", cls ? cls : "", what ? what : "");
    return strdup(buf);
}

static char *shim_sandbox_extension_issue_file(const char *cls, const char *path, uint32_t flags) {
    (void)flags;
    return ios27_fake_sandbox_token(cls, path);
}
DYLD_INTERPOSE(shim_sandbox_extension_issue_file, sandbox_extension_issue_file)

static char *shim_sandbox_extension_issue_file_to_process(const char *cls, const char *path, uint32_t flags, audit_token_t tok) {
    (void)flags; (void)tok;
    return ios27_fake_sandbox_token(cls, path);
}
DYLD_INTERPOSE(shim_sandbox_extension_issue_file_to_process, sandbox_extension_issue_file_to_process)

static char *shim_sandbox_extension_issue_file_to_process_by_pid(const char *cls, const char *path, uint32_t flags, pid_t pid) {
    (void)flags; (void)pid;
    return ios27_fake_sandbox_token(cls, path);
}
DYLD_INTERPOSE(shim_sandbox_extension_issue_file_to_process_by_pid, sandbox_extension_issue_file_to_process_by_pid)

static char *shim_sandbox_extension_issue_file_to_self(const char *cls, const char *path, uint32_t flags) {
    (void)flags;
    return ios27_fake_sandbox_token(cls, path);
}
DYLD_INTERPOSE(shim_sandbox_extension_issue_file_to_self, sandbox_extension_issue_file_to_self)

static char *shim_sandbox_extension_issue_generic(const char *cls, uint32_t flags) {
    (void)flags;
    return ios27_fake_sandbox_token(cls, NULL);
}
DYLD_INTERPOSE(shim_sandbox_extension_issue_generic, sandbox_extension_issue_generic)

static char *shim_sandbox_extension_issue_generic_to_process(const char *cls, uint32_t flags, audit_token_t tok) {
    (void)flags; (void)tok;
    return ios27_fake_sandbox_token(cls, NULL);
}
DYLD_INTERPOSE(shim_sandbox_extension_issue_generic_to_process, sandbox_extension_issue_generic_to_process)

static char *shim_sandbox_extension_issue_generic_to_process_by_pid(const char *cls, uint32_t flags, pid_t pid) {
    (void)flags; (void)pid;
    return ios27_fake_sandbox_token(cls, NULL);
}
DYLD_INTERPOSE(shim_sandbox_extension_issue_generic_to_process_by_pid, sandbox_extension_issue_generic_to_process_by_pid)

static char *shim_sandbox_extension_issue_mach(const char *cls, const char *name, uint32_t flags) {
    (void)flags;
    return ios27_fake_sandbox_token(cls, name);
}
DYLD_INTERPOSE(shim_sandbox_extension_issue_mach, sandbox_extension_issue_mach)

static char *shim_sandbox_extension_issue_mach_to_process(const char *cls, const char *name, uint32_t flags, audit_token_t tok) {
    (void)flags; (void)tok;
    return ios27_fake_sandbox_token(cls, name);
}
DYLD_INTERPOSE(shim_sandbox_extension_issue_mach_to_process, sandbox_extension_issue_mach_to_process)

static char *shim_sandbox_extension_issue_mach_to_process_by_pid(const char *cls, const char *name, uint32_t flags, pid_t pid) {
    (void)flags; (void)pid;
    return ios27_fake_sandbox_token(cls, name);
}
DYLD_INTERPOSE(shim_sandbox_extension_issue_mach_to_process_by_pid, sandbox_extension_issue_mach_to_process_by_pid)

static char *shim_sandbox_extension_issue_iokit_registry_entry_class(const char *cls, const char *entry, uint32_t flags) {
    (void)flags;
    return ios27_fake_sandbox_token(cls, entry);
}
DYLD_INTERPOSE(shim_sandbox_extension_issue_iokit_registry_entry_class, sandbox_extension_issue_iokit_registry_entry_class)

static char *shim_sandbox_extension_issue_iokit_registry_entry_class_to_process(const char *cls, const char *entry, uint32_t flags, audit_token_t tok) {
    (void)flags; (void)tok;
    return ios27_fake_sandbox_token(cls, entry);
}
DYLD_INTERPOSE(shim_sandbox_extension_issue_iokit_registry_entry_class_to_process, sandbox_extension_issue_iokit_registry_entry_class_to_process)

static char *shim_sandbox_extension_issue_iokit_registry_entry_class_to_process_by_pid(const char *cls, const char *entry, uint32_t flags, pid_t pid) {
    (void)flags; (void)pid;
    return ios27_fake_sandbox_token(cls, entry);
}
DYLD_INTERPOSE(shim_sandbox_extension_issue_iokit_registry_entry_class_to_process_by_pid, sandbox_extension_issue_iokit_registry_entry_class_to_process_by_pid)

static int64_t shim_sandbox_extension_consume(const char *token) {
    if (!token) {
        errno = EINVAL;
        return -1;
    }
    static int64_t next_handle = 1;
    return __atomic_fetch_add(&next_handle, 1, __ATOMIC_RELAXED);
}
DYLD_INTERPOSE(shim_sandbox_extension_consume, sandbox_extension_consume)

static int shim_sandbox_extension_release(int64_t handle) {
    (void)handle;
    return 0;
}
DYLD_INTERPOSE(shim_sandbox_extension_release, sandbox_extension_release)

/* --------------------------------------------------------------------------
 * 3. System power dead-name ports (avoids NSURLSession/geod IOServiceClose hang)
 * -------------------------------------------------------------------------- */
typedef void (*ios27_power_cb_t)(void *refcon, io_service_t service, uint32_t messageType, void *messageArgument);
extern io_connect_t IORegisterForSystemPower(void *refcon, IONotificationPortRef *thePortRef,
                                             ios27_power_cb_t callback, io_object_t *notifier);
extern IOReturn IODeregisterForSystemPower(io_object_t *notifier);
extern IOReturn IOAllowPowerChange(io_connect_t kernelPort, intptr_t notificationID);

static mach_port_t g_fake_ports[64];
static int g_fake_nports;

static mach_port_t ios27_fake_port(void) {
    mach_port_t port = MACH_PORT_NULL;
    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) == KERN_SUCCESS) {
        mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND);
        mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_RECEIVE, -1);
    }
    int idx = __atomic_fetch_add(&g_fake_nports, 1, __ATOMIC_RELAXED);
    if (idx < 64) {
        g_fake_ports[idx] = port;
    }
    return port;
}

static int ios27_is_fake_port(mach_port_t port) {
    if (port == MACH_PORT_NULL) return 0;
    int n = __atomic_load_n(&g_fake_nports, __ATOMIC_RELAXED);
    for (int i = 0; i < n && i < 64; i++) {
        if (g_fake_ports[i] == port) return 1;
    }
    return 0;
}

static IOReturn shim_IOServiceClose(io_connect_t connect) {
    return ios27_is_fake_port(connect) ? kIOReturnSuccess : IOServiceClose(connect);
}
DYLD_INTERPOSE(shim_IOServiceClose, IOServiceClose)

static kern_return_t shim_IOObjectRelease(io_object_t object) {
    return ios27_is_fake_port(object) ? KERN_SUCCESS : IOObjectRelease(object);
}
DYLD_INTERPOSE(shim_IOObjectRelease, IOObjectRelease)

static io_connect_t shim_IORegisterForSystemPower(void *refcon, IONotificationPortRef *thePortRef,
                                                  ios27_power_cb_t callback, io_object_t *notifier) {
    io_connect_t real = IORegisterForSystemPower(refcon, thePortRef, callback, notifier);
    if (real != MACH_PORT_NULL) return real;
    if (thePortRef) *thePortRef = IONotificationPortCreate(MACH_PORT_NULL);
    if (notifier) *notifier = ios27_fake_port();
    return ios27_fake_port();
}
DYLD_INTERPOSE(shim_IORegisterForSystemPower, IORegisterForSystemPower)

static IOReturn shim_IODeregisterForSystemPower(io_object_t *notifier) {
    (void)notifier;
    return kIOReturnSuccess;
}
DYLD_INTERPOSE(shim_IODeregisterForSystemPower, IODeregisterForSystemPower)

static IOReturn shim_IOAllowPowerChange(io_connect_t kernelPort, intptr_t notificationID) {
    (void)kernelPort; (void)notificationID;
    return kIOReturnSuccess;
}
DYLD_INTERPOSE(shim_IOAllowPowerChange, IOAllowPowerChange)

/* --------------------------------------------------------------------------
 * 4. os_state_add_handler dummy handles (OS_ACTIVITY_MODE=disable safe)
 * -------------------------------------------------------------------------- */
typedef uint64_t os_state_handle_t;
extern os_state_handle_t os_state_add_handler(dispatch_queue_t queue, void *block);
extern void os_state_remove_handler(os_state_handle_t handle);
#define IOS27_STATE_HANDLE_BASE 0x7a000000ULL

static os_state_handle_t shim_os_state_add_handler(dispatch_queue_t queue, void *block) {
    static uint64_t next = IOS27_STATE_HANDLE_BASE;
    os_state_handle_t h = os_state_add_handler(queue, block);
    return h ? h : __atomic_add_fetch(&next, 1, __ATOMIC_RELAXED);
}
DYLD_INTERPOSE(shim_os_state_add_handler, os_state_add_handler)

static void shim_os_state_remove_handler(os_state_handle_t handle) {
    if (handle <= IOS27_STATE_HANDLE_BASE || handle > IOS27_STATE_HANDLE_BASE + 0x1000000ULL) {
        os_state_remove_handler(handle);
    }
}
DYLD_INTERPOSE(shim_os_state_remove_handler, os_state_remove_handler)

/* --------------------------------------------------------------------------
 * 5. Opt-in ObjC exception logger (stderr; gated behind IOS27_EXCEPTION_TRACE=1
 *    so normal caught exceptions like Trial namespace misses in searchd and
 *    FileProvider don't pay 32x dladdr() dyld-cache scans on every boot)
 * -------------------------------------------------------------------------- */
extern void objc_exception_throw(id exception) __attribute__((noreturn));

static int g_exception_trace = -1;

static int ios27_exception_trace_enabled(void) {
    int v = __atomic_load_n(&g_exception_trace, __ATOMIC_RELAXED);
    if (v < 0) {
        const char *env = getenv("IOS27_EXCEPTION_TRACE");
        v = (env && env[0] == '1') ? 1 : 0;
        __atomic_store_n(&g_exception_trace, v, __ATOMIC_RELAXED);
    }
    return v;
}

static void ios27_print_cfstring(const char *label, CFStringRef s) {
    char buf[1024] = "(null)";
    if (s) {
        CFStringGetCString(s, buf, sizeof(buf), kCFStringEncodingUTF8);
    }
    char line[1200];
    int n = snprintf(line, sizeof(line), "ios27-shim: exception %s: %s\n", label, buf);
    if (n > 0) (void)write(2, line, (size_t)n);
}

static void shim_objc_exception_throw(id exception) __attribute__((noreturn));
static void shim_objc_exception_throw(id exception) {
    if (ios27_exception_trace_enabled()) {
        CFStringRef (*msg)(id, SEL) = (CFStringRef (*)(id, SEL))objc_msgSend;
        ios27_print_cfstring("name", msg(exception, sel_registerName("name")));
        ios27_print_cfstring("reason", msg(exception, sel_registerName("reason")));
        void *frames[32];
        int n = backtrace(frames, 32);
        for (int i = 0; i < n; i++) {
            Dl_info info;
            char line[512];
            int len;
            if (dladdr(frames[i], &info) && info.dli_fname) {
                const char *base = strrchr(info.dli_fname, '/');
                base = base ? base + 1 : info.dli_fname;
                len = snprintf(line, sizeof(line), "ios27-shim:   %p %s+%#lx (%s+%#lx)\n",
                               frames[i], base,
                               (unsigned long)((const char *)frames[i] - (const char *)info.dli_fbase),
                               info.dli_sname ? info.dli_sname : "?",
                               info.dli_saddr ? (unsigned long)((const char *)frames[i] - (const char *)info.dli_saddr) : 0UL);
            } else {
                len = snprintf(line, sizeof(line), "ios27-shim:   %p\n", frames[i]);
            }
            if (len > 0) (void)write(2, line, (size_t)len);
        }
    }
    objc_exception_throw(exception);
}
DYLD_INTERPOSE(shim_objc_exception_throw, objc_exception_throw)

/* --------------------------------------------------------------------------
 * 6. BRButtonResolverController 2s ready fallback (prevents lock/unlock hang)
 * -------------------------------------------------------------------------- */
static IMP g_br_ready_orig;

static void ios27_br_ready(id self, SEL sel, dispatch_queue_t q, void (^blk)(void)) {
    if (!blk || !q) {
        ((void (*)(id, SEL, dispatch_queue_t, void (^)(void)))g_br_ready_orig)(self, sel, q, blk);
        return;
    }
    int *fired = calloc(1, sizeof(int));
    id b_obj = ((id (*)(id, SEL))objc_msgSend)((id)blk, sel_registerName("copy"));
    void (^b)(void) = (void (^)(void))b_obj;
    void (^once)(void) = ^{
        if (__sync_bool_compare_and_swap(fired, 0, 1)) {
            b();
        }
    };
    ((void (*)(id, SEL, dispatch_queue_t, void (^)(void)))g_br_ready_orig)(self, sel, q, once);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(2 * NSEC_PER_SEC)), q, ^{
        if (__sync_bool_compare_and_swap(fired, 0, 1)) {
            static const char msg[] = "ios27-shim: ButtonResolver ready fallback fired after 2s\n";
            (void)write(2, msg, sizeof(msg) - 1);
            b();
        }
    });
}

static void ios27_br_added(const struct mach_header *mh, intptr_t slide) {
    (void)mh; (void)slide;
    if (g_br_ready_orig) return;
    Class c = objc_getClass("BRButtonResolverController");
    Method m = c ? class_getInstanceMethod(c, sel_registerName("scheduleReadyNotificationOnDispatchQueue:withBlock:")) : NULL;
    if (m) {
        g_br_ready_orig = method_setImplementation(m, (IMP)ios27_br_ready);
    }
}

/* --------------------------------------------------------------------------
 * 7. iconservicesagent "_iconservices" file owner hook
 * -------------------------------------------------------------------------- */
static IMP g_owner_orig[2];

static id ios27_owner_name(id self, SEL sel, int slot) {
    id num = ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("fileOwnerAccountID"));
    if (num && ((unsigned int (*)(id, SEL))objc_msgSend)(num, sel_registerName("unsignedIntValue")) == getuid()) {
        return (id)CFSTR("_iconservices");
    }
    return ((id (*)(id, SEL))g_owner_orig[slot])(self, sel);
}

static id ios27_owner_name0(id self, SEL sel) { return ios27_owner_name(self, sel, 0); }
static id ios27_owner_name1(id self, SEL sel) { return ios27_owner_name(self, sel, 1); }

static void ios27_owner_added(const struct mach_header *mh, intptr_t slide) {
    (void)mh; (void)slide;
    static const char *const classes[2] = { "NSDictionary", "NSFileAttributes" };
    static const IMP imps[2] = { (IMP)ios27_owner_name0, (IMP)ios27_owner_name1 };
    SEL sel = sel_registerName("fileOwnerAccountName");
    for (int k = 0; k < 2; k++) {
        Class cls = g_owner_orig[k] ? Nil : objc_getClass(classes[k]);
        if (!cls) continue;
        unsigned int count = 0;
        Method *methods = class_copyMethodList(cls, &count);
        for (unsigned int i = 0; i < count; i++) {
            if (method_getName(methods[i]) == sel) {
                g_owner_orig[k] = method_setImplementation(methods[i], imps[k]);
                break;
            }
        }
        free(methods);
    }
}

/* --------------------------------------------------------------------------
 * 8. IFConcreteImage ICRIconLayer CGImage fallback
 * -------------------------------------------------------------------------- */
static IMP g_ifimage_orig;

static id ios27_ifimage_calayer(id self, SEL sel) {
    id layer = ((id (*)(id, SEL))g_ifimage_orig)(self, sel);
    if (layer) return layer;
    void *image = ((void *(*)(id, SEL))objc_msgSend)(self, sel_registerName("CGImage"));
    Class ca = objc_getClass("CALayer");
    if (!image || !ca) return nil;
    Class tx = objc_getClass("CATransaction");
    bool bg = !pthread_main_np() && tx;
    if (bg) {
        ((void (*)(Class, SEL))objc_msgSend)(tx, sel_registerName("begin"));
        if (class_respondsToSelector(object_getClass((id)tx), sel_registerName("activateBackground:"))) {
            ((void (*)(Class, SEL, BOOL))objc_msgSend)(tx, sel_registerName("activateBackground:"), YES);
        }
    }
    layer = ((id (*)(Class, SEL))objc_msgSend)(ca, sel_registerName("layer"));
    ((void (*)(id, SEL, id))objc_msgSend)(layer, sel_registerName("setContents:"), (id)image);
    double scale = ((double (*)(id, SEL))objc_msgSend)(self, sel_registerName("scale"));
    if (scale > 0.0) {
        ((void (*)(id, SEL, double))objc_msgSend)(layer, sel_registerName("setContentsScale:"), scale);
    }
    if (bg) {
        ((void (*)(Class, SEL))objc_msgSend)(tx, sel_registerName("commit"));
    }
    return layer;
}

static void ios27_ifimage_added(const struct mach_header *mh, intptr_t slide) {
    (void)mh; (void)slide;
    if (g_ifimage_orig) return;
    Class cls = objc_getClass("IFConcreteImage");
    Method m = cls ? class_getInstanceMethod(cls, sel_registerName("ICRIconLayer")) : NULL;
    if (!m) return;
    g_ifimage_orig = method_setImplementation(m, (IMP)ios27_ifimage_calayer);
}

/* --------------------------------------------------------------------------
 * 9. RunningBoard supportsBackgroundAudio site hook (lets Maps/Audio suspend)
 * -------------------------------------------------------------------------- */
static uintptr_t g_rb_site;
static IMP g_rb_audio_orig[2];

static BOOL ios27_rb_audio(id self, SEL sel, int k, uintptr_t ret) {
    if (g_rb_site && ret == g_rb_site) {
        return NO;
    }
    return ((BOOL (*)(id, SEL))g_rb_audio_orig[k])(self, sel);
}

static BOOL ios27_rb_audio0(id self, SEL sel) {
    return ios27_rb_audio(self, sel, 0, (uintptr_t)__builtin_return_address(0));
}

static BOOL ios27_rb_audio1(id self, SEL sel) {
    return ios27_rb_audio(self, sel, 1, (uintptr_t)__builtin_return_address(0));
}

static uintptr_t ios27_rb_find_site(const struct mach_header *mh) {
    unsigned long size = 0;
    const uint8_t *text = getsegmentdata((const struct mach_header_64 *)mh, "__TEXT", &size);
    static const char msg[] = "Ignoring suspend because this process is simulated and has background audio";
    const uint8_t *str = text ? (const uint8_t *)memmem(text, size, msg, sizeof(msg) - 1) : NULL;
    if (!str) return 0;
    uintptr_t saddr = (uintptr_t)str;
    const uint32_t *code = (const uint32_t *)text;
    size_t n = size / 4;
    for (size_t i = 0; i + 2 < n; i++) {
        uint32_t a = code[i];
        if ((a & 0x9f00001fU) != 0x90000000U) continue;
        int64_t imm = ((((int64_t)((a >> 5) & 0x7ffffU) << 2) | ((a >> 29) & 3U)) << 43) >> 43;
        uintptr_t page = (((uintptr_t)&code[i]) & ~0xfffULL) + (uintptr_t)(imm << 12);
        uint32_t b = code[i + 1];
        if ((b & 0xffc003ffU) != 0x91000000U || ((b >> 5) & 31U) != (a & 31U)) continue;
        if (page + ((b >> 10) & 0xfffU) != saddr) continue;
        for (size_t k = 1; k < 20 && i >= k + 1; k++) {
            uint32_t cbz = code[i - k];
            if ((cbz & 0xff00001fU) == 0x34000000U && (code[i - k - 1] & 0xfc000000U) == 0x94000000U) {
                return (uintptr_t)&code[i - k];
            }
        }
    }
    return 0;
}

static int g_stderr_redirected;
static IMP g_rb_bsxpc_props_orig;
static IMP g_rb_xpc_props_orig;
static Ivar g_rb_ivar_xpc_props;
static pthread_mutex_t g_rb_xpc_lock = PTHREAD_MUTEX_INITIALIZER;

static BOOL ios27_rb_is_transient_xpc_props(id props) {
    if (!props) return YES;
    id exe = ((id (*)(id, SEL))objc_msgSend)(props, sel_registerName("executablePath"));
    if (!exe) return YES;
    const char *s = ((const char *(*)(id, SEL))objc_msgSend)(exe, sel_registerName("UTF8String"));
    if (!s || s[0] == '\0') return YES;
    size_t n = strlen(s);
    static const char suffix[] = "/xpcproxy_sim";
    size_t sn = sizeof(suffix) - 1;
    return (n >= sn && strcmp(s + n - sn, suffix) == 0);
}

static id ios27_rb_bsxpc_props(id self, SEL sel, id ident) {
    id res = ((id (*)(id, SEL, id))g_rb_bsxpc_props_orig)(self, sel, ident);
    if (ios27_rb_is_transient_xpc_props(res)) {
        /* launchd_sim notifies runningboardd as soon as xpcproxy_sim checks in,
         * which can precede xpcproxy_sim's execve() into the real app/extension.
         * Never leave a transient xpcproxy_sim (or nil) RBXPCBundleProperties
         * permanently cached for this PID, or RunningBoard will forever report
         * extensionPointIdentifier == nil / IsExtension == 0. */
        ((void (*)(id, SEL, id))objc_msgSend)(self, sel_registerName("removePropertiesForIdentifier:"), ident);
        id res2 = ((id (*)(id, SEL, id))g_rb_bsxpc_props_orig)(self, sel, ident);
        if (ios27_rb_is_transient_xpc_props(res2)) {
            ((void (*)(id, SEL, id))objc_msgSend)(self, sel_registerName("removePropertiesForIdentifier:"), ident);
            if (g_stderr_redirected) {
                int pid = ident ? ((int (*)(id, SEL))objc_msgSend)(ident, sel_registerName("pid")) : -1;
                id exe = res2 ? ((id (*)(id, SEL))objc_msgSend)(res2, sel_registerName("executablePath")) : nil;
                const char *es = exe ? ((const char *(*)(id, SEL))objc_msgSend)(exe, sel_registerName("UTF8String")) : "(nil)";
                dprintf(2, "ios27-rb: evicted transient BSXPC props pid=%d exe=%s\n", pid, es ?: "(nil)");
            }
        }
        return res2;
    }
    return res;
}

static id ios27_rb_xpc_props(id self, SEL sel) {
    id res = ((id (*)(id, SEL))g_rb_xpc_props_orig)(self, sel);
    if (g_rb_ivar_xpc_props && ios27_rb_is_transient_xpc_props(res)) {
        pthread_mutex_lock(&g_rb_xpc_lock);
        id prev = object_getIvar(self, g_rb_ivar_xpc_props);
        if (prev && ios27_rb_is_transient_xpc_props(prev)) {
            object_setIvar(self, g_rb_ivar_xpc_props, nil);
            ((void (*)(id, SEL))objc_msgSend)(prev, sel_registerName("release"));
        }
        pthread_mutex_unlock(&g_rb_xpc_lock);
    }
    return res;
}

static void ios27_rb_added(const struct mach_header *mh, intptr_t slide) {
    (void)mh; (void)slide;
    if (!g_rb_site) {
        uint32_t n = _dyld_image_count();
        for (uint32_t i = 0; i < n; i++) {
            const char *name = _dyld_get_image_name(i);
            if (name && strstr(name, "/RunningBoard.framework/")) {
                g_rb_site = ios27_rb_find_site(_dyld_get_image_header(i));
                break;
            }
        }
    }
    if (!g_rb_bsxpc_props_orig) {
        Class bsx = objc_getClass("RBBundlePropertiesBSXPCProvider");
        if (bsx) {
            Method m = class_getInstanceMethod(bsx, sel_registerName("propertiesForIdentifier:"));
            if (m) g_rb_bsxpc_props_orig = method_setImplementation(m, (IMP)ios27_rb_bsxpc_props);
        }
    }
    if (!g_rb_xpc_props_orig) {
        Class bp = objc_getClass("RBBundleProperties");
        if (bp) {
            g_rb_ivar_xpc_props = class_getInstanceVariable(bp, "_xpcBundleProperties");
            Method m = class_getInstanceMethod(bp, sel_registerName("_xpcBundleProperties"));
            if (m && g_rb_ivar_xpc_props) g_rb_xpc_props_orig = method_setImplementation(m, (IMP)ios27_rb_xpc_props);
        }
    }
    if (!g_rb_site) return;
    static const char *const cls[2] = { "RBBundleProperties", "RBLSBundleProperties" };
    static const IMP imp[2] = { (IMP)ios27_rb_audio0, (IMP)ios27_rb_audio1 };
    SEL sel = sel_registerName("supportsBackgroundAudio");
    for (int k = 0; k < 2; k++) {
        Class c = g_rb_audio_orig[k] ? Nil : objc_getClass(cls[k]);
        if (!c) continue;
        unsigned int cnt = 0;
        Method *ms = class_copyMethodList(c, &cnt);
        for (unsigned int i = 0; i < cnt; i++) {
            if (method_getName(ms[i]) == sel) {
                g_rb_audio_orig[k] = method_setImplementation(ms[i], imp[k]);
                break;
            }
        }
        free(ms);
    }
}

/* --------------------------------------------------------------------------
 * 10. Opt-in per-app stderr/os_log capture & BrowserEngineKit launch trace
 * -------------------------------------------------------------------------- */
typedef void (^ios27_be_done_t)(id, id);
static IMP g_be_orig[6];
static const char *g_be_names[6];
static int g_extdiag_enabled;

static ios27_be_done_t ios27_be_wrap(int idx, ios27_be_done_t done) {
    double t0 = CFAbsoluteTimeGetCurrent();
    ios27_be_done_t done_copy = done ? (ios27_be_done_t)((id (*)(id, SEL))objc_msgSend)((id)done, sel_registerName("copy")) : nil;
    ios27_be_done_t wrapped = ^(id p, id e) {
        const char *ps = p ? ((const char *(*)(id, SEL))objc_msgSend)(((id (*)(id, SEL))objc_msgSend)(p, sel_registerName("description")), sel_registerName("UTF8String")) : "(nil)";
        const char *es = e ? ((const char *(*)(id, SEL))objc_msgSend)(((id (*)(id, SEL))objc_msgSend)(e, sel_registerName("description")), sel_registerName("UTF8String")) : "(nil)";
        dprintf(2, "ios27-extdiag: %.3f %s done in %.3fs proc=%s err=%s\n",
                CFAbsoluteTimeGetCurrent(), g_be_names[idx], CFAbsoluteTimeGetCurrent() - t0, ps ?: "(nil)", es ?: "(nil)");
        if (done_copy) done_copy(p, e);
    };
    return (ios27_be_done_t)((id (*)(id, SEL))objc_msgSend)((id)wrapped, sel_registerName("copy"));
}

static void ios27_be_h3(int idx, id c, SEL s, id b, id ih, ios27_be_done_t d) {
    const char *bs = b ? ((const char *(*)(id, SEL))objc_msgSend)(((id (*)(id, SEL))objc_msgSend)(b, sel_registerName("description")), sel_registerName("UTF8String")) : "(nil)";
    dprintf(2, "ios27-extdiag: %.3f %s bundle=%s\n", CFAbsoluteTimeGetCurrent(), g_be_names[idx], bs ?: "(nil)");
    ((void (*)(id, SEL, id, id, ios27_be_done_t))g_be_orig[idx])(c, s, b, ih, ios27_be_wrap(idx, d));
}
static void ios27_be_h2(int idx, id c, SEL s, id ih, ios27_be_done_t d) {
    dprintf(2, "ios27-extdiag: %.3f %s\n", CFAbsoluteTimeGetCurrent(), g_be_names[idx]);
    ((void (*)(id, SEL, id, ios27_be_done_t))g_be_orig[idx])(c, s, ih, ios27_be_wrap(idx, d));
}

static void ios27_be0(id c, SEL s, id b, id ih, ios27_be_done_t d) { ios27_be_h3(0, c, s, b, ih, d); }
static void ios27_be1(id c, SEL s, id ih, ios27_be_done_t d) { ios27_be_h2(1, c, s, ih, d); }
static void ios27_be2(id c, SEL s, id b, id ih, ios27_be_done_t d) { ios27_be_h3(2, c, s, b, ih, d); }
static void ios27_be3(id c, SEL s, id ih, ios27_be_done_t d) { ios27_be_h2(3, c, s, ih, d); }
static void ios27_be4(id c, SEL s, id b, id ih, ios27_be_done_t d) { ios27_be_h3(4, c, s, b, ih, d); }
static void ios27_be5(id c, SEL s, id ih, ios27_be_done_t d) { ios27_be_h2(5, c, s, ih, d); }

static void ios27_be_hook(int idx, const char *cls, const char *sel_name, IMP fn) {
    Class c = objc_getClass(cls);
    Method m = c ? class_getClassMethod(c, sel_registerName(sel_name)) : NULL;
    g_be_names[idx] = sel_name;
    if (m) {
        g_be_orig[idx] = method_setImplementation(m, fn);
    }
}

static void ios27_lsdiag_once(void) {
    static int ran;
    if (__sync_lock_test_and_set(&ran, 1)) return;
    char boot_uuid[64] = {0}, prod_ver[64] = {0};
    size_t bl = sizeof(boot_uuid) - 1, pl = sizeof(prod_ver) - 1;
    int r1 = sysctlbyname("kern.bootsessionuuid", boot_uuid, &bl, NULL, 0);
    int r2 = sysctlbyname("kern.osproductversion", prod_ver, &pl, NULL, 0);
    uint32_t cs_flags = 0;
    int r3 = ios27_raw_syscall(169, getpid(), 0, &cs_flags, sizeof(cs_flags));
    uint8_t ent_hdr[8] = {0};
    int r4 = ios27_raw_syscall(169, getpid(), 7, ent_hdr, sizeof(ent_hdr));
    int e4 = errno;
    uint32_t ent_len = ((uint32_t)ent_hdr[4] << 24) | ((uint32_t)ent_hdr[5] << 16) | ((uint32_t)ent_hdr[6] << 8) | ent_hdr[7];
    dprintf(2, "ios27-lsdiag: prog=%s pid=%d bootsession=(%d,'%s') osprod=(%d,'%s') cs_status=(%d,0x%x) cs_ent=(%d,errno=%d,len=%u)\n",
            getprogname() ?: "?", getpid(), r1, boot_uuid, r2, prod_ver, r3, cs_flags, r4, e4, ent_len);
    Class url_cls = objc_getClass("NSURL");
    if (url_cls) {
        const char *rt = getenv("SIMULATOR_ROOT");
        if (rt && *rt) {
            char ap[512];
            snprintf(ap, sizeof(ap), "%s/Applications/MobileSafari.app", rt);
            id nsstr = ((id (*)(Class, SEL, const char *))objc_msgSend)(objc_getClass("NSString"), sel_registerName("stringWithUTF8String:"), ap);
            id url = ((id (*)(Class, SEL, id, BOOL))objc_msgSend)(url_cls, sel_registerName("fileURLWithPath:isDirectory:"), nsstr, YES);
            id val = nil, err = nil;
            BOOL ok = ((BOOL (*)(id, SEL, id *, id, id *))objc_msgSend)(url, sel_registerName("getResourceValue:forKey:error:"), &val, (id)CFSTR("NSURLCanonicalPathKey"), &err);
            const char *vs = val ? ((const char *(*)(id, SEL))objc_msgSend)(((id (*)(id, SEL))objc_msgSend)(val, sel_registerName("description")), sel_registerName("UTF8String")) : "(nil)";
            const char *es = err ? ((const char *(*)(id, SEL))objc_msgSend)(((id (*)(id, SEL))objc_msgSend)(err, sel_registerName("description")), sel_registerName("UTF8String")) : "(nil)";
            dprintf(2, "ios27-lsdiag: NSURLCanonicalPathKey ok=%d val=%s err=%s\n", (int)ok, vs ?: "?", es ?: "?");
        }
    }
    Class fsnode_cls = objc_getClass("FSNode");
    const char *rt0 = getenv("SIMULATOR_ROOT");
    if (fsnode_cls && rt0 && *rt0) {
        char ep[512];
        snprintf(ep, sizeof(ep), "%s/System/Library/ExtensionKit/Extensions/WebContentExtension.appex/com.apple.WebKit.WebContent", rt0);
        id ns = ((id (*)(Class, SEL, const char *))objc_msgSend)(objc_getClass("NSString"), sel_registerName("stringWithUTF8String:"), ep);
        id u = ((id (*)(Class, SEL, id, BOOL))objc_msgSend)(objc_getClass("NSURL"), sel_registerName("fileURLWithPath:isDirectory:"), ns, NO);
        id err = nil;
        id fn = ((id (*)(id, SEL, id, unsigned int, id *))objc_msgSend)(
            ((id (*)(Class, SEL))objc_msgSend)(fsnode_cls, sel_registerName("alloc")),
            sel_registerName("initWithURL:flags:error:"), u, 0, &err);
        uint64_t fid = 0, flen = 0;
        id e1 = nil, e2 = nil, e3 = nil, e4 = nil;
        BOOL reach = fn ? ((BOOL (*)(id, SEL, id *))objc_msgSend)(fn, sel_registerName("checkResourceIsReachableAndReturnError:"), &e1) : NO;
        BOOL gfid = fn ? ((BOOL (*)(id, SEL, uint64_t *, id *))objc_msgSend)(fn, sel_registerName("getFileIdentifier:error:"), &fid, &e2) : NO;
        BOOL glen = fn ? ((BOOL (*)(id, SEL, uint64_t *, id *))objc_msgSend)(fn, sel_registerName("getLength:error:"), &flen, &e3) : NO;
        id cpath = fn ? ((id (*)(id, SEL, id *))objc_msgSend)(fn, sel_registerName("canonicalPathWithError:"), &e4) : nil;
        const char *s1 = e1 ? ((const char *(*)(id, SEL))objc_msgSend)(((id (*)(id, SEL))objc_msgSend)(e1, sel_registerName("description")), sel_registerName("UTF8String")) : "(nil)";
        const char *s3 = e3 ? ((const char *(*)(id, SEL))objc_msgSend)(((id (*)(id, SEL))objc_msgSend)(e3, sel_registerName("description")), sel_registerName("UTF8String")) : "(nil)";
        const char *s4 = e4 ? ((const char *(*)(id, SEL))objc_msgSend)(((id (*)(id, SEL))objc_msgSend)(e4, sel_registerName("description")), sel_registerName("UTF8String")) : "(nil)";
        const char *cp = cpath ? ((const char *(*)(id, SEL))objc_msgSend)(cpath, sel_registerName("UTF8String")) : "(nil)";
        dprintf(2, "ios27-lsdiag: FSNode(WebContent exe) fn=%p reach=%d(err=%s) fid=%d(%llu) len=%d(%llu,err=%s) cpath=%s(err=%s)\n",
                (void *)fn, (int)reach, s1 ?: "?", (int)gfid, (unsigned long long)fid, (int)glen, (unsigned long long)flen, s3 ?: "?", cp ?: "?", s4 ?: "?");
    }
    Class app_cls = objc_getClass("LSApplicationRecord");
    if (app_cls) {
        id bid = (id)CFSTR("com.apple.mobilesafari");
        id err = nil;
        id rec = ((id (*)(id, SEL, id, BOOL, id *))objc_msgSend)(
            ((id (*)(Class, SEL))objc_msgSend)(app_cls, sel_registerName("alloc")),
            sel_registerName("initWithBundleIdentifier:allowPlaceholder:error:"), bid, NO, &err);
        uint32_t plat = rec ? ((uint32_t (*)(id, SEL))objc_msgSend)(rec, sel_registerName("platform")) : 0;
        id exu = rec ? ((id (*)(id, SEL))objc_msgSend)(rec, sel_registerName("executableURL")) : nil;
        const char *exs = exu ? ((const char *(*)(id, SEL))objc_msgSend)(((id (*)(id, SEL))objc_msgSend)(exu, sel_registerName("description")), sel_registerName("UTF8String")) : "(nil)";
        dprintf(2, "ios27-lsdiag: LSAppRecord(mobilesafari) rec=%p plat=%u exe=%s\n", (void *)rec, plat, exs ?: "?");
    }
    Class ep_cls = objc_getClass("LSExtensionPointRecord");
    if (ep_cls) {
        static const char *const eps[4] = {
            "com.apple.web-browser-engine.webcontent",
            "com.apple.posterkit.provider",
            "com.apple.widgetkit-extension",
            "com.apple.appintents-extension",
        };
        for (int i = 0; i < 4; i++) {
            id eid = ((id (*)(Class, SEL, const char *))objc_msgSend)(objc_getClass("NSString"), sel_registerName("stringWithUTF8String:"), eps[i]);
            id err = nil;
            id alloced = ((id (*)(Class, SEL))objc_msgSend)(ep_cls, sel_registerName("alloc"));
            id rec = ((id (*)(id, SEL, id, id *))objc_msgSend)(alloced, sel_registerName("initWithIdentifier:error:"), eid, &err);
            uint32_t plat = rec ? ((uint32_t (*)(id, SEL))objc_msgSend)(rec, sel_registerName("platform")) : 0;
            const char *es = err ? ((const char *(*)(id, SEL))objc_msgSend)(((id (*)(id, SEL))objc_msgSend)(err, sel_registerName("description")), sel_registerName("UTF8String")) : "(nil)";
            dprintf(2, "ios27-lsdiag: LSExtPoint(%s) rec=%p plat=%u err=%s\n", eps[i], (void *)rec, plat, es ?: "?");
        }
    }
    Class rec_cls = objc_getClass("LSApplicationExtensionRecord");
    if (rec_cls) {
        const char *rt = getenv("SIMULATOR_ROOT");
        if (rt && *rt) {
            static const char *const paths[2] = {
                "System/Library/ExtensionKit/Extensions/WebContentExtension.appex",
                "System/Library/ExtensionKit/Extensions/MercuryPosterExtension.appex",
            };
            for (int i = 0; i < 2; i++) {
                char fp[512];
                snprintf(fp, sizeof(fp), "%s/%s", rt, paths[i]);
                id ns = ((id (*)(Class, SEL, const char *))objc_msgSend)(objc_getClass("NSString"), sel_registerName("stringWithUTF8String:"), fp);
                id u = ((id (*)(Class, SEL, id, BOOL))objc_msgSend)(objc_getClass("NSURL"), sel_registerName("fileURLWithPath:isDirectory:"), ns, YES);
                id err = nil;
                id alloced = ((id (*)(Class, SEL))objc_msgSend)(rec_cls, sel_registerName("alloc"));
                id rec = ((id (*)(id, SEL, id, BOOL, id *))objc_msgSend)(alloced, sel_registerName("initWithURL:requireValid:error:"), u, NO, &err);
                id bid = rec ? ((id (*)(id, SEL))objc_msgSend)(rec, sel_registerName("bundleIdentifier")) : nil;
                uint32_t plat = rec ? ((uint32_t (*)(id, SEL))objc_msgSend)(rec, sel_registerName("platform")) : 0;
                id exu = rec ? ((id (*)(id, SEL))objc_msgSend)(rec, sel_registerName("executableURL")) : nil;
                const char *exs = exu ? ((const char *(*)(id, SEL))objc_msgSend)(((id (*)(id, SEL))objc_msgSend)(exu, sel_registerName("description")), sel_registerName("UTF8String")) : "(nil)";
                const char *bs = bid ? ((const char *(*)(id, SEL))objc_msgSend)(bid, sel_registerName("UTF8String")) : "(nil)";
                const char *es = err ? ((const char *(*)(id, SEL))objc_msgSend)(((id (*)(id, SEL))objc_msgSend)(err, sel_registerName("description")), sel_registerName("UTF8String")) : "(nil)";
                dprintf(2, "ios27-lsdiag: LSAppExtByURL(%s) rec=%p bid=%s plat=%u exe=%s err=%s\n", paths[i] + 39, (void *)rec, bs ?: "?", plat, exs ?: "?", es ?: "?");
            }
        }
        id en = ((id (*)(Class, SEL, unsigned long))objc_msgSend)(rec_cls, sel_registerName("enumeratorWithOptions:"), 0);
        int cnt = 0, hits = 0;
        id obj = nil;
        while (en && (obj = ((id (*)(id, SEL))objc_msgSend)(en, sel_registerName("nextObject"))) != nil) {
            cnt++;
            id bid = ((id (*)(id, SEL))objc_msgSend)(obj, sel_registerName("bundleIdentifier"));
            const char *bs = bid ? ((const char *(*)(id, SEL))objc_msgSend)(bid, sel_registerName("UTF8String")) : "";
            if (bs && (strstr(bs, "WebKit") || strstr(bs, "Mercury") || strstr(bs, "Poster") || strstr(bs, "Widget"))) {
                if (hits < 12) {
                    uint32_t plat = ((uint32_t (*)(id, SEL))objc_msgSend)(obj, sel_registerName("platform"));
                    id ep = ((id (*)(id, SEL))objc_msgSend)(obj, sel_registerName("extensionPointRecord"));
                    id epid = ep ? ((id (*)(id, SEL))objc_msgSend)(ep, sel_registerName("identifier")) : nil;
                    const char *eps = epid ? ((const char *(*)(id, SEL))objc_msgSend)(epid, sel_registerName("UTF8String")) : "(nil)";
                    dprintf(2, "ios27-lsdiag:   match[%d] bid=%s plat=%u ep=%s\n", hits, bs, plat, eps ?: "?");
                }
                hits++;
            }
        }
        dprintf(2, "ios27-lsdiag: total LSApplicationExtensionRecord count=%d matches=%d\n", cnt, hits);
    }
}

static void ios27_extdiag_added(const struct mach_header *mh, intptr_t slide) {
    (void)mh; (void)slide;
    static int installed;
    if (installed || !objc_getClass("BEWebContentProcess")) return;
    installed = 1;
    ios27_be_hook(0, "BEWebContentProcess", "webContentProcessWithBundleID:interruptionHandler:completion:", (IMP)ios27_be0);
    ios27_be_hook(1, "BEWebContentProcess", "webContentProcessWithInterruptionHandler:completion:", (IMP)ios27_be1);
    ios27_be_hook(2, "BENetworkingProcess", "networkProcessWithBundleID:interruptionHandler:completion:", (IMP)ios27_be2);
    ios27_be_hook(3, "BENetworkingProcess", "networkProcessWithInterruptionHandler:completion:", (IMP)ios27_be3);
    ios27_be_hook(4, "BERenderingProcess", "renderingProcessWithBundleID:interruptionHandler:completion:", (IMP)ios27_be4);
    ios27_be_hook(5, "BERenderingProcess", "renderingProcessWithInterruptionHandler:completion:", (IMP)ios27_be5);
    dprintf(2, "ios27-extdiag: BrowserEngineKit hooks installed in %s[%d]\n", getprogname() ?: "?", getpid());
    const char *prog = getprogname();
    const char *lsdiag = getenv("IOS27_LSDIAG");
    if (lsdiag && lsdiag[0] == '1' && prog && (strcmp(prog, "MobileSafari") == 0 || strcmp(prog, "PosterBoard") == 0)) {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(2 * NSEC_PER_SEC)),
                       dispatch_get_global_queue(0, 0), ^{
            ios27_lsdiag_once();
        });
    }
}

/* --------------------------------------------------------------------------
 * 10. Shared-cache path normalization & WebKit extension initializer fallback
 *     dyld_sim's _dyld_shared_cache_contains_path() hardcodes
 *     strstr(path, "simruntime/Contents/Resources/RuntimeRoot"), returning false
 *     for every shared-cache framework/bundle under our staged ios27-runtime root
 *     (especially the 24 Cryptexes/OS symlinks: WebKit, JavaScriptCore, WebCore,
 *     MobileSafari, SafariServices, WebGPU, etc.). Interposing
 *     _dyld_shared_cache_contains_path() and _dyld_shared_cache_real_path()
 *     (without touching dlopen(), which relies on __builtin_return_address(0))
 *     fixes CFBundle/NSBundle executable discovery OS-wide.
 * -------------------------------------------------------------------------- */
extern bool _dyld_shared_cache_contains_path(const char *path);
extern const char *_dyld_shared_cache_real_path(const char *path);

static const char *ios27_strip_sim_root(const char *path) {
    if (!path) return NULL;
    const char *root = getenv("DYLD_ROOT_PATH");
    if (!root || !*root) root = getenv("SIMULATOR_ROOT");
    if (root && *root) {
        size_t rlen = strlen(root);
        if (strncmp(path, root, rlen) == 0 && path[rlen] == '/') {
            return path + rlen;
        }
    }
    const char *marker = strstr(path, "/ios27-runtime/");
    if (marker) {
        return marker + sizeof("/ios27-runtime") - 1;
    }
    return path;
}

static const char *ios27_strip_cryptex(const char *path) {
    static const char cryptex[] = "/System/Cryptexes/OS";
    if (path && strncmp(path, cryptex, sizeof(cryptex) - 1) == 0 && path[sizeof(cryptex) - 1] == '/') {
        return path + sizeof(cryptex) - 1;
    }
    return NULL;
}

static bool shim_dyld_shared_cache_contains_path(const char *path) {
    if (_dyld_shared_cache_contains_path(path)) return true;
    const char *rel = ios27_strip_sim_root(path);
    if (rel && rel != path && _dyld_shared_cache_contains_path(rel)) return true;
    const char *unwrapped = ios27_strip_cryptex(rel ? rel : path);
    if (unwrapped && _dyld_shared_cache_contains_path(unwrapped)) return true;
    return false;
}
DYLD_INTERPOSE(shim_dyld_shared_cache_contains_path, _dyld_shared_cache_contains_path)

static const char *shim_dyld_shared_cache_real_path(const char *path) {
    const char *res = _dyld_shared_cache_real_path(path);
    if (res) return res;
    const char *rel = ios27_strip_sim_root(path);
    if (rel && rel != path) {
        res = _dyld_shared_cache_real_path(rel);
        if (res) return res;
    }
    const char *unwrapped = ios27_strip_cryptex(rel ? rel : path);
    if (unwrapped) {
        res = _dyld_shared_cache_real_path(unwrapped);
        if (res) return res;
    }
    return NULL;
}
DYLD_INTERPOSE(shim_dyld_shared_cache_real_path, _dyld_shared_cache_real_path)

static void *shim_CFBundleGetFunctionPointerForName(CFBundleRef bundle, CFStringRef functionName) {
    void *fn = CFBundleGetFunctionPointerForName(bundle, functionName);
    if (!fn && functionName) {
        char name[128];
        if (CFStringGetCString(functionName, name, sizeof(name), kCFStringEncodingUTF8)) {
            if (strcmp(name, "WebContentServiceInitializer") == 0 ||
                strcmp(name, "NetworkServiceInitializer") == 0 ||
                strcmp(name, "GPUServiceInitializer") == 0) {
                fn = dlsym(RTLD_DEFAULT, name);
                dprintf(2, "ios27-wk: CFBundleGetFunctionPointerForName(%s) -> %p\n", name, fn);
            }
        }
    }
    return fn;
}

DYLD_INTERPOSE(shim_CFBundleGetFunctionPointerForName, CFBundleGetFunctionPointerForName);

/* --------------------------------------------------------------------------
 * 10b. "mobile" passwd fallback (eliminates CFPreferences/NSUserDefaults
 *      "Could not resolve UID for user mobile" when RuntimeRoot has no /etc/passwd)
 * -------------------------------------------------------------------------- */
static struct passwd *shim_getpwnam(const char *name) {
    struct passwd *pw = getpwnam(name);
    if (!pw && name && strcmp(name, "mobile") == 0) {
        static struct passwd g_mobile_pw;
        static char g_mobile_dir[512];
        static char g_mobile_name[] = "mobile";
        static char g_mobile_passwd[] = "*";
        static char g_mobile_gecos[] = "Mobile User";
        static char g_mobile_shell[] = "/bin/sh";
        const char *home = getenv("HOME");
        if (!home || !*home) home = "/var/mobile";
        snprintf(g_mobile_dir, sizeof(g_mobile_dir), "%s", home);
        g_mobile_pw.pw_name = g_mobile_name;
        g_mobile_pw.pw_passwd = g_mobile_passwd;
        g_mobile_pw.pw_uid = getuid();
        g_mobile_pw.pw_gid = getgid();
        g_mobile_pw.pw_change = 0;
        g_mobile_pw.pw_class = g_mobile_passwd + 1;
        g_mobile_pw.pw_gecos = g_mobile_gecos;
        g_mobile_pw.pw_dir = g_mobile_dir;
        g_mobile_pw.pw_shell = g_mobile_shell;
        g_mobile_pw.pw_expire = 0;
        return &g_mobile_pw;
    }
    return pw;
}
DYLD_INTERPOSE(shim_getpwnam, getpwnam)

static int shim_getpwnam_r(const char *name, struct passwd *pwd, char *buffer, size_t bufsize, struct passwd **result) {
    int rc = getpwnam_r(name, pwd, buffer, bufsize, result);
    if ((rc != 0 || (result && !*result)) && name && strcmp(name, "mobile") == 0 && pwd && result) {
        const char *home = getenv("HOME");
        if (!home || !*home) home = "/var/mobile";
        size_t hlen = strlen(home) + 1;
        size_t need = sizeof("mobile") + sizeof("*") + sizeof("Mobile User") + hlen + sizeof("/bin/sh");
        if (!buffer || bufsize < need) {
            *result = NULL;
            return ERANGE;
        }
        char *p = buffer;
        memset(pwd, 0, sizeof(*pwd));
        memcpy(p, "mobile", sizeof("mobile")); pwd->pw_name = p; p += sizeof("mobile");
        memcpy(p, "*", sizeof("*")); pwd->pw_passwd = p; pwd->pw_class = p + 1; p += sizeof("*");
        memcpy(p, "Mobile User", sizeof("Mobile User")); pwd->pw_gecos = p; p += sizeof("Mobile User");
        memcpy(p, home, hlen); pwd->pw_dir = p; p += hlen;
        memcpy(p, "/bin/sh", sizeof("/bin/sh")); pwd->pw_shell = p;
        pwd->pw_uid = getuid();
        pwd->pw_gid = getgid();
        *result = pwd;
        return 0;
    }
    return rc;
}
DYLD_INTERPOSE(shim_getpwnam_r, getpwnam_r)

static int g_stderr_redirected = 0;

static void ios27_maybe_redirect_stderr(void) {
    const char *base = getenv("SIMULATOR_SHARED_RESOURCES_DIRECTORY");
    if (!base || !*base) base = getenv("HOME");
    if (!base || !*base) return;
    char cfg_buf[512] = {0};
    const char *spec = getenv("IOS27_STDERR_PROGS");
    if (!spec || !*spec) {
        char cfg_path[512];
        snprintf(cfg_path, sizeof(cfg_path), "%s/tmp/ios27-stderr-progs", base);
        int cf = open(cfg_path, O_RDONLY);
        if (cf >= 0) {
            ssize_t n = read(cf, cfg_buf, sizeof(cfg_buf) - 1);
            close(cf);
            if (n > 0) {
                while (n > 0 && (cfg_buf[n - 1] == '\n' || cfg_buf[n - 1] == '\r' || cfg_buf[n - 1] == ' ')) {
                    cfg_buf[--n] = '\0';
                }
                spec = cfg_buf;
            }
        }
    }
    if (!spec || !*spec) return;
    const char *prog = getprogname();
    if (!prog || !*prog) return;
    size_t plen = strlen(prog);
    const char *s = spec;
    while (*s) {
        const char *e = strchr(s, ',');
        size_t len = e ? (size_t)(e - s) : strlen(s);
        int dbg = len > 0 && s[len - 1] == '+';
        if (dbg) len--;
        if ((len == 1 && s[0] == '*') || (len == plen && memcmp(s, prog, plen) == 0)) {
            if (dbg) {
                setenv("OS_ACTIVITY_MODE", "debug", 1);
            } else {
                unsetenv("OS_ACTIVITY_MODE");
            }
            setenv("OS_ACTIVITY_DT_MODE", "1", 1);
            char log_path[512];
            snprintf(log_path, sizeof(log_path), "%s/var/log/app-%s-%d.log", base, prog, getpid());
            int fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
            if (fd >= 0) {
                dup2(fd, 2);
                close(fd);
            }
            g_stderr_redirected = 1;
            if (strcmp(prog, "MobileSafari") == 0 || strstr(prog, "Safari") != NULL) {
                g_extdiag_enabled = 1;
            }
            return;
        }
        s = e ? e + 1 : s + strlen(s);
    }
}

static void ios27_sigusr2_bt(int sig) {
    (void)sig;
    void *frames[32];
    int n = backtrace(frames, 32);
    char hdr[128];
    int hlen = snprintf(hdr, sizeof(hdr), "ios27-bt: prog=%s pid=%d main=%d frames=%d\n",
                        getprogname() ?: "?", getpid(), (int)pthread_main_np(), n);
    if (hlen > 0) (void)write(2, hdr, (size_t)hlen);
    for (int i = 0; i < n; i++) {
        Dl_info info;
        char line[512];
        int len;
        if (dladdr(frames[i], &info) && info.dli_fname) {
            const char *base = strrchr(info.dli_fname, '/');
            base = base ? base + 1 : info.dli_fname;
            len = snprintf(line, sizeof(line), "ios27-bt:   [%02d] %p %s+%#lx (%s+%#lx)\n",
                           i, frames[i], base,
                           (unsigned long)((const char *)frames[i] - (const char *)info.dli_fbase),
                           info.dli_sname ? info.dli_sname : "?",
                           info.dli_saddr ? (unsigned long)((const char *)frames[i] - (const char *)info.dli_saddr) : 0UL);
        } else {
            len = snprintf(line, sizeof(line), "ios27-bt:   [%02d] %p\n", i, frames[i]);
        }
        if (len > 0) (void)write(2, line, (size_t)len);
    }
}

static void ios27_quiet_os_log(void) {
    /* Silence os_log / diagnosticd mach-lookup storms in Apple system daemons,
     * SpringBoard, apps, and extensions when neither OS_ACTIVITY_MODE nor
     * OS_ACTIVITY_DT_MODE was explicitly requested (e.g. via IOS27_STDERR_PROGS).
     * User-installed apps under /Containers/Bundle/Application/ keep default
     * logging so OSLogStore works for sideloaded apps. */
    char exe[1024];
    uint32_t exelen = sizeof(exe);
    if (_NSGetExecutablePath(exe, &exelen) == 0 && strstr(exe, "/Containers/Bundle/Application/") != NULL) {
        return;
    }
    if (!getenv("OS_ACTIVITY_MODE") && !getenv("OS_ACTIVITY_DT_MODE")) {
        setenv("OS_ACTIVITY_MODE", "disable", 1);
    }
}

__attribute__((constructor))
static void ios27_metal_shim_init(void) {
    ios27_maybe_redirect_stderr();
    ios27_quiet_os_log();
    const char *prog = getprogname();
    if (g_stderr_redirected ||
        (prog && (strcmp(prog, "SpringBoard") == 0 || strcmp(prog, "cfprefsd") == 0 || strcmp(prog, "chronod") == 0)) ||
        (getenv("IOS27_SIGUSR2_BT") && getenv("IOS27_SIGUSR2_BT")[0] == '1')) {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = ios27_sigusr2_bt;
        sa.sa_flags = SA_RESTART;
        sigaction(SIGUSR2, &sa, NULL);
    }
    const char *extdiag = getenv("IOS27_EXTDIAG");
    if (extdiag && extdiag[0] == '1') {
        g_extdiag_enabled = 1;
    }
    if (g_extdiag_enabled) {
        _dyld_register_func_for_add_image(ios27_extdiag_added);
    }
    _dyld_register_func_for_add_image(ios27_br_added);
    _dyld_register_func_for_add_image(ios27_ifimage_added);
    if (prog && strcmp(prog, "iconservicesagent") == 0) {
        _dyld_register_func_for_add_image(ios27_owner_added);
    } else if (prog && strcmp(prog, "runningboardd") == 0) {
        _dyld_register_func_for_add_image(ios27_rb_added);
    }
}
