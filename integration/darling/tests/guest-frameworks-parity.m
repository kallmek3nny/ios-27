/*
 * Standalone ARM64 guest parity probe exercising 7 core iOS 27 subsystems:
 * 1. AudioToolbox: AudioConverter PCM -> AAC-LC encode + AAC-LC -> PCM decode.
 * 2. Accelerate (vDSP dot product) + libcompression (LZFSE round-trip).
 * 3. Security: SecRandomCopyBytes + ECDSA P-256 keygen/sign/verify.
 * 4. ImageIO + CoreGraphics + CoreText: glyph render + PNG/JPEG/HEIC round-trip.
 * 5. GCD dispatch_apply + SQLite3 in-memory DB.
 * 6. CoreData: NSManagedObjectModel + SQLite NSPersistentStoreCoordinator insert/fetch.
 * 7. AVFoundation: AVAssetWriter H.264 MP4 mux + AVAssetReader demux frame verification.
 */
#import <Foundation/Foundation.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <math.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct { int64_t value; int32_t timescale; uint32_t flags; int64_t epoch; } CMTime;

static id m0(id o, const char *s) { return ((id(*)(id, SEL))objc_msgSend)(o, sel_registerName(s)); }
static id m1(id o, const char *s, id a) { return ((id(*)(id, SEL, id))objc_msgSend)(o, sel_registerName(s), a); }
static id m2(id o, const char *s, id a, id b) { return ((id(*)(id, SEL, id, id))objc_msgSend)(o, sel_registerName(s), a, b); }

static void on_sig(int sig) {
    void *f[32];
    int n = backtrace(f, 32);
    dprintf(2, "PARITY_CRASH sig=%d frames=%d\n", sig, n);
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

/* ---- 1. AudioToolbox AAC encode/decode ---- */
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

typedef struct { uint32_t mNumberChannels; uint32_t mDataByteSize; void *mData; } ABuf;
typedef struct { uint32_t mNumberBuffers; ABuf mBuffers[1]; } ABufList;
typedef struct { int64_t mStartOffset; uint32_t mVariableFramesInPacket; uint32_t mDataByteSize; } ASPD;

struct pcm_feed { float *samples; uint32_t total_frames; uint32_t pos; };
static int32_t pcm_input_cb(void *conv, uint32_t *ioNumDataPackets, ABufList *ioData, ASPD **outPktDesc, void *userData) {
    (void)conv; (void)outPktDesc;
    struct pcm_feed *f = (struct pcm_feed *)userData;
    uint32_t rem = (f->pos < f->total_frames) ? (f->total_frames - f->pos) : 0;
    uint32_t n = (*ioNumDataPackets < rem) ? *ioNumDataPackets : rem;
    ioData->mBuffers[0].mNumberChannels = 1;
    ioData->mBuffers[0].mData = f->samples + f->pos;
    ioData->mBuffers[0].mDataByteSize = n * sizeof(float);
    *ioNumDataPackets = n;
    f->pos += n;
    return 0;
}

struct aac_feed { unsigned char *data; uint32_t len; int used; ASPD desc; };
static int32_t aac_input_cb(void *conv, uint32_t *ioNumDataPackets, ABufList *ioData, ASPD **outPktDesc, void *userData) {
    (void)conv;
    struct aac_feed *f = (struct aac_feed *)userData;
    if (f->used) {
        *ioNumDataPackets = 0;
        ioData->mBuffers[0].mData = NULL;
        ioData->mBuffers[0].mDataByteSize = 0;
        return 0;
    }
    f->used = 1;
    *ioNumDataPackets = 1;
    ioData->mBuffers[0].mNumberChannels = 1;
    ioData->mBuffers[0].mData = f->data;
    ioData->mBuffers[0].mDataByteSize = f->len;
    if (outPktDesc) {
        f->desc.mStartOffset = 0;
        f->desc.mVariableFramesInPacket = 0;
        f->desc.mDataByteSize = f->len;
        *outPktDesc = &f->desc;
    }
    return 0;
}

static int test_audiotoolbox(void) {
    void *at = dlopen("/System/Library/Frameworks/AudioToolbox.framework/AudioToolbox", RTLD_NOW);
    if (!at) { printf("FAIL(at-dlopen)\n"); return 1; }
    int32_t (*acNew)(const ASBD *, const ASBD *, void **) = dlsym(at, "AudioConverterNew");
    int32_t (*acFill)(void *, void *, void *, uint32_t *, ABufList *, ASPD *) = dlsym(at, "AudioConverterFillComplexBuffer");
    int32_t (*acDispose)(void *) = dlsym(at, "AudioConverterDispose");

    ASBD pcm = { 44100.0, 0x6c70636d, 1 | 8, 4, 1, 4, 1, 32, 0 };
    ASBD aac = { 44100.0, 0x61616320, 0, 0, 1024, 0, 1, 0, 0 };

    void *enc = NULL;
    int32_t st = acNew(&pcm, &aac, &enc);
    if (st != 0 || !enc) { printf("FAIL(aac-encNew): st=%d\n", (int)st); return 2; }

    float *wave = calloc(4096, sizeof(float));
    for (int i = 0; i < 4096; i++) wave[i] = 0.5f * sinf(2.0f * 3.14159265f * 440.0f * i / 44100.0f);
    struct pcm_feed feed = { wave, 4096, 0 };

    unsigned char aac_pkts[4][1024];
    uint32_t aac_lens[4] = {0};
    int encoded = 0;
    for (int p = 0; p < 4; p++) {
        ABufList out = { 1, {{ 1, sizeof(aac_pkts[p]), aac_pkts[p] }} };
        ASPD desc = {0};
        uint32_t n = 1;
        st = acFill(enc, (void *)pcm_input_cb, &feed, &n, &out, &desc);
        if (st == 0 && n == 1 && out.mBuffers[0].mDataByteSize > 0) {
            aac_lens[encoded++] = out.mBuffers[0].mDataByteSize;
        }
    }
    acDispose(enc);
    free(wave);
    if (encoded < 2) { printf("FAIL(aac-encode): encoded=%d st=%d\n", encoded, (int)st); return 3; }

    void *dec = NULL;
    st = acNew(&aac, &pcm, &dec);
    if (st != 0 || !dec) { printf("FAIL(aac-decNew): st=%d\n", (int)st); return 4; }
    float decoded_pcm[1024];
    int decoded_frames = 0;
    for (int p = 0; p < encoded; p++) {
        struct aac_feed af = { aac_pkts[p], aac_lens[p], 0, {0} };
        ABufList out = { 1, {{ 1, sizeof(decoded_pcm), decoded_pcm }} };
        uint32_t n = 1024;
        st = acFill(dec, (void *)aac_input_cb, &af, &n, &out, NULL);
        if (st == 0) decoded_frames += (int)n;
    }
    acDispose(dec);
    printf("AudioToolbox AAC: encoded=%d pkts (pkt0=%u B), decoded=%d frames\n", encoded, aac_lens[0], decoded_frames);
    if (decoded_frames < 1024) { printf("FAIL(aac-decode): decoded=%d\n", decoded_frames); return 5; }
    return 0;
}

/* ---- 2. Accelerate vDSP + libcompression ---- */
static int test_accelerate_compression(void) {
    void *acc = dlopen("/System/Library/Frameworks/Accelerate.framework/Accelerate", RTLD_NOW);
    void *comp = dlopen("/usr/lib/libcompression.dylib", RTLD_NOW);
    if (!acc || !comp) { printf("FAIL(acc/comp dlopen)\n"); return 10; }
    void (*dotpr)(const float *, long, const float *, long, float *, unsigned long) = dlsym(acc, "vDSP_dotpr");
    size_t (*comp_enc)(uint8_t *, size_t, const uint8_t *, size_t, void *, int) = dlsym(comp, "compression_encode_buffer");
    size_t (*comp_dec)(uint8_t *, size_t, const uint8_t *, size_t, void *, int) = dlsym(comp, "compression_decode_buffer");
    if (!dotpr || !comp_enc || !comp_dec) { printf("FAIL(acc/comp dlsym)\n"); return 11; }

    float a[4] = { 1.0f, 2.0f, 3.0f, 4.0f }, b[4] = { 5.0f, 6.0f, 7.0f, 8.0f }, dot = 0.0f;
    dotpr(a, 1, b, 1, &dot, 4);
    if (fabsf(dot - 70.0f) > 1e-4f) { printf("FAIL(vDSP_dotpr): got %f\n", dot); return 12; }

    uint8_t src[4096], enc[4096], dec[4096];
    for (int i = 0; i < 4096; i++) src[i] = (uint8_t)((i * 7) % 53);
    size_t clen = comp_enc(enc, sizeof(enc), src, sizeof(src), NULL, 0x801);
    size_t dlen = clen ? comp_dec(dec, sizeof(dec), enc, clen, NULL, 0x801) : 0;
    if (dlen != sizeof(src) || memcmp(src, dec, sizeof(src)) != 0) {
        printf("FAIL(lzfse): clen=%zu dlen=%zu\n", clen, dlen);
        return 13;
    }
    printf("Accelerate+Compression: vDSP_dotpr=%.1f LZFSE 4096->%zu->%zu OK\n", dot, clen, dlen);
    return 0;
}

/* ---- 3. Security (ECDSA P-256 sign/verify) ---- */
static int test_security(void) {
    void *sec = dlopen("/System/Library/Frameworks/Security.framework/Security", RTLD_NOW);
    if (!sec) { printf("FAIL(sec-dlopen)\n"); return 20; }
    int (*secRand)(void *, size_t, void *) = dlsym(sec, "SecRandomCopyBytes");
    void *(*keyGen)(CFDictionaryRef, CFErrorRef *) = dlsym(sec, "SecKeyCreateRandomKey");
    void *(*pubCopy)(void *) = dlsym(sec, "SecKeyCopyPublicKey");
    CFDataRef (*signFn)(void *, CFStringRef, CFDataRef, CFErrorRef *) = dlsym(sec, "SecKeyCreateSignature");
    Boolean (*verifyFn)(void *, CFStringRef, CFDataRef, CFDataRef, CFErrorRef *) = dlsym(sec, "SecKeyVerifySignature");
    CFStringRef *kKeyType = dlsym(sec, "kSecAttrKeyType");
    CFStringRef *kKeyTypeEC = dlsym(sec, "kSecAttrKeyTypeECSECPrimeRandom");
    CFStringRef *kKeySize = dlsym(sec, "kSecAttrKeySizeInBits");
    CFStringRef *kAlg = dlsym(sec, "kSecKeyAlgorithmECDSASignatureMessageX962SHA256");
    if (!secRand || !keyGen || !pubCopy || !signFn || !verifyFn) { printf("FAIL(sec-dlsym)\n"); return 21; }

    unsigned char rnd[32] = {0};
    if (secRand(NULL, sizeof(rnd), rnd) != 0) { printf("FAIL(SecRandomCopyBytes)\n"); return 22; }
    int bits = 256;
    CFNumberRef nbits = CFNumberCreate(NULL, kCFNumberIntType, &bits);
    const void *ks[2] = { *kKeyType, *kKeySize };
    const void *vs[2] = { *kKeyTypeEC, nbits };
    CFDictionaryRef attrs = CFDictionaryCreate(NULL, ks, vs, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFErrorRef err = NULL;
    void *priv = keyGen(attrs, &err);
    CFRelease(attrs); CFRelease(nbits);
    if (!priv) { printf("FAIL(SecKeyCreateRandomKey)\n"); return 23; }
    void *pub = pubCopy(priv);
    CFDataRef msg = CFDataCreate(NULL, rnd, sizeof(rnd));
    CFDataRef sig = signFn(priv, *kAlg, msg, &err);
    Boolean ok = (pub && sig) ? verifyFn(pub, *kAlg, msg, sig, &err) : false;
    printf("Security ECDSA-P256: sig=%ld B verify=%d\n", sig ? (long)CFDataGetLength(sig) : -1L, (int)ok);
    if (sig) CFRelease(sig);
    CFRelease(msg);
    if (pub) CFRelease(pub);
    CFRelease(priv);
    if (!ok) return 24;
    return 0;
}

/* ---- 4. ImageIO (PNG + JPEG + HEIC encode+decode) + CoreText ---- */
static int test_imageio_coretext(void) {
    void *iio = dlopen("/System/Library/Frameworks/ImageIO.framework/ImageIO", RTLD_NOW);
    void *cg = dlopen("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics", RTLD_NOW);
    void *ct = dlopen("/System/Library/Frameworks/CoreText.framework/CoreText", RTLD_NOW);
    if (!iio || !cg || !ct) { printf("FAIL(iio/cg/ct dlopen)\n"); return 30; }

    void *(*csRGB)(void) = dlsym(cg, "CGColorSpaceCreateDeviceRGB");
    void *(*bmpCtx)(void *, size_t, size_t, size_t, size_t, void *, uint32_t) = dlsym(cg, "CGBitmapContextCreate");
    void *(*mkImg)(void *) = dlsym(cg, "CGBitmapContextCreateImage");
    void (*relImg)(void *) = dlsym(cg, "CGImageRelease");
    void (*relCtx)(void *) = dlsym(cg, "CGContextRelease");
    void (*relCS)(void *) = dlsym(cg, "CGColorSpaceRelease");
    size_t (*imgW)(void *) = dlsym(cg, "CGImageGetWidth");

    void *(*dstCreate)(CFMutableDataRef, CFStringRef, size_t, CFDictionaryRef) = dlsym(iio, "CGImageDestinationCreateWithData");
    void (*dstAdd)(void *, void *, CFDictionaryRef) = dlsym(iio, "CGImageDestinationAddImage");
    Boolean (*dstFin)(void *) = dlsym(iio, "CGImageDestinationFinalize");
    void *(*srcCreate)(CFDataRef, CFDictionaryRef) = dlsym(iio, "CGImageSourceCreateWithData");
    void *(*srcImg)(void *, size_t, CFDictionaryRef) = dlsym(iio, "CGImageSourceCreateImageAtIndex");

    void *(*ctFontCreate)(CFStringRef, double, const void *) = dlsym(ct, "CTFontCreateWithName");
    void *(*ctLineCreate)(CFAttributedStringRef) = dlsym(ct, "CTLineCreateWithAttributedString");
    void (*ctLineDraw)(void *, void *) = dlsym(ct, "CTLineDraw");
    CFStringRef *kCTFontAttr = dlsym(ct, "kCTFontAttributeName");

    unsigned char *px = calloc(64 * 64, 4);
    for (int i = 0; i < 64 * 64; i++) { px[i*4] = 40; px[i*4+1] = 120; px[i*4+2] = 220; px[i*4+3] = 255; }
    void *cs = csRGB();
    void *ctx = bmpCtx(px, 64, 64, 8, 64 * 4, cs, 1);

    void *font = ctFontCreate(CFSTR("Helvetica"), 18.0, NULL);
    if (!font) { printf("FAIL(CTFontCreateWithName)\n"); return 31; }
    const void *ak[1] = { *kCTFontAttr };
    const void *av[1] = { font };
    CFDictionaryRef ad = CFDictionaryCreate(NULL, ak, av, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFAttributedStringRef astr = CFAttributedStringCreate(NULL, CFSTR("iOS 27"), ad);
    void *line = ctLineCreate(astr);
    ctLineDraw(line, ctx);
    CFRelease(line); CFRelease(astr); CFRelease(ad); CFRelease(font);

    void *img = mkImg(ctx);
    relCtx(ctx); relCS(cs); free(px);

    CFStringRef utis[3] = { CFSTR("public.png"), CFSTR("public.jpeg"), CFSTR("public.heic") };
    const char *unames[3] = { "PNG", "JPEG", "HEIC" };
    for (int u = 0; u < 3; u++) {
        CFMutableDataRef out = CFDataCreateMutable(NULL, 0);
        void *dst = dstCreate(out, utis[u], 1, NULL);
        Boolean fin = false;
        if (dst) { dstAdd(dst, img, NULL); fin = dstFin(dst); CFRelease(dst); }
        long elen = CFDataGetLength(out);
        size_t rw = 0;
        if (fin && elen > 0) {
            void *src = srcCreate(out, NULL);
            void *dec = src ? srcImg(src, 0, NULL) : NULL;
            if (dec) { rw = imgW(dec); relImg(dec); }
            if (src) CFRelease(src);
        }
        printf("ImageIO %s: fin=%d encoded=%ld B decoded_w=%zu\n", unames[u], (int)fin, elen, rw);
        CFRelease(out);
        if (!fin || rw != 64) { relImg(img); return 32 + u; }
    }
    relImg(img);
    return 0;
}

/* ---- 5. GCD dispatch_apply + SQLite3 ---- */
static int test_gcd_sqlite(void) {
    __block volatile int32_t sum = 0;
    dispatch_apply(64, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^(size_t i) {
        __sync_fetch_and_add(&sum, (int32_t)(i + 1));
    });
    if (sum != 2080) { printf("FAIL(dispatch_apply): sum=%d\n", (int)sum); return 40; }

    void *sq = dlopen("/usr/lib/libsqlite3.dylib", RTLD_NOW);
    if (!sq) return 41;
    int (*sqOpen)(const char *, void **) = dlsym(sq, "sqlite3_open");
    int (*sqExec)(void *, const char *, void *, void *, char **) = dlsym(sq, "sqlite3_exec");
    int (*sqClose)(void *) = dlsym(sq, "sqlite3_close");
    void *db = NULL;
    if (sqOpen(":memory:", &db) != 0 || !db) return 42;
    if (sqExec(db, "CREATE TABLE t(x INT); INSERT INTO t VALUES (42),(100);", NULL, NULL, NULL) != 0) return 43;
    sqClose(db);
    printf("GCD+SQLite3: dispatch_apply sum=%d, sqlite3 :memory: OK\n", (int)sum);
    return 0;
}

/* ---- 6. CoreData SQLite insert & fetch ---- */
static int test_coredata(void) {
    void *cd = dlopen("/System/Library/Frameworks/CoreData.framework/CoreData", RTLD_NOW);
    if (!cd) { printf("FAIL(cd dlopen)\n"); return 50; }
    Class Model = objc_getClass("NSManagedObjectModel");
    Class Entity = objc_getClass("NSEntityDescription");
    Class Attr = objc_getClass("NSAttributeDescription");
    Class PSC = objc_getClass("NSPersistentStoreCoordinator");
    Class MOC = objc_getClass("NSManagedObjectContext");
    Class Fetch = objc_getClass("NSFetchRequest");

    id attr = m0(m0((id)Attr, "alloc"), "init");
    ((void(*)(id, SEL, id))objc_msgSend)(attr, sel_registerName("setName:"), @"title");
    ((void(*)(id, SEL, unsigned long))objc_msgSend)(attr, sel_registerName("setAttributeType:"), 700);
    id ent = m0(m0((id)Entity, "alloc"), "init");
    ((void(*)(id, SEL, id))objc_msgSend)(ent, sel_registerName("setName:"), @"Note");
    ((void(*)(id, SEL, id))objc_msgSend)(ent, sel_registerName("setManagedObjectClassName:"), @"NSManagedObject");
    ((void(*)(id, SEL, id))objc_msgSend)(ent, sel_registerName("setProperties:"), @[attr]);
    id model = m0(m0((id)Model, "alloc"), "init");
    ((void(*)(id, SEL, id))objc_msgSend)(model, sel_registerName("setEntities:"), @[ent]);

    const char *db_path = "/tmp/ios27-parity-cd.sqlite";
    unlink(db_path);
    id psc = m1(m0((id)PSC, "alloc"), "initWithManagedObjectModel:", model);
    NSError *err = nil;
    id store = ((id(*)(id, SEL, id, id, id, id, NSError **))objc_msgSend)(
        psc, sel_registerName("addPersistentStoreWithType:configuration:URL:options:error:"),
        @"SQLite", nil, [NSURL fileURLWithPath:[NSString stringWithUTF8String:db_path]], nil, &err);
    if (!store) { printf("FAIL(cd-addStore): %s\n", [[err description] UTF8String]); return 51; }

    id moc = ((id(*)(id, SEL, unsigned long))objc_msgSend)(m0((id)MOC, "alloc"), sel_registerName("initWithConcurrencyType:"), 2);
    ((void(*)(id, SEL, id))objc_msgSend)(moc, sel_registerName("setPersistentStoreCoordinator:"), psc);
    id obj = m2((id)Entity, "insertNewObjectForEntityForName:inManagedObjectContext:", @"Note", moc);
    ((void(*)(id, SEL, id, id))objc_msgSend)(obj, sel_registerName("setValue:forKey:"), @"hello-ios27", @"title");
    BOOL saved = ((BOOL(*)(id, SEL, NSError **))objc_msgSend)(moc, sel_registerName("save:"), &err);
    id req = m1((id)Fetch, "fetchRequestWithEntityName:", @"Note");
    NSArray *rows = ((id(*)(id, SEL, id, NSError **))objc_msgSend)(moc, sel_registerName("executeFetchRequest:error:"), req, &err);
    NSString *val = rows.count > 0 ? m1(rows[0], "valueForKey:", @"title") : nil;
    ((BOOL(*)(id, SEL, id, NSError **))objc_msgSend)(psc, sel_registerName("removePersistentStore:error:"), store, &err);
    unlink(db_path); unlink("/tmp/ios27-parity-cd.sqlite-wal"); unlink("/tmp/ios27-parity-cd.sqlite-shm");
    printf("CoreData SQLite: saved=%d count=%lu title=%s\n", (int)saved, (unsigned long)rows.count, [val UTF8String] ?: "(nil)");
    if (!saved || ![val isEqualToString:@"hello-ios27"]) return 52;
    return 0;
}

/* ---- 7. AVFoundation AVAssetWriter H.264 MP4 mux + AVAssetReader demux ---- */
static int test_avfoundation_mp4(void) {
    void *avf = dlopen("/System/Library/Frameworks/AVFoundation.framework/AVFoundation", RTLD_NOW);
    void *cv = dlopen("/System/Library/Frameworks/CoreVideo.framework/CoreVideo", RTLD_NOW);
    void *cm = dlopen("/System/Library/Frameworks/CoreMedia.framework/CoreMedia", RTLD_NOW);
    if (!avf || !cv || !cm) { printf("FAIL(avf dlopen)\n"); return 60; }

    int32_t (*pbCreate)(CFAllocatorRef, size_t, size_t, uint32_t, CFDictionaryRef, void **) = dlsym(cv, "CVPixelBufferCreate");
    void (*pbRelease)(void *) = dlsym(cv, "CVPixelBufferRelease");

    const char *mp4_path = "/tmp/ios27-parity-test.mp4";
    unlink(mp4_path);
    NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:mp4_path]];

    Class Writer = objc_getClass("AVAssetWriter");
    Class WInput = objc_getClass("AVAssetWriterInput");
    Class Adaptor = objc_getClass("AVAssetWriterInputPixelBufferAdaptor");
    NSError *err = nil;
    id writer = ((id(*)(id, SEL, id, id, NSError **))objc_msgSend)(
        m0((id)Writer, "alloc"), sel_registerName("initWithURL:fileType:error:"),
        url, @"public.mpeg-4", &err);
    if (!writer) { printf("FAIL(av-writer): %s\n", [[err description] UTF8String]); return 61; }

    NSDictionary *vset = @{ @"AVVideoCodecKey": @"avc1", @"AVVideoWidthKey": @128, @"AVVideoHeightKey": @128 };
    id winput = ((id(*)(id, SEL, id, id))objc_msgSend)(
        m0((id)WInput, "alloc"), sel_registerName("initWithMediaType:outputSettings:"), @"vide", vset);
    id adaptor = m2((id)Adaptor, "assetWriterInputPixelBufferAdaptorWithAssetWriterInput:sourcePixelBufferAttributes:",
                    winput, @{ @"PixelFormatType": @(0x42475241U), @"Width": @128, @"Height": @128 });
    ((void(*)(id, SEL, id))objc_msgSend)(writer, sel_registerName("addInput:"), winput);
    BOOL started = ((BOOL(*)(id, SEL))objc_msgSend)(writer, sel_registerName("startWriting"));
    if (!started) { printf("FAIL(av-startWriting)\n"); return 62; }
    CMTime zero = { 0, 30, 1, 0 };
    ((void(*)(id, SEL, CMTime))objc_msgSend)(writer, sel_registerName("startSessionAtSourceTime:"), zero);

    int appended = 0;
    for (int i = 0; i < 6; i++) {
        for (int w = 0; w < 200; w++) {
            if (((BOOL(*)(id, SEL))objc_msgSend)(winput, sel_registerName("isReadyForMoreMediaData"))) break;
            usleep(5000);
        }
        void *pb = NULL;
        if (pbCreate(NULL, 128, 128, 0x42475241U, NULL, &pb) != 0 || !pb) return 63;
        CMTime pts = { i, 30, 1, 0 };
        BOOL ok = ((BOOL(*)(id, SEL, void *, CMTime))objc_msgSend)(
            adaptor, sel_registerName("appendPixelBuffer:withPresentationTime:"), pb, pts);
        pbRelease(pb);
        if (ok) appended++;
    }
    ((void(*)(id, SEL))objc_msgSend)(winput, sel_registerName("markAsFinished"));
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    ((void(*)(id, SEL, void(^)(void)))objc_msgSend)(writer, sel_registerName("finishWritingWithCompletionHandler:"), ^{
        dispatch_semaphore_signal(done);
    });
    dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 10LL * NSEC_PER_SEC));

    struct stat st;
    off_t fsz = (stat(mp4_path, &st) == 0) ? st.st_size : 0;

    /* Demux back with AVAssetReader */
    Class URLAsset = objc_getClass("AVURLAsset");
    Class Reader = objc_getClass("AVAssetReader");
    Class ROut = objc_getClass("AVAssetReaderTrackOutput");
    id asset = m2((id)URLAsset, "URLAssetWithURL:options:", url, nil);
    NSArray *tracks = m1(asset, "tracksWithMediaType:", @"vide");
    int read_frames = 0;
    if (tracks.count > 0) {
        id reader = ((id(*)(id, SEL, id, NSError **))objc_msgSend)(
            m0((id)Reader, "alloc"), sel_registerName("initWithAsset:error:"), asset, &err);
        id rout = ((id(*)(id, SEL, id, id))objc_msgSend)(
            m0((id)ROut, "alloc"), sel_registerName("initWithTrack:outputSettings:"),
            tracks[0], @{ @"PixelFormatType": @(0x42475241U) });
        if (reader && rout) {
            ((void(*)(id, SEL, id))objc_msgSend)(reader, sel_registerName("addOutput:"), rout);
            if (((BOOL(*)(id, SEL))objc_msgSend)(reader, sel_registerName("startReading"))) {
                void *sb;
                while ((sb = ((void*(*)(id, SEL))objc_msgSend)(rout, sel_registerName("copyNextSampleBuffer"))) != NULL) {
                    read_frames++;
                    CFRelease(sb);
                }
            }
        }
    }
    unlink(mp4_path);
    printf("AVFoundation MP4: appended=%d/6 size=%lld B read_back=%d frames\n", appended, (long long)fsz, read_frames);
    if (appended != 6 || fsz < 200 || read_frames != 6) return 64;
    return 0;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    signal(SIGSEGV, on_sig);
    signal(SIGBUS, on_sig);
    signal(SIGABRT, on_sig);
    @autoreleasepool {
        int rc;
        if ((rc = test_audiotoolbox()) != 0) return rc;
        if ((rc = test_accelerate_compression()) != 0) return rc;
        if ((rc = test_security()) != 0) return rc;
        if ((rc = test_imageio_coretext()) != 0) return rc;
        if ((rc = test_gcd_sqlite()) != 0) return rc;
        if ((rc = test_coredata()) != 0) return rc;
        if ((rc = test_avfoundation_mp4()) != 0) return rc;
        printf("DARWIN_FRAMEWORKS_PARITY_OK\n");
    }
    return 0;
}
