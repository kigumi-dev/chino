#include <gtk/gtk.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Kigumi-exported entry points for the plain GTK4 backend. */
extern int32_t kg_chino_gtk_activate(void *ud);
extern int32_t kg_chino_gtk_render(void *ud);
extern void kg_chino_gtk_event(void *ud, int64_t node, int32_t kind, int64_t iparam, const char *text);

typedef struct {
    void *ud;
    int64_t node;
} EventData;

static GApplication *g_app = NULL;
static void *g_ud = NULL;
static int g_sync_depth = 0;
static bool g_render_pending = false;
static bool g_closed = false;
static guint g_idle_id = 0;

static inline bool syncing(void) {
    return g_sync_depth > 0;
}

/* ------------------------------------------------------------------------- */
/* Application loop and scheduling                                            */
/* ------------------------------------------------------------------------- */

static void app_activate(GApplication *app, gpointer user_data) {
    (void)app;
    kg_chino_gtk_activate(user_data);
}

static void idle_render(gpointer data) {
    g_idle_id = 0;
    g_render_pending = false;
    if (!g_closed) {
        kg_chino_gtk_render(data);
    }
}

void kg_gtk_schedule(void *ud) {
    if (g_closed || g_render_pending) {
        return;
    }
    g_render_pending = true;
    g_idle_id = g_idle_add_once(idle_render, ud);
}

void kg_gtk_sync_begin(void) {
    g_sync_depth++;
}

void kg_gtk_sync_end(void) {
    if (g_sync_depth > 0) {
        g_sync_depth--;
    }
}

int32_t kg_gtk_run(void *ud) {
    if (g_idle_id != 0) {
        g_source_remove(g_idle_id);
        g_idle_id = 0;
    }
    GtkApplication *app = gtk_application_new("dev.kigumi.chino", G_APPLICATION_DEFAULT_FLAGS);
    if (!app) {
        g_closed = true;
        g_render_pending = false;
        return 1;
    }
    g_app = G_APPLICATION(app);
    g_ud = ud;
    g_sync_depth = 0;
    g_render_pending = false;
    g_closed = false;
    g_signal_connect(app, "activate", G_CALLBACK(app_activate), ud);

    char arg0[] = "chino";
    char *argv[] = {arg0, NULL};
    int status = g_application_run(G_APPLICATION(app), 1, argv);

    g_closed = true;
    if (g_idle_id != 0) {
        g_source_remove(g_idle_id);
        g_idle_id = 0;
    }
    g_render_pending = false;
    g_app = NULL;
    g_ud = NULL;
    g_object_unref(app);
    return (int32_t)status;
}

/* ------------------------------------------------------------------------- */
/* Window                                                                     */
/* ------------------------------------------------------------------------- */

static gboolean window_close_request(GtkWindow *win, gpointer user_data) {
    (void)win;
    (void)user_data;
    /* Stop the default destroy handler; Kigumi tears the tree down after the
     * main loop returns so widget refcounts stay well defined. */
    g_closed = true;
    if (g_app) {
        g_application_quit(g_app);
    }
    return TRUE;
}

void *kg_gtk_window_new(void) {
    if (!g_app) {
        return NULL;
    }
    GtkWidget *win = gtk_application_window_new(GTK_APPLICATION(g_app));
    if (!win) {
        return NULL;
    }
    g_object_ref_sink(win);
    g_signal_connect(win, "close-request", G_CALLBACK(window_close_request), NULL);
    return win;
}

void kg_gtk_window_set_title(void *win, const char *utf8) {
    if (!win) {
        return;
    }
    gtk_window_set_title(GTK_WINDOW(win), utf8 ? utf8 : "");
}

void kg_gtk_window_set_content(void *win, void *child) {
    if (!win) {
        return;
    }
    gtk_window_set_child(GTK_WINDOW(win), child ? GTK_WIDGET(child) : NULL);
}

void kg_gtk_window_present(void *win) {
    if (!win) {
        return;
    }
    gtk_window_present(GTK_WINDOW(win));
}

void kg_gtk_window_free(void *win) {
    if (!win) {
        return;
    }
    gtk_window_destroy(GTK_WINDOW(win));
    g_object_unref(win);
}

/* ------------------------------------------------------------------------- */
/* Box (also used as Column / Row / List / Fragment / container)             */
/* ------------------------------------------------------------------------- */

static GtkWidget *box_child_at(GtkWidget *box, int32_t pos) {
    GtkWidget *child = gtk_widget_get_first_child(box);
    while (child && pos > 0) {
        child = gtk_widget_get_next_sibling(child);
        pos--;
    }
    return child;
}

static int32_t box_child_index(GtkWidget *box, GtkWidget *child) {
    int32_t index = 0;
    for (GtkWidget *c = gtk_widget_get_first_child(box); c; c = gtk_widget_get_next_sibling(c)) {
        if (c == child) {
            return index;
        }
        index++;
    }
    return -1;
}

static int32_t box_child_count(GtkWidget *box) {
    int32_t count = 0;
    for (GtkWidget *c = gtk_widget_get_first_child(box); c; c = gtk_widget_get_next_sibling(c)) {
        count++;
    }
    return count;
}

static void box_apply_child_align(GtkWidget *box, GtkWidget *child) {
    const int32_t align = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(box), "chino-align"));
    if (gtk_orientable_get_orientation(GTK_ORIENTABLE(box)) == GTK_ORIENTATION_VERTICAL) {
        if (align == 1) {
            gtk_widget_set_halign(child, GTK_ALIGN_CENTER);
        } else if (align == 2) {
            gtk_widget_set_halign(child, GTK_ALIGN_END);
        } else {
            gtk_widget_set_halign(child, GTK_ALIGN_FILL);
        }
    } else {
        if (align == 1) {
            gtk_widget_set_valign(child, GTK_ALIGN_CENTER);
        } else if (align == 2) {
            gtk_widget_set_valign(child, GTK_ALIGN_END);
        } else {
            gtk_widget_set_valign(child, GTK_ALIGN_FILL);
        }
    }
}

static void box_insert_at(GtkWidget *box, GtkWidget *child, int32_t pos) {
    if (pos <= 0) {
        gtk_box_prepend(GTK_BOX(box), child);
    } else {
        GtkWidget *prev = box_child_at(box, pos - 1);
        if (prev) {
            gtk_box_insert_child_after(GTK_BOX(box), child, prev);
        } else {
            gtk_box_append(GTK_BOX(box), child);
        }
    }
    box_apply_child_align(box, child);
}

void *kg_gtk_box_new(int32_t vertical, int32_t spacing) {
    GtkWidget *box = gtk_box_new(vertical ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL, spacing);
    g_object_ref_sink(box);
    return box;
}

void kg_gtk_box_append(void *box, void *child) {
    if (!box || !child) {
        return;
    }
    GtkWidget *b = GTK_WIDGET(box);
    GtkWidget *c = GTK_WIDGET(child);
    gtk_box_append(GTK_BOX(b), c);
    box_apply_child_align(b, c);
}

void kg_gtk_box_insert(void *box, void *child, int32_t pos) {
    if (!box || !child) {
        return;
    }
    box_insert_at(GTK_WIDGET(box), GTK_WIDGET(child), pos);
}

void kg_gtk_box_remove(void *box, void *child) {
    if (!box || !child) {
        return;
    }
    GtkWidget *b = GTK_WIDGET(box);
    GtkWidget *c = GTK_WIDGET(child);
    if (gtk_widget_get_parent(c) == b) {
        gtk_box_remove(GTK_BOX(b), c);
    }
}

void kg_gtk_box_reorder(void *box, void *child, int32_t pos) {
    if (!box || !child) {
        return;
    }
    GtkWidget *b = GTK_WIDGET(box);
    GtkWidget *c = GTK_WIDGET(child);
    const int32_t current = box_child_index(b, c);
    if (current < 0) {
        box_insert_at(b, c, pos);
        return;
    }
    const int32_t count = box_child_count(b);
    int32_t target = pos <= 0 ? 0 : pos;
    if (target >= count) {
        target = count - 1;
    }
    if (current == target) {
        return;
    }
    GtkWidget *sibling = NULL;
    if (target > 0) {
        int32_t want = target - 1;
        for (GtkWidget *candidate = gtk_widget_get_first_child(b);
             candidate;
             candidate = gtk_widget_get_next_sibling(candidate)) {
            if (candidate == c) {
                continue;
            }
            if (want == 0) {
                sibling = candidate;
                break;
            }
            want--;
        }
    }
    gtk_box_reorder_child_after(GTK_BOX(b), c, sibling);
}

/* Extension beyond the minimum contract: apply BoxProps/ListProps spacing. */
void kg_gtk_box_set_spacing(void *box, int32_t spacing) {
    if (!box) {
        return;
    }
    gtk_box_set_spacing(GTK_BOX(box), spacing);
}

void kg_gtk_box_set_vertical(void *box, int32_t vertical) {
    if (!box) {
        return;
    }
    GtkWidget *b = GTK_WIDGET(box);
    const GtkOrientation orientation = vertical ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL;
    if (gtk_orientable_get_orientation(GTK_ORIENTABLE(b)) != orientation) {
        gtk_orientable_set_orientation(GTK_ORIENTABLE(b), orientation);
    }
}

void kg_gtk_box_set_align(void *box, int32_t align) {
    if (!box) {
        return;
    }
    GtkWidget *b = GTK_WIDGET(box);
    g_object_set_data(G_OBJECT(b), "chino-align", GINT_TO_POINTER(align));
    for (GtkWidget *child = gtk_widget_get_first_child(b);
         child;
         child = gtk_widget_get_next_sibling(child)) {
        box_apply_child_align(b, child);
    }
}

void kg_gtk_box_set_margin(void *box, int32_t margin) {
    if (!box) {
        return;
    }
    const int32_t value = margin < 0 ? 0 : margin;
    GtkWidget *b = GTK_WIDGET(box);
    gtk_widget_set_margin_top(b, value);
    gtk_widget_set_margin_bottom(b, value);
    gtk_widget_set_margin_start(b, value);
    gtk_widget_set_margin_end(b, value);
}

/* ------------------------------------------------------------------------- */
/* Scrolled                                                                   */
/* ------------------------------------------------------------------------- */

void *kg_gtk_scrolled_new(void) {
    GtkWidget *scroll = gtk_scrolled_window_new();
    g_object_ref_sink(scroll);
    return scroll;
}

void kg_gtk_scrolled_set_child(void *scroll, void *child) {
    if (!scroll) {
        return;
    }
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), child ? GTK_WIDGET(child) : NULL);
}

/* Extension: ScrolledProps.vertical. */
void kg_gtk_scrolled_set_vertical(void *scroll, int32_t vertical) {
    if (!scroll) {
        return;
    }
    GtkScrolledWindow *sw = GTK_SCROLLED_WINDOW(scroll);
    if (vertical) {
        gtk_scrolled_window_set_policy(sw, GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    } else {
        gtk_scrolled_window_set_policy(sw, GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
    }
}

/* ------------------------------------------------------------------------- */
/* Label                                                                      */
/* ------------------------------------------------------------------------- */

void *kg_gtk_label_new(const char *utf8) {
    GtkWidget *label = gtk_label_new(utf8 ? utf8 : "");
    g_object_ref_sink(label);
    return label;
}

void kg_gtk_label_set_text(void *label, const char *utf8) {
    if (!label) {
        return;
    }
    gtk_label_set_text(GTK_LABEL(label), utf8 ? utf8 : "");
}

/* ------------------------------------------------------------------------- */
/* Button                                                                     */
/* ------------------------------------------------------------------------- */

void *kg_gtk_button_new(const char *utf8) {
    GtkWidget *btn = gtk_button_new_with_label(utf8 ? utf8 : "");
    g_object_ref_sink(btn);
    return btn;
}

void kg_gtk_button_set_label(void *btn, const char *utf8) {
    if (!btn) {
        return;
    }
    gtk_button_set_label(GTK_BUTTON(btn), utf8 ? utf8 : "");
}

void kg_gtk_button_set_style(void *btn, int32_t style) {
    if (!btn) {
        return;
    }
    GtkWidget *w = GTK_WIDGET(btn);
    gtk_widget_remove_css_class(w, "suggested-action");
    gtk_widget_remove_css_class(w, "destructive-action");
    gtk_widget_remove_css_class(w, "flat");
    switch (style) {
    case 1:
        gtk_widget_add_css_class(w, "suggested-action");
        break;
    case 2:
        gtk_widget_add_css_class(w, "destructive-action");
        break;
    case 3:
        gtk_widget_add_css_class(w, "flat");
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------------- */
/* Generic widget properties and events                                       */
/* ------------------------------------------------------------------------- */

void kg_gtk_widget_set_visible(void *w, int32_t visible) {
    if (!w) {
        return;
    }
    gtk_widget_set_visible(GTK_WIDGET(w), visible != 0);
}

void kg_gtk_widget_set_enabled(void *w, int32_t enabled) {
    if (!w) {
        return;
    }
    gtk_widget_set_sensitive(GTK_WIDGET(w), enabled != 0);
}

void kg_gtk_widget_free(void *w) {
    if (!w) {
        return;
    }
    g_object_unref(w);
}

static void event_data_free(gpointer data, GClosure *closure) {
    (void)closure;
    g_free(data);
}

static void connect_event(void *instance, const char *signal, GCallback cb, void *ud, int64_t node) {
    EventData *ev = g_new0(EventData, 1);
    ev->ud = ud;
    ev->node = node;
    g_signal_connect_data(G_OBJECT(instance), signal, cb, ev, event_data_free, 0);
}

static void on_button_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    if (syncing() || g_closed) {
        return;
    }
    EventData *ev = user_data;
    kg_chino_gtk_event(ev->ud, ev->node, 0, 0, NULL);
}

void kg_gtk_button_on_click(void *btn, void *ud, int64_t node) {
    if (!btn) {
        return;
    }
    connect_event(btn, "clicked", G_CALLBACK(on_button_clicked), ud, node);
}

/* ------------------------------------------------------------------------- */
/* Entry / TextField                                                          */
/* ------------------------------------------------------------------------- */

void *kg_gtk_entry_new(const char *utf8, const char *placeholder) {
    GtkWidget *entry = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(entry), utf8 ? utf8 : "");
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), placeholder ? placeholder : "");
    g_object_ref_sink(entry);
    return entry;
}

void kg_gtk_entry_set_text(void *entry, const char *utf8) {
    if (!entry) {
        return;
    }
    gtk_editable_set_text(GTK_EDITABLE(entry), utf8 ? utf8 : "");
}

const char *kg_gtk_entry_text(void *entry) {
    if (!entry) {
        return "";
    }
    return gtk_editable_get_text(GTK_EDITABLE(entry));
}

void kg_gtk_entry_set_placeholder(void *entry, const char *utf8) {
    if (!entry) {
        return;
    }
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), utf8 ? utf8 : "");
}

static void on_entry_changed(GtkEditable *editable, gpointer user_data) {
    if (syncing() || g_closed) {
        return;
    }
    EventData *ev = user_data;
    const char *text = gtk_editable_get_text(editable);
    kg_chino_gtk_event(ev->ud, ev->node, 1, 0, text);
}

void kg_gtk_entry_on_change(void *entry, void *ud, int64_t node) {
    if (!entry) {
        return;
    }
    connect_event(entry, "changed", G_CALLBACK(on_entry_changed), ud, node);
}

/* ------------------------------------------------------------------------- */
/* CheckButton / Checkbox                                                     */
/* ------------------------------------------------------------------------- */

void *kg_gtk_check_new(const char *utf8, int32_t active) {
    GtkWidget *check = gtk_check_button_new_with_label(utf8 ? utf8 : "");
    gtk_check_button_set_active(GTK_CHECK_BUTTON(check), active != 0);
    g_object_ref_sink(check);
    return check;
}

void kg_gtk_check_set_active(void *check, int32_t active) {
    if (!check) {
        return;
    }
    gtk_check_button_set_active(GTK_CHECK_BUTTON(check), active != 0);
}

int32_t kg_gtk_check_active(void *check) {
    if (!check) {
        return 0;
    }
    return gtk_check_button_get_active(GTK_CHECK_BUTTON(check)) ? 1 : 0;
}

void kg_gtk_check_set_label(void *check, const char *utf8) {
    if (!check) {
        return;
    }
    gtk_check_button_set_label(GTK_CHECK_BUTTON(check), utf8 ? utf8 : "");
}

static void on_check_toggled(GtkCheckButton *check, gpointer user_data) {
    if (syncing() || g_closed) {
        return;
    }
    EventData *ev = user_data;
    int64_t active = gtk_check_button_get_active(check) ? 1 : 0;
    kg_chino_gtk_event(ev->ud, ev->node, 2, active, NULL);
}

void kg_gtk_check_on_toggle(void *check, void *ud, int64_t node) {
    if (!check) {
        return;
    }
    connect_event(check, "toggled", G_CALLBACK(on_check_toggled), ud, node);
}

/* ------------------------------------------------------------------------- */
/* StatusPage: a vertical box with title + description labels                 */
/* ------------------------------------------------------------------------- */

void *kg_gtk_status_new(void) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *title = gtk_label_new("");
    gtk_widget_add_css_class(title, "title-1");
    gtk_widget_set_halign(title, GTK_ALIGN_CENTER);
    gtk_label_set_wrap(GTK_LABEL(title), TRUE);
    GtkWidget *desc = gtk_label_new("");
    gtk_widget_add_css_class(desc, "dim-label");
    gtk_widget_set_halign(desc, GTK_ALIGN_CENTER);
    gtk_label_set_wrap(GTK_LABEL(desc), TRUE);
    gtk_label_set_justify(GTK_LABEL(desc), GTK_JUSTIFY_CENTER);
    gtk_box_append(GTK_BOX(box), title);
    gtk_box_append(GTK_BOX(box), desc);
    g_object_ref_sink(box);
    return box;
}

void kg_gtk_status_set_title(void *page, const char *utf8) {
    if (!page) {
        return;
    }
    GtkWidget *title = gtk_widget_get_first_child(GTK_WIDGET(page));
    if (title && GTK_IS_LABEL(title)) {
        gtk_label_set_text(GTK_LABEL(title), utf8 ? utf8 : "");
    }
}

void kg_gtk_status_set_description(void *page, const char *utf8) {
    if (!page) {
        return;
    }
    GtkWidget *title = gtk_widget_get_first_child(GTK_WIDGET(page));
    GtkWidget *desc = title ? gtk_widget_get_next_sibling(title) : NULL;
    if (desc && GTK_IS_LABEL(desc)) {
        gtk_label_set_text(GTK_LABEL(desc), utf8 ? utf8 : "");
    }
}

/* ------------------------------------------------------------------------- */
/* Progress                                                                   */
/* ------------------------------------------------------------------------- */

void *kg_gtk_progress_new(void) {
    GtkWidget *bar = gtk_progress_bar_new();
    g_object_ref_sink(bar);
    return bar;
}

void kg_gtk_progress_set_fraction(void *bar, double fraction) {
    if (!bar) {
        return;
    }
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(bar), fraction);
}

/* ------------------------------------------------------------------------- */
/* Separator                                                                  */
/* ------------------------------------------------------------------------- */

void *kg_gtk_separator_new(void) {
    GtkWidget *sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    g_object_ref_sink(sep);
    return sep;
}
