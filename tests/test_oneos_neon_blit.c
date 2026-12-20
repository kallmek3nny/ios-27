/* Host CTest unit tests for integration/oneos/native/ios27_neon_blit.h */
#include "../integration/oneos/native/ios27_neon_blit.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void put_le32(uint8_t *p, uint32_t v) { memcpy(p, &v, sizeof(v)); }
static void put_le64(uint8_t *p, uint64_t v) { memcpy(p, &v, sizeof(v)); }

int main(void) {
    /* 1. Verify BGRA -> RGBA row conversion across NEON vector width + odd tail (19 pixels). */
    const size_t W = 19, H = 3;
    uint8_t src[19 * 4], dst[19 * 4];
    for (size_t i = 0; i < W; ++i) {
        src[i * 4 + 0] = (uint8_t)(10 + i);  /* B */
        src[i * 4 + 1] = (uint8_t)(50 + i);  /* G */
        src[i * 4 + 2] = (uint8_t)(120 + i); /* R */
        src[i * 4 + 3] = 0xFF;               /* A */
    }
    ios27_bgra_to_rgba_row(dst, src, W);
    for (size_t i = 0; i < W; ++i) {
        assert(dst[i * 4 + 0] == (uint8_t)(120 + i)); /* R */
        assert(dst[i * 4 + 1] == (uint8_t)(50 + i));  /* G */
        assert(dst[i * 4 + 2] == (uint8_t)(10 + i));  /* B */
        assert(dst[i * 4 + 3] == 0xFF);               /* A */
    }

    /* 2. Build a synthetic SFBR v2 ring buffer with padded stride (80 bytes for 19 px = 76 bytes). */
    const uint32_t slot_bytes = 4096U;
    const size_t ring_size = IOS27_SFBR_HEADER_SIZE + IOS27_SFBR_SLOTS * slot_bytes;
    uint8_t *ring = (uint8_t *)calloc(1, ring_size);
    assert(ring != NULL);

    put_le32(ring + 0, IOS27_SFBR_MAGIC);
    put_le32(ring + 4, 2U);
    put_le32(ring + 8, IOS27_SFBR_SLOTS);
    put_le32(ring + 12, slot_bytes);
    put_le64(ring + 32, 7ULL);   /* sequence */
    put_le32(ring + 40, 2U);     /* latest slot */
    put_le64(ring + 264, 99ULL); /* producer */

    uint8_t *meta = ring + 64U + 2U * 32U;
    put_le64(meta + 0, 7ULL);
    put_le64(meta + 8, 123456ULL);
    put_le32(meta + 16, (uint32_t)W);
    put_le32(meta + 20, (uint32_t)H);
    put_le32(meta + 24, 80U);

    uint8_t *slot_px = ring + IOS27_SFBR_HEADER_SIZE + 2U * slot_bytes;
    for (size_t y = 0; y < H; ++y) {
        memcpy(slot_px + y * 80U, src, W * 4U);
    }

    ios27_sfbr_snapshot_t snap;
    assert(ios27_sfbr_peek(ring, ring_size, 0, 0, &snap) == 1);
    assert(snap.width == W && snap.height == H && snap.stride == 80U && snap.seq == 7ULL);

    /* Same seq+producer returns 0 (unchanged). */
    assert(ios27_sfbr_peek(ring, ring_size, 7ULL, 99ULL, &snap) == 0);

    uint8_t out_fb[3 * 84];
    memset(out_fb, 0, sizeof(out_fb));
    assert(ios27_sfbr_blit_rgba(ring, &snap, out_fb, 84U));
    for (size_t y = 0; y < H; ++y) {
        for (size_t i = 0; i < W; ++i) {
            assert(out_fb[y * 84U + i * 4U + 0] == (uint8_t)(120 + i));
            assert(out_fb[y * 84U + i * 4U + 1] == (uint8_t)(50 + i));
            assert(out_fb[y * 84U + i * 4U + 2] == (uint8_t)(10 + i));
            assert(out_fb[y * 84U + i * 4U + 3] == 0xFF);
        }
    }

    /* Seqlock tear detection: mutating seq causes blit to return false. */
    put_le64(ring + 32, 8ULL);
    assert(!ios27_sfbr_blit_rgba(ring, &snap, out_fb, 84U));

    /* Invalid magic returns -1. */
    put_le32(ring + 0, 0xDEADBEEFU);
    assert(ios27_sfbr_peek(ring, ring_size, 0, 0, &snap) == -1);

    free(ring);
    printf("oneos-neon-blit: all assertions passed (NEON=%d)\n", IOS27_HAS_NEON);
    return 0;
}
