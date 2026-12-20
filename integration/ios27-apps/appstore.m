/* Native ARM64 iOS 27 App Store & Web/App Hub (org.ios27.appstore).
 *
 * Provides a native iOS 27 dark-glass App Store experience:
 *   - Featured / Web Apps / Games / Installed tabs
 *   - Instant in-app full-screen WKWebView runner (Back / Reload / Safari / Done)
 *   - Direct native launch for installed iOS 27 apps via LSApplicationWorkspace
 *   - Quick URL / search bar at top to open any site or web app
 */
#include "ios27_uikit_common.h"

typedef struct {
    const char *name;
    const char *subtitle;
    const char *badge;
    const char *target; /* URL or bundle ID */
    int category;       /* 0=Featured, 1=Web Apps, 2=Games, 3=Installed */
    int is_bundle;
    double r, g, b;
} store_item_t;

static const store_item_t kStoreItems[] = {
    /* Featured & Web Apps */
    { "YouTube",      "Watch videos, music & streams",       "VIDEO",   "https://m.youtube.com",                0, 0, 0.90, 0.14, 0.14 },
    { "Spotify",      "Music & podcasts web player",         "MUSIC",   "https://open.spotify.com",             0, 0, 0.11, 0.73, 0.33 },
    { "Discord",      "Chat, voice & communities",           "SOCIAL",  "https://discord.com/app",              0, 0, 0.35, 0.40, 0.95 },
    { "Reddit",       "Dive into anything",                  "SOCIAL",  "https://www.reddit.com",               0, 0, 1.00, 0.27, 0.00 },
    { "GitHub",       "Code hosting & repositories",         "DEV",     "https://github.com",                   1, 0, 0.20, 0.24, 0.30 },
    { "ChatGPT",      "AI assistant on the web",             "AI",      "https://chatgpt.com",                  0, 0, 0.06, 0.64, 0.50 },
    { "Wikipedia",    "The free encyclopedia",               "REF",     "https://en.m.wikipedia.org",           1, 0, 0.32, 0.38, 0.46 },
    { "Hacker News",  "Tech & startup discussions",          "NEWS",    "https://news.ycombinator.com",         1, 0, 0.95, 0.42, 0.05 },
    { "Photopea",     "Full Photoshop-grade web editor",     "PHOTO",   "https://www.photopea.com",             1, 0, 0.09, 0.56, 0.53 },
    { "Apple.com",    "iPhone, Mac & iOS 27",                "APPLE",   "https://www.apple.com",                1, 0, 0.26, 0.28, 0.33 },
    /* Games */
    { "2048",         "Classic sliding tile puzzle",         "PUZZLE",  "https://play2048.co",                  2, 0, 0.93, 0.67, 0.16 },
    { "Lichess",      "Free open-source online chess",       "BOARD",   "https://lichess.org",                  2, 0, 0.28, 0.54, 0.32 },
    { "Tetris Web",   "Fast arcade block stacker",           "ARCADE",  "https://chvin.github.io/react-tetris/",2, 0, 0.44, 0.28, 0.85 },
    { "Wordle",       "Daily 5-letter word puzzle",          "WORD",    "https://www.nytimes.com/games/wordle/index.html", 2, 0, 0.33, 0.56, 0.29 },
    { "Slow Roads",   "Endless 3D WebGL driving zen",        "3D GPU",  "https://slowroads.io",                 2, 0, 0.16, 0.58, 0.88 },
    /* Installed Native iOS 27 Apps */
    { "Calculator",   "Native iOS 27 Standard & Scientific", "NATIVE",  "org.ios27.calculator",                 3, 1, 0.96, 0.58, 0.08 },
    { "Notes",        "Native persistent notes & memos",     "NATIVE",  "org.ios27.notes",                      3, 1, 0.94, 0.76, 0.14 },
    { "Clock",        "World Clock, 60fps Stopwatch & Timer","NATIVE",  "org.ios27.clock",                      3, 1, 0.22, 0.22, 0.25 },
    { "Weather",      "Live forecasts via Open-Meteo",       "NATIVE",  "org.ios27.weather",                    3, 1, 0.14, 0.54, 0.96 },
    { "Terminal",     "Native shell & Adreno 830 stats",     "NATIVE",  "org.ios27.terminal",                   3, 1, 0.08, 0.62, 0.36 },
    { "Safari",       "Apple WebKit browser",                "APPLE",   "com.apple.mobilesafari",               3, 1, 0.08, 0.54, 0.98 },
    { "Maps",         "Apple 3D Metal Maps",                 "APPLE",   "com.apple.Maps",                       3, 1, 0.18, 0.72, 0.38 },
    { "Photos",       "Apple Photos library",                "APPLE",   "com.apple.mobileslideshow",            3, 1, 0.92, 0.32, 0.48 },
    { "Settings",     "iOS 27 System Preferences",           "APPLE",   "com.apple.Preferences",                3, 1, 0.44, 0.46, 0.50 },
    { "Files",        "On-device iOS file browser",          "APPLE",   "com.apple.DocumentsApp",               3, 1, 0.10, 0.52, 0.94 },
    { "Messages",     "Apple Messages (MobileSMS)",          "APPLE",   "com.apple.MobileSMS",                  3, 1, 0.18, 0.80, 0.36 },
    { "Calendar",     "Apple Calendar",                      "APPLE",   "com.apple.mobilecal",                  3, 1, 0.90, 0.22, 0.22 },
    { "Shortcuts",    "Apple Automation Shortcuts",          "APPLE",   "com.apple.shortcuts",                  3, 1, 0.36, 0.32, 0.88 },
    { "iOS27 Hello",  "Adreno 830 Vulkan Metal sample",      "NATIVE",  "org.ios27.hello",                      3, 1, 0.14, 0.44, 0.66 },
};
static const int kStoreCount = (int)(sizeof(kStoreItems) / sizeof(kStoreItems[0]));

static id g_vc = nil;
static id g_list_stack = nil;
static id g_url_field = nil;
static id g_tab_btns[4] = { nil, nil, nil, nil };
static int g_active_tab = 0;

/* Full-screen in-app WKWebView overlay */
static id g_web_overlay = nil;
static id g_webview = nil;
static id g_web_title = nil;
static char g_current_url[512] = "";

static void open_native_bundle(const char *bundle_id) {
    dlopen("/System/Library/Frameworks/CoreServices.framework/CoreServices", RTLD_NOW);
    Class ws_cls = objc_getClass("LSApplicationWorkspace");
    if (ws_cls) {
        id ws = msg0((id)ws_cls, "defaultWorkspace");
        if (ws) {
            (void)bmsg1(ws, "openApplicationWithBundleID:", nsstr(bundle_id));
            return;
        }
    }
}

static void open_external_url(const char *url_utf8) {
    id url = msg1((id)objc_getClass("NSURL"), "URLWithString:", nsstr(url_utf8));
    if (!url) return;
    id app = msg0((id)objc_getClass("UIApplication"), "sharedApplication");
    if (app) {
        ((void (*)(id, SEL, id, id, id))objc_msgSend)(
            app, sel_registerName("openURL:options:completionHandler:"),
            url, msg0((id)objc_getClass("NSDictionary"), "dictionary"), nil);
    }
}

static void open_in_webview(const char *title, const char *url_utf8) {
    snprintf(g_current_url, sizeof(g_current_url), "%s", url_utf8);
    if (!g_web_overlay) {
        dlopen("/System/Library/Frameworks/WebKit.framework/WebKit", RTLD_NOW);
        Class wk_cls = objc_getClass("WKWebView");
        Class cfg_cls = objc_getClass("WKWebViewConfiguration");
        if (!wk_cls || !cfg_cls) {
            open_external_url(url_utf8);
            return;
        }
        id root = msg0(g_vc, "view");
        id safe = msg0(root, "safeAreaLayoutGuide");
        g_web_overlay = make_view(make_color(0.05, 0.06, 0.09, 1.0), 0.0);
        vmsg1(root, "addSubview:", g_web_overlay);
        pin_edges(g_web_overlay, root, 0.0);

        id bar = make_view(make_color(0.09, 0.11, 0.16, 1.0), 0.0);
        vmsg1(g_web_overlay, "addSubview:", bar);
        pin_eq(msg0(bar, "topAnchor"), msg0(safe, "topAnchor"), 0.0);
        pin_eq(msg0(bar, "leadingAnchor"), msg0(g_web_overlay, "leadingAnchor"), 0.0);
        pin_eq(msg0(bar, "trailingAnchor"), msg0(g_web_overlay, "trailingAnchor"), 0.0);
        pin_const_eq(msg0(bar, "heightAnchor"), 48.0);

        id hstack = make_stack(0, 8.0);
        vmsg1_i(hstack, "setAlignment:", 3 /* Center */);
        vmsg1(bar, "addSubview:", hstack);
        pin_eq(msg0(hstack, "leadingAnchor"), msg0(bar, "leadingAnchor"), 10.0);
        pin_eq(msg0(hstack, "trailingAnchor"), msg0(bar, "trailingAnchor"), -10.0);
        pin_eq(msg0(hstack, "centerYAnchor"), msg0(bar, "centerYAnchor"), 0.0);

        id done_b = make_button("Done", make_color(0.04, 0.52, 1.0, 1.0), make_color(1, 1, 1, 1),
                                14.0, 0.4, 14.0, 1, g_vc, "onWebAction:");
        pin_const_eq(msg0(done_b, "widthAnchor"), 58.0);
        pin_const_eq(msg0(done_b, "heightAnchor"), 32.0);
        id back_b = make_button("<", make_color(0.18, 0.22, 0.30, 1.0), make_color(1, 1, 1, 1),
                                16.0, 0.4, 14.0, 2, g_vc, "onWebAction:");
        pin_const_eq(msg0(back_b, "widthAnchor"), 34.0);
        pin_const_eq(msg0(back_b, "heightAnchor"), 32.0);
        g_web_title = make_label(title, 15.0, 0.4, make_color(0.95, 0.97, 1.0, 1.0), 1, 1);
        id rel_b = make_button("Reload", make_color(0.18, 0.22, 0.30, 1.0), make_color(0.75, 0.86, 1.0, 1.0),
                               13.0, 0.3, 14.0, 3, g_vc, "onWebAction:");
        pin_const_eq(msg0(rel_b, "widthAnchor"), 60.0);
        pin_const_eq(msg0(rel_b, "heightAnchor"), 32.0);
        id saf_b = make_button("Safari", make_color(0.18, 0.22, 0.30, 1.0), make_color(0.50, 0.85, 1.0, 1.0),
                               13.0, 0.3, 14.0, 4, g_vc, "onWebAction:");
        pin_const_eq(msg0(saf_b, "widthAnchor"), 56.0);
        pin_const_eq(msg0(saf_b, "heightAnchor"), 32.0);

        vmsg1(hstack, "addArrangedSubview:", done_b);
        vmsg1(hstack, "addArrangedSubview:", back_b);
        vmsg1(hstack, "addArrangedSubview:", g_web_title);
        vmsg1(hstack, "addArrangedSubview:", rel_b);
        vmsg1(hstack, "addArrangedSubview:", saf_b);

        id cfg = msg0(msg0((id)cfg_cls, "alloc"), "init");
        vmsg1_b(cfg, "setAllowsInlineMediaPlayback:", true);
        struct CGRect zero_r = { { 0, 0 }, { 320, 480 } };
        g_webview = ((id (*)(id, SEL, struct CGRect, id))objc_msgSend)(
            msg0((id)wk_cls, "alloc"), sel_registerName("initWithFrame:configuration:"), zero_r, cfg);
        vmsg1_b(g_webview, "setTranslatesAutoresizingMaskIntoConstraints:", false);
        vmsg1(g_web_overlay, "addSubview:", g_webview);
        pin_eq(msg0(g_webview, "topAnchor"), msg0(bar, "bottomAnchor"), 0.0);
        pin_eq(msg0(g_webview, "leadingAnchor"), msg0(g_web_overlay, "leadingAnchor"), 0.0);
        pin_eq(msg0(g_webview, "trailingAnchor"), msg0(g_web_overlay, "trailingAnchor"), 0.0);
        pin_eq(msg0(g_webview, "bottomAnchor"), msg0(g_web_overlay, "bottomAnchor"), 0.0);
    }
    vmsg1(g_web_title, "setText:", nsstr(title));
    vmsg1_b(g_web_overlay, "setHidden:", false);
    id url = msg1((id)objc_getClass("NSURL"), "URLWithString:", nsstr(url_utf8));
    if (url) {
        id req = msg1((id)objc_getClass("NSURLRequest"), "requestWithURL:", url);
        (void)msg1(g_webview, "loadRequest:", req);
    }
}

static void on_web_action(id self, SEL _cmd, id sender) {
    (void)self; (void)_cmd;
    long tag = lmsg0(sender, "tag");
    if (tag == 1 && g_web_overlay) {
        vmsg1_b(g_web_overlay, "setHidden:", true);
    } else if (tag == 2 && g_webview) {
        (void)msg0(g_webview, "goBack");
    } else if (tag == 3 && g_webview) {
        (void)msg0(g_webview, "reload");
    } else if (tag == 4 && g_current_url[0]) {
        open_external_url(g_current_url);
    }
}

static void rebuild_list(void) {
    clear_stack(g_list_stack);
    for (int t = 0; t < 4; t++) {
        if (!g_tab_btns[t]) continue;
        bool active = (t == g_active_tab);
        vmsg1(g_tab_btns[t], "setBackgroundColor:",
              active ? make_color(0.04, 0.52, 1.0, 1.0) : make_color(0.14, 0.17, 0.24, 1.0));
    }

    for (int i = 0; i < kStoreCount; i++) {
        const store_item_t *it = &kStoreItems[i];
        bool show = false;
        if (g_active_tab == 0) show = (it->category == 0 || it->category == 2);
        else if (g_active_tab == 1) show = (it->category == 0 || it->category == 1);
        else if (g_active_tab == 2) show = (it->category == 2);
        else show = (it->category == 3);
        if (!show) continue;

        id card = make_view(make_color(0.11, 0.14, 0.20, 1.0), 18.0);
        pin_const_eq(msg0(card, "heightAnchor"), 74.0);

        id row = make_stack(0, 12.0);
        vmsg1_i(row, "setAlignment:", 3 /* Center */);
        vmsg1(card, "addSubview:", row);
        pin_eq(msg0(row, "leadingAnchor"), msg0(card, "leadingAnchor"), 12.0);
        pin_eq(msg0(row, "trailingAnchor"), msg0(card, "trailingAnchor"), -12.0);
        pin_eq(msg0(row, "centerYAnchor"), msg0(card, "centerYAnchor"), 0.0);

        /* Colored app tile monogram */
        id icon = make_view(make_color(it->r, it->g, it->b, 1.0), 13.0);
        pin_const_eq(msg0(icon, "widthAnchor"), 50.0);
        pin_const_eq(msg0(icon, "heightAnchor"), 50.0);
        char mono[3] = { it->name[0], (it->name[1] ? it->name[1] : '\0'), '\0' };
        id mlbl = make_label(mono, 18.0, 0.6, make_color(1, 1, 1, 1), 1, 1);
        vmsg1(icon, "addSubview:", mlbl);
        pin_edges(mlbl, icon, 0.0);

        id text_col = make_stack(1, 2.0);
        id name_lbl = make_label(it->name, 16.0, 0.45, make_color(0.96, 0.97, 1.0, 1.0), 1, 0);
        id sub_lbl = make_label(it->subtitle, 12.0, 0.0, make_color(0.62, 0.68, 0.78, 1.0), 1, 0);
        id bdg_lbl = make_label(it->badge, 10.0, 0.5, make_color(0.45, 0.76, 1.0, 1.0), 1, 0);
        vmsg1(text_col, "addArrangedSubview:", name_lbl);
        vmsg1(text_col, "addArrangedSubview:", sub_lbl);
        vmsg1(text_col, "addArrangedSubview:", bdg_lbl);

        id open_btn = make_button(it->is_bundle ? "OPEN" : "GET",
                                  make_color(0.16, 0.22, 0.34, 1.0),
                                  make_color(0.24, 0.66, 1.0, 1.0),
                                  13.0, 0.6, 15.0, i, g_vc, "onItemTap:");
        pin_const_eq(msg0(open_btn, "widthAnchor"), 68.0);
        pin_const_eq(msg0(open_btn, "heightAnchor"), 30.0);

        vmsg1(row, "addArrangedSubview:", icon);
        vmsg1(row, "addArrangedSubview:", text_col);
        vmsg1(row, "addArrangedSubview:", open_btn);
        vmsg1(g_list_stack, "addArrangedSubview:", card);
    }

    if (g_active_tab == 3) {
        id note = make_label(
            "Tip: Install custom ARM64 iOS Simulator .app bundles via\n"
            "python tools/ios27-ctl.py install MyApp.app",
            12.0, 0.0, make_color(0.55, 0.62, 0.72, 1.0), 0, 1);
        vmsg1(g_list_stack, "addArrangedSubview:", note);
    }
}

static void on_tab_tap(id self, SEL _cmd, id sender) {
    (void)self; (void)_cmd;
    long idx = lmsg0(sender, "tag");
    if (idx >= 0 && idx < 4) {
        g_active_tab = (int)idx;
        rebuild_list();
    }
}

static void on_item_tap(id self, SEL _cmd, id sender) {
    (void)self; (void)_cmd;
    long idx = lmsg0(sender, "tag");
    if (idx < 0 || idx >= kStoreCount) return;
    const store_item_t *it = &kStoreItems[idx];
    if (it->is_bundle) {
        open_native_bundle(it->target);
    } else {
        open_in_webview(it->name, it->target);
    }
}

static void on_go_url(id self, SEL _cmd, id sender) {
    (void)self; (void)_cmd; (void)sender;
    if (!g_url_field) return;
    vmsg0(g_url_field, "resignFirstResponder");
    const char *raw = cstr(msg0(g_url_field, "text"));
    if (!raw || !*raw) return;
    char url[512];
    if (strncmp(raw, "http://", 7) == 0 || strncmp(raw, "https://", 8) == 0) {
        snprintf(url, sizeof(url), "%s", raw);
    } else if (strchr(raw, '.') != NULL && strchr(raw, ' ') == NULL) {
        snprintf(url, sizeof(url), "https://%s", raw);
    } else {
        snprintf(url, sizeof(url), "https://duckduckgo.com/?q=%s", raw);
    }
    open_in_webview(raw, url);
}

static void vc_view_did_load(id self, SEL _cmd) {
    (void)_cmd;
    g_vc = self;
    struct objc_super sup = { self, class_getSuperclass(object_getClass(self)) };
    ((void (*)(struct objc_super *, SEL))objc_msgSendSuper)(&sup, sel_registerName("viewDidLoad"));

    id root = msg0(self, "view");
    vmsg1(root, "setBackgroundColor:", make_color(0.05, 0.07, 0.11, 1.0));
    id safe = msg0(root, "safeAreaLayoutGuide");

    id header = make_stack(1, 10.0);
    vmsg1(root, "addSubview:", header);
    pin_eq(msg0(header, "topAnchor"), msg0(safe, "topAnchor"), 10.0);
    pin_eq(msg0(header, "leadingAnchor"), msg0(safe, "leadingAnchor"), 16.0);
    pin_eq(msg0(header, "trailingAnchor"), msg0(safe, "trailingAnchor"), -16.0);

    id title_row = make_stack(1, 2.0);
    vmsg1(title_row, "addArrangedSubview:",
          make_label("App Store", 32.0, 0.62, make_color(1, 1, 1, 1), 1, 0));
    vmsg1(title_row, "addArrangedSubview:",
          make_label("iOS 27 Native · Web Apps, Games & Installed Hub", 13.0, 0.0,
                     make_color(0.55, 0.72, 0.96, 1.0), 1, 0));
    vmsg1(header, "addArrangedSubview:", title_row);

    /* Quick URL / search bar */
    id url_row = make_stack(0, 8.0);
    g_url_field = msg0(msg0((id)objc_getClass("UITextField"), "alloc"), "init");
    vmsg1_b(g_url_field, "setTranslatesAutoresizingMaskIntoConstraints:", false);
    vmsg1(g_url_field, "setBackgroundColor:", make_color(0.16, 0.21, 0.30, 1.0));
    vmsg1(g_url_field, "setTextColor:", make_color(1, 1, 1, 1));
    vmsg1(g_url_field, "setFont:", make_font(15.0, 0.0));
    id ph_attrs = msg2((id)objc_getClass("NSDictionary"), "dictionaryWithObject:forKey:",
                       make_color(0.68, 0.76, 0.88, 1.0), nsstr("NSColor"));
    id attr_ph = msg2(msg0((id)objc_getClass("NSAttributedString"), "alloc"),
                      "initWithString:attributes:",
                      nsstr("  Enter URL or search (e.g. youtube.com)"), ph_attrs);
    vmsg1(g_url_field, "setAttributedPlaceholder:", attr_ph);
    vmsg1_i(g_url_field, "setAutocapitalizationType:", 0);
    vmsg1_i(g_url_field, "setAutocorrectionType:", 1);
    vmsg1_f(msg0(g_url_field, "layer"), "setCornerRadius:", 12.0);
    pin_const_eq(msg0(g_url_field, "heightAnchor"), 40.0);

    id go_btn = make_button("Open", make_color(0.04, 0.52, 1.0, 1.0), make_color(1, 1, 1, 1),
                            14.0, 0.5, 12.0, 0, self, "onGoUrl:");
    pin_const_eq(msg0(go_btn, "widthAnchor"), 64.0);
    pin_const_eq(msg0(go_btn, "heightAnchor"), 40.0);
    vmsg1(url_row, "addArrangedSubview:", g_url_field);
    vmsg1(url_row, "addArrangedSubview:", go_btn);
    vmsg1(header, "addArrangedSubview:", url_row);

    /* Segmented category pills */
    id tabs = make_stack(0, 6.0);
    vmsg1_i(tabs, "setDistribution:", 1 /* FillEqually */);
    const char *tab_names[4] = { "Featured", "Web Apps", "Games", "Installed" };
    for (int t = 0; t < 4; t++) {
        g_tab_btns[t] = make_button(tab_names[t], make_color(0.14, 0.17, 0.24, 1.0),
                                    make_color(1, 1, 1, 1), 13.0, 0.4, 12.0, t, self, "onTabTap:");
        pin_const_eq(msg0(g_tab_btns[t], "heightAnchor"), 34.0);
        vmsg1(tabs, "addArrangedSubview:", g_tab_btns[t]);
    }
    vmsg1(header, "addArrangedSubview:", tabs);

    id scroll = msg0(msg0((id)objc_getClass("UIScrollView"), "alloc"), "init");
    vmsg1_b(scroll, "setTranslatesAutoresizingMaskIntoConstraints:", false);
    vmsg1(root, "addSubview:", scroll);
    pin_eq(msg0(scroll, "topAnchor"), msg0(header, "bottomAnchor"), 12.0);
    pin_eq(msg0(scroll, "leadingAnchor"), msg0(safe, "leadingAnchor"), 0.0);
    pin_eq(msg0(scroll, "trailingAnchor"), msg0(safe, "trailingAnchor"), 0.0);
    pin_eq(msg0(scroll, "bottomAnchor"), msg0(root, "bottomAnchor"), 0.0);

    g_list_stack = make_stack(1, 10.0);
    vmsg1(scroll, "addSubview:", g_list_stack);
    id content_guide = msg0(scroll, "contentLayoutGuide");
    id frame_guide = msg0(scroll, "frameLayoutGuide");
    pin_eq(msg0(g_list_stack, "topAnchor"), msg0(content_guide, "topAnchor"), 4.0);
    pin_eq(msg0(g_list_stack, "bottomAnchor"), msg0(content_guide, "bottomAnchor"), -24.0);
    pin_eq(msg0(g_list_stack, "leadingAnchor"), msg0(content_guide, "leadingAnchor"), 16.0);
    pin_eq(msg0(g_list_stack, "trailingAnchor"), msg0(content_guide, "trailingAnchor"), -16.0);
    pin_eq(msg0(g_list_stack, "widthAnchor"), msg0(frame_guide, "widthAnchor"), -32.0);

    rebuild_list();
}

IOS27_DEFINE_APP_BOILERPLATE(store, "IOS27AppStoreViewController")

int main(int argc, char *argv[]) {
    setvbuf(stderr, NULL, _IONBF, 0);
    Class vc_cls = objc_allocateClassPair(objc_getClass("UIViewController"), "IOS27AppStoreViewController", 0);
    class_addMethod(vc_cls, sel_registerName("viewDidLoad"), (IMP)vc_view_did_load, "v@:");
    class_addMethod(vc_cls, sel_registerName("onTabTap:"), (IMP)on_tab_tap, "v@:@");
    class_addMethod(vc_cls, sel_registerName("onItemTap:"), (IMP)on_item_tap, "v@:@");
    class_addMethod(vc_cls, sel_registerName("onGoUrl:"), (IMP)on_go_url, "v@:@");
    class_addMethod(vc_cls, sel_registerName("onWebAction:"), (IMP)on_web_action, "v@:@");
    objc_registerClassPair(vc_cls);
    return store_run_app(argc, argv, "IOS27AppStoreSceneDelegate", "IOS27AppStoreAppDelegate");
}
