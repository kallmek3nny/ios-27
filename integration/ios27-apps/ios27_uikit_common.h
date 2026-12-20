/* Shared SDK-free ARM64 iOS 27 Simulator UIKit + AutoLayout helpers.
 *
 * Uses pure Objective-C runtime messaging so apps compile cleanly with Darling's
 * cross-compiler + ld.lld against Apple's iOS 27.0 (24A434) dyld shared cache.
 */
#ifndef IOS27_UIKIT_COMMON_H
#define IOS27_UIKIT_COMMON_H

#import <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <math.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int UIApplicationMain(int argc, char *argv[], id principalClassName, id delegateClassName);
extern id MTLCreateSystemDefaultDevice(void);

static inline id msg0(id o, const char *s) {
    return ((id (*)(id, SEL))objc_msgSend)(o, sel_registerName(s));
}
static inline id msg1(id o, const char *s, id a) {
    return ((id (*)(id, SEL, id))objc_msgSend)(o, sel_registerName(s), a);
}
static inline id msg2(id o, const char *s, id a, id b) {
    return ((id (*)(id, SEL, id, id))objc_msgSend)(o, sel_registerName(s), a, b);
}
static inline id msg3(id o, const char *s, id a, id b, id c) {
    return ((id (*)(id, SEL, id, id, id))objc_msgSend)(o, sel_registerName(s), a, b, c);
}
static inline void vmsg0(id o, const char *s) {
    ((void (*)(id, SEL))objc_msgSend)(o, sel_registerName(s));
}
static inline void vmsg1(id o, const char *s, id a) {
    ((void (*)(id, SEL, id))objc_msgSend)(o, sel_registerName(s), a);
}
static inline void vmsg2(id o, const char *s, id a, id b) {
    ((void (*)(id, SEL, id, id))objc_msgSend)(o, sel_registerName(s), a, b);
}
static inline void vmsg1_i(id o, const char *s, long a) {
    ((void (*)(id, SEL, long))objc_msgSend)(o, sel_registerName(s), a);
}
static inline void vmsg1_u(id o, const char *s, unsigned long a) {
    ((void (*)(id, SEL, unsigned long))objc_msgSend)(o, sel_registerName(s), a);
}
static inline void vmsg1_f(id o, const char *s, CGFloat a) {
    ((void (*)(id, SEL, CGFloat))objc_msgSend)(o, sel_registerName(s), a);
}
static inline void vmsg1_b(id o, const char *s, bool a) {
    ((void (*)(id, SEL, bool))objc_msgSend)(o, sel_registerName(s), a);
}
static inline long lmsg0(id o, const char *s) {
    return ((long (*)(id, SEL))objc_msgSend)(o, sel_registerName(s));
}
static inline unsigned long umsg0(id o, const char *s) {
    return ((unsigned long (*)(id, SEL))objc_msgSend)(o, sel_registerName(s));
}
static inline bool bmsg1(id o, const char *s, id a) {
    return ((bool (*)(id, SEL, id))objc_msgSend)(o, sel_registerName(s), a);
}
static inline id msg1_u(id o, const char *s, unsigned long a) {
    return ((id (*)(id, SEL, unsigned long))objc_msgSend)(o, sel_registerName(s), a);
}
static inline id msg1_i(id o, const char *s, long a) {
    return ((id (*)(id, SEL, long))objc_msgSend)(o, sel_registerName(s), a);
}

static inline id nsstr(const char *utf8) {
    return ((id (*)(Class, SEL, const char *))objc_msgSend)(
        objc_getClass("NSString"), sel_registerName("stringWithUTF8String:"), utf8 ? utf8 : "");
}

static inline const char *cstr(id s) {
    if (!s) return "";
    const char *p = ((const char *(*)(id, SEL))objc_msgSend)(s, sel_registerName("UTF8String"));
    return p ? p : "";
}

static inline id make_color(CGFloat r, CGFloat g, CGFloat b, CGFloat a) {
    return ((id (*)(Class, SEL, CGFloat, CGFloat, CGFloat, CGFloat))objc_msgSend)(
        objc_getClass("UIColor"), sel_registerName("colorWithRed:green:blue:alpha:"), r, g, b, a);
}

static inline id make_font(CGFloat size, CGFloat weight) {
    return ((id (*)(Class, SEL, CGFloat, CGFloat))objc_msgSend)(
        objc_getClass("UIFont"), sel_registerName("systemFontOfSize:weight:"), size, weight);
}

static inline id make_mono_font(CGFloat size, CGFloat weight) {
    SEL sel = sel_registerName("monospacedSystemFontOfSize:weight:");
    Class cls = objc_getClass("UIFont");
    if (((bool (*)(id, SEL, SEL))objc_msgSend)((id)cls, sel_registerName("respondsToSelector:"), sel)) {
        return ((id (*)(Class, SEL, CGFloat, CGFloat))objc_msgSend)(cls, sel, size, weight);
    }
    return make_font(size, weight);
}

static inline id make_mono_digits_font(CGFloat size, CGFloat weight) {
    SEL sel = sel_registerName("monospacedDigitSystemFontOfSize:weight:");
    Class cls = objc_getClass("UIFont");
    if (((bool (*)(id, SEL, SEL))objc_msgSend)((id)cls, sel_registerName("respondsToSelector:"), sel)) {
        return ((id (*)(Class, SEL, CGFloat, CGFloat))objc_msgSend)(cls, sel, size, weight);
    }
    return make_font(size, weight);
}

static inline id make_view(id bg_color, CGFloat radius) {
    id v = msg0(msg0((id)objc_getClass("UIView"), "alloc"), "init");
    vmsg1_b(v, "setTranslatesAutoresizingMaskIntoConstraints:", false);
    if (bg_color) vmsg1(v, "setBackgroundColor:", bg_color);
    if (radius > 0.0) {
        id layer = msg0(v, "layer");
        vmsg1_f(layer, "setCornerRadius:", radius);
        vmsg1_b(layer, "setMasksToBounds:", true);
    }
    return v;
}

static inline id make_label(const char *text, CGFloat font_size, CGFloat weight, id color, long lines, long align) {
    id lbl = msg0(msg0((id)objc_getClass("UILabel"), "alloc"), "init");
    vmsg1_b(lbl, "setTranslatesAutoresizingMaskIntoConstraints:", false);
    vmsg1(lbl, "setText:", nsstr(text));
    vmsg1(lbl, "setFont:", make_font(font_size, weight));
    vmsg1(lbl, "setTextColor:", color);
    vmsg1_i(lbl, "setNumberOfLines:", lines);
    vmsg1_i(lbl, "setTextAlignment:", align);
    return lbl;
}

static inline id make_stack(long axis, CGFloat spacing) {
    id st = msg0(msg0((id)objc_getClass("UIStackView"), "alloc"), "init");
    vmsg1_b(st, "setTranslatesAutoresizingMaskIntoConstraints:", false);
    vmsg1_i(st, "setAxis:", axis);
    vmsg1_f(st, "setSpacing:", spacing);
    return st;
}

static inline id make_button(const char *title, id bg, id fg, CGFloat font_size, CGFloat weight,
                             CGFloat radius, long tag, id target, const char *action_sel) {
    id b = ((id (*)(Class, SEL, long))objc_msgSend)(
        objc_getClass("UIButton"), sel_registerName("buttonWithType:"), 0L);
    vmsg1_b(b, "setTranslatesAutoresizingMaskIntoConstraints:", false);
    if (bg) vmsg1(b, "setBackgroundColor:", bg);
    ((void (*)(id, SEL, id, unsigned long))objc_msgSend)(
        b, sel_registerName("setTitle:forState:"), nsstr(title), 0UL);
    if (fg) {
        ((void (*)(id, SEL, id, unsigned long))objc_msgSend)(
            b, sel_registerName("setTitleColor:forState:"), fg, 0UL);
    }
    id tl = msg0(b, "titleLabel");
    if (tl) vmsg1(tl, "setFont:", make_font(font_size, weight));
    if (radius > 0.0) {
        id layer = msg0(b, "layer");
        vmsg1_f(layer, "setCornerRadius:", radius);
        vmsg1_b(layer, "setMasksToBounds:", true);
    }
    vmsg1_i(b, "setTag:", tag);
    if (target && action_sel) {
        ((void (*)(id, SEL, id, SEL, unsigned long))objc_msgSend)(
            b, sel_registerName("addTarget:action:forControlEvents:"),
            target, sel_registerName(action_sel), 1UL << 6 /* TouchUpInside */);
    }
    return b;
}

static inline void pin_eq(id a, id b, CGFloat c) {
    id con = ((id (*)(id, SEL, id, CGFloat))objc_msgSend)(
        a, sel_registerName("constraintEqualToAnchor:constant:"), b, c);
    vmsg1_b(con, "setActive:", true);
}
static inline void pin_ge(id a, id b, CGFloat c) {
    id con = ((id (*)(id, SEL, id, CGFloat))objc_msgSend)(
        a, sel_registerName("constraintGreaterThanOrEqualToAnchor:constant:"), b, c);
    vmsg1_b(con, "setActive:", true);
}
static inline void pin_le(id a, id b, CGFloat c) {
    id con = ((id (*)(id, SEL, id, CGFloat))objc_msgSend)(
        a, sel_registerName("constraintLessThanOrEqualToAnchor:constant:"), b, c);
    vmsg1_b(con, "setActive:", true);
}
static inline void pin_const_eq(id a, CGFloat c) {
    id con = ((id (*)(id, SEL, CGFloat))objc_msgSend)(
        a, sel_registerName("constraintEqualToConstant:"), c);
    vmsg1_b(con, "setActive:", true);
}
static inline void pin_edges(id child, id parent, CGFloat inset) {
    pin_eq(msg0(child, "topAnchor"), msg0(parent, "topAnchor"), inset);
    pin_eq(msg0(child, "bottomAnchor"), msg0(parent, "bottomAnchor"), -inset);
    pin_eq(msg0(child, "leadingAnchor"), msg0(parent, "leadingAnchor"), inset);
    pin_eq(msg0(child, "trailingAnchor"), msg0(parent, "trailingAnchor"), -inset);
}

static inline void clear_stack(id stack) {
    id arr = msg0(stack, "arrangedSubviews");
    id copy = msg0(arr, "copy");
    unsigned long n = umsg0(copy, "count");
    for (unsigned long i = 0; i < n; i++) {
        id sub = msg1_u(copy, "objectAtIndex:", i);
        vmsg1(stack, "removeArrangedSubview:", sub);
        vmsg0(sub, "removeFromSuperview");
    }
}

static inline id app_documents_path(const char *filename) {
    id home = nsstr(getenv("HOME") ?: "/tmp");
    id docs = msg1(home, "stringByAppendingPathComponent:", nsstr("Documents"));
    id fm = msg0((id)objc_getClass("NSFileManager"), "defaultManager");
    ((bool (*)(id, SEL, id, bool, id, id *))objc_msgSend)(
        fm, sel_registerName("createDirectoryAtPath:withIntermediateDirectories:attributes:error:"),
        docs, true, nil, NULL);
    return filename ? msg1(docs, "stringByAppendingPathComponent:", nsstr(filename)) : docs;
}

/* Shared SceneDelegate + AppDelegate boilerplate macro for clean single-window UIKit apps */
#define IOS27_DEFINE_APP_BOILERPLATE(PREFIX, VC_CLASS_NAME) \
    static id g_window = nil; \
    static id PREFIX##_scene_get_window(id self, SEL _cmd) { (void)self; (void)_cmd; return g_window; } \
    static void PREFIX##_scene_set_window(id self, SEL _cmd, id w) { (void)self; (void)_cmd; g_window = w; } \
    static void PREFIX##_scene_will_connect(id self, SEL _cmd, id scene, id session, id options) { \
        (void)self; (void)_cmd; (void)session; (void)options; \
        if (!scene) return; \
        g_window = msg1(msg0((id)objc_getClass("UIWindow"), "alloc"), "initWithWindowScene:", scene); \
        id vc = msg0(msg0((id)objc_getClass(VC_CLASS_NAME), "alloc"), "init"); \
        vmsg1(g_window, "setRootViewController:", vc); \
        msg0(g_window, "makeKeyAndVisible"); \
    } \
    static id PREFIX##_app_scene_config(id self, SEL _cmd, id app, id session, id options) { \
        (void)self; (void)_cmd; (void)app; (void)options; \
        return msg2((id)objc_getClass("UISceneConfiguration"), \
                    "configurationWithName:sessionRole:", nsstr("Default"), msg0(session, "role")); \
    } \
    static bool PREFIX##_app_did_finish(id self, SEL _cmd, id app, id options) { \
        (void)self; (void)_cmd; (void)app; (void)options; return true; \
    } \
    static int PREFIX##_run_app(int argc, char *argv[], const char *scene_cls_name, const char *app_cls_name) { \
        Class responder = objc_getClass("UIResponder"); \
        Class scene_cls = objc_allocateClassPair(responder, scene_cls_name, 0); \
        Protocol *p1 = objc_getProtocol("UISceneDelegate"); if (p1) class_addProtocol(scene_cls, p1); \
        Protocol *p2 = objc_getProtocol("UIWindowSceneDelegate"); if (p2) class_addProtocol(scene_cls, p2); \
        class_addMethod(scene_cls, sel_registerName("window"), (IMP)PREFIX##_scene_get_window, "@@:"); \
        class_addMethod(scene_cls, sel_registerName("setWindow:"), (IMP)PREFIX##_scene_set_window, "v@:@"); \
        class_addMethod(scene_cls, sel_registerName("scene:willConnectToSession:options:"), \
                        (IMP)PREFIX##_scene_will_connect, "v@:@@@"); \
        objc_registerClassPair(scene_cls); \
        Class app_cls = objc_allocateClassPair(responder, app_cls_name, 0); \
        Protocol *p3 = objc_getProtocol("UIApplicationDelegate"); if (p3) class_addProtocol(app_cls, p3); \
        class_addMethod(app_cls, sel_registerName("application:didFinishLaunchingWithOptions:"), \
                        (IMP)PREFIX##_app_did_finish, "B@:@@"); \
        class_addMethod(app_cls, sel_registerName("application:configurationForConnectingSceneSession:options:"), \
                        (IMP)PREFIX##_app_scene_config, "@@:@@@"); \
        objc_registerClassPair(app_cls); \
        return UIApplicationMain(argc, argv, nil, nsstr(app_cls_name)); \
    }

#endif /* IOS27_UIKIT_COMMON_H */
