/*
 * ARM64 iOS 27 GPU + CoreImage + Vision ML + CoreML + CoreAudio HAL streaming probe.
 * Exercises:
 * 1. Metal: runtime MSL shader compilation -> SPIR-V -> Adreno 830 Vulkan compute dispatch.
 * 2. CoreImage: Metal-backed CIContext CIGaussianBlur + CIQRCodeGenerator.
 * 3. Vision: VNDetectRectanglesRequest + VNClassifyImageRequest (1,303-class Espresso CNN).
 * 4. CoreML: MLMultiArray Float32 tensor allocation & read/write.
 * 5. CoreAudio HAL + AudioToolbox AudioQueue: live 440 Hz stereo 48 kHz PCM streaming
 *    through ios27-audio.dylib over AF_UNIX using the x86A wire protocol used by GuestAudio.java.
 */
#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <math.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

typedef struct { unsigned long width, height, depth; } MTLSize_t;
typedef struct { double x, y; } CGPoint_t;
typedef struct { double w, h; } CGSize_t;
typedef struct { CGPoint_t origin; CGSize_t size; } CGRect_t;
typedef struct { double a, b, c, d, tx, ty; } CGAffineTransform_t;

static id m0(id o, const char *s) { return ((id(*)(id, SEL))objc_msgSend)(o, sel_registerName(s)); }
static id m1(id o, const char *s, id a) { return ((id(*)(id, SEL, id))objc_msgSend)(o, sel_registerName(s), a); }

static void on_sig(int sig) {
    void *f[32];
    int n = backtrace(f, 32);
    dprintf(2, "GPU_ML_AUDIO_CRASH sig=%d frames=%d\n", sig, n);
    for (int i = 0; i < n; i++) {
        Dl_info di;
        if (dladdr(f[i], &di) && di.dli_fname) {
            const char *b = strrchr(di.dli_fname, '/');
            dprintf(2, "  [%02d] %s+%#lx (%s+%#lx)\n", i, b ? b + 1 : di.dli_fname,
                    (unsigned long)((char*)f[i] - (char*)di.dli_fbase),
                    di.dli_sname ?: "?",
                    di.dli_saddr ? (unsigned long)((char*)f[i] - (char*)di.dli_saddr) : 0UL);
        }
    }
    _exit(128 + sig);
}

/* ---- 1. Metal Compute Shader on Adreno 830 Vulkan ---- */
static id g_mtl_device = nil;

static int test_metal_compute(void) {
    void *mtl = dlopen("/System/Library/Frameworks/Metal.framework/Metal", RTLD_NOW);
    if (!mtl) { printf("FAIL(mtl dlopen): %s\n", dlerror()); return 1; }
    id (*createDev)(void) = dlsym(mtl, "MTLCreateSystemDefaultDevice");
    if (!createDev) { printf("FAIL(mtl dlsym)\n"); return 2; }

    id dev = nil;
    for (int attempt = 0; attempt < 20 && !dev; attempt++) {
        dev = createDev();
        if (!dev) usleep(250000);
    }
    if (!dev) { printf("FAIL(MTLCreateSystemDefaultDevice == nil)\n"); return 3; }
    g_mtl_device = dev;

    NSString *name = m0(dev, "name");
    uint64_t regID = ((uint64_t(*)(id, SEL))objc_msgSend)(dev, sel_registerName("registryID"));
    printf("Metal device: '%s' registryID=%#llx\n", [name UTF8String] ?: "?", (unsigned long long)regID);

    NSString *src =
        @"#include <metal_stdlib>\n"
        @"using namespace metal;\n"
        @"kernel void vec_fma(device const float *a [[buffer(0)]],\n"
        @"                    device const float *b [[buffer(1)]],\n"
        @"                    device float *out [[buffer(2)]],\n"
        @"                    uint gid [[thread_position_in_grid]]) {\n"
        @"    out[gid] = a[gid] * 2.5f + b[gid];\n"
        @"}\n";
    NSError *err = nil;
    id lib = ((id(*)(id, SEL, id, id, NSError **))objc_msgSend)(
        dev, sel_registerName("newLibraryWithSource:options:error:"), src, nil, &err);
    if (!lib) { printf("FAIL(newLibraryWithSource): %s\n", [[err description] UTF8String] ?: "(nil)"); return 4; }
    id fn = m1(lib, "newFunctionWithName:", @"vec_fma");
    id pso = fn ? ((id(*)(id, SEL, id, NSError **))objc_msgSend)(
        dev, sel_registerName("newComputePipelineStateWithFunction:error:"), fn, &err) : nil;
    if (!pso) { printf("FAIL(newComputePipelineState): %s\n", [[err description] UTF8String] ?: "(nil)"); return 5; }

    const unsigned long N = 256;
    id bufA = ((id(*)(id, SEL, unsigned long, unsigned long))objc_msgSend)(dev, sel_registerName("newBufferWithLength:options:"), N * sizeof(float), 0);
    id bufB = ((id(*)(id, SEL, unsigned long, unsigned long))objc_msgSend)(dev, sel_registerName("newBufferWithLength:options:"), N * sizeof(float), 0);
    id bufO = ((id(*)(id, SEL, unsigned long, unsigned long))objc_msgSend)(dev, sel_registerName("newBufferWithLength:options:"), N * sizeof(float), 0);
    float *pA = ((float*(*)(id, SEL))objc_msgSend)(bufA, sel_registerName("contents"));
    float *pB = ((float*(*)(id, SEL))objc_msgSend)(bufB, sel_registerName("contents"));
    float *pO = ((float*(*)(id, SEL))objc_msgSend)(bufO, sel_registerName("contents"));
    for (unsigned long i = 0; i < N; i++) {
        pA[i] = (float)i;
        pB[i] = 10.0f - (float)(i % 7);
        pO[i] = -1.0f;
    }

    id q = m0(dev, "newCommandQueue");
    id cb = m0(q, "commandBuffer");
    id enc = m0(cb, "computeCommandEncoder");
    ((void(*)(id, SEL, id))objc_msgSend)(enc, sel_registerName("setComputePipelineState:"), pso);
    ((void(*)(id, SEL, id, unsigned long, unsigned long))objc_msgSend)(enc, sel_registerName("setBuffer:offset:atIndex:"), bufA, 0, 0);
    ((void(*)(id, SEL, id, unsigned long, unsigned long))objc_msgSend)(enc, sel_registerName("setBuffer:offset:atIndex:"), bufB, 0, 1);
    ((void(*)(id, SEL, id, unsigned long, unsigned long))objc_msgSend)(enc, sel_registerName("setBuffer:offset:atIndex:"), bufO, 0, 2);
    MTLSize_t groups = { N / 32, 1, 1 }, tg = { 32, 1, 1 };
    ((void(*)(id, SEL, MTLSize_t, MTLSize_t))objc_msgSend)(
        enc, sel_registerName("dispatchThreadgroups:threadsPerThreadgroup:"), groups, tg);
    ((void(*)(id, SEL))objc_msgSend)(enc, sel_registerName("endEncoding"));
    ((void(*)(id, SEL))objc_msgSend)(cb, sel_registerName("commit"));
    ((void(*)(id, SEL))objc_msgSend)(cb, sel_registerName("waitUntilCompleted"));

    int bad = 0;
    for (unsigned long i = 0; i < N; i++) {
        if (fabsf(pO[i] - (pA[i] * 2.5f + pB[i])) > 1e-3f) bad++;
    }
    printf("Metal Compute vec_fma(256): out[0]=%.2f out[10]=%.2f out[255]=%.2f mismatches=%d\n",
           pO[0], pO[10], pO[255], bad);
    return bad == 0 ? 0 : 6;
}

/* ---- 2. CoreImage Metal Pipeline ---- */
static int test_coreimage_metal(void) {
    void *ci = dlopen("/System/Library/Frameworks/CoreImage.framework/CoreImage", RTLD_NOW);
    void *cg = dlopen("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics", RTLD_NOW);
    if (!ci || !cg) return 10;

    id ctx = m1((id)objc_getClass("CIContext"), "contextWithMTLDevice:", g_mtl_device);
    if (!ctx) return 11;

    id col = ((id(*)(Class, SEL, double, double, double, double))objc_msgSend)(
        objc_getClass("CIColor"), sel_registerName("colorWithRed:green:blue:alpha:"), 0.25, 0.5, 0.75, 1.0);
    CGRect_t rect = {{0, 0}, {64, 64}};
    id img = ((id(*)(id, SEL, CGRect_t))objc_msgSend)(
        m1((id)objc_getClass("CIImage"), "imageWithColor:", col), sel_registerName("imageByCroppingToRect:"), rect);
    id flt = m1((id)objc_getClass("CIFilter"), "filterWithName:", @"CIGaussianBlur");
    ((void(*)(id, SEL, id, id))objc_msgSend)(flt, sel_registerName("setValue:forKey:"), img, @"inputImage");
    ((void(*)(id, SEL, id, id))objc_msgSend)(flt, sel_registerName("setValue:forKey:"), @2.0, @"inputRadius");
    void *cgImg = ((void*(*)(id, SEL, id, CGRect_t))objc_msgSend)(ctx, sel_registerName("createCGImage:fromRect:"), m0(flt, "outputImage"), rect);
    size_t (*imgW)(void *) = dlsym(cg, "CGImageGetWidth");
    size_t (*imgH)(void *) = dlsym(cg, "CGImageGetHeight");
    void (*relImg)(void *) = dlsym(cg, "CGImageRelease");
    size_t w = cgImg ? imgW(cgImg) : 0, h = cgImg ? imgH(cgImg) : 0;
    if (cgImg) relImg(cgImg);

    id qr = m1((id)objc_getClass("CIFilter"), "filterWithName:", @"CIQRCodeGenerator");
    ((void(*)(id, SEL, id, id))objc_msgSend)(qr, sel_registerName("setValue:forKey:"),
        [@"IOS27-ADRENO830-OK" dataUsingEncoding:NSUTF8StringEncoding], @"inputMessage");
    id qrOut = m0(qr, "outputImage");
    CGAffineTransform_t sc = { 8.0, 0, 0, 8.0, 0, 0 };
    qrOut = ((id(*)(id, SEL, CGAffineTransform_t))objc_msgSend)(qrOut, sel_registerName("imageByApplyingTransform:"), sc);
    CGRect_t qext = ((CGRect_t(*)(id, SEL))objc_msgSend)(qrOut, sel_registerName("extent"));
    void *qrCG = ((void*(*)(id, SEL, id, CGRect_t))objc_msgSend)(ctx, sel_registerName("createCGImage:fromRect:"), qrOut, qext);
    size_t qw = qrCG ? imgW(qrCG) : 0;
    if (qrCG) relImg(qrCG);

    printf("CoreImage Metal: CIGaussianBlur=%zux%zu CIQRCodeGenerator=%zux%zu\n", w, h, qw, qw);
    return (w == 64 && h == 64 && qw >= 160) ? 0 : 12;
}

/* ---- 3. Vision (VNDetectRectangles + 1,303-class VNClassifyImage Espresso CNN) + CoreML ---- */
static int test_vision_coreml(void) {
    void *vn = dlopen("/System/Library/Frameworks/Vision.framework/Vision", RTLD_NOW);
    void *cg = dlopen("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics", RTLD_NOW);
    void *cml = dlopen("/System/Library/Frameworks/CoreML.framework/CoreML", RTLD_NOW);
    if (!vn || !cg || !cml) return 20;

    void *(*csRGB)(void) = dlsym(cg, "CGColorSpaceCreateDeviceRGB");
    void *(*bmpCtx)(void *, size_t, size_t, size_t, size_t, void *, uint32_t) = dlsym(cg, "CGBitmapContextCreate");
    void (*setRGBFill)(void *, double, double, double, double) = dlsym(cg, "CGContextSetRGBFillColor");
    void (*fillRect)(void *, CGRect_t) = dlsym(cg, "CGContextFillRect");
    void *(*mkImg)(void *) = dlsym(cg, "CGBitmapContextCreateImage");
    void (*relImg)(void *) = dlsym(cg, "CGImageRelease");
    void (*relCtx)(void *) = dlsym(cg, "CGContextRelease");
    void (*relCS)(void *) = dlsym(cg, "CGColorSpaceRelease");

    unsigned char *px = calloc(320 * 320, 4);
    void *cs = csRGB();
    void *bctx = bmpCtx(px, 320, 320, 8, 320 * 4, cs, 1);
    setRGBFill(bctx, 1.0, 1.0, 1.0, 1.0);
    fillRect(bctx, (CGRect_t){{0, 0}, {320, 320}});
    setRGBFill(bctx, 0.1, 0.1, 0.1, 1.0);
    fillRect(bctx, (CGRect_t){{60, 60}, {200, 160}});
    void *cgImg = mkImg(bctx);
    relCtx(bctx); relCS(cs); free(px);

    Class VNHandler = objc_getClass("VNImageRequestHandler");
    Class VNRect = objc_getClass("VNDetectRectanglesRequest");
    Class VNClassify = objc_getClass("VNClassifyImageRequest");

    id rreq = m0(m0((id)VNRect, "alloc"), "init");
    ((void(*)(id, SEL, BOOL))objc_msgSend)(rreq, sel_registerName("setUsesCPUOnly:"), YES);
    id creq = m0(m0((id)VNClassify, "alloc"), "init");
    ((void(*)(id, SEL, BOOL))objc_msgSend)(creq, sel_registerName("setUsesCPUOnly:"), YES);

    id hdl = ((id(*)(id, SEL, void *, id))objc_msgSend)(
        m0((id)VNHandler, "alloc"), sel_registerName("initWithCGImage:options:"), cgImg, @{});
    NSError *err = nil;
    BOOL ok = ((BOOL(*)(id, SEL, id, NSError **))objc_msgSend)(hdl, sel_registerName("performRequests:error:"), @[rreq, creq], &err);
    NSArray *rres = m0(rreq, "results");
    NSArray *cres = m0(creq, "results");
    NSString *top = cres.count > 0 ? m0(cres[0], "identifier") : @"(none)";
    float topConf = cres.count > 0 ? ((float(*)(id, SEL))objc_msgSend)(cres[0], sel_registerName("confidence")) : 0.0f;
    relImg(cgImg);

    /* CoreML MLMultiArray */
    Class MA = objc_getClass("MLMultiArray");
    id arr = ((id(*)(id, SEL, id, long, NSError **))objc_msgSend)(
        m0((id)MA, "alloc"), sel_registerName("initWithShape:dataType:error:"), @[@2, @3], 65568, &err);
    float *dp = arr ? ((float*(*)(id, SEL))objc_msgSend)(arr, sel_registerName("dataPointer")) : NULL;
    if (dp) { for (int i = 0; i < 6; i++) dp[i] = (float)(i + 1) * 1.5f; }

    printf("Vision+CoreML: ok=%d rects=%lu classes=%lu top='%s'(%.3f) MLMultiArray[5]=%.2f\n",
           (int)ok, (unsigned long)rres.count, (unsigned long)cres.count,
           [top UTF8String], topConf, dp ? dp[5] : -1.0f);
    return (ok && rres.count >= 1 && cres.count >= 1000 && dp && fabsf(dp[5] - 9.0f) < 1e-3f) ? 0 : 21;
}

/* ---- 4. CoreAudio HAL + AudioQueue -> ios27-audio.dylib x86A PCM socket streaming ---- */
typedef struct {
    double mSampleRate;
    uint32_t mFormatID;
    uint32_t mFormatFlags;
    uint32_t mBytesPerPacket;
    uint32_t mFramesPerPacket;
    uint32_t mBytesPerFrame;
    uint32_t mChannelsPerFrame;
    uint32_t mBitsPerChannel;
    uint32_t mReserved;
} ASBD;

typedef struct {
    const uint32_t mAudioDataBytesCapacity;
    void *const mAudioData;
    uint32_t mAudioDataByteSize;
    void *mUserData;
    const uint32_t mPacketDescriptionCapacity;
    void *const mPacketDescriptions;
    uint32_t mPacketDescriptionCount;
} AQBuf;

struct audio_sink_state {
    int listen_fd;
    volatile int stop;
    int got_header;
    char magic[5];
    uint32_t dir, rate, ch;
    uint64_t total_floats;
    double sum_sq;
    float peak;
};

static void *audio_sink_thread(void *arg) {
    struct audio_sink_state *st = (struct audio_sink_state *)arg;
    struct timeval tv = { 3, 0 };
    setsockopt(st->listen_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    int cfd = accept(st->listen_fd, NULL, NULL);
    if (cfd < 0) return NULL;
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    uint32_t hdr[4] = {0};
    ssize_t n = read(cfd, hdr, sizeof(hdr));
    if (n == sizeof(hdr)) {
        memcpy(st->magic, &hdr[0], 4);
        st->magic[4] = '\0';
        st->dir = hdr[1];
        st->rate = hdr[2];
        st->ch = hdr[3];
        st->got_header = 1;
        float buf[1024];
        while (!st->stop && st->total_floats < 48000) {
            ssize_t r = read(cfd, buf, sizeof(buf));
            if (r <= 0) break;
            size_t cnt = (size_t)r / sizeof(float);
            for (size_t i = 0; i < cnt; i++) {
                float v = buf[i];
                if (isfinite(v)) {
                    float a = fabsf(v);
                    if (a > st->peak) st->peak = a;
                    st->sum_sq += (double)v * (double)v;
                }
            }
            st->total_floats += cnt;
        }
    }
    close(cfd);
    return NULL;
}

static uint32_t g_aq_phase = 0;
static int32_t (*g_aq_enqueue)(void *, AQBuf *, uint32_t, const void *) = NULL;

static void aq_fill_buf(AQBuf *b) {
    float *out = (float *)b->mAudioData;
    uint32_t frames = b->mAudioDataBytesCapacity / (2 * sizeof(float));
    for (uint32_t i = 0; i < frames; i++) {
        float s = 0.4f * sinf(2.0f * 3.14159265f * 440.0f * (float)(g_aq_phase++) / 48000.0f);
        out[i * 2] = s;
        out[i * 2 + 1] = s;
    }
    b->mAudioDataByteSize = frames * 2 * sizeof(float);
}

static void aq_callback(void *user, void *aq, AQBuf *buf) {
    (void)user;
    if (g_aq_phase < 48000) {
        aq_fill_buf(buf);
        g_aq_enqueue(aq, buf, 0, NULL);
    }
}

typedef struct { uint32_t mSelector, mScope, mElement; } AOPropAddr;

static int test_coreaudio_streaming(void) {
    void *ca = dlopen("/System/Library/Frameworks/CoreAudio.framework/CoreAudio", RTLD_NOW);
    void *at = dlopen("/System/Library/Frameworks/AudioToolbox.framework/AudioToolbox", RTLD_NOW);
    if (!ca || !at) return 30;

    int32_t (*getProp)(uint32_t, const AOPropAddr *, uint32_t, const void *, uint32_t *, void *) =
        dlsym(ca, "AudioObjectGetPropertyData");
    uint32_t devID = 0, sz = sizeof(devID);
    AOPropAddr a = { 0x644f7574 /* dOut */, 0x676c6f62 /* glob */, 0 };
    int32_t st = getProp ? getProp(1, &a, 0, NULL, &sz, &devID) : -1;
    double rate = 0; sz = sizeof(rate);
    AOPropAddr r = { 0x6e737274 /* nsrt */, 0x676c6f62, 0 };
    int32_t st2 = (st == 0 && devID) ? getProp(devID, &r, 0, NULL, &sz, &rate) : -1;
    printf("CoreAudio HAL: defaultOut=%#x (st=%d) sampleRate=%.0f (st=%d)\n", devID, st, rate, st2);
    if (st != 0 || !devID || st2 != 0 || rate < 44100.0) return 31;

    /* Bind local AF_UNIX socket matching GuestAudio.java / simaudio.c x86A protocol */
    const char *sock_path = "/tmp/ios27-audio-probe.sock";
    unlink(sock_path);
    int lfd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (lfd < 0) { printf("FAIL(audio socket)\n"); return 32; }
    struct sockaddr_un addr = {0};
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sock_path);
    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(lfd, 2) != 0) {
        close(lfd);
        printf("FAIL(audio bind/listen)\n");
        return 33;
    }
    setenv("X86SIM_AUDIO_SOCKET", sock_path, 1);

    struct audio_sink_state sink = { .listen_fd = lfd };
    pthread_t th;
    pthread_create(&th, NULL, audio_sink_thread, &sink);

    int32_t (*aqNew)(const ASBD *, void *, void *, CFRunLoopRef, CFStringRef, uint32_t, void **) = dlsym(at, "AudioQueueNewOutput");
    int32_t (*aqAlloc)(void *, uint32_t, AQBuf **) = dlsym(at, "AudioQueueAllocateBuffer");
    g_aq_enqueue = dlsym(at, "AudioQueueEnqueueBuffer");
    int32_t (*aqStart)(void *, const void *) = dlsym(at, "AudioQueueStart");
    int32_t (*aqStop)(void *, Boolean) = dlsym(at, "AudioQueueStop");
    int32_t (*aqDispose)(void *, Boolean) = dlsym(at, "AudioQueueDispose");

    ASBD fmt = { 48000.0, 0x6c70636d, 1 | 8, 8, 1, 8, 2, 32, 0 };
    void *aq = NULL;
    int32_t qst = aqNew(&fmt, (void *)aq_callback, NULL, NULL, NULL, 0, &aq);
    if (qst != 0 || !aq) {
        sink.stop = 1; close(lfd); pthread_join(th, NULL); unlink(sock_path);
        printf("FAIL(AudioQueueNewOutput): st=%d\n", qst);
        return 34;
    }
    for (int i = 0; i < 4; i++) {
        AQBuf *b = NULL;
        aqAlloc(aq, 2048 * 2 * sizeof(float), &b);
        if (b) { aq_fill_buf(b); g_aq_enqueue(aq, b, 0, NULL); }
    }
    qst = aqStart(aq, NULL);
    for (int w = 0; w < 30 && sink.total_floats < 16384; w++) usleep(50000);
    sink.stop = 1;
    aqStop(aq, true);
    aqDispose(aq, true);
    close(lfd);
    pthread_join(th, NULL);
    unlink(sock_path);

    double rms = sink.total_floats > 0 ? sqrt(sink.sum_sq / (double)sink.total_floats) : 0.0;
    printf("CoreAudio AudioQueue->x86A: aqStart=%d hdr=%d magic='%s' dir=%u rate=%u ch=%u floats=%llu peak=%.3f rms=%.3f\n",
           qst, sink.got_header, sink.magic, sink.dir, sink.rate, sink.ch,
           (unsigned long long)sink.total_floats, sink.peak, rms);
    if (qst != 0 || !sink.got_header || strcmp(sink.magic, "x86A") != 0 || sink.dir != 0 ||
        sink.rate != 48000 || sink.ch != 2 || sink.total_floats < 4096 || rms < 0.05) {
        return 35;
    }
    return 0;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    signal(SIGSEGV, on_sig);
    signal(SIGBUS, on_sig);
    signal(SIGABRT, on_sig);
    @autoreleasepool {
        int r1 = test_metal_compute();
        int r2 = test_coreimage_metal();
        int r3 = test_vision_coreml();
        int r4 = test_coreaudio_streaming();
        printf("SUMMARY: metal=%d ci=%d vision_coreml=%d audio=%d\n", r1, r2, r3, r4);
        if (!r1 && !r2 && !r3 && !r4) {
            printf("DARWIN_GPU_ML_AUDIO_PARITY_OK\n");
            return 0;
        }
        return r1 ? r1 : (r2 ? r2 : (r3 ? r3 : r4));
    }
}
