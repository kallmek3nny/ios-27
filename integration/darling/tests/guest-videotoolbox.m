/*
 * Standalone ARM64 guest probe verifying:
 * 1. thread_info(THREAD_BASIC_INFO) reports POLICY_TIMESHARE.
 * 2. thread_info(THREAD_SCHED_TIMESHARE_INFO) succeeds with valid priorities,
 *    while THREAD_SCHED_FIFO_INFO and THREAD_SCHED_RR_INFO return KERN_INVALID_POLICY.
 * 3. Native Apple VideoToolbox H.264 (H264SW.videocodec) and HEVC (HEVCSW.videocodec)
 *    encode 6/6 frames and decode 6/6 frames with zero errors.
 */
#import <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <mach/policy.h>
#include <mach/thread_info.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int32_t OSStatus;
typedef struct { int64_t value; int32_t timescale; uint32_t flags; int64_t epoch; } CMTime;
static const CMTime kCMTimeInvalid = { 0, 0, 0, 0 };

struct enc_state {
    void *samples[16];
    int count;
    int errs;
};

static void enc_cb(void *refcon, void *srcRefcon, OSStatus status, uint32_t flags, void *sb) {
    (void)srcRefcon; (void)flags;
    struct enc_state *st = (struct enc_state *)refcon;
    if (status == 0 && sb) {
        if (st->count < 16) {
            CFRetain(sb);
            st->samples[st->count++] = sb;
        }
    } else {
        st->errs++;
    }
}

struct dec_state {
    int decoded;
    int errs;
};

static void dec_cb(void *refcon, void *srcRefcon, OSStatus status, uint32_t flags, void *imgBuf, CMTime pts, CMTime dur) {
    (void)srcRefcon; (void)flags; (void)pts; (void)dur;
    struct dec_state *st = (struct dec_state *)refcon;
    if (status == 0 && imgBuf) st->decoded++;
    else st->errs++;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);

    /* Part 1: Verify Mach thread_info scheduling policy & timeshare flavor */
    mach_port_t self_th = mach_thread_self();
    thread_basic_info_data_t basic;
    mach_msg_type_number_t cnt = THREAD_BASIC_INFO_COUNT;
    kern_return_t kr = thread_info(self_th, THREAD_BASIC_INFO, (thread_info_t)&basic, &cnt);
    if (kr != KERN_SUCCESS || basic.policy != POLICY_TIMESHARE) {
        printf("FAIL(basic-policy): kr=%d policy=%d\n", (int)kr, (int)basic.policy);
        return 1;
    }

    policy_timeshare_info_data_t ts;
    cnt = POLICY_TIMESHARE_INFO_COUNT;
    kr = thread_info(self_th, THREAD_SCHED_TIMESHARE_INFO, (thread_info_t)&ts, &cnt);
    if (kr != KERN_SUCCESS || cnt != POLICY_TIMESHARE_INFO_COUNT || ts.base_priority <= 0 || ts.max_priority < ts.base_priority) {
        printf("FAIL(timeshare-info): kr=%d cnt=%u base=%d max=%d\n",
               (int)kr, (unsigned)cnt, (int)ts.base_priority, (int)ts.max_priority);
        return 2;
    }

    policy_fifo_info_data_t fi;
    cnt = POLICY_FIFO_INFO_COUNT;
    kr = thread_info(self_th, THREAD_SCHED_FIFO_INFO, (thread_info_t)&fi, &cnt);
    if (kr != KERN_INVALID_POLICY) {
        printf("FAIL(fifo-info): expected KERN_INVALID_POLICY, got %d\n", (int)kr);
        return 3;
    }

    policy_rr_info_data_t rr;
    cnt = POLICY_RR_INFO_COUNT;
    kr = thread_info(self_th, THREAD_SCHED_RR_INFO, (thread_info_t)&rr, &cnt);
    if (kr != KERN_INVALID_POLICY) {
        printf("FAIL(rr-info): expected KERN_INVALID_POLICY, got %d\n", (int)kr);
        return 4;
    }
    mach_port_deallocate(mach_task_self(), self_th);

    /* Part 2: Verify VideoToolbox H.264 & HEVC software encode + decode */
    void *vt = dlopen("/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox", RTLD_NOW);
    void *cm = dlopen("/System/Library/Frameworks/CoreMedia.framework/CoreMedia", RTLD_NOW);
    void *cv = dlopen("/System/Library/Frameworks/CoreVideo.framework/CoreVideo", RTLD_NOW);
    if (!vt || !cm || !cv) {
        printf("FAIL(dlopen): vt=%p cm=%p cv=%p\n", vt, cm, cv);
        return 5;
    }

    OSStatus (*encCreate)(CFAllocatorRef, int32_t, int32_t, uint32_t, CFDictionaryRef, CFDictionaryRef, CFAllocatorRef, void *, void *, void **) =
        dlsym(vt, "VTCompressionSessionCreate");
    OSStatus (*encFrame)(void *, void *, CMTime, CMTime, CFDictionaryRef, void *, uint32_t *) =
        dlsym(vt, "VTCompressionSessionEncodeFrame");
    OSStatus (*encComplete)(void *, CMTime) = dlsym(vt, "VTCompressionSessionCompleteFrames");
    void (*encInvalidate)(void *) = dlsym(vt, "VTCompressionSessionInvalidate");

    OSStatus (*decCreate)(CFAllocatorRef, void *, CFDictionaryRef, CFDictionaryRef, const void *, void **) =
        dlsym(vt, "VTDecompressionSessionCreate");
    OSStatus (*decFrame)(void *, void *, uint32_t, void *, uint32_t *) =
        dlsym(vt, "VTDecompressionSessionDecodeFrame");
    OSStatus (*decWait)(void *) = dlsym(vt, "VTDecompressionSessionWaitForAsynchronousFrames");
    void (*decInvalidate)(void *) = dlsym(vt, "VTDecompressionSessionInvalidate");

    void *(*sbGetFmt)(void *) = dlsym(cm, "CMSampleBufferGetFormatDescription");
    size_t (*sbGetSize)(void *) = dlsym(cm, "CMSampleBufferGetTotalSampleSize");

    int32_t (*pbCreate)(CFAllocatorRef, size_t, size_t, uint32_t, CFDictionaryRef, void **) =
        dlsym(cv, "CVPixelBufferCreate");
    void (*pbRelease)(void *) = dlsym(cv, "CVPixelBufferRelease");

    uint32_t codecs[2] = { 0x61766331 /* 'avc1' */, 0x68766331 /* 'hvc1' */ };
    const char *names[2] = { "H.264", "HEVC" };

    for (int c = 0; c < 2; c++) {
        struct enc_state es = {0};
        void *sess = NULL;
        OSStatus st = encCreate(NULL, 128, 128, codecs[c], NULL, NULL, NULL, (void *)enc_cb, &es, &sess);
        if (st != 0 || !sess) {
            printf("FAIL(%s-encCreate): st=%d\n", names[c], (int)st);
            return 6 + c * 4;
        }
        for (int i = 0; i < 6; i++) {
            void *pb = NULL;
            if (pbCreate(NULL, 128, 128, 0x42475241U, NULL, &pb) != 0 || !pb) return 7 + c * 4;
            CMTime pts = { i, 30, 1, 0 };
            uint32_t info = 0;
            encFrame(sess, pb, pts, kCMTimeInvalid, NULL, NULL, &info);
            pbRelease(pb);
        }
        encComplete(sess, kCMTimeInvalid);
        encInvalidate(sess);
        CFRelease(sess);

        size_t total_bytes = 0;
        for (int i = 0; i < es.count; i++) total_bytes += sbGetSize(es.samples[i]);
        printf("%s encoded %d/6 (%zu B)\n", names[c], es.count, total_bytes);
        if (es.count != 6 || es.errs != 0) {
            printf("FAIL(%s-encode): count=%d errs=%d\n", names[c], es.count, es.errs);
            return 8 + c * 4;
        }

        struct dec_state ds = {0};
        struct { void *cb; void *ref; } cb_rec = { (void *)dec_cb, &ds };
        void *dec = NULL;
        OSStatus dst = decCreate(NULL, sbGetFmt(es.samples[0]), NULL, NULL, &cb_rec, &dec);
        if (dst != 0 || !dec) {
            printf("FAIL(%s-decCreate): st=%d\n", names[c], (int)dst);
            return 9 + c * 4;
        }
        for (int i = 0; i < es.count; i++) {
            uint32_t info = 0;
            decFrame(dec, es.samples[i], 0, NULL, &info);
        }
        decWait(dec);
        decInvalidate(dec);
        CFRelease(dec);
        for (int i = 0; i < es.count; i++) CFRelease(es.samples[i]);
        printf("%s decoded %d/6 (errs=%d)\n", names[c], ds.decoded, ds.errs);
        if (ds.decoded != 6 || ds.errs != 0) {
            printf("FAIL(%s-decode): decoded=%d errs=%d\n", names[c], ds.decoded, ds.errs);
            return 10 + c * 4;
        }
    }

    printf("DARWIN_VIDEOTOOLBOX_OK\n");
    return 0;
}
