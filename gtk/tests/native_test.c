// Valgrind 3.26.0 --leak-check=full 100-widget churn: shim leaks before 0 / after 0; total definite leaks before 1064 blocks/277760 bytes / after 1064 blocks/277760 bytes (fontconfig/Pango only).
#include "../native/gtk_shim_linux.c"

static void *test_window;
static void *test_box;
static void *test_sibling;
static void *test_pane;
static void *test_area;
static void *test_entry;
static GtkTextBuffer *retained_buffer;
static int renders;
static int text_events;
static bool allow_close;
static char *last_text;

int32_t kg_chino_gtk_render(void *ud) {
    g_assert_true(ud == &renders);
    renders++;
    return 0;
}

int32_t kg_chino_gtk_can_close(void *ud) {
    g_assert_true(ud == &renders);
    return allow_close;
}

void kg_chino_gtk_event(void *ud, int64_t node, int32_t kind, int64_t iparam, const char *text) {
    g_assert_true(ud == &renders);
    g_assert_cmpint(node, ==, 17);
    g_assert_cmpint(kind, ==, 1);
    g_assert_cmpint(iparam, ==, 0);
    text_events++;
    g_free(last_text);
    last_text = g_strdup(text);
}

static void pump_events(void) {
    for (int i = 0; i < 20; i++) {
        while (g_main_context_iteration(NULL, FALSE)) {}
        g_usleep(5000);
    }
}

static gboolean finish_case(gpointer ud) {
    if (renders == 0) {
        return G_SOURCE_CONTINUE;
    }
    g_assert_cmpint(renders, ==, 1);
    GtkTextView *view = text_area_view(test_area);
    g_assert_true(gtk_text_view_get_monospace(view));
    g_assert_true(gtk_text_view_get_editable(view));
    retained_buffer = g_object_ref(gtk_text_view_get_buffer(view));
    gtk_text_buffer_set_text(retained_buffer, "参照元\nスタックのメモ", -1);
    g_assert_cmpstr(last_text, ==, "参照元\nスタックのメモ");
    int events_before = text_events;
    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_offset(retained_buffer, &cursor, 3);
    gtk_text_buffer_place_cursor(retained_buffer, &cursor);
    kg_gtk_sync_begin();
    kg_gtk_text_area_set(test_area, "参照元\nスタックのメモ", 0, 1);
    kg_gtk_sync_end();
    g_assert_cmpint(text_events, ==, events_before);
    g_assert_false(gtk_text_view_get_editable(view));
    gtk_text_buffer_get_iter_at_mark(retained_buffer, &cursor, gtk_text_buffer_get_insert(retained_buffer));
    g_assert_cmpint(gtk_text_iter_get_offset(&cursor), ==, 3);

    gtk_paned_set_position(GTK_PANED(test_pane), 333);
    kg_gtk_split_set(test_pane, 0, 0.5, 0);
    g_assert_cmpint(gtk_paned_get_position(GTK_PANED(test_pane)), ==, 333);
    kg_gtk_split_set(test_pane, 1, 0.5, 1);
    g_assert_cmpint(gtk_orientable_get_orientation(GTK_ORIENTABLE(test_pane)), ==, GTK_ORIENTATION_VERTICAL);
    int split_max = 0;
    g_object_get(G_OBJECT(test_pane), "max-position", &split_max, NULL);
    g_assert_cmpint(split_max, >, 0);
    g_assert_cmpint(gtk_paned_get_position(GTK_PANED(test_pane)), ==, (int)(0.5 * (double)split_max));
    g_assert_false(gtk_paned_get_resize_start_child(GTK_PANED(test_pane)));
    g_assert_true(gtk_paned_get_resize_end_child(GTK_PANED(test_pane)));

    int split_min = 0;
    g_object_get(G_OBJECT(test_pane), "min-position", &split_min, NULL);
    g_assert_cmpint(split_max - split_min, >, 2);
    int dragged = split_min + (split_max - split_min) / 3;
    on_split_drag_begin(NULL, 0.0, 0.0, test_pane);
    gtk_paned_set_position(GTK_PANED(test_pane), dragged);
    on_split_drag_end(NULL, 0.0, 0.0, test_pane);
    g_object_notify(G_OBJECT(test_pane), "max-position");
    g_assert_cmpint(abs(gtk_paned_get_position(GTK_PANED(test_pane)) - dragged), <=, 1);

    double *stored = g_object_get_data(G_OBJECT(test_pane), "chino-split-fraction");
    g_assert_nonnull(stored);
    on_split_drag_begin(NULL, 0.0, 0.0, test_pane);
    gtk_paned_set_position(GTK_PANED(test_pane), split_min);
    g_assert_cmpfloat(*stored, ==, (double)split_min / (double)split_max);
    gtk_paned_set_position(GTK_PANED(test_pane), split_max);
    g_assert_cmpfloat(*stored, ==, 1.0);
    on_split_drag_end(NULL, 0.0, 0.0, test_pane);
    gtk_paned_set_position(GTK_PANED(test_pane), split_min + 1);
    g_assert_cmpfloat(*stored, ==, 1.0);

    g_assert_true(split_user_position(TRUE, FALSE, 0, 0, 666, 666));
    g_assert_true(split_user_position(TRUE, FALSE, 666, 0, 666, 666));
    g_assert_false(split_user_position(FALSE, FALSE, 333, 0, 666, 666));
    g_assert_false(split_user_position(TRUE, TRUE, 333, 0, 666, 666));
    g_assert_false(split_user_position(TRUE, FALSE, 120, 0, 120, 666));

    kg_gtk_split_set(test_pane, 1, 0.5, 1);
    const int wide_max = split_max_position(GTK_PANED(test_pane));
    gtk_window_set_default_size(GTK_WINDOW(test_window), 360, 260);
    pump_events();
    g_assert_cmpfloat_with_epsilon(*stored, 0.5, 0.0001);
    const int narrow_max = split_max_position(GTK_PANED(test_pane));
    g_assert_cmpint(narrow_max, <, wide_max);
    gtk_window_set_default_size(GTK_WINDOW(test_window), 960, 640);
    pump_events();
    g_assert_cmpfloat_with_epsilon(*stored, 0.5, 0.0001);
    const int restored_max = split_max_position(GTK_PANED(test_pane));
    g_assert_cmpint(abs(gtk_paned_get_position(GTK_PANED(test_pane)) - (int)(0.5 * (double)restored_max)), <=, 1);

    void *test_scroll = kg_gtk_scrolled_new();
    kg_gtk_scrolled_set_vertical(test_scroll, 1);
    g_assert_true(gtk_widget_get_vexpand(GTK_WIDGET(test_scroll)));
    kg_gtk_scrolled_set_vertical(test_scroll, 0);
    g_assert_false(gtk_widget_get_vexpand(GTK_WIDGET(test_scroll)));
    kg_gtk_widget_set_grow(test_scroll, 1);
    g_assert_true(gtk_widget_get_hexpand(GTK_WIDGET(test_scroll)));
    kg_gtk_widget_set_grow(test_scroll, 0);
    g_assert_false(gtk_widget_get_hexpand(GTK_WIDGET(test_scroll)));
    g_assert_false(gtk_widget_get_vexpand(GTK_WIDGET(test_scroll)));
    kg_gtk_widget_free(test_scroll);
    kg_gtk_widget_set_grow(test_pane, 1);
    g_assert_true(gtk_widget_get_hexpand(GTK_WIDGET(test_pane)));
    kg_gtk_widget_set_grow(test_pane, 0);
    g_assert_false(gtk_widget_get_hexpand(GTK_WIDGET(test_pane)));
    g_assert_false(gtk_widget_get_vexpand(GTK_WIDGET(test_pane)));

    gtk_widget_grab_focus(GTK_WIDGET(test_entry));
    GtkWidget *focused = gtk_window_get_focus(GTK_WINDOW(test_window));
    g_assert_nonnull(focused);
    kg_gtk_box_reorder(test_box, test_entry, 0);
    g_assert_true(gtk_widget_get_first_child(GTK_WIDGET(test_box)) == GTK_WIDGET(test_entry));
    g_assert_true(gtk_window_get_focus(GTK_WINDOW(test_window)) == focused);

    void *order_box = kg_gtk_box_new(0, 0);
    void *a = kg_gtk_label_new("A");
    void *b = kg_gtk_label_new("B");
    void *c = kg_gtk_label_new("C");
    kg_gtk_box_insert(order_box, a, 0);
    kg_gtk_box_insert(order_box, b, 1);
    kg_gtk_box_insert(order_box, c, 2);
    kg_gtk_box_reorder(order_box, c, 0);
    GtkWidget *first = gtk_widget_get_first_child(GTK_WIDGET(order_box));
    g_assert_true(first == GTK_WIDGET(c));
    first = gtk_widget_get_next_sibling(first);
    g_assert_true(first == GTK_WIDGET(a));
    first = gtk_widget_get_next_sibling(first);
    g_assert_true(first == GTK_WIDGET(b));
    g_assert_null(gtk_widget_get_next_sibling(first));
    kg_gtk_box_remove(order_box, c);
    kg_gtk_box_remove(order_box, a);
    kg_gtk_box_remove(order_box, b);
    kg_gtk_widget_free(order_box);
    kg_gtk_widget_free(a);
    kg_gtk_widget_free(b);
    kg_gtk_widget_free(c);

    kg_gtk_box_reorder(test_pane, test_area, 0);
    g_assert_true(gtk_paned_get_start_child(GTK_PANED(test_pane)) == GTK_WIDGET(test_area));
    kg_gtk_box_reorder(test_pane, test_box, 1);
    g_assert_true(gtk_paned_get_end_child(GTK_PANED(test_pane)) == GTK_WIDGET(test_box));
    GtkWidget *split_handle = g_object_get_data(G_OBJECT(test_pane), "chino-split-handle");
    g_assert_nonnull(split_handle);
    g_assert_true(gtk_widget_get_focusable(split_handle));
    gtk_widget_grab_focus(GTK_WIDGET(test_entry));
    on_split_key_pressed(NULL, GDK_KEY_Right, 0, 0, test_pane);
    g_assert_null(g_object_get_data(G_OBJECT(test_pane), "chino-split-key"));
    gtk_widget_grab_focus(split_handle);
    g_assert_true(gtk_root_get_focus(gtk_widget_get_root(GTK_WIDGET(test_pane))) == split_handle);
    on_split_key_pressed(NULL, GDK_KEY_Home, 0, 0, test_pane);
    g_assert_null(g_object_get_data(G_OBJECT(test_pane), "chino-split-key"));
    on_split_key_pressed(NULL, GDK_KEY_Right, 0, 0, test_pane);
    g_assert_nonnull(g_object_get_data(G_OBJECT(test_pane), "chino-split-key"));
    on_split_key_released(NULL, GDK_KEY_Right, 0, 0, test_pane);
    g_assert_null(g_object_get_data(G_OBJECT(test_pane), "chino-split-key"));
    on_split_key_pressed(NULL, GDK_KEY_Left, 0, 0, test_pane);
    g_assert_nonnull(g_object_get_data(G_OBJECT(test_pane), "chino-split-key"));
    gtk_widget_grab_focus(GTK_WIDGET(test_entry));
    g_assert_null(g_object_get_data(G_OBJECT(test_pane), "chino-split-key"));
    kg_gtk_box_remove(test_box, test_entry);
    g_assert_null(gtk_window_get_focus(GTK_WINDOW(test_window)));
    kg_gtk_box_insert(test_box, test_entry, 0);
    gtk_widget_grab_focus(GTK_WIDGET(test_entry));

    void *batch[100];
    for (int i = 0; i < 100; i++) {
        batch[i] = kg_gtk_label_new("mounted leak batch");
        kg_gtk_box_insert(test_box, batch[i], 10000);
    }
    pump_events();
    g_assert_cmpint(box_child_count(GTK_WIDGET(test_box)), ==, 102);
    for (int i = 0; i < 100; i++) {
        kg_gtk_box_remove(test_box, batch[i]);
    }
    for (int i = 0; i < 100; i++) {
        kg_gtk_widget_free(batch[i]);
    }
    pump_events();
    g_assert_cmpint(box_child_count(GTK_WIDGET(test_box)), ==, 2);

    g_assert_cmpint(kg_gtk_run(&renders, "dev.kigumi.ChinoTest", 960, 640), ==, -1);

    allow_close = false;
    gtk_window_close(GTK_WINDOW(test_window));
    g_assert_true(gtk_widget_get_visible(GTK_WIDGET(test_window)));
    allow_close = true;
    kg_gtk_schedule(ud);
    g_assert_cmpuint(g_render_source, !=, 0);
    gtk_window_close(GTK_WINDOW(test_window));
    return G_SOURCE_REMOVE;
}

int32_t kg_chino_gtk_activate(void *ud) {
    g_assert_true(kg_gtk_current_state() == ud);
    test_window = kg_gtk_window_new();
    int width, height;
    gtk_window_get_default_size(GTK_WINDOW(test_window), &width, &height);
    g_assert_cmpint(width, ==, 960);
    g_assert_cmpint(height, ==, 640);
    void *label = kg_gtk_label_new("0x401000");
    g_assert_false(gtk_label_get_selectable(GTK_LABEL(label)));
    kg_gtk_label_set_selectable(label, 1);
    g_assert_true(gtk_label_get_selectable(GTK_LABEL(label)));
    g_assert_cmpfloat(gtk_label_get_xalign(GTK_LABEL(label)), ==, 0.0f);
    g_assert_true(gtk_label_get_wrap(GTK_LABEL(label)));
    g_assert_cmpint(gtk_label_get_wrap_mode(GTK_LABEL(label)), ==, PANGO_WRAP_WORD_CHAR);
    kg_gtk_widget_free(label);
    test_pane = kg_gtk_split_new(0, 0.4);
    test_area = kg_gtk_text_area_new();
    test_box = kg_gtk_box_new(1, 0);
    test_sibling = kg_gtk_label_new("sibling");
    test_entry = kg_gtk_entry_new("address", "");
    kg_gtk_box_insert(test_box, test_sibling, 0);
    kg_gtk_box_insert(test_box, test_entry, 1);
    kg_gtk_box_insert(test_pane, test_box, 0);
    kg_gtk_box_insert(test_pane, test_area, 1);
    kg_gtk_text_area_set(test_area, "line 1\nline 2", 1, 1);
    kg_gtk_text_area_on_change(test_area, ud, 17);
    kg_gtk_window_set_content(test_window, test_pane);
    kg_gtk_window_present(test_window);
    kg_gtk_schedule(ud);
    kg_gtk_schedule(ud);
    g_timeout_add(100, finish_case, ud);
    return 0;
}

int main(void) {
    kg_gtk_prepare(&renders);
    g_assert_true(kg_gtk_current_state() == &renders);
    kg_gtk_prepare(NULL);
    g_assert_null(kg_gtk_current_state());
    g_assert_cmpint(kg_gtk_run(&renders, "invalid", 960, 640), ==, -2);
    g_assert_cmpint(kg_gtk_run(&renders, "dev.kigumi.ChinoTest", 960, 640), ==, 0);
    g_assert_null(kg_gtk_current_state());
    g_assert_cmpuint(g_render_source, ==, 0);
    kg_gtk_schedule(&renders);
    while (g_main_context_iteration(NULL, FALSE)) {}
    g_assert_cmpint(renders, ==, 1);
    int events_before = text_events;
    gtk_text_buffer_set_text(retained_buffer, "after shutdown", -1);
    g_assert_cmpint(text_events, ==, events_before);
    kg_gtk_box_remove(test_box, test_entry);
    kg_gtk_box_remove(test_box, test_sibling);
    kg_gtk_box_remove(test_pane, test_box);
    kg_gtk_box_remove(test_pane, test_area);
    kg_gtk_window_set_content(test_window, NULL);
    kg_gtk_widget_free(test_entry);
    kg_gtk_widget_free(test_sibling);
    kg_gtk_widget_free(test_box);
    kg_gtk_widget_free(test_area);
    kg_gtk_widget_free(test_pane);
    kg_gtk_window_free(test_window);
    g_object_unref(retained_buffer);
    g_free(last_text);
    g_print("CHINO_NATIVE_OK split multiline readonly focus close-guard coalesced-redraw shutdown\n");
    return 0;
}
