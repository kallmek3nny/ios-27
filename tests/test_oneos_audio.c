/* Host CTest unit tests for integration/oneos/native/ios27_audio_proto.h */
#include "../integration/oneos/native/ios27_audio_proto.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static void make_hdr(uint8_t out[16], const char magic[4], uint32_t dir, uint32_t rate, uint32_t ch) {
    memcpy(out, magic, 4);
    out[4] = (uint8_t)(dir & 0xffU);
    out[5] = (uint8_t)((dir >> 8) & 0xffU);
    out[6] = (uint8_t)((dir >> 16) & 0xffU);
    out[7] = (uint8_t)((dir >> 24) & 0xffU);
    out[8] = (uint8_t)(rate & 0xffU);
    out[9] = (uint8_t)((rate >> 8) & 0xffU);
    out[10] = (uint8_t)((rate >> 16) & 0xffU);
    out[11] = (uint8_t)((rate >> 24) & 0xffU);
    out[12] = (uint8_t)(ch & 0xffU);
    out[13] = (uint8_t)((ch >> 8) & 0xffU);
    out[14] = (uint8_t)((ch >> 16) & 0xffU);
    out[15] = (uint8_t)((ch >> 24) & 0xffU);
}

int main(void) {
    uint8_t raw[16];
    ios27_audio_header_t hdr;

    make_hdr(raw, "x86A", 0, 48000, 2);
    assert(ios27_audio_parse_header(raw, &hdr));
    assert(hdr.direction == 0 && hdr.sample_rate == 48000 && hdr.channels == 2);

    make_hdr(raw, "x86A", 0, 44100, 1);
    assert(ios27_audio_parse_header(raw, &hdr));
    assert(hdr.direction == 0 && hdr.sample_rate == 44100 && hdr.channels == 1);

    /* Reject capture streams, wrong magic, unsupported sample rates & channels. */
    make_hdr(raw, "x86A", 1, 48000, 2);
    assert(!ios27_audio_parse_header(raw, &hdr));
    make_hdr(raw, "BAD!", 0, 48000, 2);
    assert(!ios27_audio_parse_header(raw, &hdr));
    make_hdr(raw, "x86A", 0, 22050, 2);
    assert(!ios27_audio_parse_header(raw, &hdr));
    make_hdr(raw, "x86A", 0, 48000, 4);
    assert(!ios27_audio_parse_header(raw, &hdr));

    float samples[6] = { 0.25f, -0.5f, 2.5f, -3.0f, NAN, INFINITY };
    ios27_audio_sanitize_pcm(samples, 6);
    assert(fabsf(samples[0] - 0.25f) < 1e-6f);
    assert(fabsf(samples[1] - (-0.5f)) < 1e-6f);
    assert(samples[2] == 1.0f);
    assert(samples[3] == -1.0f);
    assert(samples[4] == 0.0f);
    assert(samples[5] == 0.0f);

    printf("oneos-audio-proto: all assertions passed\n");
    return 0;
}
