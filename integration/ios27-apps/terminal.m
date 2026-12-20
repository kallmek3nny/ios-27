/* Native ARM64 iOS 27 Terminal & System Monitor (org.ios27.terminal).
 *
 * Interactive command runner (popen) + live iOS 27 / Adreno 830 Metal hardware banner.
 */
#include "ios27_uikit_common.h"
#include <sys/utsname.h>
#include <unistd.h>

static id g_output = nil;
static id g_cmd_field = nil;
static char g_buf[16384] = "";

static void append_text(const char *s) {
    if (!s || !*s) return;
    size_t cur = strlen(g_buf);
    size_t add = strlen(s);
    if (cur + add + 1 >= sizeof(g_buf)) {
        size_t keep = sizeof(g_buf) / 2;
        if (cur > keep) {
            memmove(g_buf, g_buf + (cur - keep), keep + 1);
            cur = keep;
        } else {
            g_buf[0] = '\0';
            cur = 0;
        }
    }
    strncat(g_buf, s, sizeof(g_buf) - cur - 1);
    if (g_output) {
        vmsg1(g_output, "setText:", nsstr(g_buf));
        unsigned long len = umsg0(nsstr(g_buf), "length");
        typedef struct { unsigned long loc; unsigned long len; } nsrange_t;
        nsrange_t rng = { len > 0 ? len - 1 : 0, 1 };
        ((void (*)(id, SEL, nsrange_t))objc_msgSend)(
            g_output, sel_registerName("scrollRangeToVisible:"), rng);
    }
}

static void run_shell_cmd(const char *cmd) {
    if (!cmd || !*cmd) return;
    if (strcmp(cmd, "clear") == 0) {
        g_buf[0] = '\0';
        if (g_output) vmsg1(g_output, "setText:", nsstr(""));
        return;
    }
    char hdr[300];
    snprintf(hdr, sizeof(hdr), "\n$ %s\n", cmd);
    append_text(hdr);

    if (strcmp(cmd, "gpu") == 0) {
        id mtl = MTLCreateSystemDefaultDevice();
        id pinfo = msg0((id)objc_getClass("NSProcessInfo"), "processInfo");
        unsigned long cpus = umsg0(pinfo, "processorCount");
        unsigned long long ram = ((unsigned long long (*)(id, SEL))objc_msgSend)(
            pinfo, sel_registerName("physicalMemory"));
        char line[256];
        snprintf(line, sizeof(line),
                 "Metal GPU : %s\nCPU Cores : %lu\nRAM       : %.1f GB\nPID / UID : %d / %d\n",
                 mtl ? cstr(msg0(mtl, "name")) : "(none)",
                 cpus, (double)ram / (1024.0 * 1024.0 * 1024.0),
                 (int)getpid(), (int)getuid());
        append_text(line);
        return;
    }

    char full[600];
    snprintf(full, sizeof(full), "%s 2>&1", cmd);
    FILE *fp = popen(full, "r");
    if (!fp) {
        append_text("(popen failed)\n");
        return;
    }
    char chunk[512];
    int lines = 0;
    while (fgets(chunk, sizeof(chunk), fp) != NULL && lines < 80) {
        append_text(chunk);
        lines++;
    }
    int rc = pclose(fp);
    if (lines == 0) {
        char done[64];
        snprintf(done, sizeof(done), "(exit %d)\n", rc);
        append_text(done);
    }
}

static const char *kQuickCmds[] = {
    "gpu", "uname -a", "id", "ls /Applications | head -n 20", "df -h", "clear"
};
static const char *kQuickLabels[] = {
    "Metal GPU", "uname", "id", "Apps", "df -h", "Clear"
};

static void on_quick_cmd(id self, SEL _cmd, id sender) {
    (void)self; (void)_cmd;
    long idx = lmsg0(sender, "tag");
    if (idx >= 0 && idx < 6) run_shell_cmd(kQuickCmds[idx]);
}

static void on_run_input(id self, SEL _cmd, id sender) {
    (void)self; (void)_cmd; (void)sender;
    if (!g_cmd_field) return;
    vmsg0(g_cmd_field, "resignFirstResponder");
    const char *txt = cstr(msg0(g_cmd_field, "text"));
    if (txt && *txt) {
        run_shell_cmd(txt);
        vmsg1(g_cmd_field, "setText:", nsstr(""));
    }
}

static void vc_view_did_load(id self, SEL _cmd) {
    (void)_cmd;
    struct objc_super sup = { self, class_getSuperclass(object_getClass(self)) };
    ((void (*)(struct objc_super *, SEL))objc_msgSendSuper)(&sup, sel_registerName("viewDidLoad"));

    id root = msg0(self, "view");
    vmsg1(root, "setBackgroundColor:", make_color(0.03, 0.04, 0.05, 1.0));
    id safe = msg0(root, "safeAreaLayoutGuide");

    id hdr = make_label("Terminal · iOS 27 ARM64", 22.0, 0.6,
                        make_color(0.24, 0.92, 0.56, 1.0), 1, 0);
    vmsg1(root, "addSubview:", hdr);
    pin_eq(msg0(hdr, "topAnchor"), msg0(safe, "topAnchor"), 10.0);
    pin_eq(msg0(hdr, "leadingAnchor"), msg0(safe, "leadingAnchor"), 16.0);
    pin_eq(msg0(hdr, "trailingAnchor"), msg0(safe, "trailingAnchor"), -16.0);

    id qrow = make_stack(0, 6.0);
    vmsg1_i(qrow, "setDistribution:", 1);
    vmsg1(root, "addSubview:", qrow);
    pin_eq(msg0(qrow, "topAnchor"), msg0(hdr, "bottomAnchor"), 10.0);
    pin_eq(msg0(qrow, "leadingAnchor"), msg0(safe, "leadingAnchor"), 14.0);
    pin_eq(msg0(qrow, "trailingAnchor"), msg0(safe, "trailingAnchor"), -14.0);
    for (int i = 0; i < 6; i++) {
        id b = make_button(kQuickLabels[i], make_color(0.09, 0.14, 0.12, 1.0),
                           make_color(0.32, 0.95, 0.62, 1.0), 11.0, 0.5, 10.0,
                           i, self, "onQuickCmd:");
        pin_const_eq(msg0(b, "heightAnchor"), 32.0);
        vmsg1(qrow, "addArrangedSubview:", b);
    }

    id in_row = make_stack(0, 8.0);
    vmsg1(root, "addSubview:", in_row);
    pin_eq(msg0(in_row, "leadingAnchor"), msg0(safe, "leadingAnchor"), 14.0);
    pin_eq(msg0(in_row, "trailingAnchor"), msg0(safe, "trailingAnchor"), -14.0);
    pin_eq(msg0(in_row, "bottomAnchor"), msg0(safe, "bottomAnchor"), -10.0);

    g_cmd_field = msg0(msg0((id)objc_getClass("UITextField"), "alloc"), "init");
    vmsg1_b(g_cmd_field, "setTranslatesAutoresizingMaskIntoConstraints:", false);
    vmsg1(g_cmd_field, "setBackgroundColor:", make_color(0.09, 0.11, 0.13, 1.0));
    vmsg1(g_cmd_field, "setTextColor:", make_color(0.34, 0.96, 0.62, 1.0));
    vmsg1(g_cmd_field, "setFont:", make_mono_font(14.0, 0.0));
    vmsg1(g_cmd_field, "setPlaceholder:", nsstr("  $ enter shell command..."));
    vmsg1_i(g_cmd_field, "setAutocapitalizationType:", 0);
    vmsg1_i(g_cmd_field, "setAutocorrectionType:", 1);
    vmsg1_f(msg0(g_cmd_field, "layer"), "setCornerRadius:", 10.0);
    pin_const_eq(msg0(g_cmd_field, "heightAnchor"), 40.0);

    id run_b = make_button("Run", make_color(0.12, 0.66, 0.36, 1.0), make_color(1, 1, 1, 1),
                           14.0, 0.6, 10.0, 0, self, "onRunInput:");
    pin_const_eq(msg0(run_b, "widthAnchor"), 58.0);
    pin_const_eq(msg0(run_b, "heightAnchor"), 40.0);
    vmsg1(in_row, "addArrangedSubview:", g_cmd_field);
    vmsg1(in_row, "addArrangedSubview:", run_b);

    g_output = msg0(msg0((id)objc_getClass("UITextView"), "alloc"), "init");
    vmsg1_b(g_output, "setTranslatesAutoresizingMaskIntoConstraints:", false);
    vmsg1(g_output, "setBackgroundColor:", make_color(0.05, 0.07, 0.08, 1.0));
    vmsg1(g_output, "setTextColor:", make_color(0.36, 0.96, 0.62, 1.0));
    vmsg1(g_output, "setFont:", make_mono_font(13.0, 0.0));
    vmsg1_b(g_output, "setEditable:", false);
    vmsg1_f(msg0(g_output, "layer"), "setCornerRadius:", 14.0);
    vmsg1(root, "addSubview:", g_output);
    pin_eq(msg0(g_output, "topAnchor"), msg0(qrow, "bottomAnchor"), 10.0);
    pin_eq(msg0(g_output, "leadingAnchor"), msg0(safe, "leadingAnchor"), 14.0);
    pin_eq(msg0(g_output, "trailingAnchor"), msg0(safe, "trailingAnchor"), -14.0);
    pin_eq(msg0(g_output, "bottomAnchor"), msg0(in_row, "topAnchor"), -10.0);

    struct utsname un;
    uname(&un);
    char banner[256];
    snprintf(banner, sizeof(banner), "iOS 27.0 (24A434) Native ARM64 Terminal\n%s %s %s\n",
             un.sysname, un.release, un.machine);
    append_text(banner);
    run_shell_cmd("gpu");
}

IOS27_DEFINE_APP_BOILERPLATE(term, "IOS27TerminalViewController")

int main(int argc, char *argv[]) {
    setvbuf(stderr, NULL, _IONBF, 0);
    Class vc_cls = objc_allocateClassPair(objc_getClass("UIViewController"), "IOS27TerminalViewController", 0);
    class_addMethod(vc_cls, sel_registerName("viewDidLoad"), (IMP)vc_view_did_load, "v@:");
    class_addMethod(vc_cls, sel_registerName("onQuickCmd:"), (IMP)on_quick_cmd, "v@:@");
    class_addMethod(vc_cls, sel_registerName("onRunInput:"), (IMP)on_run_input, "v@:@");
    objc_registerClassPair(vc_cls);
    return term_run_app(argc, argv, "IOS27TerminalSceneDelegate", "IOS27TerminalAppDelegate");
}
