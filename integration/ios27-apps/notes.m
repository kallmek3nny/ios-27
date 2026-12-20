/* Native ARM64 iOS 27 Notes (org.ios27.notes).
 *
 * Persistent on-device Notes app with authentic yellow-accented iOS dark UI,
 * create/edit/delete notes stored in Documents/notes.plist inside the app container.
 */
#include "ios27_uikit_common.h"

static id g_vc = nil;
static id g_notes = nil; /* NSMutableArray of NSMutableDictionary {title, body, date} */
static id g_list_stack = nil;
static id g_editor_panel = nil;
static id g_title_field = nil;
static id g_body_view = nil;
static id g_count_lbl = nil;
static long g_editing_idx = -1;

static id notes_store_path(void) {
    return app_documents_path("notes.plist");
}

static void save_notes(void) {
    if (!g_notes) return;
    ((bool (*)(id, SEL, id, bool))objc_msgSend)(
        g_notes, sel_registerName("writeToFile:atomically:"), notes_store_path(), true);
}

static id make_note_dict(const char *title, const char *body, const char *date) {
    id d = msg0(msg0((id)objc_getClass("NSMutableDictionary"), "alloc"), "init");
    vmsg2(d, "setObject:forKey:", nsstr(title), nsstr("title"));
    vmsg2(d, "setObject:forKey:", nsstr(body), nsstr("body"));
    vmsg2(d, "setObject:forKey:", nsstr(date), nsstr("date"));
    return d;
}

static const char *now_stamp(char *buf, size_t n) {
    time_t t = time(NULL);
    struct tm tm_v;
    localtime_r(&t, &tm_v);
    strftime(buf, n, "%b %d, %H:%M", &tm_v);
    return buf;
}

static void load_notes(void) {
    id loaded = msg1((id)objc_getClass("NSMutableArray"), "arrayWithContentsOfFile:", notes_store_path());
    g_notes = msg0(msg0((id)objc_getClass("NSMutableArray"), "alloc"), "init");
    if (loaded) {
        unsigned long n = umsg0(loaded, "count");
        for (unsigned long i = 0; i < n; i++) {
            id item = msg1_u(loaded, "objectAtIndex:", i);
            id mut = msg0(item, "mutableCopy");
            if (mut) vmsg1(g_notes, "addObject:", mut);
        }
    }
    if (umsg0(g_notes, "count") == 0) {
        char ts[32];
        vmsg1(g_notes, "addObject:", make_note_dict(
            "Welcome to iOS 27 Notes",
            "Running natively on Galaxy S25+ via Darling + Adreno 830 Metal.\n\n"
            "Tap + New Note to write your own notes. Everything saves persistently right inside your iOS 27 container.",
            now_stamp(ts, sizeof(ts))));
        vmsg1(g_notes, "addObject:", make_note_dict(
            "Quick Tips",
            "- Hold VolUp + VolDown for 3s to return to One UI anytime\n"
            "- Open App Store for YouTube, Spotify, Discord, Games & native apps\n"
            "- Swipe down from top-right for iOS 27 Control Center",
            now_stamp(ts, sizeof(ts))));
        save_notes();
    }
}

static void rebuild_notes_list(void) {
    clear_stack(g_list_stack);
    unsigned long n = umsg0(g_notes, "count");
    char hdr[64];
    snprintf(hdr, sizeof(hdr), "%lu Note%s", n, n == 1 ? "" : "s");
    if (g_count_lbl) vmsg1(g_count_lbl, "setText:", nsstr(hdr));

    for (unsigned long i = 0; i < n; i++) {
        id d = msg1_u(g_notes, "objectAtIndex:", i);
        const char *title = cstr(msg1(d, "objectForKey:", nsstr("title")));
        const char *body  = cstr(msg1(d, "objectForKey:", nsstr("body")));
        const char *date  = cstr(msg1(d, "objectForKey:", nsstr("date")));

        id card = make_view(make_color(0.11, 0.12, 0.15, 1.0), 16.0);
        pin_const_eq(msg0(card, "heightAnchor"), 84.0);

        id col = make_stack(1, 4.0);
        vmsg1(card, "addSubview:", col);
        pin_eq(msg0(col, "leadingAnchor"), msg0(card, "leadingAnchor"), 14.0);
        pin_eq(msg0(col, "trailingAnchor"), msg0(card, "trailingAnchor"), -76.0);
        pin_eq(msg0(col, "centerYAnchor"), msg0(card, "centerYAnchor"), 0.0);

        id t_lbl = make_label((title && *title) ? title : "Untitled Note",
                              17.0, 0.5, make_color(1, 1, 1, 1), 1, 0);
        id d_lbl = make_label(date, 12.0, 0.3, make_color(0.95, 0.78, 0.20, 1.0), 1, 0);
        id b_lbl = make_label(body, 13.0, 0.0, make_color(0.62, 0.65, 0.72, 1.0), 1, 0);
        vmsg1(col, "addArrangedSubview:", t_lbl);
        vmsg1(col, "addArrangedSubview:", d_lbl);
        vmsg1(col, "addArrangedSubview:", b_lbl);

        id open_b = make_button("Edit", make_color(0.20, 0.18, 0.10, 1.0),
                                make_color(0.98, 0.80, 0.22, 1.0), 14.0, 0.5, 14.0,
                                (long)i, g_vc, "onOpenNote:");
        vmsg1(card, "addSubview:", open_b);
        pin_eq(msg0(open_b, "trailingAnchor"), msg0(card, "trailingAnchor"), -12.0);
        pin_eq(msg0(open_b, "centerYAnchor"), msg0(card, "centerYAnchor"), 0.0);
        pin_const_eq(msg0(open_b, "widthAnchor"), 56.0);
        pin_const_eq(msg0(open_b, "heightAnchor"), 34.0);

        vmsg1(g_list_stack, "addArrangedSubview:", card);
    }
}

static void open_editor_for(long idx) {
    g_editing_idx = idx;
    if (idx >= 0 && (unsigned long)idx < umsg0(g_notes, "count")) {
        id d = msg1_u(g_notes, "objectAtIndex:", (unsigned long)idx);
        vmsg1(g_title_field, "setText:", msg1(d, "objectForKey:", nsstr("title")));
        vmsg1(g_body_view, "setText:", msg1(d, "objectForKey:", nsstr("body")));
    } else {
        vmsg1(g_title_field, "setText:", nsstr(""));
        vmsg1(g_body_view, "setText:", nsstr(""));
    }
    vmsg1_b(g_editor_panel, "setHidden:", false);
}

static void on_new_note(id self, SEL _cmd, id sender) {
    (void)self; (void)_cmd; (void)sender;
    open_editor_for(-1);
}

static void on_open_note(id self, SEL _cmd, id sender) {
    (void)self; (void)_cmd;
    open_editor_for(lmsg0(sender, "tag"));
}

static void on_editor_action(id self, SEL _cmd, id sender) {
    (void)self; (void)_cmd;
    long tag = lmsg0(sender, "tag");
    vmsg0(g_title_field, "resignFirstResponder");
    vmsg0(g_body_view, "resignFirstResponder");
    if (tag == 1) { /* Save */
        const char *title = cstr(msg0(g_title_field, "text"));
        const char *body  = cstr(msg0(g_body_view, "text"));
        char ts[32];
        now_stamp(ts, sizeof(ts));
        if ((title && *title) || (body && *body)) {
            const char *t_use = (title && *title) ? title : "Untitled Note";
            if (g_editing_idx >= 0 && (unsigned long)g_editing_idx < umsg0(g_notes, "count")) {
                id d = msg1_u(g_notes, "objectAtIndex:", (unsigned long)g_editing_idx);
                vmsg2(d, "setObject:forKey:", nsstr(t_use), nsstr("title"));
                vmsg2(d, "setObject:forKey:", nsstr(body), nsstr("body"));
                vmsg2(d, "setObject:forKey:", nsstr(ts), nsstr("date"));
            } else {
                id d = make_note_dict(t_use, body, ts);
                ((void (*)(id, SEL, id, unsigned long))objc_msgSend)(
                    g_notes, sel_registerName("insertObject:atIndex:"), d, 0UL);
            }
            save_notes();
        }
    } else if (tag == 2) { /* Delete */
        if (g_editing_idx >= 0 && (unsigned long)g_editing_idx < umsg0(g_notes, "count")) {
            vmsg1_u(g_notes, "removeObjectAtIndex:", (unsigned long)g_editing_idx);
            save_notes();
        }
    }
    vmsg1_b(g_editor_panel, "setHidden:", true);
    rebuild_notes_list();
}

static void vc_view_did_load(id self, SEL _cmd) {
    (void)_cmd;
    g_vc = self;
    struct objc_super sup = { self, class_getSuperclass(object_getClass(self)) };
    ((void (*)(struct objc_super *, SEL))objc_msgSendSuper)(&sup, sel_registerName("viewDidLoad"));

    load_notes();

    id root = msg0(self, "view");
    vmsg1(root, "setBackgroundColor:", make_color(0.05, 0.05, 0.07, 1.0));
    id safe = msg0(root, "safeAreaLayoutGuide");

    id hdr = make_stack(0, 10.0);
    vmsg1_i(hdr, "setAlignment:", 3);
    vmsg1(root, "addSubview:", hdr);
    pin_eq(msg0(hdr, "topAnchor"), msg0(safe, "topAnchor"), 12.0);
    pin_eq(msg0(hdr, "leadingAnchor"), msg0(safe, "leadingAnchor"), 18.0);
    pin_eq(msg0(hdr, "trailingAnchor"), msg0(safe, "trailingAnchor"), -18.0);

    id title_col = make_stack(1, 2.0);
    vmsg1(title_col, "addArrangedSubview:", make_label("Notes", 32.0, 0.62, make_color(1, 1, 1, 1), 1, 0));
    g_count_lbl = make_label("", 13.0, 0.3, make_color(0.98, 0.80, 0.22, 1.0), 1, 0);
    vmsg1(title_col, "addArrangedSubview:", g_count_lbl);

    id new_btn = make_button("+ New Note", make_color(0.95, 0.75, 0.14, 1.0),
                             make_color(0.08, 0.07, 0.04, 1.0), 14.0, 0.6, 18.0,
                             0, self, "onNewNote:");
    pin_const_eq(msg0(new_btn, "widthAnchor"), 112.0);
    pin_const_eq(msg0(new_btn, "heightAnchor"), 38.0);
    vmsg1(hdr, "addArrangedSubview:", title_col);
    vmsg1(hdr, "addArrangedSubview:", new_btn);

    id scroll = msg0(msg0((id)objc_getClass("UIScrollView"), "alloc"), "init");
    vmsg1_b(scroll, "setTranslatesAutoresizingMaskIntoConstraints:", false);
    vmsg1(root, "addSubview:", scroll);
    pin_eq(msg0(scroll, "topAnchor"), msg0(hdr, "bottomAnchor"), 14.0);
    pin_eq(msg0(scroll, "leadingAnchor"), msg0(safe, "leadingAnchor"), 0.0);
    pin_eq(msg0(scroll, "trailingAnchor"), msg0(safe, "trailingAnchor"), 0.0);
    pin_eq(msg0(scroll, "bottomAnchor"), msg0(root, "bottomAnchor"), 0.0);

    g_list_stack = make_stack(1, 10.0);
    vmsg1(scroll, "addSubview:", g_list_stack);
    id cg = msg0(scroll, "contentLayoutGuide");
    id fg = msg0(scroll, "frameLayoutGuide");
    pin_eq(msg0(g_list_stack, "topAnchor"), msg0(cg, "topAnchor"), 4.0);
    pin_eq(msg0(g_list_stack, "bottomAnchor"), msg0(cg, "bottomAnchor"), -24.0);
    pin_eq(msg0(g_list_stack, "leadingAnchor"), msg0(cg, "leadingAnchor"), 16.0);
    pin_eq(msg0(g_list_stack, "trailingAnchor"), msg0(cg, "trailingAnchor"), -16.0);
    pin_eq(msg0(g_list_stack, "widthAnchor"), msg0(fg, "widthAnchor"), -32.0);

    /* Full-screen note editor overlay */
    g_editor_panel = make_view(make_color(0.06, 0.06, 0.08, 1.0), 0.0);
    vmsg1_b(g_editor_panel, "setHidden:", true);
    vmsg1(root, "addSubview:", g_editor_panel);
    pin_edges(g_editor_panel, root, 0.0);

    id ebar = make_stack(0, 10.0);
    vmsg1(g_editor_panel, "addSubview:", ebar);
    pin_eq(msg0(ebar, "topAnchor"), msg0(safe, "topAnchor"), 10.0);
    pin_eq(msg0(ebar, "leadingAnchor"), msg0(safe, "leadingAnchor"), 16.0);
    pin_eq(msg0(ebar, "trailingAnchor"), msg0(safe, "trailingAnchor"), -16.0);

    id cancel_b = make_button("Cancel", make_color(0.16, 0.17, 0.21, 1.0), make_color(1, 1, 1, 1),
                              14.0, 0.4, 14.0, 0, self, "onEditorAction:");
    id del_b    = make_button("Delete", make_color(0.32, 0.12, 0.14, 1.0), make_color(1.0, 0.45, 0.45, 1.0),
                              14.0, 0.4, 14.0, 2, self, "onEditorAction:");
    id save_b   = make_button("Save", make_color(0.95, 0.75, 0.14, 1.0), make_color(0.08, 0.07, 0.04, 1.0),
                              14.0, 0.6, 14.0, 1, self, "onEditorAction:");
    pin_const_eq(msg0(cancel_b, "heightAnchor"), 36.0);
    pin_const_eq(msg0(del_b, "heightAnchor"), 36.0);
    pin_const_eq(msg0(save_b, "heightAnchor"), 36.0);
    vmsg1_i(ebar, "setDistribution:", 1);
    vmsg1(ebar, "addArrangedSubview:", cancel_b);
    vmsg1(ebar, "addArrangedSubview:", del_b);
    vmsg1(ebar, "addArrangedSubview:", save_b);

    g_title_field = msg0(msg0((id)objc_getClass("UITextField"), "alloc"), "init");
    vmsg1_b(g_title_field, "setTranslatesAutoresizingMaskIntoConstraints:", false);
    vmsg1(g_title_field, "setBackgroundColor:", make_color(0.11, 0.12, 0.15, 1.0));
    vmsg1(g_title_field, "setTextColor:", make_color(1, 1, 1, 1));
    vmsg1(g_title_field, "setFont:", make_font(22.0, 0.55));
    vmsg1(g_title_field, "setPlaceholder:", nsstr("  Note title..."));
    vmsg1_f(msg0(g_title_field, "layer"), "setCornerRadius:", 12.0);
    vmsg1(g_editor_panel, "addSubview:", g_title_field);
    pin_eq(msg0(g_title_field, "topAnchor"), msg0(ebar, "bottomAnchor"), 14.0);
    pin_eq(msg0(g_title_field, "leadingAnchor"), msg0(safe, "leadingAnchor"), 16.0);
    pin_eq(msg0(g_title_field, "trailingAnchor"), msg0(safe, "trailingAnchor"), -16.0);
    pin_const_eq(msg0(g_title_field, "heightAnchor"), 46.0);

    g_body_view = msg0(msg0((id)objc_getClass("UITextView"), "alloc"), "init");
    vmsg1_b(g_body_view, "setTranslatesAutoresizingMaskIntoConstraints:", false);
    vmsg1(g_body_view, "setBackgroundColor:", make_color(0.11, 0.12, 0.15, 1.0));
    vmsg1(g_body_view, "setTextColor:", make_color(0.92, 0.94, 0.98, 1.0));
    vmsg1(g_body_view, "setFont:", make_font(16.0, 0.0));
    vmsg1_f(msg0(g_body_view, "layer"), "setCornerRadius:", 14.0);
    vmsg1(g_editor_panel, "addSubview:", g_body_view);
    pin_eq(msg0(g_body_view, "topAnchor"), msg0(g_title_field, "bottomAnchor"), 12.0);
    pin_eq(msg0(g_body_view, "leadingAnchor"), msg0(safe, "leadingAnchor"), 16.0);
    pin_eq(msg0(g_body_view, "trailingAnchor"), msg0(safe, "trailingAnchor"), -16.0);
    pin_eq(msg0(g_body_view, "bottomAnchor"), msg0(safe, "bottomAnchor"), -18.0);

    rebuild_notes_list();
}

IOS27_DEFINE_APP_BOILERPLATE(notes, "IOS27NotesViewController")

int main(int argc, char *argv[]) {
    setvbuf(stderr, NULL, _IONBF, 0);
    Class vc_cls = objc_allocateClassPair(objc_getClass("UIViewController"), "IOS27NotesViewController", 0);
    class_addMethod(vc_cls, sel_registerName("viewDidLoad"), (IMP)vc_view_did_load, "v@:");
    class_addMethod(vc_cls, sel_registerName("onNewNote:"), (IMP)on_new_note, "v@:@");
    class_addMethod(vc_cls, sel_registerName("onOpenNote:"), (IMP)on_open_note, "v@:@");
    class_addMethod(vc_cls, sel_registerName("onEditorAction:"), (IMP)on_editor_action, "v@:@");
    objc_registerClassPair(vc_cls);
    return notes_run_app(argc, argv, "IOS27NotesSceneDelegate", "IOS27NotesAppDelegate");
}
