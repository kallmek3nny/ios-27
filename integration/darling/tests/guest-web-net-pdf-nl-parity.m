/*
 * Standalone ARM64 guest parity probe exercising 5 core iOS 27 subsystems:
 * 1. JavaScriptCore: ES6 evaluation + WebAssembly.Module/Instance execution.
 * 2. Network.framework: nw_listener + nw_connection loopback TCP data round-trip.
 * 3. Foundation NSURLSession: HTTP/1.1 GET against in-process POSIX loopback server.
 * 4. PDFKit: CGPDFContext generation -> PDFDocument reload & text extraction.
 * 5. NaturalLanguage: NLLanguageRecognizer + NLTagger word tokenization.
 */
#import <Foundation/Foundation.h>
#include <arpa/inet.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <netinet/in.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct { double x, y; } CGPoint_t;
typedef struct { double w, h; } CGSize_t;
typedef struct { CGPoint_t origin; CGSize_t size; } CGRect_t;

static id m0(id o, const char *s) { return ((id(*)(id, SEL))objc_msgSend)(o, sel_registerName(s)); }
static id m1(id o, const char *s, id a) { return ((id(*)(id, SEL, id))objc_msgSend)(o, sel_registerName(s), a); }

static void on_sig(int sig) {
    void *f[32];
    int n = backtrace(f, 32);
    dprintf(2, "PROBE_CRASH sig=%d frames=%d\n", sig, n);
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

/* ---- 1. JavaScriptCore ES6 + WebAssembly ---- */
static int test_jsc_wasm(void) {
    void *jsc = dlopen("/System/Library/Frameworks/JavaScriptCore.framework/JavaScriptCore", RTLD_NOW);
    if (!jsc) { printf("FAIL(jsc dlopen): %s\n", dlerror()); return 1; }
    Class JSContext = objc_getClass("JSContext");
    id ctx = m0(m0((id)JSContext, "alloc"), "init");
    if (!ctx) { printf("FAIL(JSContext init)\n"); return 2; }

    id v1 = m1(ctx, "evaluateScript:", @"[1,2,3,4,5].map(x => x * x).reduce((a,b) => a + b, 0)");
    int sum = ((int(*)(id, SEL))objc_msgSend)(v1, sel_registerName("toInt32"));

    NSString *wasmScript =
        @"(() => {\n"
        @"  if (typeof WebAssembly === 'undefined') return -1;\n"
        @"  const bytes = new Uint8Array([\n"
        @"    0x00,0x61,0x73,0x6d, 0x01,0x00,0x00,0x00,\n"
        @"    0x01,0x07,0x01,0x60,0x02,0x7f,0x7f,0x01,0x7f,\n"
        @"    0x03,0x02,0x01,0x00,\n"
        @"    0x07,0x07,0x01,0x03,0x61,0x64,0x64,0x00,0x00,\n"
        @"    0x0a,0x09,0x01,0x07,0x00,0x20,0x00,0x20,0x01,0x6a,0x0b\n"
        @"  ]);\n"
        @"  const mod = new WebAssembly.Module(bytes);\n"
        @"  const inst = new WebAssembly.Instance(mod);\n"
        @"  return inst.exports.add(19, 23);\n"
        @"})()";
    id v2 = m1(ctx, "evaluateScript:", wasmScript);
    id exc = m0(ctx, "exception");
    int wres = ((int(*)(id, SEL))objc_msgSend)(v2, sel_registerName("toInt32"));
    printf("JavaScriptCore: ES6 sum=%d WebAssembly add(19,23)=%d exc=%s\n",
           sum, wres, exc ? [[exc description] UTF8String] : "(nil)");
    return (sum == 55 && wres == 42 && !exc) ? 0 : 3;
}

/* ---- 2. Network.framework (nw_listener + nw_connection loopback TCP) ---- */
static int test_network_framework(void) {
    void *nw = dlopen("/System/Library/Frameworks/Network.framework/Network", RTLD_NOW);
    if (!nw) { printf("FAIL(nw dlopen)\n"); return 10; }
    void *(*paramsCreateTCP)(void *, void *) = dlsym(nw, "nw_parameters_create_secure_tcp");
    void *(*listenerCreate)(void *) = dlsym(nw, "nw_listener_create");
    void (*listenerSetQ)(void *, dispatch_queue_t) = dlsym(nw, "nw_listener_set_queue");
    void (*listenerSetState)(void *, void (^)(int, void *)) = dlsym(nw, "nw_listener_set_state_changed_handler");
    void (*listenerSetNewConn)(void *, void (^)(void *)) = dlsym(nw, "nw_listener_set_new_connection_handler");
    void (*listenerStart)(void *) = dlsym(nw, "nw_listener_start");
    void (*listenerCancel)(void *) = dlsym(nw, "nw_listener_cancel");
    uint16_t (*listenerPort)(void *) = dlsym(nw, "nw_listener_get_port");
    void *(*epHostPort)(const char *, const char *) = dlsym(nw, "nw_endpoint_create_host");
    void *(*connCreate)(void *, void *) = dlsym(nw, "nw_connection_create");
    void (*connSetQ)(void *, dispatch_queue_t) = dlsym(nw, "nw_connection_set_queue");
    void (*connStart)(void *) = dlsym(nw, "nw_connection_start");
    void (*connCancel)(void *) = dlsym(nw, "nw_connection_cancel");
    void (*connSend)(void *, dispatch_data_t, void *, bool, void (^)(void *)) = dlsym(nw, "nw_connection_send");
    void (*connRecv)(void *, uint32_t, uint32_t, void (^)(dispatch_data_t, void *, bool, void *)) = dlsym(nw, "nw_connection_receive");
    void **kDisable = dlsym(nw, "_nw_parameters_configure_protocol_disable");
    void **kDefault = dlsym(nw, "_nw_parameters_configure_protocol_default_configuration");
    void **kDefaultMsg = dlsym(nw, "_nw_content_context_default_message");
    if (!paramsCreateTCP || !listenerCreate || !connCreate || !kDisable || !kDefault || !kDefaultMsg) {
        printf("FAIL(nw dlsym)\n"); return 11;
    }

    dispatch_queue_t q = dispatch_queue_create("nw.test", DISPATCH_QUEUE_SERIAL);
    void *params = paramsCreateTCP(*kDisable, *kDefault);
    void *lst = listenerCreate(params);
    listenerSetQ(lst, q);

    dispatch_semaphore_t ready = dispatch_semaphore_create(0);
    dispatch_semaphore_t got_reply = dispatch_semaphore_create(0);
    __block uint16_t port = 0;
    char *echoed = calloc(1, 64);

    listenerSetState(lst, ^(int st, void *err) {
        (void)err;
        if (st == 2) {
            port = listenerPort(lst);
            dispatch_semaphore_signal(ready);
        }
    });
    listenerSetNewConn(lst, ^(void *sconn) {
        connSetQ(sconn, q);
        connStart(sconn);
        connRecv(sconn, 1, 64, ^(dispatch_data_t data, void *ctx, bool is_comp, void *err) {
            (void)ctx; (void)is_comp; (void)err;
            if (data) connSend(sconn, data, *kDefaultMsg, true, ^(void *serr) { (void)serr; });
        });
    });
    listenerStart(lst);
    long wait_r = dispatch_semaphore_wait(ready, dispatch_time(DISPATCH_TIME_NOW, 5LL * NSEC_PER_SEC));
    if (wait_r != 0 || port == 0) {
        printf("FAIL(nw_listener ready): wait=%ld port=%u\n", wait_r, port);
        listenerCancel(lst);
        free(echoed);
        return 12;
    }

    char pstr[16];
    snprintf(pstr, sizeof(pstr), "%u", port);
    void *ep = epHostPort("127.0.0.1", pstr);
    void *cparams = paramsCreateTCP(*kDisable, *kDefault);
    void *conn = connCreate(ep, cparams);
    connSetQ(conn, q);
    connStart(conn);

    const char *msg = "NW-IOS27-OK";
    dispatch_data_t d = dispatch_data_create(msg, strlen(msg), q, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    connSend(conn, d, *kDefaultMsg, true, ^(void *err) { (void)err; });
    connRecv(conn, 1, 64, ^(dispatch_data_t data, void *ctx, bool is_comp, void *err) {
        (void)ctx; (void)is_comp; (void)err;
        if (data) {
            const void *buf = NULL; size_t sz = 0;
            dispatch_data_t flat = dispatch_data_create_map(data, &buf, &sz);
            if (buf && sz > 0) {
                size_t cp = sz < 63 ? sz : 63;
                memcpy(echoed, buf, cp);
                echoed[cp] = '\0';
            }
            (void)flat;
        }
        dispatch_semaphore_signal(got_reply);
    });
    dispatch_semaphore_wait(got_reply, dispatch_time(DISPATCH_TIME_NOW, 5LL * NSEC_PER_SEC));
    connCancel(conn);
    listenerCancel(lst);
    int ok = strcmp(echoed, "NW-IOS27-OK") == 0;
    printf("Network.framework TCP loopback: port=%u echoed='%s'\n", port, echoed);
    free(echoed);
    return ok ? 0 : 13;
}

/* ---- 3. NSURLSession HTTP/1.1 loopback ---- */
struct http_srv { int fd; };
static void *http_srv_thread(void *arg) {
    struct http_srv *s = (struct http_srv *)arg;
    struct timeval tv = { 5, 0 };
    setsockopt(s->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    int c = accept(s->fd, NULL, NULL);
    if (c >= 0) {
        char req[1024];
        (void)read(c, req, sizeof(req));
        const char *resp = "HTTP/1.1 200 OK\r\nContent-Length: 14\r\nConnection: close\r\n\r\nIOS27-HTTP-OK!";
        (void)write(c, resp, strlen(resp));
        close(c);
    }
    return NULL;
}

static int test_nsurlsession(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 20;
    struct sockaddr_in sin = {0};
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sin.sin_port = 0;
    if (bind(fd, (struct sockaddr *)&sin, sizeof(sin)) != 0 || listen(fd, 2) != 0) {
        close(fd); return 21;
    }
    socklen_t sl = sizeof(sin);
    getsockname(fd, (struct sockaddr *)&sin, &sl);
    uint16_t port = ntohs(sin.sin_port);

    struct http_srv srv = { .fd = fd };
    pthread_t th;
    pthread_create(&th, NULL, http_srv_thread, &srv);

    NSURL *url = [NSURL URLWithString:[NSString stringWithFormat:@"http://127.0.0.1:%u/ping", port]];
    NSURLSessionConfiguration *cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
    NSURLSession *sess = [NSURLSession sessionWithConfiguration:cfg];
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    __block NSString *body = nil;
    __block NSInteger status = 0;
    __block NSError *rerr = nil;
    NSURLSessionDataTask *task = [sess dataTaskWithURL:url completionHandler:^(NSData *data, NSURLResponse *resp, NSError *err) {
        rerr = err;
        if ([resp isKindOfClass:[NSHTTPURLResponse class]]) status = [(NSHTTPURLResponse *)resp statusCode];
        if (data) body = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
        dispatch_semaphore_signal(sem);
    }];
    [task resume];
    dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 8LL * NSEC_PER_SEC));
    [sess invalidateAndCancel];
    close(fd);
    pthread_join(th, NULL);
    printf("NSURLSession HTTP/1.1: port=%u status=%ld body='%s' err=%s\n",
           port, (long)status, [body UTF8String] ?: "(nil)", rerr ? [[rerr description] UTF8String] : "(nil)");
    return (status == 200 && [body isEqualToString:@"IOS27-HTTP-OK!"]) ? 0 : 22;
}

/* ---- 4. PDFKit (CGPDFContext -> PDFDocument round-trip + text extraction) ---- */
static int test_pdfkit(void) {
    void *pdfk = dlopen("/System/Library/Frameworks/PDFKit.framework/PDFKit", RTLD_NOW);
    void *cg = dlopen("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics", RTLD_NOW);
    void *ct = dlopen("/System/Library/Frameworks/CoreText.framework/CoreText", RTLD_NOW);
    if (!pdfk || !cg || !ct) { printf("FAIL(pdfkit dlopen)\n"); return 30; }

    void *(*dcCreate)(CFMutableDataRef) = dlsym(cg, "CGDataConsumerCreateWithCFData");
    void *(*pdfCreate)(void *, const CGRect_t *, CFDictionaryRef) = dlsym(cg, "CGPDFContextCreate");
    void (*pdfBegin)(void *, CFDictionaryRef) = dlsym(cg, "CGPDFContextBeginPage");
    void (*pdfEnd)(void *) = dlsym(cg, "CGPDFContextEndPage");
    void (*pdfClose)(void *) = dlsym(cg, "CGPDFContextClose");
    void (*setTextPos)(void *, double, double) = dlsym(cg, "CGContextSetTextPosition");
    void *(*ctFont)(CFStringRef, double, const void *) = dlsym(ct, "CTFontCreateWithName");
    void *(*ctLine)(CFAttributedStringRef) = dlsym(ct, "CTLineCreateWithAttributedString");
    void (*ctDraw)(void *, void *) = dlsym(ct, "CTLineDraw");
    CFStringRef *kCTFontAttr = dlsym(ct, "kCTFontAttributeName");

    CFMutableDataRef pdfData = CFDataCreateMutable(NULL, 0);
    void *dc = dcCreate(pdfData);
    CGRect_t media = {{0, 0}, {300, 200}};
    void *ctx = pdfCreate(dc, &media, NULL);
    pdfBegin(ctx, NULL);
    void *font = ctFont(CFSTR("Helvetica"), 24.0, NULL);
    const void *ak[1] = { *kCTFontAttr };
    const void *av[1] = { font };
    CFDictionaryRef ad = CFDictionaryCreate(NULL, ak, av, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFAttributedStringRef astr = CFAttributedStringCreate(NULL, CFSTR("iOS 27 Native PDF"), ad);
    void *line = ctLine(astr);
    setTextPos(ctx, 20.0, 100.0);
    ctDraw(line, ctx);
    pdfEnd(ctx);
    pdfClose(ctx);
    CFRelease(line); CFRelease(astr); CFRelease(ad); CFRelease(font);
    CFRelease(ctx); CFRelease(dc);

    Class PDFDoc = objc_getClass("PDFDocument");
    id doc = m1(m0((id)PDFDoc, "alloc"), "initWithData:", (__bridge NSData *)pdfData);
    unsigned long pages = doc ? ((unsigned long(*)(id, SEL))objc_msgSend)(doc, sel_registerName("pageCount")) : 0;
    NSString *txt = doc ? m0(doc, "string") : nil;
    long pdfLen = CFDataGetLength(pdfData);
    CFRelease(pdfData);
    printf("PDFKit: bytes=%ld pages=%lu text='%s'\n", pdfLen, pages, [txt UTF8String] ?: "(nil)");
    return (pages == 1 && txt && [txt rangeOfString:@"iOS 27 Native PDF"].location != NSNotFound) ? 0 : 31;
}

/* ---- 5. NaturalLanguage (NLLanguageRecognizer + NLTagger) ---- */
static int test_naturallanguage(void) {
    void *nl = dlopen("/System/Library/Frameworks/NaturalLanguage.framework/NaturalLanguage", RTLD_NOW);
    if (!nl) { printf("FAIL(nl dlopen)\n"); return 40; }
    Class Rec = objc_getClass("NLLanguageRecognizer");
    NSString *lang = m1((id)Rec, "dominantLanguageForString:", @"The quick brown fox jumps over the lazy dog on Galaxy S25.");
    id *kTokenType = dlsym(nl, "NLTagSchemeTokenType");
    if (!kTokenType || !*kTokenType) { printf("FAIL(NLTagSchemeTokenType)\n"); return 41; }
    Class Tagger = objc_getClass("NLTagger");
    id tagger = m1(m0((id)Tagger, "alloc"), "initWithTagSchemes:", @[*kTokenType]);
    NSString *sample = @"Apple iOS 27 runs natively!";
    ((void(*)(id, SEL, id))objc_msgSend)(tagger, sel_registerName("setString:"), sample);
    __block int words = 0;
    NSRange r = NSMakeRange(0, sample.length);
    ((void(*)(id, SEL, NSRange, long, id, unsigned long, void(^)(id, NSRange, BOOL *)))objc_msgSend)(
        tagger, sel_registerName("enumerateTagsInRange:unit:scheme:options:usingBlock:"),
        r, 0, *kTokenType, 2 | 4 | 8,
        ^(id tag, NSRange tr, BOOL *stop) { (void)tag; (void)tr; (void)stop; words++; });
    printf("NaturalLanguage: dominant='%s' words=%d\n", [lang UTF8String] ?: "(nil)", words);
    return ([lang isEqualToString:@"en"] && words == 5) ? 0 : 42;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    signal(SIGSEGV, on_sig);
    signal(SIGBUS, on_sig);
    signal(SIGABRT, on_sig);
    @autoreleasepool {
        int r1 = test_jsc_wasm();
        int r2 = test_network_framework();
        int r3 = test_nsurlsession();
        int r4 = test_pdfkit();
        int r5 = test_naturallanguage();
        printf("SUMMARY: jsc_wasm=%d nw=%d http=%d pdf=%d nl=%d\n", r1, r2, r3, r4, r5);
        if (!r1 && !r2 && !r3 && !r4 && !r5) {
            printf("DARWIN_WEB_NET_PDF_NL_OK\n");
            return 0;
        }
        return r1 ? r1 : (r2 ? r2 : (r3 ? r3 : (r4 ? r4 : r5)));
    }
}
