/* Pure C11 parser & sanitizer for the x86Sim / ios27-audio.dylib "x86A" wire protocol.
 * Shared by ios27_aaudio_bridge (OneOS container audio server) and host CTest unit tests.
 */
#ifndef IOS27_AUDIO_PROTO_H
#define IOS27_AUDIO_PROTO_H

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define IOS27_AUDIO_HEADER_BYTES 16U

typedef struct {
    uint32_t direction;   /* 0 = playback (guest -> host), 1 = capture */
    uint32_t sample_rate; /* 44100 or 48000 Hz */
    uint32_t channels;    /* 1 (mono) or 2 (stereo) */
} ios27_audio_header_t;

static inline uint32_t ios27_read_le32(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

/* Parse a 16-byte simaudio header. Returns true only for valid playback streams. */
static inline bool ios27_audio_parse_header(const uint8_t hdr[IOS27_AUDIO_HEADER_BYTES],
                                            ios27_audio_header_t *out) {
    if (!hdr || !out) return false;
    if (memcmp(hdr, "x86A", 4) != 0) return false;
    uint32_t dir = ios27_read_le32(hdr + 4);
    uint32_t rate = ios27_read_le32(hdr + 8);
    uint32_t ch = ios27_read_le32(hdr + 12);
    if (dir != 0U) return false;
    if (rate != 44100U && rate != 48000U) return false;
    if (ch != 1U && ch != 2U) return false;
    out->direction = dir;
    out->sample_rate = rate;
    out->channels = ch;
    return true;
}

/* Clamp non-finite and out-of-range float32 samples into [-1.0f, 1.0f] in place. */
static inline void ios27_audio_sanitize_pcm(float *samples, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        float v = samples[i];
        if (!isfinite(v)) {
            samples[i] = 0.0f;
        } else if (v > 1.0f) {
            samples[i] = 1.0f;
        } else if (v < -1.0f) {
            samples[i] = -1.0f;
        }
    }
}

#endif /* IOS27_AUDIO_PROTO_H */
