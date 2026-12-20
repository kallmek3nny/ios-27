/* Native ARM64 iOS 27 Calculator (org.ios27.calculator).
 *
 * Authentic dark OLED iOS Calculator with Standard + Scientific mode toggle,
 * live expression history line, chained operations, backspace, and full math functions.
 */
#include "ios27_uikit_common.h"

enum {
    KEY_0 = 0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9,
    KEY_DOT = 10, KEY_AC = 11, KEY_SIGN = 12, KEY_PCT = 13, KEY_BACK = 14,
    KEY_DIV = 20, KEY_MUL = 21, KEY_SUB = 22, KEY_ADD = 23, KEY_EQ = 24,
    KEY_SIN = 30, KEY_COS = 31, KEY_TAN = 32, KEY_SQRT = 33,
    KEY_SQ = 34, KEY_LN = 35, KEY_PI = 36, KEY_INV = 37, KEY_SCI_TOGGLE = 38
};

static id g_display = nil;
static id g_expr = nil;
static id g_sci_row1 = nil;
static id g_sci_row2 = nil;
static bool g_sci_visible = false;

static char g_input[64] = "0";
static char g_expr_str[96] = "";
static double g_acc = 0.0;
static int g_pending_op = 0;
static bool g_start_new = true;

static void fmt_number(double v, char *out, size_t n) {
    if (isnan(v) || isinf(v)) {
        snprintf(out, n, "Error");
        return;
    }
    if (fabs(v) < 1e-12) v = 0.0;
    snprintf(out, n, "%.10g", v);
}

static void refresh_display(void) {
    if (g_display) vmsg1(g_display, "setText:", nsstr(g_input));
    if (g_expr) vmsg1(g_expr, "setText:", nsstr(g_expr_str));
}

static double current_val(void) {
    return strtod(g_input, NULL);
}

static void apply_pending(void) {
    double cur = current_val();
    if (g_pending_op == KEY_ADD) g_acc += cur;
    else if (g_pending_op == KEY_SUB) g_acc -= cur;
    else if (g_pending_op == KEY_MUL) g_acc *= cur;
    else if (g_pending_op == KEY_DIV) g_acc = (cur == 0.0) ? NAN : (g_acc / cur);
    else g_acc = cur;
    fmt_number(g_acc, g_input, sizeof(g_input));
}

static const char *op_symbol(int op) {
    if (op == KEY_ADD) return "+";
    if (op == KEY_SUB) return "-";
    if (op == KEY_MUL) return "x";
    if (op == KEY_DIV) return "/";
    return "";
}

static void on_key_tap(id self, SEL _cmd, id sender) {
    (void)self; (void)_cmd;
    long k = lmsg0(sender, "tag");

    if (k == KEY_SCI_TOGGLE) {
        g_sci_visible = !g_sci_visible;
        if (g_sci_row1) vmsg1_b(g_sci_row1, "setHidden:", !g_sci_visible);
        if (g_sci_row2) vmsg1_b(g_sci_row2, "setHidden:", !g_sci_visible);
        return;
    }

    if (k >= KEY_0 && k <= KEY_9) {
        char d = (char)('0' + k);
        if (g_start_new || strcmp(g_input, "0") == 0 || strcmp(g_input, "Error") == 0) {
            g_input[0] = d; g_input[1] = '\0';
            g_start_new = false;
        } else if (strlen(g_input) < 16) {
            size_t l = strlen(g_input);
            g_input[l] = d; g_input[l + 1] = '\0';
        }
    } else if (k == KEY_DOT) {
        if (g_start_new || strcmp(g_input, "Error") == 0) {
            snprintf(g_input, sizeof(g_input), "0.");
            g_start_new = false;
        } else if (!strchr(g_input, '.') && strlen(g_input) < 16) {
            strcat(g_input, ".");
        }
    } else if (k == KEY_AC) {
        snprintf(g_input, sizeof(g_input), "0");
        g_expr_str[0] = '\0';
        g_acc = 0.0;
        g_pending_op = 0;
        g_start_new = true;
    } else if (k == KEY_BACK) {
        size_t l = strlen(g_input);
        if (!g_start_new && l > 1) {
            g_input[l - 1] = '\0';
            if (strcmp(g_input, "-") == 0) snprintf(g_input, sizeof(g_input), "0");
        } else {
            snprintf(g_input, sizeof(g_input), "0");
            g_start_new = true;
        }
    } else if (k == KEY_SIGN) {
        fmt_number(-current_val(), g_input, sizeof(g_input));
    } else if (k == KEY_PCT) {
        fmt_number(current_val() / 100.0, g_input, sizeof(g_input));
        g_start_new = true;
    } else if (k >= KEY_DIV && k <= KEY_ADD) {
        if (!g_start_new && g_pending_op) {
            apply_pending();
        } else {
            g_acc = current_val();
        }
        g_pending_op = (int)k;
        char tmp[48];
        fmt_number(g_acc, tmp, sizeof(tmp));
        snprintf(g_expr_str, sizeof(g_expr_str), "%s %s", tmp, op_symbol(g_pending_op));
        g_start_new = true;
    } else if (k == KEY_EQ) {
        if (g_pending_op) {
            char a_s[32], b_s[32];
            fmt_number(g_acc, a_s, sizeof(a_s));
            snprintf(b_s, sizeof(b_s), "%s", g_input);
            snprintf(g_expr_str, sizeof(g_expr_str), "%s %s %s =", a_s, op_symbol(g_pending_op), b_s);
            apply_pending();
            g_pending_op = 0;
            g_start_new = true;
        }
    } else if (k >= KEY_SIN && k <= KEY_INV) {
        double v = current_val();
        double res = v;
        if (k == KEY_SIN) res = sin(v * 3.14159265358979323846 / 180.0);
        else if (k == KEY_COS) res = cos(v * 3.14159265358979323846 / 180.0);
        else if (k == KEY_TAN) res = tan(v * 3.14159265358979323846 / 180.0);
        else if (k == KEY_SQRT) res = (v < 0.0) ? NAN : sqrt(v);
        else if (k == KEY_SQ) res = v * v;
        else if (k == KEY_LN) res = (v <= 0.0) ? NAN : log(v);
        else if (k == KEY_PI) res = 3.14159265358979323846;
        else if (k == KEY_INV) res = (v == 0.0) ? NAN : (1.0 / v);
        fmt_number(res, g_input, sizeof(g_input));
        g_start_new = true;
    }
    refresh_display();
}

static id make_key_row(id target, const char *labels[4], const int tags[4], const int styles[4], CGFloat h) {
    id row = make_stack(0, 12.0);
    vmsg1_i(row, "setDistribution:", 1 /* FillEqually */);
    id c_num = make_color(0.18, 0.19, 0.21, 1.0);
    id c_fn  = make_color(0.36, 0.37, 0.40, 1.0);
    id c_op  = make_color(1.00, 0.62, 0.04, 1.0);
    id c_sci = make_color(0.12, 0.15, 0.22, 1.0);
    id c_w   = make_color(1.0, 1.0, 1.0, 1.0);
    for (int i = 0; i < 4; i++) {
        id bg = (styles[i] == 2) ? c_op : (styles[i] == 1 ? c_fn : (styles[i] == 3 ? c_sci : c_num));
        CGFloat fs = (styles[i] == 3) ? 17.0 : 28.0;
        id b = make_button(labels[i], bg, c_w, fs, 0.35, h * 0.5, tags[i], target, "onKeyTap:");
        pin_const_eq(msg0(b, "heightAnchor"), h);
        vmsg1(row, "addArrangedSubview:", b);
    }
    return row;
}

static void vc_view_did_load(id self, SEL _cmd) {
    (void)_cmd;
    struct objc_super sup = { self, class_getSuperclass(object_getClass(self)) };
    ((void (*)(struct objc_super *, SEL))objc_msgSendSuper)(&sup, sel_registerName("viewDidLoad"));

    id root = msg0(self, "view");
    vmsg1(root, "setBackgroundColor:", make_color(0.0, 0.0, 0.0, 1.0));
    id safe = msg0(root, "safeAreaLayoutGuide");

    id top_bar = make_stack(0, 8.0);
    vmsg1(root, "addSubview:", top_bar);
    pin_eq(msg0(top_bar, "topAnchor"), msg0(safe, "topAnchor"), 10.0);
    pin_eq(msg0(top_bar, "leadingAnchor"), msg0(safe, "leadingAnchor"), 18.0);
    pin_eq(msg0(top_bar, "trailingAnchor"), msg0(safe, "trailingAnchor"), -18.0);

    id sci_btn = make_button("Scientific", make_color(0.14, 0.16, 0.20, 1.0),
                             make_color(1.0, 0.68, 0.18, 1.0), 14.0, 0.4, 16.0,
                             KEY_SCI_TOGGLE, self, "onKeyTap:");
    pin_const_eq(msg0(sci_btn, "widthAnchor"), 104.0);
    pin_const_eq(msg0(sci_btn, "heightAnchor"), 34.0);
    id title = make_label("Calculator", 15.0, 0.3, make_color(0.55, 0.57, 0.62, 1.0), 1, 2);
    vmsg1(top_bar, "addArrangedSubview:", sci_btn);
    vmsg1(top_bar, "addArrangedSubview:", title);

    id keypad = make_stack(1, 12.0);
    vmsg1(root, "addSubview:", keypad);
    pin_eq(msg0(keypad, "leadingAnchor"), msg0(safe, "leadingAnchor"), 16.0);
    pin_eq(msg0(keypad, "trailingAnchor"), msg0(safe, "trailingAnchor"), -16.0);
    pin_eq(msg0(keypad, "bottomAnchor"), msg0(safe, "bottomAnchor"), -18.0);

    g_expr = make_label("", 22.0, 0.0, make_color(0.56, 0.58, 0.62, 1.0), 1, 2);
    vmsg1(root, "addSubview:", g_expr);

    g_display = make_label("0", 68.0, -0.3, make_color(1.0, 1.0, 1.0, 1.0), 1, 2);
    vmsg1(g_display, "setFont:", make_mono_digits_font(68.0, -0.25));
    vmsg1_b(g_display, "setAdjustsFontSizeToFitWidth:", true);
    vmsg1_f(g_display, "setMinimumScaleFactor:", 0.4);
    vmsg1(root, "addSubview:", g_display);

    pin_eq(msg0(g_display, "leadingAnchor"), msg0(safe, "leadingAnchor"), 20.0);
    pin_eq(msg0(g_display, "trailingAnchor"), msg0(safe, "trailingAnchor"), -20.0);
    pin_eq(msg0(g_display, "bottomAnchor"), msg0(keypad, "topAnchor"), -18.0);
    pin_eq(msg0(g_expr, "leadingAnchor"), msg0(safe, "leadingAnchor"), 20.0);
    pin_eq(msg0(g_expr, "trailingAnchor"), msg0(safe, "trailingAnchor"), -20.0);
    pin_eq(msg0(g_expr, "bottomAnchor"), msg0(g_display, "topAnchor"), -4.0);

    const char *s1_l[4] = { "sin", "cos", "tan", "sqrt" };
    const int   s1_t[4] = { KEY_SIN, KEY_COS, KEY_TAN, KEY_SQRT };
    const int   s1_s[4] = { 3, 3, 3, 3 };
    g_sci_row1 = make_key_row(self, s1_l, s1_t, s1_s, 46.0);
    vmsg1_b(g_sci_row1, "setHidden:", true);
    vmsg1(keypad, "addArrangedSubview:", g_sci_row1);

    const char *s2_l[4] = { "x^2", "ln", "pi", "1/x" };
    const int   s2_t[4] = { KEY_SQ, KEY_LN, KEY_PI, KEY_INV };
    const int   s2_s[4] = { 3, 3, 3, 3 };
    g_sci_row2 = make_key_row(self, s2_l, s2_t, s2_s, 46.0);
    vmsg1_b(g_sci_row2, "setHidden:", true);
    vmsg1(keypad, "addArrangedSubview:", g_sci_row2);

    const char *r1_l[4] = { "AC", "+/-", "%", "/" };
    const int   r1_t[4] = { KEY_AC, KEY_SIGN, KEY_PCT, KEY_DIV };
    const int   r1_s[4] = { 1, 1, 1, 2 };
    vmsg1(keypad, "addArrangedSubview:", make_key_row(self, r1_l, r1_t, r1_s, 74.0));

    const char *r2_l[4] = { "7", "8", "9", "x" };
    const int   r2_t[4] = { KEY_7, KEY_8, KEY_9, KEY_MUL };
    const int   r2_s[4] = { 0, 0, 0, 2 };
    vmsg1(keypad, "addArrangedSubview:", make_key_row(self, r2_l, r2_t, r2_s, 74.0));

    const char *r3_l[4] = { "4", "5", "6", "-" };
    const int   r3_t[4] = { KEY_4, KEY_5, KEY_6, KEY_SUB };
    const int   r3_s[4] = { 0, 0, 0, 2 };
    vmsg1(keypad, "addArrangedSubview:", make_key_row(self, r3_l, r3_t, r3_s, 74.0));

    const char *r4_l[4] = { "1", "2", "3", "+" };
    const int   r4_t[4] = { KEY_1, KEY_2, KEY_3, KEY_ADD };
    const int   r4_s[4] = { 0, 0, 0, 2 };
    vmsg1(keypad, "addArrangedSubview:", make_key_row(self, r4_l, r4_t, r4_s, 74.0));

    const char *r5_l[4] = { "DEL", "0", ".", "=" };
    const int   r5_t[4] = { KEY_BACK, KEY_0, KEY_DOT, KEY_EQ };
    const int   r5_s[4] = { 1, 0, 0, 2 };
    vmsg1(keypad, "addArrangedSubview:", make_key_row(self, r5_l, r5_t, r5_s, 74.0));
}

IOS27_DEFINE_APP_BOILERPLATE(calc, "IOS27CalcViewController")

int main(int argc, char *argv[]) {
    setvbuf(stderr, NULL, _IONBF, 0);
    Class vc_cls = objc_allocateClassPair(objc_getClass("UIViewController"), "IOS27CalcViewController", 0);
    class_addMethod(vc_cls, sel_registerName("viewDidLoad"), (IMP)vc_view_did_load, "v@:");
    class_addMethod(vc_cls, sel_registerName("onKeyTap:"), (IMP)on_key_tap, "v@:@");
    objc_registerClassPair(vc_cls);
    return calc_run_app(argc, argv, "IOS27CalcSceneDelegate", "IOS27CalcAppDelegate");
}
