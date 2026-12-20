/* Pure C11 + ARM64 NEON zero-copy SFBR v1/v2 ring blitter for OneOSIos27Display.
 *
 * Converts BGRA8888 (Apple SimFramebuffer pixel layout) directly to RGBA8888
 * (Android ANativeWindow WINDOW_FORMAT_RGBA_8888) in a single pass with NEON
 * vld4q_u8/vst4q_u8 on AArch64 (16 pixels per iteration) and scalar fallback
 * on host CTest builds.
 */
#ifndef IOS27_NEON_BLIT_H
#define IOS27_NEON_BLIT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(__aarch64__) || defined(__ARM_NEON)
#include <arm_neon.h>
#define IOS27_HAS_NEON 1
#else
#define IOS27_HAS_NEON 0
#endif

#define IOS27_SFBR_MAGIC       0x52424653U /* "SFBR" little-endian */
#define IOS27_SFBR_HEADER_SIZE 4096U
#define IOS27_SFBR_SLOTS       4U
#define IOS27_SFBR_MAX_DIM     8192U
#define IOS27_SFBR_MAX_PIXELS  16777216ULL
#define IOS27_SFBR_MAX_STRIDE  32768U
#define IOS27_SFBR_MAX_SLOT    134217728ULL

static inline uint32_t ios27_le32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline uint64_t ios27_le64(const uint8_t *p) {
    uint64_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline bool ios27_sfbr_valid_frame(uint32_t w, uint32_t h, uint32_t stride) {
    return w > 0U && h > 0U && w <= IOS27_SFBR_MAX_DIM && h <= IOS27_SFBR_MAX_DIM
        && (uint64_t)w * (uint64_t)h <= IOS27_SFBR_MAX_PIXELS
        && stride >= w * 4U && stride <= IOS27_SFBR_MAX_STRIDE && (stride & 3U) == 0U
        && (uint64_t)stride * (uint64_t)h <= IOS27_SFBR_MAX_SLOT;
}

static inline bool ios27_sfbr_valid_header(const uint8_t *base, size_t file_size,
                                           uint32_t *out_slot_bytes) {
    if (!base || file_size < IOS27_SFBR_HEADER_SIZE) return false;
    uint32_t magic = ios27_le32(base + 0);
    uint32_t version = ios27_le32(base + 4);
    uint32_t nslots = ios27_le32(base + 8);
    uint32_t slot_bytes = ios27_le32(base + 12);
    if (magic != IOS27_SFBR_MAGIC) return false;
    if (version != 1U && version != 2U) return false;
    if (nslots != IOS27_SFBR_SLOTS) return false;
    if (slot_bytes == 0U || (uint64_t)slot_bytes > IOS27_SFBR_MAX_SLOT || (slot_bytes & 4095U) != 0U) return false;
    if ((uint64_t)file_size != (uint64_t)IOS27_SFBR_HEADER_SIZE + (uint64_t)IOS27_SFBR_SLOTS * (uint64_t)slot_bytes) {
        return false;
    }
    if (out_slot_bytes) *out_slot_bytes = slot_bytes;
    return true;
}

/* Single-pass BGRA8888 -> RGBA8888 row conversion with prefetching. */
static inline void ios27_bgra_to_rgba_row(uint8_t *dst, const uint8_t *src, size_t width_px) {
    size_t x = 0;
#if IOS27_HAS_NEON
    for (; x + 16U <= width_px; x += 16U) {
        __builtin_prefetch(src + (x + 64U) * 4U, 0, 0);
        uint8x16x4_t px = vld4q_u8(src + x * 4U);
        uint8x16_t tmp = px.val[0];
        px.val[0] = px.val[2];
        px.val[2] = tmp;
        vst4q_u8(dst + x * 4U, px);
    }
#endif
    for (; x < width_px; ++x) {
        const uint8_t *s = src + x * 4U;
        uint8_t *d = dst + x * 4U;
        d[0] = s[2]; /* R */
        d[1] = s[1]; /* G */
        d[2] = s[0]; /* B */
        d[3] = s[3]; /* A */
    }
}

typedef struct {
    uint64_t seq;
    uint64_t producer;
    uint32_t slot;
    uint32_t slot_bytes;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint64_t slot_meta[4];
} ios27_sfbr_snapshot_t;

/* Inspect SFBR header & return:
 *   1 if a newer frame is ready in *out,
 *   0 if unchanged or not yet published,
 *  -1 if header/layout is invalid.
 */
static inline int ios27_sfbr_peek(const uint8_t *base, size_t file_size,
                                  uint64_t last_seq, uint64_t last_producer,
                                  ios27_sfbr_snapshot_t *out) {
    uint32_t slot_bytes = 0;
    if (!ios27_sfbr_valid_header(base, file_size, &slot_bytes)) return -1;

    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    uint64_t seq = ios27_le64(base + 32);
    uint32_t latest = ios27_le32(base + 40);
    uint64_t producer = ios27_le64(base + 264);
    if (seq == 0U || latest >= IOS27_SFBR_SLOTS) return 0;
    if (seq == last_seq && producer == last_producer) return 0;

    const uint8_t *meta = base + 64U + (size_t)latest * 32U;
    uint64_t slot_seq = ios27_le64(meta + 0);
    if (slot_seq != seq) return 0;

    uint32_t w = ios27_le32(meta + 16);
    uint32_t h = ios27_le32(meta + 20);
    uint32_t stride = ios27_le32(meta + 24);
    if (!ios27_sfbr_valid_frame(w, h, stride)) return 0;
    if ((uint64_t)stride * (uint64_t)h > (uint64_t)slot_bytes) return 0;

    out->seq = seq;
    out->producer = producer;
    out->slot = latest;
    out->slot_bytes = slot_bytes;
    out->width = w;
    out->height = h;
    out->stride = stride;
    out->slot_meta[0] = ios27_le64(meta + 0);
    out->slot_meta[1] = ios27_le64(meta + 8);
    out->slot_meta[2] = ios27_le64(meta + 16);
    out->slot_meta[3] = ios27_le64(meta + 24);
    return 1;
}

/* Copy rows [y_start, y_end) of a peeked SFBR frame into RGBA8888 destination (no seqlock check). */
static inline void ios27_sfbr_blit_rgba_rows(const uint8_t *base, const ios27_sfbr_snapshot_t *snap,
                                             uint8_t *dst_bits, uint32_t dst_stride_bytes,
                                             uint32_t y_start, uint32_t y_end) {
    if (!base || !snap || !dst_bits || dst_stride_bytes < snap->width * 4U) return;
    if (y_end > snap->height) y_end = snap->height;
    const uint8_t *src_base = base + IOS27_SFBR_HEADER_SIZE + (size_t)snap->slot * (size_t)snap->slot_bytes;
    for (uint32_t y = y_start; y < y_end; ++y) {
        ios27_bgra_to_rgba_row(dst_bits + (size_t)y * dst_stride_bytes,
                               src_base + (size_t)y * snap->stride,
                               snap->width);
    }
}

/* Verify that the SFBR seqlock header & slot metadata held unchanged across a blit. */
static inline bool ios27_sfbr_verify_seqlock(const uint8_t *base, const ios27_sfbr_snapshot_t *snap) {
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (ios27_le64(base + 32) != snap->seq ||
        ios27_le32(base + 40) != snap->slot ||
        ios27_le64(base + 264) != snap->producer) {
        return false;
    }
    const uint8_t *meta = base + 64U + (size_t)snap->slot * 32U;
    for (int i = 0; i < 4; ++i) {
        if (ios27_le64(meta + (size_t)i * 8U) != snap->slot_meta[i]) return false;
    }
    return true;
}

/* Copy a peeked SFBR frame into RGBA8888 destination and verify the seqlock held across the copy. */
static inline bool ios27_sfbr_blit_rgba(const uint8_t *base, const ios27_sfbr_snapshot_t *snap,
                                        uint8_t *dst_bits, uint32_t dst_stride_bytes) {
    if (!base || !snap || !dst_bits || dst_stride_bytes < snap->width * 4U) return false;
    ios27_sfbr_blit_rgba_rows(base, snap, dst_bits, dst_stride_bytes, 0U, snap->height);
    return ios27_sfbr_verify_seqlock(base, snap);
}

#endif /* IOS27_NEON_BLIT_H */
