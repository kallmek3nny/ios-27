/* Native ARM64 iOS 27 Clock (org.ios27.clock).
 *
 * World Clock + 60fps Stopwatch (with Lap splits) + Countdown Timer in sleek iOS dark OLED UI.
 */
#include "ios27_uikit_common.h"
#include <time.h>

static id g_tab_btns[3] = { nil, nil, nil };
static id g_panels[3] = { nil, nil, nil };
static int g_tab = 0;

/* World Clock */
typedef struct { const char *city; int utc_offset_h; } tz_city_t;
static const tz_city_t kCities[] = {
    { "New York",  -5 },
    { "Cupertino", -8 },
    { "Chicago",   -6 },
    { "London",     0 },
    { "Paris",      1 },
    { "Tokyo",      9 },
};
static id g_city_lbls[6] = { nil };
static id g_local_big = nil;

/* Stopwatch */
static id g_sw_lbl = nil;
static id g_sw_start_btn = nil;
static id g_sw_lap_btn = nil;
static id g_lap_stack = nil;
static bool g_sw_running = false;
static double g_sw_elapsed = 0.0;
static double g_sw_last_tick = 0.0;
static int g_lap_count = 0;

/* Timer */
static id g_tm_lbl = nil;
static id g_tm_start_btn = nil;
static id g_tm_status = nil;
static bool g_tm_running = false;
static double g_tm_rem = 300.0; /* default 5 min */
static double g_tm_last_tick = 0.0;

static double mono_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void update_stopwatch_label(void) {
    int total_cs = (int)(g_sw_elapsed * 100.0);
    int cs = total_cs % 100;
    int s  = (total_cs / 100) % 60;
    int m  = (total_cs / 6000) % 60;
    char buf[32];
    snprintf(buf, sizeof(buf), "%02d:%02d.%02d", m, s, cs);
    if (g_sw_lbl) vmsg1(g_sw_lbl, "setText:", nsstr(buf));
}

static void update_timer_label(void) {
    int rem = (int)ceil(g_tm_rem);
    if (rem < 0) rem = 0;
    int s = rem % 60;
    int m = (rem / 60) % 60;
    int h = rem / 3600;
    char buf[32];
    if (h > 0) snprintf(buf, sizeof(buf), "%02d:%02d:%02d", h, m, s);
    else snprintf(buf, sizeof(buf), "%02d:%02d", m, s);
    if (g_tm_lbl) vmsg1(g_tm_lbl, "setText:", nsstr(buf));
}

static void update_world_clock(void) {
    time_t now = time(NULL);
    struct tm loc;
    localtime_r(&now, &loc);
    char lbuf[32];
    strftime(lbuf, sizeof(lbuf), "%H:%M:%S", &loc);
    if (g_local_big) vmsg1(g_local_big, "setText:", nsstr(lbuf));
    for (int i = 0; i < 6; i++) {
        time_t ct = now + (time_t)(kCities[i].utc_offset_h * 3600);
        struct tm gtm;
        gmtime_r(&ct, &gtm);
        char cbuf[32];
        snprintf(cbuf, sizeof(cbuf), "%02d:%02d:%02d", gtm.tm_hour, gtm.tm_min, gtm.tm_sec);
        if (g_city_lbls[i]) vmsg1(g_city_lbls[i], "setText:", nsstr(cbuf));
    }
}

static void on_tick(id self, SEL _cmd, id timer) {
    (void)self; (void)_cmd; (void)timer;
    double now = mono_sec();
    static double last_wc = 0.0;
    if (now - last_wc >= 0.25) {
        last_wc = now;
        update_world_clock();
    }
    if (g_sw_running) {
        g_sw_elapsed += (now - g_sw_last_tick);
        g_sw_last_tick = now;
        update_stopwatch_label();
    }
    if (g_tm_running) {
        g_tm_rem -= (now - g_tm_last_tick);
        g_tm_last_tick = now;
        if (g_tm_rem <= 0.0) {
            g_tm_rem = 0.0;
            g_tm_running = false;
            if (g_tm_status) vmsg1(g_tm_status, "setText:", nsstr("Timer Complete!"));
            if (g_tm_start_btn) {
                ((void (*)(id, SEL, id, unsigned long))objc_msgSend)(
                    g_tm_start_btn, sel_registerName("setTitle:forState:"), nsstr("Start"), 0UL);
            }
        }
        update_timer_label();
    }
}

static void switch_tab(int idx) {
    g_tab = idx;
    for (int i = 0; i < 3; i++) {
        if (g_panels[i]) vmsg1_b(g_panels[i], "setHidden:", i != idx);
        if (g_tab_btns[i]) {
            vmsg1(g_tab_btns[i], "setBackgroundColor:",
                  i == idx ? make_color(1.0, 0.58, 0.04, 1.0) : make_color(0.14, 0.15, 0.18, 1.0));
        }
    }
}

static void on_tab(id self, SEL _cmd, id sender) {
    (void)self; (void)_cmd;
    long t = lmsg0(sender, "tag");
    if (t >= 0 && t < 3) switch_tab((int)t);
}

static void on_sw_btn(id self, SEL _cmd, id sender) {
    (void)self; (void)_cmd;
    long tag = lmsg0(sender, "tag");
    if (tag == 1) { /* Start/Stop */
        g_sw_running = !g_sw_running;
        g_sw_last_tick = mono_sec();
        ((void (*)(id, SEL, id, unsigned long))objc_msgSend)(
            g_sw_start_btn, sel_registerName("setTitle:forState:"),
            nsstr(g_sw_running ? "Stop" : "Start"), 0UL);
        vmsg1(g_sw_start_btn, "setBackgroundColor:",
              g_sw_running ? make_color(0.75, 0.14, 0.14, 1.0) : make_color(0.10, 0.56, 0.24, 1.0));
        ((void (*)(id, SEL, id, unsigned long))objc_msgSend)(
            g_sw_lap_btn, sel_registerName("setTitle:forState:"),
            nsstr(g_sw_running ? "Lap" : "Reset"), 0UL);
    } else if (tag == 2) { /* Lap / Reset */
        if (g_sw_running) {
            g_lap_count++;
            int total_cs = (int)(g_sw_elapsed * 100.0);
            char buf[64];
            snprintf(buf, sizeof(buf), "Lap %d          %02d:%02d.%02d",
                     g_lap_count, (total_cs / 6000) % 60, (total_cs / 100) % 60, total_cs % 100);
            id lbl = make_label(buf, 16.0, 0.3, make_color(0.92, 0.94, 0.98, 1.0), 1, 0);
            vmsg1(lbl, "setFont:", make_mono_digits_font(16.0, 0.3));
            ((void (*)(id, SEL, id, unsigned long))objc_msgSend)(
                g_lap_stack, sel_registerName("insertArrangedSubview:atIndex:"), lbl, 0UL);
        } else {
            g_sw_elapsed = 0.0;
            g_lap_count = 0;
            clear_stack(g_lap_stack);
            update_stopwatch_label();
        }
    }
}

static void on_tm_btn(id self, SEL _cmd, id sender) {
    (void)self; (void)_cmd;
    long tag = lmsg0(sender, "tag");
    if (tag >= 100) {
        g_tm_running = false;
        g_tm_rem = (double)(tag - 100);
        if (g_tm_status) vmsg1(g_tm_status, "setText:", nsstr("Ready"));
        ((void (*)(id, SEL, id, unsigned long))objc_msgSend)(
            g_tm_start_btn, sel_registerName("setTitle:forState:"), nsstr("Start"), 0UL);
        update_timer_label();
    } else if (tag == 1) {
        if (g_tm_rem <= 0.0) g_tm_rem = 60.0;
        g_tm_running = !g_tm_running;
        g_tm_last_tick = mono_sec();
        if (g_tm_status) vmsg1(g_tm_status, "setText:", nsstr(g_tm_running ? "Running..." : "Paused"));
        ((void (*)(id, SEL, id, unsigned long))objc_msgSend)(
            g_tm_start_btn, sel_registerName("setTitle:forState:"),
            nsstr(g_tm_running ? "Pause" : "Start"), 0UL);
    } else if (tag == 2) {
        g_tm_running = false;
        g_tm_rem = 300.0;
        if (g_tm_status) vmsg1(g_tm_status, "setText:", nsstr("Reset to 05:00"));
        ((void (*)(id, SEL, id, unsigned long))objc_msgSend)(
            g_tm_start_btn, sel_registerName("setTitle:forState:"), nsstr("Start"), 0UL);
        update_timer_label();
    }
}

static void vc_view_did_load(id self, SEL _cmd) {
    (void)_cmd;
    struct objc_super sup = { self, class_getSuperclass(object_getClass(self)) };
    ((void (*)(struct objc_super *, SEL))objc_msgSendSuper)(&sup, sel_registerName("viewDidLoad"));

    id root = msg0(self, "view");
    vmsg1(root, "setBackgroundColor:", make_color(0.0, 0.0, 0.0, 1.0));
    id safe = msg0(root, "safeAreaLayoutGuide");

    id title = make_label("Clock", 32.0, 0.62, make_color(1, 1, 1, 1), 1, 0);
    vmsg1(root, "addSubview:", title);
    pin_eq(msg0(title, "topAnchor"), msg0(safe, "topAnchor"), 10.0);
    pin_eq(msg0(title, "leadingAnchor"), msg0(safe, "leadingAnchor"), 18.0);

    id tabs = make_stack(0, 8.0);
    vmsg1_i(tabs, "setDistribution:", 1);
    vmsg1(root, "addSubview:", tabs);
    pin_eq(msg0(tabs, "topAnchor"), msg0(title, "bottomAnchor"), 12.0);
    pin_eq(msg0(tabs, "leadingAnchor"), msg0(safe, "leadingAnchor"), 16.0);
    pin_eq(msg0(tabs, "trailingAnchor"), msg0(safe, "trailingAnchor"), -16.0);
    const char *tnames[3] = { "World Clock", "Stopwatch", "Timer" };
    for (int i = 0; i < 3; i++) {
        g_tab_btns[i] = make_button(tnames[i], make_color(0.14, 0.15, 0.18, 1.0), make_color(1, 1, 1, 1),
                                    14.0, 0.5, 14.0, i, self, "onTab:");
        pin_const_eq(msg0(g_tab_btns[i], "heightAnchor"), 38.0);
        vmsg1(tabs, "addArrangedSubview:", g_tab_btns[i]);
    }

    for (int i = 0; i < 3; i++) {
        g_panels[i] = make_view(make_color(0, 0, 0, 1), 0.0);
        vmsg1(root, "addSubview:", g_panels[i]);
        pin_eq(msg0(g_panels[i], "topAnchor"), msg0(tabs, "bottomAnchor"), 16.0);
        pin_eq(msg0(g_panels[i], "leadingAnchor"), msg0(safe, "leadingAnchor"), 16.0);
        pin_eq(msg0(g_panels[i], "trailingAnchor"), msg0(safe, "trailingAnchor"), -16.0);
        pin_eq(msg0(g_panels[i], "bottomAnchor"), msg0(safe, "bottomAnchor"), -16.0);
    }

    /* Panel 0: World Clock */
    id wc_stack = make_stack(1, 10.0);
    vmsg1(g_panels[0], "addSubview:", wc_stack);
    pin_eq(msg0(wc_stack, "topAnchor"), msg0(g_panels[0], "topAnchor"), 4.0);
    pin_eq(msg0(wc_stack, "leadingAnchor"), msg0(g_panels[0], "leadingAnchor"), 0.0);
    pin_eq(msg0(wc_stack, "trailingAnchor"), msg0(g_panels[0], "trailingAnchor"), 0.0);

    id loc_card = make_view(make_color(0.10, 0.11, 0.14, 1.0), 18.0);
    pin_const_eq(msg0(loc_card, "heightAnchor"), 110.0);
    id loc_col = make_stack(1, 4.0);
    vmsg1(loc_card, "addSubview:", loc_col);
    pin_edges(loc_col, loc_card, 14.0);
    vmsg1(loc_col, "addArrangedSubview:",
          make_label("LOCAL TIME", 12.0, 0.5, make_color(1.0, 0.62, 0.08, 1.0), 1, 1));
    g_local_big = make_label("--:--:--", 48.0, -0.2, make_color(1, 1, 1, 1), 1, 1);
    vmsg1(g_local_big, "setFont:", make_mono_digits_font(48.0, -0.2));
    vmsg1(loc_col, "addArrangedSubview:", g_local_big);
    vmsg1(wc_stack, "addArrangedSubview:", loc_card);

    for (int i = 0; i < 6; i++) {
        id row_card = make_view(make_color(0.09, 0.10, 0.12, 1.0), 14.0);
        pin_const_eq(msg0(row_card, "heightAnchor"), 58.0);
        id row = make_stack(0, 8.0);
        vmsg1(row_card, "addSubview:", row);
        pin_eq(msg0(row, "leadingAnchor"), msg0(row_card, "leadingAnchor"), 16.0);
        pin_eq(msg0(row, "trailingAnchor"), msg0(row_card, "trailingAnchor"), -16.0);
        pin_eq(msg0(row, "centerYAnchor"), msg0(row_card, "centerYAnchor"), 0.0);
        vmsg1(row, "addArrangedSubview:",
              make_label(kCities[i].city, 20.0, 0.3, make_color(1, 1, 1, 1), 1, 0));
        g_city_lbls[i] = make_label("--:--:--", 24.0, -0.1, make_color(0.95, 0.96, 1.0, 1.0), 1, 2);
        vmsg1(g_city_lbls[i], "setFont:", make_mono_digits_font(24.0, -0.1));
        vmsg1(row, "addArrangedSubview:", g_city_lbls[i]);
        vmsg1(wc_stack, "addArrangedSubview:", row_card);
    }

    /* Panel 1: Stopwatch */
    id sw_col = make_stack(1, 20.0);
    vmsg1(g_panels[1], "addSubview:", sw_col);
    pin_eq(msg0(sw_col, "topAnchor"), msg0(g_panels[1], "topAnchor"), 24.0);
    pin_eq(msg0(sw_col, "leadingAnchor"), msg0(g_panels[1], "leadingAnchor"), 0.0);
    pin_eq(msg0(sw_col, "trailingAnchor"), msg0(g_panels[1], "trailingAnchor"), 0.0);
    g_sw_lbl = make_label("00:00.00", 64.0, -0.3, make_color(1, 1, 1, 1), 1, 1);
    vmsg1(g_sw_lbl, "setFont:", make_mono_digits_font(64.0, -0.25));
    vmsg1(sw_col, "addArrangedSubview:", g_sw_lbl);
    id sw_btns = make_stack(0, 18.0);
    vmsg1_i(sw_btns, "setDistribution:", 1);
    g_sw_lap_btn = make_button("Reset", make_color(0.20, 0.21, 0.24, 1.0), make_color(1, 1, 1, 1),
                               18.0, 0.5, 28.0, 2, self, "onSwBtn:");
    g_sw_start_btn = make_button("Start", make_color(0.10, 0.56, 0.24, 1.0), make_color(1, 1, 1, 1),
                                 18.0, 0.5, 28.0, 1, self, "onSwBtn:");
    pin_const_eq(msg0(g_sw_lap_btn, "heightAnchor"), 56.0);
    pin_const_eq(msg0(g_sw_start_btn, "heightAnchor"), 56.0);
    vmsg1(sw_btns, "addArrangedSubview:", g_sw_lap_btn);
    vmsg1(sw_btns, "addArrangedSubview:", g_sw_start_btn);
    vmsg1(sw_col, "addArrangedSubview:", sw_btns);
    g_lap_stack = make_stack(1, 8.0);
    vmsg1(sw_col, "addArrangedSubview:", g_lap_stack);

    /* Panel 2: Timer */
    id tm_col = make_stack(1, 18.0);
    vmsg1(g_panels[2], "addSubview:", tm_col);
    pin_eq(msg0(tm_col, "topAnchor"), msg0(g_panels[2], "topAnchor"), 24.0);
    pin_eq(msg0(tm_col, "leadingAnchor"), msg0(g_panels[2], "leadingAnchor"), 0.0);
    pin_eq(msg0(tm_col, "trailingAnchor"), msg0(g_panels[2], "trailingAnchor"), 0.0);
    g_tm_lbl = make_label("05:00", 72.0, -0.3, make_color(1, 1, 1, 1), 1, 1);
    vmsg1(g_tm_lbl, "setFont:", make_mono_digits_font(72.0, -0.25));
    g_tm_status = make_label("Select preset or tap Start", 15.0, 0.2, make_color(1.0, 0.62, 0.08, 1.0), 1, 1);
    vmsg1(tm_col, "addArrangedSubview:", g_tm_lbl);
    vmsg1(tm_col, "addArrangedSubview:", g_tm_status);

    id presets = make_stack(0, 8.0);
    vmsg1_i(presets, "setDistribution:", 1);
    const char *pl[5] = { "1m", "3m", "5m", "10m", "30m" };
    const int   ps[5] = { 60, 180, 300, 600, 1800 };
    for (int i = 0; i < 5; i++) {
        id pb = make_button(pl[i], make_color(0.16, 0.17, 0.21, 1.0), make_color(1, 1, 1, 1),
                            15.0, 0.4, 14.0, 100 + ps[i], self, "onTmBtn:");
        pin_const_eq(msg0(pb, "heightAnchor"), 42.0);
        vmsg1(presets, "addArrangedSubview:", pb);
    }
    vmsg1(tm_col, "addArrangedSubview:", presets);

    id tm_btns = make_stack(0, 18.0);
    vmsg1_i(tm_btns, "setDistribution:", 1);
    id tm_rst = make_button("Reset", make_color(0.20, 0.21, 0.24, 1.0), make_color(1, 1, 1, 1),
                            18.0, 0.5, 28.0, 2, self, "onTmBtn:");
    g_tm_start_btn = make_button("Start", make_color(1.0, 0.58, 0.04, 1.0), make_color(1, 1, 1, 1),
                                 18.0, 0.5, 28.0, 1, self, "onTmBtn:");
    pin_const_eq(msg0(tm_rst, "heightAnchor"), 56.0);
    pin_const_eq(msg0(g_tm_start_btn, "heightAnchor"), 56.0);
    vmsg1(tm_btns, "addArrangedSubview:", tm_rst);
    vmsg1(tm_btns, "addArrangedSubview:", g_tm_start_btn);
    vmsg1(tm_col, "addArrangedSubview:", tm_btns);

    switch_tab(0);
    update_world_clock();

    /* 30 Hz UI update timer for crisp stopwatch & live world clock */
    ((id (*)(Class, SEL, double, id, SEL, id, bool))objc_msgSend)(
        objc_getClass("NSTimer"),
        sel_registerName("scheduledTimerWithTimeInterval:target:selector:userInfo:repeats:"),
        0.033, self, sel_registerName("onTick:"), nil, true);
}

IOS27_DEFINE_APP_BOILERPLATE(clk, "IOS27ClockViewController")

int main(int argc, char *argv[]) {
    setvbuf(stderr, NULL, _IONBF, 0);
    Class vc_cls = objc_allocateClassPair(objc_getClass("UIViewController"), "IOS27ClockViewController", 0);
    class_addMethod(vc_cls, sel_registerName("viewDidLoad"), (IMP)vc_view_did_load, "v@:");
    class_addMethod(vc_cls, sel_registerName("onTab:"), (IMP)on_tab, "v@:@");
    class_addMethod(vc_cls, sel_registerName("onSwBtn:"), (IMP)on_sw_btn, "v@:@");
    class_addMethod(vc_cls, sel_registerName("onTmBtn:"), (IMP)on_tm_btn, "v@:@");
    class_addMethod(vc_cls, sel_registerName("onTick:"), (IMP)on_tick, "v@:@");
    objc_registerClassPair(vc_cls);
    return clk_run_app(argc, argv, "IOS27ClockSceneDelegate", "IOS27ClockAppDelegate");
}
