#import <Foundation/Foundation.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

// One stream per editing session. Only the foreground app can apply edits, and
// a delayed command from the last field must never reach the next responder.
static __weak id editor;
static int listener = -1, client = -1;
static NSTimer *timer;
static char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
static NSMutableData *pending;
static FILE *diagnostics;
static struct stat bound;
static BOOL externalKeyboard;

static void trace(const char *event) {
    if (diagnostics) {
        fprintf(diagnostics, "%lld %s\n", (long long)time(NULL), event);
        fflush(diagnostics);
    }
}

// The host supplies text only. UIKit's language check otherwise asks
// AssistantServices about offline dictation while bringing up the editor.
static BOOL noDictation(id self, SEL cmd, id language) {
    (void)self;
    (void)cmd;
    (void)language;
    static BOOL reported;
    if (!reported) { trace("host keyboard without dictation"); reported = YES; }
    return NO;
}

static void configureHostDictation(void) {
    Class cls = objc_getClass("AFDictationConnection");
    SEL check = sel_registerName("dictationIsAvailableForLanguage:");
    Method m = class_getInstanceMethod(cls, check);
    if (!m || method_getNumberOfArguments(m) != 3 || method_getImplementation(m) == (IMP)noDictation) return;
    char result[8], language[8];
    method_getReturnType(m, result, sizeof(result));
    method_getArgumentType(m, 2, language, sizeof(language));
    if ((result[0] != 'B' && result[0] != 'c') || language[0] != '@') return;
    class_replaceMethod(cls, check, (IMP)noDictation, method_getTypeEncoding(m));
    trace("configured dictation");
}

static id value(id obj, const char *name) {
    SEL sel = sel_registerName(name);
    return [obj respondsToSelector:sel] ? ((id (*)(id, SEL))objc_msgSend)(obj, sel) : nil;
}

static BOOL active(id field) {
    SEL sel = sel_registerName("isFirstResponder");
    id window = value(field, "window");
    return window && [field respondsToSelector:sel] && ((BOOL (*)(id, SEL))objc_msgSend)(field, sel) &&
        value(value(objc_getClass("UIApplication"), "sharedApplication"), "keyWindow") == window;
}

static void disconnect(void) {
    if (client < 0) return;
    close(client);
    client = -1;
    pending = nil;
}

static void stop(void) {
    editor = nil;
    disconnect();
    if (listener < 0) return;
    [timer invalidate];
    timer = nil;
    close(listener);
    listener = -1;
    struct stat current;
    if (!lstat(path, &current) && current.st_dev == bound.st_dev && current.st_ino == bound.st_ino)
        unlink(path);
    trace("stop");
}

// Each line is '-', 'r' (return/submit), or '+' followed by base64 UTF-8.
static void applyLine(NSData *line) {
    id field = editor;
    if (!active(field)) { stop(); return; }
    const uint8_t *bytes = line.bytes;
    if (line.length == 1 && bytes[0] == '-') {
        SEL back = sel_registerName("deleteBackward");
        if ([field respondsToSelector:back]) {
            trace("delete");
            ((void (*)(id, SEL))objc_msgSend)(field, back);
            trace("deleted");
        }
    } else if (line.length == 1 && bytes[0] == 'r') {
        trace("return");
        Class tfCls = objc_getClass("UITextField");
        if (tfCls && [field isKindOfClass:tfCls]) {
            id del = value(field, "delegate");
            SEL shouldRet = sel_registerName("textFieldShouldReturn:");
            BOOL cont = YES;
            if (del && [del respondsToSelector:shouldRet]) {
                cont = ((BOOL (*)(id, SEL, id))objc_msgSend)(del, shouldRet, field);
            }
            SEL sendAct = sel_registerName("sendActionsForControlEvents:");
            if (cont && [field respondsToSelector:sendAct]) {
                ((void (*)(id, SEL, unsigned long))objc_msgSend)(field, sendAct, 1UL << 19 /* UIControlEventEditingDidEndOnExit */);
            }
        } else {
            ((void (*)(id, SEL, id))objc_msgSend)(field, sel_registerName("insertText:"), @"\n");
        }
        trace("returned");
    } else if (line.length > 1 && bytes[0] == '+') {
        NSData *encoded = [line subdataWithRange:NSMakeRange(1, line.length - 1)];
        NSData *data = [[NSData alloc] initWithBase64EncodedData:encoded options:0];
        NSString *text = data ? [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] : nil;
        if (text.length) {
            trace("insert");
            ((void (*)(id, SEL, id))objc_msgSend)(field, sel_registerName("insertText:"), text);
            trace("inserted");
        }
    }
}

static void receive(int fd) {
    uint8_t buf[4096];
    ssize_t n = read(fd, buf, sizeof(buf));
    if (n < 0 && (errno == EINTR || errno == EAGAIN)) return;
    if (n <= 0) { disconnect(); return; }
    [pending appendBytes:buf length:(NSUInteger)n];
    while (client == fd && pending.length) {
        const uint8_t *start = pending.bytes;
        const uint8_t *end = memchr(start, '\n', pending.length);
        if (!end) break;
        NSUInteger size = end - start;
        if (size > 65536) { disconnect(); return; }
        NSData *line = [pending subdataWithRange:NSMakeRange(0, size)];
        [pending replaceBytesInRange:NSMakeRange(0, size + 1) withBytes:NULL length:0];
        applyLine(line);
    }
    if (pending.length > 65536) disconnect();
}

static BOOL configure(int fd) {
    return fcntl(fd, F_SETFL, O_NONBLOCK) != -1 && fcntl(fd, F_SETFD, FD_CLOEXEC) != -1;
}

// The simulator's workqueue does not reliably wake DISPATCH_SOURCE_TYPE_READ
// for local sockets. Check readiness only during an active edit on the UI loop.
static void service(void) {
    static BOOL reported;
    if (!reported) { trace("servicing"); reported = YES; }
    if (!active(editor)) { stop(); return; }
    if (client < 0) {
        struct sockaddr_un peer;
        socklen_t size = sizeof(peer);
        int fd = accept(listener, (struct sockaddr *)&peer, &size);
        if (fd < 0) return;
        // A filesystem socket can survive a crash. The host opens its IME
        // only after an active UIKit responder has acknowledged this client.
        int one = 1;
        if (!configure(fd) || setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)) ||
                write(fd, "R", 1) != 1) { close(fd); return; }
        client = fd;
        pending = [NSMutableData data];
        trace("connected");
    }
    receive(client);
}

// UIKit still performs the editing. A zero-height input view lets the host
// supply the keyboard without loading the simulator's keyboard image set.
static void prepareInputView(id field) {
    configureHostDictation();
    SEL set = sel_registerName("setInputView:");
    if (![field respondsToSelector:set] || value(field, "inputView")) return;
    id view = [objc_getClass("UIView") new];
    if (!view) return;
    ((void (*)(id, SEL, id))objc_msgSend)(field, set, view);
    trace("external keyboard");
}

static void enableExternalKeyboard(Class cls) {
    SEL focus = sel_registerName("becomeFirstResponder");
    Method m = class_getInstanceMethod(cls, focus);
    if (!m || method_getNumberOfArguments(m) != 2) return;
    BOOL (*original)(id, SEL) = (void *)method_getImplementation(m);
    IMP change = imp_implementationWithBlock(^BOOL(id field) {
        prepareInputView(field);
        return original(field, focus);
    });
    class_replaceMethod(cls, focus, change, method_getTypeEncoding(m));
}

static void start(id field) {
    if (![field respondsToSelector:sel_registerName("insertText:")] || !active(field)) return;
    if (field == editor && listener >= 0) return;
    stop();
    int server = socket(AF_UNIX, SOCK_STREAM, 0);
    if (server < 0) return;
    if (!configure(server)) { close(server); return; }
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    strlcpy(addr.sun_path, path, sizeof(addr.sun_path));
    struct stat previous;
    if (!lstat(path, &previous) && S_ISSOCK(previous.st_mode)) unlink(path);
    if (bind(server, (struct sockaddr *)&addr, sizeof(addr)) || lstat(path, &bound)) { close(server); return; }
    listener = server;
    if (chmod(path, 0600) || listen(server, 2)) { stop(); return; }
    editor = field;
    trace("listening");
    timer = [NSTimer timerWithTimeInterval:0.033 repeats:YES block:^(NSTimer *t) {
        if (timer == t) service();
    }];
    [[NSRunLoop mainRunLoop] addTimer:timer forMode:NSRunLoopCommonModes];
}

__attribute__((constructor)) static void install(void) {
    const char *dir = getenv("SIMULATOR_SHARED_RESOURCES_DIRECTORY");
    const char *prog = getprogname();
    if (!dir || !prog) return;
    int n = snprintf(path, sizeof(path), "%s/textinput.sock", dir);
    if (n < 0 || (size_t)n >= sizeof(path)) return;
    externalKeyboard = getenv("IOS27_EXTERNAL_KEYBOARD") != NULL;
    if (getenv("IOS27_TEXT_TRACE")) {
        char log[256];
        snprintf(log, sizeof(log), "%s/var/log/ios27-edit-%d.log", dir, getpid());
        diagnostics = fopen(log, "a");
        trace("loaded");
    }
    dispatch_async(dispatch_get_main_queue(), ^{
        if (!objc_getClass("UITextField") && !objc_getClass("UITextView")) return;
        if (externalKeyboard) {
            configureHostDictation();
            enableExternalKeyboard(objc_getClass("UITextField"));
            enableExternalKeyboard(objc_getClass("UITextView"));
        }
        NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
        if (diagnostics) {
            for (NSString *event in @[@"UIKeyboardWillShowNotification", @"UIKeyboardDidShowNotification", @"UITextFieldTextDidChangeNotification"]) {
                [center addObserverForName:event object:nil queue:nil usingBlock:^(NSNotification *note) {
                    trace(note.name.UTF8String);
                }];
            }
        }
        for (NSString *event in @[@"UITextFieldTextDidBeginEditingNotification", @"UITextViewTextDidBeginEditingNotification"]) {
            [center addObserverForName:event object:nil queue:nil usingBlock:^(NSNotification *note) {
                trace("begin");
                dispatch_async(dispatch_get_main_queue(), ^{ start(note.object); });
            }];
        }
        for (NSString *event in @[@"UITextFieldTextDidEndEditingNotification", @"UITextViewTextDidEndEditingNotification",
                                   @"UIApplicationWillResignActiveNotification"]) {
            [center addObserverForName:event object:nil queue:nil usingBlock:^(NSNotification *note) {
                if (editor == note.object || [event isEqualToString:@"UIApplicationWillResignActiveNotification"]) stop();
            }];
        }
    });
}
