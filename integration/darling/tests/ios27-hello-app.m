/* Original SDK-free ARM64 iOS 27 Simulator UIKit + Metal demo app.
 *
 * Exercises the complete third-party app pipeline on Galaxy S25+:
 *   ios27-ctl.py install -> IXAppInstallCoordinator -> installcoordinationd ->
 *   installd -> containermanagerd -> lsd -> SpringBoard -> runningboardd ->
 *   UIApplicationMain -> UIKit + CoreAnimation + Metal (Adreno 830 Vulkan).
 */
#import <CoreFoundation/CoreFoundation.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

extern int UIApplicationMain(int argc, char *argv[], id principalClassName, id delegateClassName);
extern id MTLCreateSystemDefaultDevice(void);

static id msg0(id o, const char *s) { return ((id (*)(id, SEL))objc_msgSend)(o, sel_registerName(s)); }
static void vmsg1(id o, const char *s, id a) { ((void (*)(id, SEL, id))objc_msgSend)(o, sel_registerName(s), a); }
static void vmsg1_i(id o, const char *s, long a) { ((void (*)(id, SEL, long))objc_msgSend)(o, sel_registerName(s), a); }
static void vmsg1_f(id o, const char *s, CGFloat a) { ((void (*)(id, SEL, CGFloat))objc_msgSend)(o, sel_registerName(s), a); }
static void vmsg1_b(id o, const char *s, bool a) { ((void (*)(id, SEL, bool))objc_msgSend)(o, sel_registerName(s), a); }

static id nsstr(const char *utf8) {
    return ((id (*)(Class, SEL, const char *))objc_msgSend)(
        objc_getClass("NSString"), sel_registerName("stringWithUTF8String:"), utf8 ? utf8 : "");
}

static const char *cstr(id s) {
    if (!s) return "(nil)";
    const char *p = ((const char *(*)(id, SEL))objc_msgSend)(s, sel_registerName("UTF8String"));
    return p ? p : "(nil)";
}

static id make_color(CGFloat r, CGFloat g, CGFloat b, CGFloat a) {
    return ((id (*)(Class, SEL, CGFloat, CGFloat, CGFloat, CGFloat))objc_msgSend)(
        objc_getClass("UIColor"), sel_registerName("colorWithRed:green:blue:alpha:"), r, g, b, a);
}

static id make_font(CGFloat size, CGFloat weight) {
    return ((id (*)(Class, SEL, CGFloat, CGFloat))objc_msgSend)(
        objc_getClass("UIFont"), sel_registerName("systemFontOfSize:weight:"), size, weight);
}

static id make_label(CGRect frame, const char *text, CGFloat font_size, CGFloat weight, id color, long lines) {
    id lbl = ((id (*)(id, SEL, CGRect))objc_msgSend)(
        msg0((id)objc_getClass("UILabel"), "alloc"), sel_registerName("initWithFrame:"), frame);
    vmsg1(lbl, "setText:", nsstr(text));
    vmsg1(lbl, "setFont:", make_font(font_size, weight));
    vmsg1(lbl, "setTextColor:", color);
    vmsg1_i(lbl, "setNumberOfLines:", lines);
    vmsg1_i(lbl, "setTextAlignment:", 1 /* NSTextAlignmentCenter */);
    return lbl;
}

static id g_window = nil;
static id g_counter_btn = nil;
static int g_taps = 0;

static void on_button_tap(id self, SEL _cmd, id sender) {
    (void)self; (void)_cmd; (void)sender;
    g_taps++;
    char buf[64];
    snprintf(buf, sizeof(buf), "Native UIKit Taps: %d", g_taps);
    ((void (*)(id, SEL, id, unsigned long))objc_msgSend)(
        g_counter_btn, sel_registerName("setTitle:forState:"), nsstr(buf), 0UL);
}

static bool app_did_finish_launching(id self, SEL _cmd, id app, id opts) {
    (void)_cmd; (void)app; (void)opts;
    id screen = msg0((id)objc_getClass("UIScreen"), "mainScreen");
    CGRect bounds = ((CGRect (*)(id, SEL))objc_msgSend)(screen, sel_registerName("bounds"));
    CGFloat w = bounds.size.width > 0 ? bounds.size.width : 402.0;
    CGFloat h = bounds.size.height > 0 ? bounds.size.height : 874.0;

    g_window = ((id (*)(id, SEL, CGRect))objc_msgSend)(
        msg0((id)objc_getClass("UIWindow"), "alloc"), sel_registerName("initWithFrame:"), bounds);

    id vc = msg0(msg0((id)objc_getClass("UIViewController"), "alloc"), "init");
    id root = msg0(vc, "view");
    vmsg1(root, "setBackgroundColor:", make_color(0.06, 0.09, 0.16, 1.0));

    /* Card container */
    CGRect card_frame = { { 24.0, 110.0 }, { w - 48.0, 460.0 } };
    id card = ((id (*)(id, SEL, CGRect))objc_msgSend)(
        msg0((id)objc_getClass("UIView"), "alloc"), sel_registerName("initWithFrame:"), card_frame);
    vmsg1(card, "setBackgroundColor:", make_color(0.11, 0.15, 0.25, 1.0));
    id card_layer = msg0(card, "layer");
    vmsg1_f(card_layer, "setCornerRadius:", 28.0);
    vmsg1_b(card_layer, "setMasksToBounds:", true);
    vmsg1(root, "addSubview:", card);

    CGFloat cw = card_frame.size.width;
    vmsg1(card, "addSubview:", make_label(
        (CGRect){ { 16.0, 28.0 }, { cw - 32.0, 26.0 } },
        "THIRD-PARTY ARM64 iOS APP", 13.0, 0.4, make_color(0.44, 0.80, 0.76, 1.0), 1));

    vmsg1(card, "addSubview:", make_label(
        (CGRect){ { 16.0, 62.0 }, { cw - 32.0, 74.0 } },
        "iOS 27 Native\non Galaxy S25+", 30.0, 0.56, make_color(1.0, 1.0, 1.0, 1.0), 2));

    id dev = msg0((id)objc_getClass("UIDevice"), "currentDevice");
    id sys_name = msg0(dev, "systemName");
    id sys_ver = msg0(dev, "systemVersion");
    id model = msg0(dev, "model");
    id mtl = MTLCreateSystemDefaultDevice();
    id mtl_name = mtl ? msg0(mtl, "name") : nil;
    id pinfo = msg0((id)objc_getClass("NSProcessInfo"), "processInfo");
    unsigned long cpus = ((unsigned long (*)(id, SEL))objc_msgSend)(pinfo, sel_registerName("processorCount"));

    char info[512];
    snprintf(info, sizeof(info),
             "OS: %s %s (%s)\n"
             "GPU: %s\n"
             "Screen: %.0f x %.0f pt  |  CPUs: %lu\n"
             "Bundle: org.ios27.hello (Sideloaded)",
             cstr(sys_name), cstr(sys_ver), cstr(model),
             mtl_name ? cstr(mtl_name) : "(no Metal)",
             w, h, cpus);

    vmsg1(card, "addSubview:", make_label(
        (CGRect){ { 18.0, 154.0 }, { cw - 36.0, 145.0 } },
        info, 15.0, 0.0, make_color(0.80, 0.87, 0.95, 1.0), 0));

    /* Interactive rounded button */
    g_counter_btn = ((id (*)(Class, SEL, long))objc_msgSend)(
        objc_getClass("UIButton"), sel_registerName("buttonWithType:"), 0L);
    ((void (*)(id, SEL, CGRect))objc_msgSend)(
        g_counter_btn, sel_registerName("setFrame:"), (CGRect){ { 32.0, 340.0 }, { cw - 64.0, 56.0 } });
    vmsg1(g_counter_btn, "setBackgroundColor:", make_color(0.04, 0.52, 1.0, 1.0));
    ((void (*)(id, SEL, id, unsigned long))objc_msgSend)(
        g_counter_btn, sel_registerName("setTitle:forState:"), nsstr("Tap Me — Native UIKit"), 0UL);
    vmsg1_f(msg0(g_counter_btn, "layer"), "setCornerRadius:", 18.0);
    ((void (*)(id, SEL, id, SEL, unsigned long))objc_msgSend)(
        g_counter_btn, sel_registerName("addTarget:action:forControlEvents:"),
        self, sel_registerName("onButtonTap:"), 1UL << 6 /* UIControlEventTouchUpInside */);
    vmsg1(card, "addSubview:", g_counter_btn);

    vmsg1(root, "addSubview:", make_label(
        (CGRect){ { 24.0, h - 110.0 }, { w - 48.0, 50.0 } },
        "Installed via IXAppInstallCoordinator -> installd\nRendered on Adreno 830 Vulkan via Metal",
        13.0, 0.0, make_color(0.58, 0.65, 0.74, 1.0), 2));

    vmsg1(g_window, "setRootViewController:", vc);
    msg0(g_window, "makeKeyAndVisible");
    return true;
}

int main(int argc, char *argv[]) {
    Class responder = objc_getClass("UIResponder");
    Class delegate_cls = objc_allocateClassPair(responder, "IOS27HelloAppDelegate", 0);
    class_addMethod(delegate_cls,
                    sel_registerName("application:didFinishLaunchingWithOptions:"),
                    (IMP)app_did_finish_launching, "B@:@@");
    class_addMethod(delegate_cls,
                    sel_registerName("onButtonTap:"),
                    (IMP)on_button_tap, "v@:@");
    objc_registerClassPair(delegate_cls);
    return UIApplicationMain(argc, argv, nil, nsstr("IOS27HelloAppDelegate"));
}
