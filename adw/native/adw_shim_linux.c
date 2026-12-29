#include <adwaita.h>
#include <gtk/gtk.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Kigumi-exported entry points (see docs/agent-memo/design_2026-12-17.md §6). */
extern int32_t kg_chino_adw_activate(void *ud);
extern int32_t kg_chino_adw_render(void *ud);
extern int32_t kg_chino_adw_can_close(void *ud);
extern void kg_chino_adw_event(void *ud, int64_t node, int32_t kind, int64_t iparam, const char *text);

typedef struct {
    void *ud;
    int64_t node;
} EventData;

static GApplication *g_app = NULL;
static void *g_ud = NULL;
static void *g_prepared_ud = NULL;
static int g_sync_depth = 0;
static guint g_render_source = 0;
static GMutex g_schedule_lock;
static bool g_closed = false;
static int g_window_width = 800;
static int g_window_height = 600;
static GtkWidget *g_main_window = NULL;

static inline bool syncing(void) {
    return g_sync_depth > 0;
}

/* ------------------------------------------------------------------------- */
/* Application loop and scheduling                                            */
/* ------------------------------------------------------------------------- */

static void app_activate(GApplication *app, gpointer user_data) {
    (void)app;
    kg_chino_adw_activate(user_data);
}

static gboolean idle_render(gpointer data) {
    g_mutex_lock(&g_schedule_lock);
    g_render_source = 0;
    bool active = !g_closed && data == g_ud;
    g_mutex_unlock(&g_schedule_lock);
    if (active) {
        kg_chino_adw_render(data);
    }
    return G_SOURCE_REMOVE;
}

void kg_adw_schedule(void *ud) {
    g_mutex_lock(&g_schedule_lock);
    if (!g_closed && ud && ud == g_ud && !g_render_source) {
        g_render_source = g_idle_add(idle_render, ud);
    }
    g_mutex_unlock(&g_schedule_lock);
}

void kg_adw_prepare(void *ud) {
    g_prepared_ud = ud;
}

void *kg_adw_current_state(void) {
    return g_prepared_ud ? g_prepared_ud : g_ud;
}

void kg_adw_sync_begin(void) {
    g_sync_depth++;
}

void kg_adw_sync_end(void) {
    if (g_sync_depth > 0) {
        g_sync_depth--;
    }
}

int32_t kg_adw_run(void *ud, const char *application_id, int32_t width, int32_t height) {
    if (g_app) {
        return -1;
    }
    if (!application_id || !g_application_id_is_valid(application_id)) {
        return -2;
    }
    AdwApplication *app = adw_application_new(application_id, G_APPLICATION_NON_UNIQUE);
    if (!app) {
        g_closed = true;
        return 1;
    }
    g_app = G_APPLICATION(app);
    g_sync_depth = 0;
    g_window_width = width;
    g_window_height = height;
    g_mutex_lock(&g_schedule_lock);
    g_ud = ud;
    g_render_source = 0;
    g_closed = false;
    g_mutex_unlock(&g_schedule_lock);
    g_signal_connect(app, "activate", G_CALLBACK(app_activate), ud);

    char arg0[] = "chino";
    char *argv[] = {arg0, NULL};
    int status = g_application_run(G_APPLICATION(app), 1, argv);

    g_mutex_lock(&g_schedule_lock);
    g_closed = true;
    g_ud = NULL;
    if (g_render_source) {
        g_source_remove(g_render_source);
        g_render_source = 0;
    }
    g_mutex_unlock(&g_schedule_lock);
    g_app = NULL;
    g_object_unref(app);
    return (int32_t)status;
}

/* ------------------------------------------------------------------------- */
/* Window                                                                     */
/* ------------------------------------------------------------------------- */

static gboolean window_close_request(GtkWindow *win, gpointer user_data) {
    (void)user_data;
    if (g_app && g_ud && kg_chino_adw_can_close(g_ud)) {
        g_mutex_lock(&g_schedule_lock);
        g_closed = true;
        g_mutex_unlock(&g_schedule_lock);
        gtk_window_set_focus(win, NULL);
        g_application_quit(g_app);
    }
    return TRUE;
}

void *kg_adw_window_new(void) {
    if (!g_app) {
        return NULL;
    }
    GtkWidget *win = adw_application_window_new(GTK_APPLICATION(g_app));
    if (!win) {
        return NULL;
    }
    gtk_window_set_default_size(GTK_WINDOW(win), g_window_width, g_window_height);
    GtkWidget *toolbar = adw_toolbar_view_new();
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), adw_header_bar_new());
    adw_application_window_set_content(ADW_APPLICATION_WINDOW(win), toolbar);
    g_object_set_data(G_OBJECT(win), "chino-toolbar", toolbar);
    g_object_ref_sink(win);
    g_signal_connect(win, "close-request", G_CALLBACK(window_close_request), NULL);
    if (!g_main_window) {
        g_main_window = win;
    }
    return win;
}

void kg_adw_window_set_title(void *win, const char *utf8) {
    if (!win) {
        return;
    }
    gtk_window_set_title(GTK_WINDOW(win), utf8 ? utf8 : "");
}

void kg_adw_window_set_content(void *win, void *child) {
    if (!win) {
        return;
    }
    AdwToolbarView *toolbar = ADW_TOOLBAR_VIEW(g_object_get_data(G_OBJECT(win), "chino-toolbar"));
    if (!toolbar) {
        return;
    }
    adw_toolbar_view_set_content(toolbar, child ? GTK_WIDGET(child) : NULL);
}

void kg_adw_window_present(void *win) {
    if (!win) {
        return;
    }
    gtk_window_present(GTK_WINDOW(win));
}

void kg_adw_window_free(void *win) {
    if (!win) {
        return;
    }
    if (g_main_window == win) {
        g_main_window = NULL;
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
    if (!GTK_IS_BOX(box)) {
        return;
    }
    const int32_t align = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(box), "chino-align"));
    if (gtk_orientable_get_orientation(GTK_ORIENTABLE(box)) == GTK_ORIENTATION_VERTICAL) {
        if (align == 0) {
            gtk_widget_set_halign(child, GTK_ALIGN_START);
        } else if (align == 1) {
            gtk_widget_set_halign(child, GTK_ALIGN_CENTER);
        } else if (align == 2) {
            gtk_widget_set_halign(child, GTK_ALIGN_END);
        } else {
            gtk_widget_set_halign(child, GTK_ALIGN_FILL);
        }
    } else {
        if (align == 0) {
            gtk_widget_set_valign(child, GTK_ALIGN_START);
        } else if (align == 1) {
            gtk_widget_set_valign(child, GTK_ALIGN_CENTER);
        } else if (align == 2) {
            gtk_widget_set_valign(child, GTK_ALIGN_END);
        } else {
            gtk_widget_set_valign(child, GTK_ALIGN_FILL);
        }
    }
}

static void box_insert_at(GtkWidget *box, GtkWidget *child, int32_t pos) {
    if (GTK_IS_PANED(box)) {
        GtkPaned *pane = GTK_PANED(box);
        if (gtk_paned_get_start_child(pane) == child) {
            gtk_paned_set_start_child(pane, NULL);
        }
        if (gtk_paned_get_end_child(pane) == child) {
            gtk_paned_set_end_child(pane, NULL);
        }
        if (pos <= 0) {
            gtk_paned_set_start_child(pane, child);
        } else {
            gtk_paned_set_end_child(pane, child);
        }
        return;
    }
    if (!GTK_IS_BOX(box)) {
        return;
    }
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

void *kg_adw_box_new(int32_t vertical, int32_t spacing) {
    GtkWidget *box = gtk_box_new(vertical ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL, spacing);
    g_object_set_data(G_OBJECT(box), "chino-align", GINT_TO_POINTER(3));
    g_object_ref_sink(box);
    return box;
}

void kg_adw_box_append(void *box, void *child) {
    if (!box || !child) {
        return;
    }
    GtkWidget *b = GTK_WIDGET(box);
    GtkWidget *c = GTK_WIDGET(child);
    if (GTK_IS_PANED(b)) {
        if (gtk_paned_get_start_child(GTK_PANED(b)) == NULL) {
            gtk_paned_set_start_child(GTK_PANED(b), c);
        } else {
            gtk_paned_set_end_child(GTK_PANED(b), c);
        }
        return;
    }
    if (!GTK_IS_BOX(b)) {
        return;
    }
    gtk_box_append(GTK_BOX(b), c);
    box_apply_child_align(b, c);
}

void kg_adw_box_insert(void *box, void *child, int32_t pos) {
    if (!box || !child) {
        return;
    }
    box_insert_at(GTK_WIDGET(box), GTK_WIDGET(child), pos);
}

void kg_adw_box_remove(void *box, void *child) {
    if (!box || !child) {
        return;
    }
    GtkWidget *b = GTK_WIDGET(box);
    GtkWidget *c = GTK_WIDGET(child);
    GtkRoot *root = gtk_widget_get_root(c);
    if (root) {
        GtkWidget *focus = gtk_root_get_focus(root);
        if (focus && (focus == c || gtk_widget_is_ancestor(focus, c))) {
            gtk_root_set_focus(root, NULL);
        }
    }
    if (GTK_IS_PANED(b)) {
        GtkPaned *pane = GTK_PANED(b);
        if (gtk_paned_get_start_child(pane) == c) {
            gtk_paned_set_start_child(pane, NULL);
        }
        if (gtk_paned_get_end_child(pane) == c) {
            gtk_paned_set_end_child(pane, NULL);
        }
    } else if (GTK_IS_BOX(b) && gtk_widget_get_parent(c) == b) {
        gtk_box_remove(GTK_BOX(b), c);
    }
}

void kg_adw_box_reorder(void *box, void *child, int32_t pos) {
    if (!box || !child) {
        return;
    }
    GtkWidget *b = GTK_WIDGET(box);
    GtkWidget *c = GTK_WIDGET(child);
    if (GTK_IS_PANED(b)) {
        GtkPaned *pane = GTK_PANED(b);
        GtkWidget *current = pos == 0 ? gtk_paned_get_start_child(pane) : gtk_paned_get_end_child(pane);
        if (current != c) {
            box_insert_at(b, c, pos);
        }
        return;
    }
    if (!GTK_IS_BOX(b)) {
        return;
    }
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
void kg_adw_box_set_spacing(void *box, int32_t spacing) {
    if (!box || !GTK_IS_BOX(box)) {
        return;
    }
    gtk_box_set_spacing(GTK_BOX(box), spacing);
}

void kg_adw_box_set_vertical(void *box, int32_t vertical) {
    if (!box) {
        return;
    }
    GtkWidget *b = GTK_WIDGET(box);
    const GtkOrientation orientation = vertical ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL;
    if (gtk_orientable_get_orientation(GTK_ORIENTABLE(b)) != orientation) {
        gtk_orientable_set_orientation(GTK_ORIENTABLE(b), orientation);
    }
}

void kg_adw_box_set_align(void *box, int32_t align) {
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

void kg_adw_box_set_margin(void *box, int32_t margin) {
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

void *kg_adw_scrolled_new(void) {
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_widget_set_hexpand(scroll, TRUE);
    gtk_widget_set_vexpand(scroll, TRUE);
    g_object_ref_sink(scroll);
    return scroll;
}

void kg_adw_scrolled_set_child(void *scroll, void *child) {
    if (!scroll) {
        return;
    }
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), child ? GTK_WIDGET(child) : NULL);
}

/* Extension beyond the minimum contract: ScrolledProps.vertical. */
void kg_adw_scrolled_set_vertical(void *scroll, int32_t vertical) {
    if (!scroll) {
        return;
    }
    GtkScrolledWindow *sw = GTK_SCROLLED_WINDOW(scroll);
    if (vertical) {
        gtk_widget_set_vexpand(scroll, TRUE);
        gtk_scrolled_window_set_policy(sw, GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    } else {
        gtk_widget_set_vexpand(scroll, FALSE);
        gtk_scrolled_window_set_policy(sw, GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
    }
}

/* ------------------------------------------------------------------------- */
/* Split                                                                      */
/* ------------------------------------------------------------------------- */

static int split_max_position(GtkPaned *pane) {
    int max = 0;
    g_object_get(G_OBJECT(pane), "max-position", &max, NULL);
    return max;
}

static int split_min_position(GtkPaned *pane) {
    int min = 0;
    g_object_get(G_OBJECT(pane), "min-position", &min, NULL);
    return min;
}

static gboolean split_user_position(gboolean dragging, gboolean applying, int position, int min, int max, int last_max) {
    return dragging && !applying && max > 0 && last_max == max && position >= min && position <= max;
}

static void split_set_position_guarded(GtkPaned *pane, int position) {
    GObject *object = G_OBJECT(pane);
    gboolean nested = g_object_get_data(object, "chino-split-applying") != NULL;
    g_object_set_data(object, "chino-split-applying", GINT_TO_POINTER(1));
    gtk_paned_set_position(pane, position);
    if (!nested) {
        g_object_set_data(object, "chino-split-applying", NULL);
    }
}

static void on_split_drag_begin(GtkGestureDrag *gesture, double start_x, double start_y, gpointer pane) {
    (void)gesture;
    (void)start_x;
    (void)start_y;
    g_object_set_data(G_OBJECT(pane), "chino-split-dragging", GINT_TO_POINTER(1));
}

static void on_split_drag_end(GtkGestureDrag *gesture, double offset_x, double offset_y, gpointer pane) {
    (void)gesture;
    (void)offset_x;
    (void)offset_y;
    g_object_set_data(G_OBJECT(pane), "chino-split-dragging", NULL);
}

static void on_split_drag_cancel(GtkGesture *gesture, GdkEventSequence *sequence, gpointer pane) {
    (void)gesture;
    (void)sequence;
    g_object_set_data(G_OBJECT(pane), "chino-split-dragging", NULL);
}

static void on_split_focus_leave(GtkEventControllerFocus *controller, gpointer pane) {
    (void)controller;
    g_object_set_data(G_OBJECT(pane), "chino-split-key", NULL);
}

static gboolean on_split_key_pressed(GtkEventControllerKey *controller, guint keyval, guint keycode, GdkModifierType state, gpointer pane) {
    (void)controller;
    (void)keycode;
    (void)state;
    if (keyval != GDK_KEY_Left && keyval != GDK_KEY_Right && keyval != GDK_KEY_Up && keyval != GDK_KEY_Down) {
        return FALSE;
    }
    GtkRoot *root = gtk_widget_get_root(GTK_WIDGET(pane));
    GtkWidget *focus = root ? gtk_root_get_focus(root) : NULL;
    GtkWidget *handle = g_object_get_data(G_OBJECT(pane), "chino-split-handle");
    if (focus && focus == handle) {
        g_object_set_data(G_OBJECT(pane), "chino-split-key", GINT_TO_POINTER(1));
    }
    return FALSE;
}

static void on_split_key_released(GtkEventControllerKey *controller, guint keyval, guint keycode, GdkModifierType state, gpointer pane) {
    (void)controller;
    (void)keyval;
    (void)keycode;
    (void)state;
    g_object_set_data(G_OBJECT(pane), "chino-split-key", NULL);
}

static void on_split_position(GObject *object, GParamSpec *pspec, gpointer user_data) {
    (void)pspec;
    (void)user_data;
    GtkPaned *pane = GTK_PANED(object);
    double *fraction = g_object_get_data(object, "chino-split-fraction");
    if (!fraction) {
        return;
    }
    const int position = gtk_paned_get_position(pane);
    const int max = split_max_position(pane);
    const int min = split_min_position(pane);
    const int last_max = GPOINTER_TO_INT(g_object_get_data(object, "chino-split-max"));
    const gboolean applying = g_object_get_data(object, "chino-split-applying") != NULL;
    const gboolean dragging = g_object_get_data(object, "chino-split-dragging") != NULL || g_object_get_data(object, "chino-split-key") != NULL;
    if (split_user_position(dragging, applying, position, min, max, last_max)) {
        *fraction = (double)position / (double)max;
    }
}

static void on_split_max_position(GObject *object, GParamSpec *pspec, gpointer user_data) {
    (void)pspec;
    (void)user_data;
    GtkPaned *pane = GTK_PANED(object);
    double *fraction = g_object_get_data(object, "chino-split-fraction");
    const int max = split_max_position(pane);
    g_object_set_data(object, "chino-split-max", GINT_TO_POINTER(max));
    if (fraction && max > 0) {
        const int position = (int)(*fraction * (double)max);
        if (gtk_paned_get_position(pane) != position) {
            split_set_position_guarded(pane, position);
        }
    }
}

void *kg_adw_split_new(int32_t vertical, double fraction) {
    GtkWidget *pane = gtk_paned_new(vertical ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL);
    double *stored = g_new(double, 1);
    *stored = fraction;
    g_object_set_data_full(G_OBJECT(pane), "chino-split-fraction", stored, g_free);
    g_signal_connect(pane, "notify::max-position", G_CALLBACK(on_split_max_position), NULL);
    g_signal_connect(pane, "notify::position", G_CALLBACK(on_split_position), NULL);
    GtkWidget *handle = gtk_widget_get_first_child(pane);
    GtkWidget *target = handle ? handle : pane;
    g_object_set_data(G_OBJECT(pane), "chino-split-handle", handle);
    if (handle) {
        gtk_widget_set_focusable(handle, TRUE);
    }
    GtkGesture *drag = gtk_gesture_drag_new();
    g_signal_connect(drag, "drag-begin", G_CALLBACK(on_split_drag_begin), pane);
    g_signal_connect(drag, "drag-end", G_CALLBACK(on_split_drag_end), pane);
    g_signal_connect(drag, "cancel", G_CALLBACK(on_split_drag_cancel), pane);
    gtk_widget_add_controller(target, GTK_EVENT_CONTROLLER(drag));
    if (handle) {
        GtkEventController *focus = gtk_event_controller_focus_new();
        g_signal_connect(focus, "leave", G_CALLBACK(on_split_focus_leave), pane);
        gtk_widget_add_controller(handle, focus);
    }
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_split_key_pressed), pane);
    g_signal_connect(keys, "key-released", G_CALLBACK(on_split_key_released), pane);
    gtk_widget_add_controller(pane, keys);
    gtk_paned_set_resize_start_child(GTK_PANED(pane), FALSE);
    gtk_paned_set_resize_end_child(GTK_PANED(pane), TRUE);
    gtk_paned_set_shrink_start_child(GTK_PANED(pane), FALSE);
    gtk_paned_set_shrink_end_child(GTK_PANED(pane), FALSE);
    gtk_widget_set_hexpand(pane, TRUE);
    gtk_widget_set_vexpand(pane, TRUE);
    g_object_ref_sink(pane);
    return pane;
}

void kg_adw_split_set(void *pane, int32_t vertical, double fraction, int32_t update_position) {
    if (!pane) {
        return;
    }
    GObject *object = G_OBJECT(pane);
    if (update_position) {
        double *stored = g_object_get_data(object, "chino-split-fraction");
        if (!stored) {
            stored = g_new(double, 1);
            g_object_set_data_full(object, "chino-split-fraction", stored, g_free);
        }
        *stored = fraction;
    }
    gboolean nested = g_object_get_data(object, "chino-split-applying") != NULL;
    g_object_set_data(object, "chino-split-applying", GINT_TO_POINTER(1));
    gtk_orientable_set_orientation(GTK_ORIENTABLE(pane), vertical ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL);
    if (update_position) {
        const int max = split_max_position(GTK_PANED(pane));
        if (max > 0) {
            g_object_set_data(object, "chino-split-max", GINT_TO_POINTER(max));
            split_set_position_guarded(GTK_PANED(pane), (int)(fraction * (double)max));
        }
    }
    if (!nested) {
        g_object_set_data(object, "chino-split-applying", NULL);
    }
}

/* ------------------------------------------------------------------------- */
/* Label                                                                      */
/* ------------------------------------------------------------------------- */

void *kg_adw_label_new(const char *utf8) {
    GtkWidget *label = gtk_label_new(utf8 ? utf8 : "");
    g_object_ref_sink(label);
    return label;
}

void kg_adw_label_set_text(void *label, const char *utf8) {
    if (!label) {
        return;
    }
    gtk_label_set_text(GTK_LABEL(label), utf8 ? utf8 : "");
}

void kg_adw_label_set_selectable(void *label, int32_t selectable) {
    if (!label) {
        return;
    }
    gtk_label_set_selectable(GTK_LABEL(label), selectable != 0);
}

/* ------------------------------------------------------------------------- */
/* Button                                                                     */
/* ------------------------------------------------------------------------- */

void *kg_adw_button_new(const char *utf8) {
    GtkWidget *btn = gtk_button_new_with_label(utf8 ? utf8 : "");
    g_object_ref_sink(btn);
    return btn;
}

void kg_adw_button_set_label(void *btn, const char *utf8) {
    if (!btn) {
        return;
    }
    gtk_button_set_label(GTK_BUTTON(btn), utf8 ? utf8 : "");
}

void kg_adw_button_set_style(void *btn, int32_t style) {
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

void kg_adw_widget_set_visible(void *w, int32_t visible) {
    if (!w) {
        return;
    }
    gtk_widget_set_visible(GTK_WIDGET(w), visible != 0);
}

void kg_adw_widget_set_enabled(void *w, int32_t enabled) {
    if (!w) {
        return;
    }
    gtk_widget_set_sensitive(GTK_WIDGET(w), enabled != 0);
}

void kg_adw_widget_focus(void *w) {
    if (!w) {
        return;
    }
    gtk_widget_grab_focus(GTK_WIDGET(w));
}

void kg_adw_widget_set_grow(void *w, int32_t grow) {
    if (!w) {
        return;
    }
    GtkWidget *widget = GTK_WIDGET(w);
    GtkWidget *parent = gtk_widget_get_parent(widget);
    const gboolean expand = grow != 0;
    if (parent && GTK_IS_ORIENTABLE(parent)) {
        if (gtk_orientable_get_orientation(GTK_ORIENTABLE(parent)) == GTK_ORIENTATION_VERTICAL) {
            gtk_widget_set_vexpand(widget, expand);
        } else {
            gtk_widget_set_hexpand(widget, expand);
        }
    } else {
        gtk_widget_set_hexpand(widget, expand);
        gtk_widget_set_vexpand(widget, expand);
    }
}

void kg_adw_widget_free(void *w) {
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
    EventData *ev = user_data;
    if (syncing() || g_closed || ev->ud != g_ud) {
        return;
    }
    kg_chino_adw_event(ev->ud, ev->node, 0, 0, NULL);
}

void kg_adw_button_on_click(void *btn, void *ud, int64_t node) {
    if (!btn) {
        return;
    }
    connect_event(btn, "clicked", G_CALLBACK(on_button_clicked), ud, node);
}

/* ------------------------------------------------------------------------- */
/* Entry / TextField                                                          */
/* ------------------------------------------------------------------------- */

void *kg_adw_entry_new(const char *utf8, const char *placeholder) {
    GtkWidget *entry = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(entry), utf8 ? utf8 : "");
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), placeholder ? placeholder : "");
    g_object_ref_sink(entry);
    return entry;
}

void kg_adw_entry_set_text(void *entry, const char *utf8) {
    if (!entry) {
        return;
    }
    gtk_editable_set_text(GTK_EDITABLE(entry), utf8 ? utf8 : "");
}

const char *kg_adw_entry_text(void *entry) {
    if (!entry) {
        return "";
    }
    return gtk_editable_get_text(GTK_EDITABLE(entry));
}

void kg_adw_entry_set_placeholder(void *entry, const char *utf8) {
    if (!entry) {
        return;
    }
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), utf8 ? utf8 : "");
}

static void on_entry_changed(GtkEditable *editable, gpointer user_data) {
    EventData *ev = user_data;
    if (syncing() || g_closed || ev->ud != g_ud) {
        return;
    }
    const char *text = gtk_editable_get_text(editable);
    kg_chino_adw_event(ev->ud, ev->node, 1, 0, text);
}

void kg_adw_entry_on_change(void *entry, void *ud, int64_t node) {
    if (!entry) {
        return;
    }
    connect_event(entry, "changed", G_CALLBACK(on_entry_changed), ud, node);
}

static void on_entry_submit(GtkEntry *entry, gpointer user_data) {
    EventData *ev = user_data;
    if (syncing() || g_closed || ev->ud != g_ud) {
        return;
    }
    const char *text = gtk_editable_get_text(GTK_EDITABLE(entry));
    kg_chino_adw_event(ev->ud, ev->node, 3, 0, text);
}

void kg_adw_entry_on_submit(void *entry, void *ud, int64_t node) {
    if (!entry) {
        return;
    }
    connect_event(entry, "activate", G_CALLBACK(on_entry_submit), ud, node);
}

/* ------------------------------------------------------------------------- */
/* TextArea                                                                   */
/* ------------------------------------------------------------------------- */

static GtkTextView *text_area_view(void *area) {
    return GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(area)));
}

void *kg_adw_text_area_new(void) {
    GtkWidget *area = gtk_scrolled_window_new();
    GtkWidget *view = gtk_text_view_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_NONE);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(view), 8);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(view), 8);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(view), 6);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(area), view);
    gtk_widget_set_hexpand(area, TRUE);
    gtk_widget_set_vexpand(area, TRUE);
    g_object_ref_sink(area);
    return area;
}

void kg_adw_text_area_set(void *area, const char *utf8, int32_t editable, int32_t monospace) {
    if (!area) {
        return;
    }
    GtkTextView *view = text_area_view(area);
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    char *current = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
    const char *value = utf8 ? utf8 : "";
    if (strcmp(current, value) != 0) {
        gtk_text_buffer_set_text(buffer, value, -1);
    }
    g_free(current);
    gtk_text_view_set_editable(view, editable != 0);
    gtk_text_view_set_cursor_visible(view, editable != 0);
    gtk_text_view_set_monospace(view, monospace != 0);
}

const char *kg_adw_text_area_text(void *area) {
    static char *buffer = NULL;
    if (buffer) {
        g_free(buffer);
        buffer = NULL;
    }
    if (!area) {
        return "";
    }
    GtkTextView *view = text_area_view(area);
    GtkTextBuffer *text_buffer = gtk_text_view_get_buffer(view);
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(text_buffer, &start, &end);
    buffer = gtk_text_buffer_get_text(text_buffer, &start, &end, TRUE);
    return buffer ? buffer : "";
}

static void on_text_area_changed(GtkTextBuffer *buffer, gpointer user_data) {
    EventData *ev = user_data;
    if (syncing() || g_closed || ev->ud != g_ud) {
        return;
    }
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    char *text = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
    kg_chino_adw_event(ev->ud, ev->node, 1, 0, text);
    g_free(text);
}

void kg_adw_text_area_on_change(void *area, void *ud, int64_t node) {
    if (!area) {
        return;
    }
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(text_area_view(area));
    connect_event(buffer, "changed", G_CALLBACK(on_text_area_changed), ud, node);
}

/* ------------------------------------------------------------------------- */
/* CheckButton / Checkbox                                                     */
/* ------------------------------------------------------------------------- */

void *kg_adw_check_new(const char *utf8, int32_t active) {
    GtkWidget *check = gtk_check_button_new_with_label(utf8 ? utf8 : "");
    gtk_check_button_set_active(GTK_CHECK_BUTTON(check), active != 0);
    g_object_ref_sink(check);
    return check;
}

void kg_adw_check_set_active(void *check, int32_t active) {
    if (!check) {
        return;
    }
    gtk_check_button_set_active(GTK_CHECK_BUTTON(check), active != 0);
}

int32_t kg_adw_check_active(void *check) {
    if (!check) {
        return 0;
    }
    return gtk_check_button_get_active(GTK_CHECK_BUTTON(check)) ? 1 : 0;
}

void kg_adw_check_set_label(void *check, const char *utf8) {
    if (!check) {
        return;
    }
    gtk_check_button_set_label(GTK_CHECK_BUTTON(check), utf8 ? utf8 : "");
}

static void on_check_toggled(GtkCheckButton *check, gpointer user_data) {
    EventData *ev = user_data;
    if (syncing() || g_closed || ev->ud != g_ud) {
        return;
    }
    int64_t active = gtk_check_button_get_active(check) ? 1 : 0;
    kg_chino_adw_event(ev->ud, ev->node, 2, active, NULL);
}

void kg_adw_check_on_toggle(void *check, void *ud, int64_t node) {
    if (!check) {
        return;
    }
    connect_event(check, "toggled", G_CALLBACK(on_check_toggled), ud, node);
}

/* ------------------------------------------------------------------------- */
/* StatusPage                                                                 */
/* ------------------------------------------------------------------------- */

void *kg_adw_status_new(void) {
    GtkWidget *page = adw_status_page_new();
    g_object_ref_sink(page);
    return page;
}

void kg_adw_status_set_title(void *page, const char *utf8) {
    if (!page) {
        return;
    }
    adw_status_page_set_title(ADW_STATUS_PAGE(page), utf8 ? utf8 : NULL);
}

void kg_adw_status_set_description(void *page, const char *utf8) {
    if (!page) {
        return;
    }
    if (!utf8) {
        adw_status_page_set_description(ADW_STATUS_PAGE(page), NULL);
        return;
    }
    char *escaped = g_markup_escape_text(utf8, -1);
    adw_status_page_set_description(ADW_STATUS_PAGE(page), escaped);
    g_free(escaped);
}

/* ------------------------------------------------------------------------- */
/* Progress                                                                   */
/* ------------------------------------------------------------------------- */

void *kg_adw_progress_new(void) {
    GtkWidget *bar = gtk_progress_bar_new();
    g_object_ref_sink(bar);
    return bar;
}

void kg_adw_progress_set_fraction(void *bar, double fraction) {
    if (!bar) {
        return;
    }
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(bar), fraction);
}

/* ------------------------------------------------------------------------- */
/* Separator                                                                  */
/* ------------------------------------------------------------------------- */

void *kg_adw_separator_new(void) {
    GtkWidget *sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    g_object_ref_sink(sep);
    return sep;
}

/* ------------------------------------------------------------------------- */
/* Accessibility                                                              */
/* ------------------------------------------------------------------------- */

void kg_adw_widget_set_accessible(void *w, const char *label, const char *description) {
    if (!w || !GTK_IS_ACCESSIBLE(w)) {
        return;
    }
    GtkAccessible *accessible = GTK_ACCESSIBLE(w);
    if (label && *label) {
        gtk_accessible_update_property(accessible, GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
    } else {
        gtk_accessible_reset_property(accessible, GTK_ACCESSIBLE_PROPERTY_LABEL);
    }
    if (description && *description) {
        gtk_accessible_update_property(accessible, GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, description, -1);
    } else {
        gtk_accessible_reset_property(accessible, GTK_ACCESSIBLE_PROPERTY_DESCRIPTION);
    }
}

/* ------------------------------------------------------------------------- */
/* Modal dialogs                                                              */
/* ------------------------------------------------------------------------- */

typedef struct {
    AdwDialog *dialog;
    AdwAlertDialog *alert;
    GtkWidget *message;
    GtkWidget *confirm;
    GtkWidget *cancel;
    void *ud;
    int64_t node;
    int kind;
    bool open;
} AdwDialogState;

static void adw_dialog_emit(AdwDialogState *st, int32_t result) {
    if (!st || !st->open) {
        return;
    }
    st->open = false;
    if (st->dialog) {
        adw_dialog_force_close(st->dialog);
    }
    void *ud = st->ud;
    int64_t node = st->node;
    if (ud && node >= 0) {
        kg_chino_adw_event(ud, node, 4, result, NULL);
    }
}

static void adw_dialog_on_response(AdwAlertDialog *self, const char *response, gpointer data) {
    (void)self;
    AdwDialogState *st = (AdwDialogState *)data;
    bool confirmed = response && strcmp(response, "confirm") == 0;
    adw_dialog_emit(st, confirmed ? 1 : 0);
}

static void adw_dialog_on_closed(AdwDialog *self, gpointer data) {
    (void)self;
    AdwDialogState *st = (AdwDialogState *)data;
    if (st && st->open) {
        st->open = false;
        void *ud = st->ud;
        int64_t node = st->node;
        if (ud && node >= 0) {
            kg_chino_adw_event(ud, node, 4, 0, NULL);
        }
    }
}

static void adw_sheet_on_confirm(GtkButton *button, gpointer data) {
    (void)button;
    adw_dialog_emit((AdwDialogState *)data, 1);
}

static void adw_sheet_on_cancel(GtkButton *button, gpointer data) {
    (void)button;
    adw_dialog_emit((AdwDialogState *)data, 0);
}

void *kg_adw_dialog_new(int32_t kind) {
    if (!g_app) {
        return NULL;
    }
    AdwDialogState *st = g_new0(AdwDialogState, 1);
    st->kind = kind;
    if (kind == 0 || kind == 1) {
        AdwAlertDialog *alert = ADW_ALERT_DIALOG(adw_alert_dialog_new("", ""));
        st->dialog = ADW_DIALOG(alert);
        st->alert = alert;
        g_object_ref_sink(st->dialog);
        adw_alert_dialog_add_response(alert, "confirm", "Confirm");
        adw_alert_dialog_set_response_appearance(alert, "confirm", ADW_RESPONSE_SUGGESTED);
        if (kind == 1) {
            adw_alert_dialog_add_response(alert, "cancel", "Cancel");
            adw_alert_dialog_set_close_response(alert, "cancel");
        } else {
            adw_alert_dialog_set_close_response(alert, "confirm");
        }
        adw_alert_dialog_set_default_response(alert, "confirm");
        g_signal_connect(alert, "response", G_CALLBACK(adw_dialog_on_response), st);
        g_signal_connect(st->dialog, "closed", G_CALLBACK(adw_dialog_on_closed), st);
    } else {
        AdwDialog *dialog = adw_dialog_new();
        st->dialog = dialog;
        g_object_ref_sink(dialog);
        gtk_window_set_title(GTK_WINDOW(dialog), "");
        GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
        gtk_widget_set_margin_start(box, 18);
        gtk_widget_set_margin_end(box, 18);
        gtk_widget_set_margin_top(box, 18);
        gtk_widget_set_margin_bottom(box, 18);
        GtkWidget *message = gtk_label_new("");
        gtk_label_set_wrap(GTK_LABEL(message), TRUE);
        GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_widget_set_halign(buttons, GTK_ALIGN_END);
        GtkWidget *cancel = gtk_button_new_with_label("Cancel");
        GtkWidget *confirm = gtk_button_new_with_label("Confirm");
        gtk_widget_add_css_class(confirm, "suggested-action");
        g_signal_connect(cancel, "clicked", G_CALLBACK(adw_sheet_on_cancel), st);
        g_signal_connect(confirm, "clicked", G_CALLBACK(adw_sheet_on_confirm), st);
        gtk_box_append(GTK_BOX(buttons), cancel);
        gtk_box_append(GTK_BOX(buttons), confirm);
        gtk_box_append(GTK_BOX(box), message);
        gtk_box_append(GTK_BOX(box), buttons);
        adw_dialog_set_child(dialog, box);
        st->message = message;
        st->confirm = confirm;
        st->cancel = cancel;
        g_signal_connect(dialog, "closed", G_CALLBACK(adw_dialog_on_closed), st);
    }
    g_object_set_data_full(G_OBJECT(st->dialog), "chino-dialog", st, g_free);
    return st->dialog;
}

void kg_adw_dialog_set(void *dialog, const char *title, const char *message, const char *confirm_label, const char *cancel_label) {
    if (!dialog) {
        return;
    }
    AdwDialogState *st = g_object_get_data(G_OBJECT(dialog), "chino-dialog");
    if (!st) {
        return;
    }
    const char *heading = title ? title : "";
    const char *body = message ? message : "";
    const char *confirm = (confirm_label && *confirm_label) ? confirm_label : "Confirm";
    const char *cancel = (cancel_label && *cancel_label) ? cancel_label : "Cancel";
    if (st->alert) {
        adw_alert_dialog_set_heading(st->alert, heading);
        adw_alert_dialog_set_body(st->alert, body);
        adw_alert_dialog_set_response_label(st->alert, "confirm", confirm);
        if (st->kind == 1) {
            adw_alert_dialog_set_response_label(st->alert, "cancel", cancel);
        }
    } else {
        adw_dialog_set_title(st->dialog, heading);
        if (st->message) {
            gtk_label_set_text(GTK_LABEL(st->message), body);
            gtk_widget_set_visible(st->message, body[0] != '\0');
        }
        if (st->confirm) {
            gtk_button_set_label(GTK_BUTTON(st->confirm), confirm);
        }
        if (st->cancel) {
            gtk_button_set_label(GTK_BUTTON(st->cancel), cancel);
        }
    }
}

void kg_adw_dialog_on_result(void *dialog, void *ud, int64_t node) {
    if (!dialog) {
        return;
    }
    AdwDialogState *st = g_object_get_data(G_OBJECT(dialog), "chino-dialog");
    if (!st) {
        return;
    }
    st->ud = ud;
    st->node = node;
}

void kg_adw_dialog_set_open(void *dialog, int32_t open) {
    if (!dialog) {
        return;
    }
    AdwDialogState *st = g_object_get_data(G_OBJECT(dialog), "chino-dialog");
    if (!st || st->open == (open != 0)) {
        return;
    }
    if (open) {
        GtkWindow *parent = NULL;
        if (g_app) {
            parent = gtk_application_get_active_window(GTK_APPLICATION(g_app));
            if (!parent) {
                GList *windows = gtk_application_get_windows(GTK_APPLICATION(g_app));
                if (windows) {
                    parent = GTK_WINDOW(windows->data);
                }
            }
        }
        if (!parent && g_main_window) {
            parent = GTK_WINDOW(g_main_window);
        }
        if (!parent) {
            return;
        }
        st->open = true;
        adw_dialog_present(st->dialog, GTK_WIDGET(parent));
    } else {
        st->open = false;
        adw_dialog_force_close(st->dialog);
    }
}

void kg_adw_dialog_free(void *dialog) {
    if (!dialog) {
        return;
    }
    AdwDialogState *st = g_object_get_data(G_OBJECT(dialog), "chino-dialog");
    if (st) {
        st->open = false;
        st->ud = NULL;
        st->node = 0;
    }
    adw_dialog_force_close(ADW_DIALOG(dialog));
    g_object_unref(dialog);
}
