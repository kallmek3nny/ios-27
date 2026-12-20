/* JNI bridge for OneOSIos27Display: zero-copy mmap + ARM64 NEON -> ANativeWindow_Buffer.
 *
 * Eliminates Java FileChannel.read, IntBuffer.get(int[]), Bitmap.setPixels, and Canvas.drawBitmap:
 * copies BGRA8888 directly from mmap'd framebuffer.ring into Hardware Composer's RGBA8888
 * ANativeWindow buffer in a single NEON pass (~1.5 ms for 1206x2622 on Snapdragon 8 Elite).
 */
#include "ios27_neon_blit.h"

#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <fcntl.h>
#include <jni.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    int fd;
    uint8_t *map;
    size_t map_size;
    dev_t dev;
    ino_t ino;
    uint64_t last_seq;
    uint64_t last_producer;
    uint32_t win_w;
    uint32_t win_h;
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

static bool ring_ensure_mapped(ring_ctx_t *ctx) {
    if (!ctx->map || (++ctx->stat_tick >= 30)) {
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
    ring_unmap(ctx);
    free(ctx);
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
    if (!ring_ensure_mapped(ctx)) return 0;

    ios27_sfbr_snapshot_t snap;
    int prc = ios27_sfbr_peek(ctx->map, ctx->map_size, ctx->last_seq, ctx->last_producer, &snap);
    if (prc < 0) {
        ring_unmap(ctx);
        return 0;
    }
    if (prc == 0) return 0;

    ANativeWindow *win = ANativeWindow_fromSurface(env, jsurface);
    if (!win) return -1;

    if (ctx->win_w != snap.width || ctx->win_h != snap.height) {
        if (ANativeWindow_setBuffersGeometry(win, (int32_t)snap.width, (int32_t)snap.height,
                                             WINDOW_FORMAT_RGBA_8888) != 0) {
            ANativeWindow_release(win);
            return -1;
        }
        ctx->win_w = snap.width;
        ctx->win_h = snap.height;
    }

    ANativeWindow_Buffer buf;
    if (ANativeWindow_lock(win, &buf, NULL) != 0) {
        ANativeWindow_release(win);
        return -1;
    }

    bool ok = false;
    if (buf.bits && buf.width >= (int32_t)snap.width && buf.height >= (int32_t)snap.height &&
        buf.stride >= (int32_t)snap.width &&
        (buf.format == WINDOW_FORMAT_RGBA_8888 || buf.format == WINDOW_FORMAT_RGBX_8888)) {
        ok = ios27_sfbr_blit_rgba(ctx->map, &snap, (uint8_t *)buf.bits, (uint32_t)buf.stride * 4U);
    }

    int post_rc = ANativeWindow_unlockAndPost(win);
    ANativeWindow_release(win);
    if (!ok || post_rc != 0) return 0;

    ctx->last_seq = snap.seq;
    ctx->last_producer = snap.producer;
    if (outDims && (*env)->GetArrayLength(env, outDims) >= 2) {
        jint dims[2] = { (jint)snap.width, (jint)snap.height };
        (*env)->SetIntArrayRegion(env, outDims, 0, 2, dims);
    }
    return 1;
}
