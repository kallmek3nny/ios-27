/* Original SDK-free ARM64 iOS 27 Simulator UIKit (UIScene + AutoLayout) + Metal demo app.
 *
 * Exercises the complete third-party app lifecycle on Galaxy S25+:
 *   ios27-ctl.py install -> IXAppInstallCoordinator -> installcoordinationd ->
 *   installd -> containermanagerd -> lsd -> SpringBoard -> runningboardd ->
 *   UIApplicationMain -> UISceneDelegate -> UIWindow(windowScene:) ->
 *   UIKit AutoLayout + CoreAnimation + Metal (Adreno 830 Vulkan) + live touch & rotation.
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
static id msg1(id o, const char *s, id a) { return ((id (*)(id, SEL, id))objc_msgSend)(o, sel_registerName(s), a); }
static id msg2(id o, const char *s, id a, id b) { return ((id (*)(id, SEL, id, id))objc_msgSend)(o, sel_registerName(s), a, b); }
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

static id make_label(const char *text, CGFloat font_size, CGFloat weight, id color, long lines) {
    id lbl = msg0(msg0((id)objc_getClass("UILabel"), "alloc"), "init");
    vmsg1_b(lbl, "setTranslatesAutoresizingMaskIntoConstraints:", false);
    vmsg1(lbl, "setText:", nsstr(text));
    vmsg1(lbl, "setFont:", make_font(font_size, weight));
    vmsg1(lbl, "setTextColor:", color);
    vmsg1_i(lbl, "setNumberOfLines:", lines);
    vmsg1_i(lbl, "setTextAlignment:", 1 /* NSTextAlignmentCenter */);
    return lbl;
}

static void pin_eq(id a, id b, CGFloat c) {
    id con = ((id (*)(id, SEL, id, CGFloat))objc_msgSend)(
        a, sel_registerName("constraintEqualToAnchor:constant:"), b, c);
    vmsg1_b(con, "setActive:", true);
}

static void pin_ge(id a, id b, CGFloat c) {
    id con = ((id (*)(id, SEL, id, CGFloat))objc_msgSend)(
        a, sel_registerName("constraintGreaterThanOrEqualToAnchor:constant:"), b, c);
    vmsg1_b(con, "setActive:", true);
}

static void pin_le(id a, id b, CGFloat c) {
    id con = ((id (*)(id, SEL, id, CGFloat))objc_msgSend)(
        a, sel_registerName("constraintLessThanOrEqualToAnchor:constant:"), b, c);
    vmsg1_b(con, "setActive:", true);
}

static void pin_const_eq(id a, CGFloat c) {
    id con = ((id (*)(id, SEL, CGFloat))objc_msgSend)(
        a, sel_registerName("constraintEqualToConstant:"), c);
    vmsg1_b(con, "setActive:", true);
}

static void pin_const_le(id a, CGFloat c) {
    id con = ((id (*)(id, SEL, CGFloat))objc_msgSend)(
        a, sel_registerName("constraintLessThanOrEqualToConstant:"), c);
    vmsg1_b(con, "setActive:", true);
}

static id g_window = nil;
static id g_counter_btn = nil;
static id g_info_lbl = nil;
static int g_taps = 0;

static void update_info_text(void) {
    if (!g_info_lbl) return;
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
             "CPUs: %lu  |  Bundle: org.ios27.hello",
             cstr(sys_name), cstr(sys_ver), cstr(model),
             mtl_name ? cstr(mtl_name) : "(no Metal)",
             cpus);
    vmsg1(g_info_lbl, "setText:", nsstr(info));
}

static void on_button_tap(id self, SEL _cmd, id sender) {
    (void)self; (void)_cmd; (void)sender;
    g_taps++;
    char buf[64];
    snprintf(buf, sizeof(buf), "Native UIKit Taps: %d", g_taps);
    ((void (*)(id, SEL, id, unsigned long))objc_msgSend)(
        g_counter_btn, sel_registerName("setTitle:forState:"), nsstr(buf), 0UL);
}

static void vc_view_did_load(id self, SEL _cmd) {
    (void)_cmd;
    fprintf(stderr, "iOS27Hello: vc_view_did_load (AutoLayout)\n");
    struct objc_super sup = { self, class_getSuperclass(object_getClass(self)) };
    ((void (*)(struct objc_super *, SEL))objc_msgSendSuper)(&sup, sel_registerName("viewDidLoad"));

    id root = msg0(self, "view");
    vmsg1(root, "setBackgroundColor:", make_color(0.05, 0.08, 0.15, 1.0));
    id safe = msg0(root, "safeAreaLayoutGuide");

    id card = msg0(msg0((id)objc_getClass("UIView"), "alloc"), "init");
    vmsg1_b(card, "setTranslatesAutoresizingMaskIntoConstraints:", false);
    vmsg1(card, "setBackgroundColor:", make_color(0.10, 0.15, 0.26, 1.0));
    id card_layer = msg0(card, "layer");
    vmsg1_f(card_layer, "setCornerRadius:", 28.0);
    vmsg1_b(card_layer, "setMasksToBounds:", true);
    vmsg1(root, "addSubview:", card);

    id stack = msg0(msg0((id)objc_getClass("UIStackView"), "alloc"), "init");
    vmsg1_b(stack, "setTranslatesAutoresizingMaskIntoConstraints:", false);
    vmsg1_i(stack, "setAxis:", 1 /* UILayoutConstraintAxisVertical */);
    vmsg1_i(stack, "setAlignment:", 0 /* UIStackViewAlignmentFill */);
    vmsg1_f(stack, "setSpacing:", 16.0);
    vmsg1(card, "addSubview:", stack);

    id badge = make_label("THIRD-PARTY ARM64 iOS 27 APP", 13.0, 0.4, make_color(0.44, 0.86, 0.78, 1.0), 1);
    id title = make_label("iOS 27 Native\non Galaxy S25+", 28.0, 0.56, make_color(1.0, 1.0, 1.0, 1.0), 2);
    g_info_lbl = make_label("", 15.0, 0.0, make_color(0.82, 0.89, 0.96, 1.0), 0);
    update_info_text();

    g_counter_btn = ((id (*)(Class, SEL, long))objc_msgSend)(
        objc_getClass("UIButton"), sel_registerName("buttonWithType:"), 0L);
    vmsg1_b(g_counter_btn, "setTranslatesAutoresizingMaskIntoConstraints:", false);
    vmsg1(g_counter_btn, "setBackgroundColor:", make_color(0.04, 0.52, 1.0, 1.0));
    ((void (*)(id, SEL, id, unsigned long))objc_msgSend)(
        g_counter_btn, sel_registerName("setTitle:forState:"), nsstr("Tap Me — Native UIKit"), 0UL);
    vmsg1_f(msg0(g_counter_btn, "layer"), "setCornerRadius:", 18.0);
    ((void (*)(id, SEL, id, SEL, unsigned long))objc_msgSend)(
        g_counter_btn, sel_registerName("addTarget:action:forControlEvents:"),
        self, sel_registerName("onButtonTap:"), 1UL << 6 /* UIControlEventTouchUpInside */);
    pin_const_eq(msg0(g_counter_btn, "heightAnchor"), 54.0);

    vmsg1(stack, "addArrangedSubview:", badge);
    vmsg1(stack, "addArrangedSubview:", title);
    vmsg1(stack, "addArrangedSubview:", g_info_lbl);
    vmsg1(stack, "addArrangedSubview:", g_counter_btn);

    id footer = make_label(
        "Installed via IXAppInstallCoordinator -> installd\nRendered on Adreno 830 Vulkan via Metal",
        12.0, 0.0, make_color(0.58, 0.65, 0.74, 1.0), 2);
    vmsg1(root, "addSubview:", footer);

    /* Center card in safeArea, capped width so both portrait and landscape look balanced */
    pin_eq(msg0(card, "centerXAnchor"), msg0(safe, "centerXAnchor"), 0.0);
    pin_eq(msg0(card, "centerYAnchor"), msg0(safe, "centerYAnchor"), -16.0);
    pin_ge(msg0(card, "leadingAnchor"), msg0(safe, "leadingAnchor"), 24.0);
    pin_le(msg0(card, "trailingAnchor"), msg0(safe, "trailingAnchor"), -24.0);
    pin_const_le(msg0(card, "widthAnchor"), 520.0);
    /* Give card a default full-width preference up to 520pt via high-priority width constraint */
    id pref_w = ((id (*)(id, SEL, id, CGFloat))objc_msgSend)(
        msg0(card, "widthAnchor"), sel_registerName("constraintEqualToAnchor:constant:"),
        msg0(safe, "widthAnchor"), -48.0);
    ((void (*)(id, SEL, float))objc_msgSend)(pref_w, sel_registerName("setPriority:"), 750.0f);
    vmsg1_b(pref_w, "setActive:", true);

    /* Pin stack inside card with 24pt padding */
    pin_eq(msg0(stack, "topAnchor"), msg0(card, "topAnchor"), 24.0);
    pin_eq(msg0(stack, "bottomAnchor"), msg0(card, "bottomAnchor"), -24.0);
    pin_eq(msg0(stack, "leadingAnchor"), msg0(card, "leadingAnchor"), 24.0);
    pin_eq(msg0(stack, "trailingAnchor"), msg0(card, "trailingAnchor"), -24.0);

    /* Pin footer to bottom of safeArea */
    pin_eq(msg0(footer, "centerXAnchor"), msg0(safe, "centerXAnchor"), 0.0);
    pin_ge(msg0(footer, "leadingAnchor"), msg0(safe, "leadingAnchor"), 20.0);
    pin_le(msg0(footer, "trailingAnchor"), msg0(safe, "trailingAnchor"), -20.0);
    pin_eq(msg0(footer, "bottomAnchor"), msg0(safe, "bottomAnchor"), -8.0);
}

static id scene_get_window(id self, SEL _cmd) {
    (void)self; (void)_cmd;
    return g_window;
}

static void scene_set_window(id self, SEL _cmd, id w) {
    (void)self; (void)_cmd;
    g_window = w;
}

static void scene_will_connect(id self, SEL _cmd, id scene, id session, id options) {
    (void)self; (void)_cmd; (void)session; (void)options;
    fprintf(stderr, "iOS27Hello: scene_will_connect scene=%p\n", (void *)scene);
    if (!scene) return;
    g_window = msg1(msg0((id)objc_getClass("UIWindow"), "alloc"), "initWithWindowScene:", scene);
    id vc = msg0(msg0((id)objc_getClass("IOS27HelloViewController"), "alloc"), "init");
    vmsg1(g_window, "setRootViewController:", vc);
    msg0(g_window, "makeKeyAndVisible");
}

static id app_scene_config(id self, SEL _cmd, id app, id session, id options) {
    (void)self; (void)_cmd; (void)app; (void)options;
    id role = msg0(session, "role");
    return msg2((id)objc_getClass("UISceneConfiguration"),
                "configurationWithName:sessionRole:", nsstr("Default"), role);
}

static bool app_did_finish(id self, SEL _cmd, id app, id options) {
    (void)self; (void)_cmd; (void)app; (void)options;
    return true;
}

int main(int argc, char *argv[]) {
    setvbuf(stderr, NULL, _IONBF, 0);
    Class vc_cls = objc_allocateClassPair(objc_getClass("UIViewController"), "IOS27HelloViewController", 0);
    class_addMethod(vc_cls, sel_registerName("viewDidLoad"), (IMP)vc_view_did_load, "v@:");
    class_addMethod(vc_cls, sel_registerName("onButtonTap:"), (IMP)on_button_tap, "v@:@");
    objc_registerClassPair(vc_cls);

    Class responder = objc_getClass("UIResponder");
    Class scene_cls = objc_allocateClassPair(responder, "IOS27HelloSceneDelegate", 0);
    Protocol *p_scene = objc_getProtocol("UISceneDelegate");
    if (p_scene) class_addProtocol(scene_cls, p_scene);
    Protocol *p_wscene = objc_getProtocol("UIWindowSceneDelegate");
    if (p_wscene) class_addProtocol(scene_cls, p_wscene);
    class_addMethod(scene_cls, sel_registerName("window"), (IMP)scene_get_window, "@@:");
    class_addMethod(scene_cls, sel_registerName("setWindow:"), (IMP)scene_set_window, "v@:@");
    class_addMethod(scene_cls, sel_registerName("scene:willConnectToSession:options:"),
                    (IMP)scene_will_connect, "v@:@@@");
    objc_registerClassPair(scene_cls);

    Class app_cls = objc_allocateClassPair(responder, "IOS27HelloAppDelegate", 0);
    Protocol *p_app = objc_getProtocol("UIApplicationDelegate");
    if (p_app) class_addProtocol(app_cls, p_app);
    class_addMethod(app_cls, sel_registerName("application:didFinishLaunchingWithOptions:"),
                    (IMP)app_did_finish, "B@:@@");
    class_addMethod(app_cls, sel_registerName("application:configurationForConnectingSceneSession:options:"),
                    (IMP)app_scene_config, "@@:@@@");
    objc_registerClassPair(app_cls);

    return UIApplicationMain(argc, argv, nil, nsstr("IOS27HelloAppDelegate"));
}
