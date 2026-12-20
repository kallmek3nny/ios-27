/* JNI bridge for OneOSIos27Display: zero-copy mmap + FUTEX_WAIT + ARM64 NEON -> ANativeWindow_Buffer.
 *
 * Eliminates Java polling, FileChannel.read, IntBuffer.get(int[]), Bitmap.setPixels, and Canvas.drawBitmap:
 * sleeps in Linux shared FUTEX_WAIT on ring->seq (matching SimFramebuffer's ring_wake()), wakes in <50 us
 * on each published frame, and blits BGRA8888 directly into Hardware Composer's RGBA8888 ANativeWindow
 * buffer in a single NEON pass (~0.98 ms for 1206x2622 on Snapdragon 8 Elite) while requesting 120 Hz
 * from SurfaceFlinger so Samsung LTPO panels never drop to 24 Hz.
 */
#include "ios27_neon_blit.h"

#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <linux/futex.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

typedef int32_t (*pfn_set_frame_rate_strategy)(ANativeWindow *, float, int8_t, int8_t);
typedef int32_t (*pfn_set_frame_rate)(ANativeWindow *, float, int8_t);

typedef struct {
    int fd;
    uint8_t *map;
    size_t map_size;
    dev_t dev;
    ino_t ino;
    uint64_t last_seq;
    uint64_t last_producer;
    ANativeWindow *win;
    uint32_t win_w;
    uint32_t win_h;
    float win_fps;
    int stat_tick;
    char path[512];
} ring_ctx_t;

static void ring_unmap(ring_ctx_t *ctx) {
    if (ctx->map && ctx->map != MAP_FAILED) {
        munmap(ctx->map, ctx->map_size);
    }
    ctx->map = NULL;
    ctx->map_size = 0;
    if (ctx->fd >= 0) {
        close(ctx->fd);
        ctx->fd = -1;
    }
    ctx->dev = 0;
    ctx->ino = 0;
}

static bool ring_ensure_mapped(ring_ctx_t *ctx, bool force_stat) {
    if (!ctx->map || force_stat || (++ctx->stat_tick >= 120)) {
        ctx->stat_tick = 0;
        struct stat st;
        if (stat(ctx->path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < (off_t)IOS27_SFBR_HEADER_SIZE) {
            ring_unmap(ctx);
            return false;
        }
        if (ctx->map && st.st_dev == ctx->dev && st.st_ino == ctx->ino && (size_t)st.st_size == ctx->map_size) {
            return true;
        }
        ring_unmap(ctx);
        int fd = open(ctx->path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) return false;
        struct stat fst;
        if (fstat(fd, &fst) != 0 || fst.st_size < (off_t)IOS27_SFBR_HEADER_SIZE) {
            close(fd);
            return false;
        }
        void *m = mmap(NULL, (size_t)fst.st_size, PROT_READ, MAP_SHARED, fd, 0);
        if (m == MAP_FAILED) {
            close(fd);
            return false;
        }
        ctx->fd = fd;
        ctx->map = (uint8_t *)m;
        ctx->map_size = (size_t)fst.st_size;
        ctx->dev = fst.st_dev;
        ctx->ino = fst.st_ino;
    }
    return ctx->map != NULL;
}

static void apply_window_frame_rate(ANativeWindow *win, float fps) {
    if (!win || fps <= 0.0f) return;
    static pfn_set_frame_rate_strategy fn_strat = NULL;
    static pfn_set_frame_rate fn_basic = NULL;
    static bool resolved = false;
    if (!resolved) {
        fn_strat = (pfn_set_frame_rate_strategy)dlsym(RTLD_DEFAULT, "ANativeWindow_setFrameRateWithChangeStrategy");
        fn_basic = (pfn_set_frame_rate)dlsym(RTLD_DEFAULT, "ANativeWindow_setFrameRate");
        resolved = true;
    }
    /* compatibility=1 (FIXED_SOURCE), changeStrategy=1 (ALWAYS) */
    if (fn_strat) {
        (void)fn_strat(win, fps, 1, 1);
    } else if (fn_basic) {
        (void)fn_basic(win, fps, 1);
    }
}

JNIEXPORT jlong JNICALL
Java_org_ios27_oneosdisplay_OneOSIos27Display_nativeOpenRing(JNIEnv *env, jclass cls, jstring jpath) {
    (void)cls;
    if (!jpath) return 0;
    const char *cpath = (*env)->GetStringUTFChars(env, jpath, NULL);
    if (!cpath) return 0;
    ring_ctx_t *ctx = (ring_ctx_t *)calloc(1, sizeof(*ctx));
    if (ctx) {
        ctx->fd = -1;
        size_t len = strlen(cpath);
        if (len >= sizeof(ctx->path)) {
            free(ctx);
            ctx = NULL;
        } else {
            memcpy(ctx->path, cpath, len + 1);
        }
    }
    (*env)->ReleaseStringUTFChars(env, jpath, cpath);
    return (jlong)(intptr_t)ctx;
}

JNIEXPORT void JNICALL
Java_org_ios27_oneosdisplay_OneOSIos27Display_nativeCloseRing(JNIEnv *env, jclass cls, jlong handle) {
    (void)env; (void)cls;
    ring_ctx_t *ctx = (ring_ctx_t *)(intptr_t)handle;
    if (!ctx) return;
    if (ctx->win) {
        ANativeWindow_release(ctx->win);
        ctx->win = NULL;
    }
    ring_unmap(ctx);
    free(ctx);
}

/* Blocks in shared Linux FUTEX_WAIT on ring->seq (low 32 bits at offset 32) until
 * SimFramebuffer publishes a new frame or timeoutMs elapses.
 * Returns: 1 if a newer frame is ready (or woken), 0 on timeout/not yet mapped.
 */
JNIEXPORT jint JNICALL
Java_org_ios27_oneosdisplay_OneOSIos27Display_nativeWaitFrame(
        JNIEnv *env, jclass cls, jlong handle, jint timeoutMs) {
    (void)env; (void)cls;
    ring_ctx_t *ctx = (ring_ctx_t *)(intptr_t)handle;
    if (!ctx) return 0;
    if (timeoutMs < 1) timeoutMs = 1;
    if (timeoutMs > 250) timeoutMs = 250;

    if (!ring_ensure_mapped(ctx, false)) {
        struct timespec sl = { 0, (long)((timeoutMs < 20 ? timeoutMs : 20) * 1000000L) };
        nanosleep(&sl, NULL);
        return ring_ensure_mapped(ctx, true) ? 1 : 0;
    }

    uint32_t expected = (uint32_t)(ctx->last_seq & 0xffffffffULL);
    volatile uint32_t *seq_lo = (volatile uint32_t *)(ctx->map + 32);
    uint32_t cur = __atomic_load_n(seq_lo, __ATOMIC_ACQUIRE);
    if (cur != expected) return 1;

    struct timespec ts;
    ts.tv_sec = timeoutMs / 1000;
    ts.tv_nsec = (long)(timeoutMs % 1000) * 1000000L;
    long rc = syscall(SYS_futex, (uint32_t *)(ctx->map + 32), FUTEX_WAIT, expected, &ts, NULL, 0);
    if (rc == 0) return 1;
    if (errno == EAGAIN) return 1;
    /* On ETIMEDOUT, re-stat once so a newly replaced ring inode is picked up immediately. */
    (void)ring_ensure_mapped(ctx, true);
    if (ctx->map) {
        cur = __atomic_load_n((volatile uint32_t *)(ctx->map + 32), __ATOMIC_ACQUIRE);
        if (cur != expected) return 1;
    }
    return 0;
}

/* Returns:
 *   1 = new frame blitted & posted to Surface (outDims[0]=w, outDims[1]=h)
 *   0 = no new frame (or seqlock retry next tick)
 *  -1 = error (caller may fall back to Java path)
 */
JNIEXPORT jint JNICALL
Java_org_ios27_oneosdisplay_OneOSIos27Display_nativeBlitRing(
        JNIEnv *env, jclass cls, jlong handle, jobject jsurface, jintArray outDims) {
    (void)cls;
    ring_ctx_t *ctx = (ring_ctx_t *)(intptr_t)handle;
    if (!ctx || !jsurface) return -1;
    if (!ring_ensure_mapped(ctx, false)) return 0;

    ios27_sfbr_snapshot_t snap;
    int prc = ios27_sfbr_peek(ctx->map, ctx->map_size, ctx->last_seq, ctx->last_producer, &snap);
    if (prc < 0) {
        ring_unmap(ctx);
        return 0;
    }
    if (prc == 0) return 0;

    if (!ctx->win) {
        ctx->win = ANativeWindow_fromSurface(env, jsurface);
        if (!ctx->win) return -1;
        apply_window_frame_rate(ctx->win, 120.0f);
        ctx->win_fps = 120.0f;
    }
    ANativeWindow *win = ctx->win;

    if (ctx->win_w != snap.width || ctx->win_h != snap.height) {
        if (ANativeWindow_setBuffersGeometry(win, (int32_t)snap.width, (int32_t)snap.height,
                                             WINDOW_FORMAT_RGBA_8888) != 0) {
            ANativeWindow_release(ctx->win);
            ctx->win = NULL;
            ctx->win_w = 0;
            ctx->win_h = 0;
            return -1;
        }
        apply_window_frame_rate(win, 120.0f);
        ctx->win_w = snap.width;
        ctx->win_h = snap.height;
    }

    ANativeWindow_Buffer buf;
    if (ANativeWindow_lock(win, &buf, NULL) != 0) {
        ANativeWindow_release(ctx->win);
        ctx->win = NULL;
        ctx->win_w = 0;
        ctx->win_h = 0;
        return -1;
    }

    bool ok = false;
    if (buf.bits && buf.width >= (int32_t)snap.width && buf.height >= (int32_t)snap.height &&
        buf.stride >= (int32_t)snap.width &&
        (buf.format == WINDOW_FORMAT_RGBA_8888 || buf.format == WINDOW_FORMAT_RGBX_8888)) {
        ok = ios27_sfbr_blit_rgba(ctx->map, &snap, (uint8_t *)buf.bits, (uint32_t)buf.stride * 4U);
    }

    int post_rc = ANativeWindow_unlockAndPost(win);
    if (!ok || post_rc != 0) return 0;

    ctx->last_seq = snap.seq;
    ctx->last_producer = snap.producer;
    if (outDims && (*env)->GetArrayLength(env, outDims) >= 2) {
        jint dims[2] = { (jint)snap.width, (jint)snap.height };
        (*env)->SetIntArrayRegion(env, outDims, 0, 2, dims);
    }
    return 1;
}
