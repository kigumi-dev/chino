// chino Qt 6 Widgets backend shim. Exports the kg_qt_* C ABI and calls back
// into the Kigumi-provided kg_chino_qt_activate / kg_chino_qt_render /
// kg_chino_qt_event symbols.

#include <QApplication>
#include <QBoxLayout>
#include <QByteArray>
#include <QCheckBox>
#include <QCloseEvent>
#include <QDialog>
#include <QFont>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QObject>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QSplitter>
#include <QString>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <mutex>

#include <atomic>
#include <cstdint>

extern "C" {
int32_t kg_chino_qt_activate(void* ud);
int32_t kg_chino_qt_render(void* ud);
int32_t kg_chino_qt_can_close(void* ud);
void kg_chino_qt_event(void* ud, int64_t node, int32_t kind, int64_t iparam, const char* text);
}

// Handle for one native widget. Qt parents child widgets; the handle only
// remembers the widget plus cached layout/child-label pointers.
struct QtHandle {
    QWidget* widget = nullptr;
    QBoxLayout* box = nullptr;   // box layout for Window and box containers
    QWidget* content = nullptr;  // Window's current content widget
    QLabel* titleLabel = nullptr;
    QLabel* descLabel = nullptr;
    bool visible = true;
    int32_t buttonStyle = -1;
    int32_t align = 3;
    double splitFraction = 0.35;
    QLabel* dialogTitle = nullptr;
    QLabel* dialogMessage = nullptr;
    QPushButton* dialogConfirm = nullptr;
    QPushButton* dialogCancel = nullptr;
    void* dialogUd = nullptr;
    int64_t dialogNode = 0;
    bool dialogOpen = false;
    int32_t dialogKind = 0;
};

static QtHandle* H(void* p) {
    return static_cast<QtHandle*>(p);
}

// ---------------------------------------------------------------------------
// Process-wide UI state. Qt widgets and events stay on the UI thread.
// ---------------------------------------------------------------------------
static bool g_syncing = false;
static std::atomic<bool> g_closed{ false };
static std::atomic<bool> g_scheduled{ false };
static QApplication* g_app = nullptr;
static std::mutex g_app_lock;
static void* g_ud = nullptr;
static void* g_prepared_ud = nullptr;
static int32_t g_window_width = 800;
static int32_t g_window_height = 600;

class ChinoWindow : public QWidget {
protected:
    void closeEvent(QCloseEvent* event) override {
        if (g_ud && kg_chino_qt_can_close(g_ud) == 0) {
            event->ignore();
            return;
        }
        QWidget::closeEvent(event);
    }
};

struct QtHandle;

class ChinoDialog : public QDialog {
public:
    QtHandle* handle = nullptr;
protected:
    void closeEvent(QCloseEvent* event) override;
};

// argv storage must stay alive for the lifetime of QApplication.
static int g_argc = 1;
static char g_arg0[] = "chino";
static char* g_argv[] = { g_arg0, nullptr };

static QString fromUtf8(const char* utf8) {
    if (!utf8) {
        return QString();
    }
    return QString::fromUtf8(utf8);
}

static QString mnemonicText(const char* utf8) {
    QString text = fromUtf8(utf8);
    text.replace("&", "&&");
    return text;
}

// Calls Kigumi's event callback for a simple control event.
static void emitEvent(void* ud, int64_t node, int32_t kind, int64_t iparam, const char* text) {
    if (g_syncing || g_closed.load()) {
        return;
    }
    kg_chino_qt_event(ud, node, kind, iparam, text);
}

void ChinoDialog::closeEvent(QCloseEvent* event) {
    if (handle && handle->dialogOpen) {
        handle->dialogOpen = false;
        hide();
        emitEvent(handle->dialogUd, handle->dialogNode, 4, 0, nullptr);
        event->ignore();
        return;
    }
    QDialog::closeEvent(event);
}

// ---------------------------------------------------------------------------
// Host loop / scheduling / sync flag.
// ---------------------------------------------------------------------------
extern "C" void kg_qt_prepare(void* ud) {
    g_prepared_ud = ud;
}

extern "C" void* kg_qt_current_state() {
    return g_prepared_ud ? g_prepared_ud : g_ud;
}

extern "C" int32_t kg_qt_run(void* ud, const char* application_id, int32_t width, int32_t height) {
    if (g_app) {
        return -1;
    }
    g_ud = ud;
    g_window_width = width > 0 ? width : 800;
    g_window_height = height > 0 ? height : 600;
    g_closed.store(false);
    g_syncing = false;
    g_scheduled.store(false);
    g_argc = 1;
    g_argv[0] = g_arg0;

    auto* app = new QApplication(g_argc, g_argv);
    if (application_id && application_id[0] != '\0') {
        app->setApplicationName(fromUtf8(application_id));
    }
    {
        std::lock_guard<std::mutex> lock(g_app_lock);
        g_app = app;
    }

    QObject::connect(app, &QCoreApplication::aboutToQuit, []() {
        g_closed.store(true);
        g_scheduled.store(false);
    });

    if (g_ud) {
        kg_chino_qt_activate(g_ud);
    }
    return app->exec();
}

extern "C" void kg_qt_cleanup(void) {
    g_syncing = false;
    g_closed.store(true);
    g_scheduled.store(false);
    {
        std::lock_guard<std::mutex> lock(g_app_lock);
        if (g_app) {
            delete g_app;
            g_app = nullptr;
        }
    }
    g_ud = nullptr;
    g_prepared_ud = nullptr;
}

extern "C" void kg_qt_schedule(void* ud) {
    if (g_closed.load()) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_app_lock);
    if (g_scheduled.exchange(true)) {
        return;
    }
    if (!g_app) {
        g_scheduled.store(false);
        return;
    }
    QTimer::singleShot(0, g_app, [ud]() {
        g_scheduled.store(false);
        if (g_closed.load()) {
            return;
        }
        kg_chino_qt_render(ud);
    });
}

extern "C" void kg_qt_sync_begin(void) {
    g_syncing = true;
}

extern "C" void kg_qt_sync_end(void) {
    g_syncing = false;
}

// ---------------------------------------------------------------------------
// Window.
// ---------------------------------------------------------------------------
extern "C" void* kg_qt_window_new(void) {
    auto* h = new QtHandle();
    auto* window = new ChinoWindow();
    auto* layout = new QVBoxLayout(window);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    h->widget = window;
    h->box = layout;
    return h;
}

extern "C" void kg_qt_window_set_title(void* win, const char* utf8) {
    auto* h = H(win);
    if (!h || !h->widget) {
        return;
    }
    const QString title = fromUtf8(utf8);
    if (h->widget->windowTitle() != title) {
        h->widget->setWindowTitle(title);
    }
}

extern "C" void kg_qt_window_set_content(void* win, void* child) {
    auto* h = H(win);
    if (!h || !h->widget || !h->box) {
        return;
    }
    if (h->content) {
        h->box->removeWidget(h->content);
        h->content->hide();
        h->content = nullptr;
    }
    if (child) {
        auto* ch = H(child);
        if (ch && ch->widget) {
            h->content = ch->widget;
            h->box->addWidget(ch->widget);
            ch->widget->setVisible(ch->visible);
        }
    }
}

extern "C" void kg_qt_window_present(void* win) {
    auto* h = H(win);
    if (!h || !h->widget) {
        return;
    }
    h->widget->resize(g_window_width, g_window_height);
    h->widget->show();
    h->widget->raise();
    h->widget->activateWindow();
}

extern "C" void kg_qt_window_free(void* win) {
    auto* h = H(win);
    if (!h) {
        return;
    }
    delete h->widget;
    delete h;
}

// ---------------------------------------------------------------------------
// Box (QVBoxLayout / QHBoxLayout) containers.
// ---------------------------------------------------------------------------
static bool qt_box_vertical(QtHandle* h) {
    const auto dir = h->box->direction();
    return dir == QBoxLayout::TopToBottom || dir == QBoxLayout::BottomToTop;
}

static Qt::Alignment qt_box_alignment(QtHandle* h) {
    const bool vertical = qt_box_vertical(h);
    switch (h->align) {
        case 0:
            return vertical ? Qt::AlignLeft : Qt::AlignTop;
        case 1:
            return vertical ? Qt::AlignHCenter : Qt::AlignVCenter;
        case 2:
            return vertical ? Qt::AlignRight : Qt::AlignBottom;
        default:
            return Qt::Alignment();
    }
}

static void qt_apply_box_align(QtHandle* h) {
    if (!h || !h->box) {
        return;
    }
    const Qt::Alignment alignment = qt_box_alignment(h);
    for (int i = 0; i < h->box->count(); i++) {
        QLayoutItem* item = h->box->itemAt(i);
        if (item && item->widget()) {
            h->box->setAlignment(item->widget(), alignment);
        }
    }
}

static void qt_apply_box_align_child(QtHandle* h, QWidget* widget) {
    if (h && h->box && widget) {
        h->box->setAlignment(widget, qt_box_alignment(h));
    }
}

extern "C" void* kg_qt_box_new(int32_t vertical, int32_t spacing) {
    auto* h = new QtHandle();
    auto* widget = new QWidget();
    QBoxLayout* layout = vertical != 0
        ? static_cast<QBoxLayout*>(new QVBoxLayout(widget))
        : static_cast<QBoxLayout*>(new QHBoxLayout(widget));
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(spacing < 0 ? 0 : spacing);
    h->widget = widget;
    h->box = layout;
    return h;
}

extern "C" void kg_qt_box_set_spacing(void* box, int32_t spacing) {
    auto* h = H(box);
    if (!h || !h->box) {
        return;
    }
    const int value = spacing < 0 ? 0 : spacing;
    if (h->box->spacing() != value) {
        h->box->setSpacing(value);
    }
}

extern "C" void kg_qt_box_set_vertical(void* box, int32_t vertical) {
    auto* h = H(box);
    if (!h || !h->widget) {
        return;
    }
    if (auto* splitter = qobject_cast<QSplitter*>(h->widget)) {
        splitter->setOrientation(vertical != 0 ? Qt::Vertical : Qt::Horizontal);
        return;
    }
    if (!h->box) {
        return;
    }
    const auto dir = vertical != 0 ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight;
    if (h->box->direction() != dir) {
        h->box->setDirection(dir);
        qt_apply_box_align(h);
    }
}

extern "C" void kg_qt_box_set_align(void* box, int32_t align) {
    auto* h = H(box);
    if (!h || !h->box) {
        return;
    }
    h->align = align;
    qt_apply_box_align(h);
}

extern "C" void kg_qt_box_set_margin(void* box, int32_t margin) {
    auto* h = H(box);
    if (!h || !h->widget) {
        return;
    }
    const int value = margin < 0 ? 0 : margin;
    h->widget->setContentsMargins(value, value, value, value);
}

extern "C" void kg_qt_box_append(void* box, void* child) {
    auto* b = H(box);
    auto* c = H(child);
    if (!b || !c || !b->widget || !c->widget) {
        return;
    }
    if (auto* splitter = qobject_cast<QSplitter*>(b->widget)) {
        const int idx = splitter->indexOf(c->widget);
        if (idx >= 0) {
            c->widget->setParent(nullptr);
        }
        splitter->addWidget(c->widget);
        c->widget->setVisible(c->visible);
        return;
    }
    if (!b->box) {
        return;
    }
    const int idx = b->box->indexOf(c->widget);
    if (idx >= 0) {
        b->box->removeWidget(c->widget);
    }
    b->box->addWidget(c->widget);
    qt_apply_box_align_child(b, c->widget);
    c->widget->setVisible(c->visible);
}

extern "C" void kg_qt_box_insert(void* box, void* child, int32_t pos) {
    auto* b = H(box);
    auto* c = H(child);
    if (!b || !c || !b->widget || !c->widget) {
        return;
    }
    if (auto* splitter = qobject_cast<QSplitter*>(b->widget)) {
        if (splitter->indexOf(c->widget) >= 0) {
            c->widget->setParent(nullptr);
        }
        int at = pos <= 0 ? 0 : pos;
        const int count = splitter->count();
        if (at > count) {
            at = count;
        }
        splitter->insertWidget(at, c->widget);
        c->widget->setVisible(c->visible);
        return;
    }
    if (!b->box) {
        return;
    }
    int idx = b->box->indexOf(c->widget);
    if (idx >= 0) {
        b->box->removeWidget(c->widget);
    }
    int at = pos <= 0 ? 0 : pos;
    const int count = b->box->count();
    if (at > count) {
        at = count;
    }
    b->box->insertWidget(at, c->widget);
    qt_apply_box_align_child(b, c->widget);
    c->widget->setVisible(c->visible);
}

extern "C" void kg_qt_box_remove(void* box, void* child) {
    auto* b = H(box);
    auto* c = H(child);
    if (!b || !c || !b->widget || !c->widget) {
        return;
    }
    if (auto* splitter = qobject_cast<QSplitter*>(b->widget)) {
        if (splitter->indexOf(c->widget) >= 0) {
            c->widget->setParent(nullptr);
        }
        c->widget->hide();
        return;
    }
    if (!b->box) {
        return;
    }
    const int idx = b->box->indexOf(c->widget);
    if (idx >= 0) {
        b->box->removeWidget(c->widget);
    }
    c->widget->hide();
}

extern "C" void kg_qt_box_reorder(void* box, void* child, int32_t pos) {
    auto* b = H(box);
    auto* c = H(child);
    if (!b || !c || !b->widget || !c->widget) {
        return;
    }
    if (auto* splitter = qobject_cast<QSplitter*>(b->widget)) {
        const int count = splitter->count();
        int at = pos <= 0 ? 0 : pos;
        const int idx = splitter->indexOf(c->widget);
        if (idx >= 0) {
            if (count > 0 && at >= count) {
                at = count - 1;
            }
            if (idx == at) {
                c->widget->setVisible(c->visible);
                return;
            }
            c->widget->setParent(nullptr);
        }
        const int remaining = splitter->count();
        if (at > remaining) {
            at = remaining;
        }
        splitter->insertWidget(at, c->widget);
        c->widget->setVisible(c->visible);
        return;
    }
    if (!b->box) {
        return;
    }
    const int count = b->box->count();
    int at = pos <= 0 ? 0 : pos;
    const int idx = b->box->indexOf(c->widget);
    if (idx >= 0) {
        if (count > 0 && at >= count) {
            at = count - 1;
        }
        if (idx == at) {
            c->widget->setVisible(c->visible);
            return;
        }
        b->box->removeWidget(c->widget);
    }
    const int remaining = b->box->count();
    if (at > remaining) {
        at = remaining;
    }
    b->box->insertWidget(at, c->widget);
    qt_apply_box_align_child(b, c->widget);
    c->widget->setVisible(c->visible);
}

// ---------------------------------------------------------------------------
// Scrolled (QScrollArea + inner box supplied by the Kigumi reconciler).
// ---------------------------------------------------------------------------
extern "C" void* kg_qt_scrolled_new(void) {
    auto* h = new QtHandle();
    auto* area = new QScrollArea();
    area->setWidgetResizable(true);
    area->setFrameShape(QFrame::NoFrame);
    area->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    h->widget = area;
    return h;
}

extern "C" void kg_qt_scrolled_set_child(void* scroll, void* child) {
    auto* h = H(scroll);
    if (!h || !h->widget) {
        return;
    }
    auto* area = static_cast<QScrollArea*>(h->widget);
    if (child) {
        auto* c = H(child);
        if (!c || !c->widget) {
            return;
        }
        if (area->widget() == c->widget) {
            c->widget->setVisible(c->visible);
            return;
        }
        if (area->widget()) {
            QWidget* old = area->takeWidget();
            if (old) {
                old->hide();
            }
        }
        area->setWidget(c->widget);
        c->widget->setVisible(c->visible);
    } else {
        if (area->widget()) {
            QWidget* old = area->takeWidget();
            if (old) {
                old->hide();
            }
        }
    }
}

extern "C" void kg_qt_scrolled_set_vertical(void* scroll, int32_t vertical) {
    auto* h = H(scroll);
    if (!h || !h->widget) {
        return;
    }
    auto* area = static_cast<QScrollArea*>(h->widget);
    if (vertical != 0) {
        area->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    } else {
        area->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        area->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    }
}

// ---------------------------------------------------------------------------
// Split (QSplitter).
// ---------------------------------------------------------------------------
static void qt_apply_split_position(QtHandle* h) {
    if (!h || !h->widget) {
        return;
    }
    auto* splitter = qobject_cast<QSplitter*>(h->widget);
    if (!splitter) {
        return;
    }
    int total = splitter->orientation() == Qt::Horizontal ? splitter->width() : splitter->height();
    if (total <= 0) {
        total = 1000;
    }
    int first = (int)(h->splitFraction * (double)total);
    if (first < 0) {
        first = 0;
    }
    if (first > total) {
        first = total;
    }
    splitter->setSizes(QList<int>{first, total - first});
}

extern "C" void* kg_qt_split_new(int32_t vertical, double fraction) {
    auto* h = new QtHandle();
    auto* splitter = new QSplitter(vertical != 0 ? Qt::Vertical : Qt::Horizontal);
    splitter->setChildrenCollapsible(false);
    h->widget = splitter;
    h->splitFraction = fraction;
    return h;
}

extern "C" void kg_qt_split_set(void* pane, int32_t vertical, double fraction, int32_t update_position) {
    auto* h = H(pane);
    if (!h || !h->widget) {
        return;
    }
    auto* splitter = qobject_cast<QSplitter*>(h->widget);
    if (!splitter) {
        return;
    }
    splitter->setOrientation(vertical != 0 ? Qt::Vertical : Qt::Horizontal);
    h->splitFraction = fraction;
    if (update_position != 0) {
        qt_apply_split_position(h);
    }
}

// ---------------------------------------------------------------------------
// Label.
// ---------------------------------------------------------------------------
extern "C" void* kg_qt_label_new(const char* utf8) {
    auto* h = new QtHandle();
    auto* label = new QLabel();
    label->setTextFormat(Qt::PlainText);
    label->setText(fromUtf8(utf8));
    h->widget = label;
    return h;
}

extern "C" void kg_qt_label_set_text(void* label, const char* utf8) {
    auto* h = H(label);
    if (!h || !h->widget) {
        return;
    }
    auto* l = static_cast<QLabel*>(h->widget);
    const QString text = fromUtf8(utf8);
    if (l->text() != text) {
        l->setText(text);
    }
}

extern "C" void kg_qt_label_set_selectable(void* label, int32_t selectable) {
    auto* h = H(label);
    if (!h || !h->widget) {
        return;
    }
    auto* l = static_cast<QLabel*>(h->widget);
    if (selectable != 0) {
        l->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        l->setFocusPolicy(Qt::ClickFocus);
    } else {
        l->setTextInteractionFlags(Qt::NoTextInteraction);
        l->setFocusPolicy(Qt::NoFocus);
    }
}

// ---------------------------------------------------------------------------
// Button.
// ---------------------------------------------------------------------------
extern "C" void* kg_qt_button_new(const char* utf8) {
    auto* h = new QtHandle();
    auto* button = new QPushButton();
    button->setText(mnemonicText(utf8));
    h->widget = button;
    h->buttonStyle = -1;
    return h;
}

extern "C" void kg_qt_button_set_label(void* btn, const char* utf8) {
    auto* h = H(btn);
    if (!h || !h->widget) {
        return;
    }
    auto* b = static_cast<QPushButton*>(h->widget);
    const QString text = mnemonicText(utf8);
    if (b->text() != text) {
        b->setText(text);
    }
}

extern "C" void kg_qt_button_set_style(void* btn, int32_t style) {
    auto* h = H(btn);
    if (!h || !h->widget || h->buttonStyle == style) {
        return;
    }
    auto* b = static_cast<QPushButton*>(h->widget);
    b->setDefault(false);
    b->setFlat(false);
    b->setStyleSheet(QString());
    switch (style) {
        case 1: // Suggested
            b->setDefault(true);
            break;
        case 2: // Destructive: red button styling
            b->setStyleSheet(QStringLiteral(
                "QPushButton { color: #ffffff; background-color: #c01c28; }"
                "QPushButton:disabled { color: #ffffff; background-color: #8c8c8c; }"));
            break;
        case 3: // Flat
            b->setFlat(true);
            break;
        default: // Default
            break;
    }
    h->buttonStyle = style;
}

extern "C" void kg_qt_button_on_click(void* btn, void* ud, int64_t node) {
    auto* h = H(btn);
    if (!h || !h->widget) {
        return;
    }
    auto* b = static_cast<QPushButton*>(h->widget);
    QObject::connect(b, &QPushButton::clicked, [ud, node](bool) {
        emitEvent(ud, node, 0, 0, nullptr);
    });
}

// ---------------------------------------------------------------------------
// Common widget operations.
// ---------------------------------------------------------------------------
extern "C" void kg_qt_widget_set_visible(void* w, int32_t visible) {
    auto* h = H(w);
    if (!h || !h->widget) {
        return;
    }
    h->visible = visible != 0;
    h->widget->setVisible(h->visible);
}

extern "C" void kg_qt_widget_set_enabled(void* w, int32_t enabled) {
    auto* h = H(w);
    if (!h || !h->widget) {
        return;
    }
    const bool want = enabled != 0;
    if (h->widget->isEnabled() != want) {
        h->widget->setEnabled(want);
    }
}

extern "C" void kg_qt_widget_free(void* w) {
    auto* h = H(w);
    if (!h) {
        return;
    }
    delete h->widget;
    delete h;
}

extern "C" void kg_qt_widget_focus(void* w) {
    auto* h = H(w);
    if (!h || !h->widget) {
        return;
    }
    h->widget->setFocus(Qt::OtherFocusReason);
}

extern "C" void kg_qt_widget_set_grow(void* w, int32_t grow) {
    auto* h = H(w);
    if (!h || !h->widget) {
        return;
    }
    QWidget* parent = h->widget->parentWidget();
    QLayout* layout = parent ? parent->layout() : nullptr;
    if (auto* box = qobject_cast<QBoxLayout*>(layout)) {
        const int index = box->indexOf(h->widget);
        if (index >= 0) {
            box->setStretch(index, grow != 0 ? 1 : 0);
        }
    }
}

// ---------------------------------------------------------------------------
// TextField (QLineEdit).
// ---------------------------------------------------------------------------
extern "C" void* kg_qt_entry_new(const char* utf8, const char* placeholder) {
    auto* h = new QtHandle();
    auto* edit = new QLineEdit();
    edit->setText(fromUtf8(utf8));
    edit->setPlaceholderText(fromUtf8(placeholder));
    h->widget = edit;
    return h;
}

extern "C" void kg_qt_entry_set_text(void* entry, const char* utf8) {
    auto* h = H(entry);
    if (!h || !h->widget) {
        return;
    }
    auto* edit = static_cast<QLineEdit*>(h->widget);
    const QString text = fromUtf8(utf8);
    // Only write when the native value differs, to preserve cursor/IME state.
    if (edit->text() != text) {
        edit->setText(text);
    }
}

extern "C" const char* kg_qt_entry_text(void* entry) {
    static thread_local QByteArray out;
    auto* h = H(entry);
    if (!h || !h->widget) {
        out.clear();
        return out.constData();
    }
    auto* edit = static_cast<QLineEdit*>(h->widget);
    out = edit->text().toUtf8();
    return out.constData();
}

extern "C" void kg_qt_entry_set_placeholder(void* entry, const char* utf8) {
    auto* h = H(entry);
    if (!h || !h->widget) {
        return;
    }
    auto* edit = static_cast<QLineEdit*>(h->widget);
    const QString text = fromUtf8(utf8);
    if (edit->placeholderText() != text) {
        edit->setPlaceholderText(text);
    }
}

extern "C" void kg_qt_entry_on_change(void* entry, void* ud, int64_t node) {
    auto* h = H(entry);
    if (!h || !h->widget) {
        return;
    }
    auto* edit = static_cast<QLineEdit*>(h->widget);
    QObject::connect(edit, &QLineEdit::textChanged, [ud, node](const QString& text) {
        if (g_syncing || g_closed.load()) {
            return;
        }
        const QByteArray utf8 = text.toUtf8();
        kg_chino_qt_event(ud, node, 1, 0, utf8.constData());
    });
}

extern "C" void kg_qt_entry_on_submit(void* entry, void* ud, int64_t node) {
    auto* h = H(entry);
    if (!h || !h->widget) {
        return;
    }
    auto* edit = static_cast<QLineEdit*>(h->widget);
    QObject::connect(edit, &QLineEdit::returnPressed, [ud, node, edit]() {
        if (g_syncing || g_closed.load()) {
            return;
        }
        const QByteArray utf8 = edit->text().toUtf8();
        kg_chino_qt_event(ud, node, 3, 0, utf8.constData());
    });
}

// ---------------------------------------------------------------------------
// TextArea (QPlainTextEdit).
// ---------------------------------------------------------------------------
extern "C" void* kg_qt_text_area_new() {
    auto* h = new QtHandle();
    auto* edit = new QPlainTextEdit();
    h->widget = edit;
    return h;
}

extern "C" void kg_qt_text_area_set(void* area, const char* utf8, int32_t editable, int32_t monospace) {
    auto* h = H(area);
    if (!h || !h->widget) {
        return;
    }
    auto* edit = static_cast<QPlainTextEdit*>(h->widget);
    const QString text = fromUtf8(utf8);
    if (edit->toPlainText() != text) {
        edit->setPlainText(text);
    }
    edit->setReadOnly(editable == 0);
    QFont font;
    if (monospace != 0) {
        font.setFamily(QStringLiteral("monospace"));
        font.setStyleHint(QFont::Monospace);
    }
    edit->setFont(font);
}

extern "C" const char* kg_qt_text_area_text(void* area) {
    static thread_local QByteArray out;
    auto* h = H(area);
    if (!h || !h->widget) {
        out.clear();
        return out.constData();
    }
    auto* edit = static_cast<QPlainTextEdit*>(h->widget);
    out = edit->toPlainText().toUtf8();
    return out.constData();
}

extern "C" void kg_qt_text_area_on_change(void* area, void* ud, int64_t node) {
    auto* h = H(area);
    if (!h || !h->widget) {
        return;
    }
    auto* edit = static_cast<QPlainTextEdit*>(h->widget);
    QObject::connect(edit, &QPlainTextEdit::textChanged, [edit, ud, node]() {
        if (g_syncing || g_closed.load()) {
            return;
        }
        const QByteArray utf8 = edit->toPlainText().toUtf8();
        emitEvent(ud, node, 1, 0, utf8.constData());
    });
}

// ---------------------------------------------------------------------------
// Checkbox.
// ---------------------------------------------------------------------------
extern "C" void* kg_qt_check_new(const char* utf8, int32_t active) {
    auto* h = new QtHandle();
    auto* check = new QCheckBox();
    check->setText(mnemonicText(utf8));
    check->setChecked(active != 0);
    h->widget = check;
    return h;
}

extern "C" void kg_qt_check_set_active(void* check, int32_t active) {
    auto* h = H(check);
    if (!h || !h->widget) {
        return;
    }
    auto* cb = static_cast<QCheckBox*>(h->widget);
    const bool want = active != 0;
    if (cb->isChecked() != want) {
        cb->setChecked(want);
    }
}

extern "C" int32_t kg_qt_check_active(void* check) {
    auto* h = H(check);
    if (!h || !h->widget) {
        return 0;
    }
    return static_cast<QCheckBox*>(h->widget)->isChecked() ? 1 : 0;
}

extern "C" void kg_qt_check_set_label(void* check, const char* utf8) {
    auto* h = H(check);
    if (!h || !h->widget) {
        return;
    }
    auto* cb = static_cast<QCheckBox*>(h->widget);
    const QString text = mnemonicText(utf8);
    if (cb->text() != text) {
        cb->setText(text);
    }
}

extern "C" void kg_qt_check_on_toggle(void* check, void* ud, int64_t node) {
    auto* h = H(check);
    if (!h || !h->widget) {
        return;
    }
    auto* cb = static_cast<QCheckBox*>(h->widget);
    QObject::connect(cb, &QCheckBox::toggled, [ud, node](bool checked) {
        emitEvent(ud, node, 2, checked ? 1 : 0, nullptr);
    });
}

// ---------------------------------------------------------------------------
// StatusPage: vertical box with a bold title label and description label.
// ---------------------------------------------------------------------------
extern "C" void* kg_qt_status_new(void) {
    auto* h = new QtHandle();
    auto* page = new QWidget();
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(24, 24, 24, 24);
    layout->setSpacing(8);

    auto* title = new QLabel(page);
    title->setTextFormat(Qt::PlainText);
    QFont font = title->font();
    font.setBold(true);
    if (font.pointSize() > 0) {
        font.setPointSize(font.pointSize() + 6);
    }
    title->setFont(font);

    auto* desc = new QLabel(page);
    desc->setTextFormat(Qt::PlainText);
    desc->setWordWrap(true);

    layout->addWidget(title);
    layout->addWidget(desc);
    layout->addStretch(1);

    h->widget = page;
    h->titleLabel = title;
    h->descLabel = desc;
    return h;
}

extern "C" void kg_qt_status_set_title(void* page, const char* utf8) {
    auto* h = H(page);
    if (!h || !h->titleLabel) {
        return;
    }
    const QString text = fromUtf8(utf8);
    if (h->titleLabel->text() != text) {
        h->titleLabel->setText(text);
    }
}

extern "C" void kg_qt_status_set_description(void* page, const char* utf8) {
    auto* h = H(page);
    if (!h || !h->descLabel) {
        return;
    }
    const QString text = fromUtf8(utf8);
    if (h->descLabel->text() != text) {
        h->descLabel->setText(text);
    }
}

// ---------------------------------------------------------------------------
// Progress (0..1 fraction mapped to a 0..1000 progress bar).
// ---------------------------------------------------------------------------
extern "C" void* kg_qt_progress_new(void) {
    auto* h = new QtHandle();
    auto* bar = new QProgressBar();
    bar->setRange(0, 1000);
    bar->setValue(0);
    bar->setTextVisible(false);
    h->widget = bar;
    return h;
}

extern "C" void kg_qt_progress_set_fraction(void* p, double fraction) {
    auto* h = H(p);
    if (!h || !h->widget) {
        return;
    }
    double f = fraction;
    if (!(f >= 0.0)) {
        f = 0.0;
    } else if (f > 1.0) {
        f = 1.0;
    }
    const int value = static_cast<int>(f * 1000.0 + 0.5);
    auto* bar = static_cast<QProgressBar*>(h->widget);
    if (bar->value() != value) {
        bar->setValue(value);
    }
}

// ---------------------------------------------------------------------------
// Separator (QFrame horizontal line).
// ---------------------------------------------------------------------------
extern "C" void* kg_qt_separator_new(void) {
    auto* h = new QtHandle();
    auto* line = new QFrame();
    line->setFrameShape(QFrame::HLine);
    line->setFrameShadow(QFrame::Sunken);
    h->widget = line;
    return h;
}

// ---------------------------------------------------------------------------
// Accessibility (QWidget accessible name and description).
// ---------------------------------------------------------------------------
extern "C" void kg_qt_widget_set_accessible(void* w, const char* label, const char* description) {
    auto* h = H(w);
    if (!h || !h->widget) {
        return;
    }
    h->widget->setAccessibleName(fromUtf8(label));
    h->widget->setAccessibleDescription(fromUtf8(description));
}

// ---------------------------------------------------------------------------
// Modal dialogs (QDialog).
// ---------------------------------------------------------------------------
extern "C" void* kg_qt_dialog_new(int32_t kind) {
    auto* h = new QtHandle();
    auto* dialog = new ChinoDialog();
    dialog->handle = h;
    dialog->setModal(true);
    h->widget = dialog;
    h->dialogKind = kind;

    auto* layout = new QVBoxLayout(dialog);
    auto* title = new QLabel();
    QFont titleFont = title->font();
    titleFont.setBold(true);
    title->setFont(titleFont);
    auto* message = new QLabel();
    message->setWordWrap(true);
    auto* buttons = new QHBoxLayout();
    buttons->addStretch(1);
    auto* cancel = new QPushButton();
    auto* confirm = new QPushButton();
    confirm->setDefault(true);
    buttons->addWidget(cancel);
    buttons->addWidget(confirm);
    layout->addWidget(title);
    layout->addWidget(message);
    layout->addLayout(buttons);
    h->dialogTitle = title;
    h->dialogMessage = message;
    h->dialogConfirm = confirm;
    h->dialogCancel = cancel;

    QObject::connect(cancel, &QPushButton::clicked, [h]() {
        if (!h->dialogOpen) {
            return;
        }
        h->dialogOpen = false;
        if (h->widget) {
            h->widget->hide();
        }
        emitEvent(h->dialogUd, h->dialogNode, 4, 0, nullptr);
    });
    QObject::connect(confirm, &QPushButton::clicked, [h]() {
        if (!h->dialogOpen) {
            return;
        }
        h->dialogOpen = false;
        if (h->widget) {
            h->widget->hide();
        }
        emitEvent(h->dialogUd, h->dialogNode, 4, 1, nullptr);
    });
    QObject::connect(dialog, &QDialog::rejected, [h]() {
        if (!h->dialogOpen) {
            return;
        }
        h->dialogOpen = false;
        if (h->widget) {
            h->widget->hide();
        }
        emitEvent(h->dialogUd, h->dialogNode, 4, 0, nullptr);
    });
    return h;
}

extern "C" void kg_qt_dialog_set(void* dialog, const char* title, const char* message, const char* confirm_label, const char* cancel_label) {
    auto* h = H(dialog);
    if (!h) {
        return;
    }
    const QString titleText = fromUtf8(title);
    const QString messageText = fromUtf8(message);
    const QString confirmText = (confirm_label && *confirm_label) ? fromUtf8(confirm_label) : QStringLiteral("Confirm");
    const QString cancelText = (cancel_label && *cancel_label) ? fromUtf8(cancel_label) : QStringLiteral("Cancel");
    if (h->dialogTitle) {
        if (h->dialogTitle->text() != titleText) {
            h->dialogTitle->setText(titleText);
        }
        h->dialogTitle->setVisible(!titleText.isEmpty());
    }
    if (h->dialogMessage) {
        if (h->dialogMessage->text() != messageText) {
            h->dialogMessage->setText(messageText);
        }
        h->dialogMessage->setVisible(!messageText.isEmpty());
    }
    if (h->widget) {
        h->widget->setWindowTitle(titleText);
    }
    if (h->dialogConfirm) {
        h->dialogConfirm->setText(mnemonicText(confirm_label ? confirm_label : "Confirm"));
        h->dialogConfirm->setVisible(true);
    }
    if (h->dialogCancel) {
        h->dialogCancel->setText(mnemonicText(cancel_label ? cancel_label : "Cancel"));
        h->dialogCancel->setVisible(h->dialogKind != 0);
    }
}

extern "C" void kg_qt_dialog_on_result(void* dialog, void* ud, int64_t node) {
    auto* h = H(dialog);
    if (!h) {
        return;
    }
    h->dialogUd = ud;
    h->dialogNode = node;
}

extern "C" void kg_qt_dialog_set_open(void* dialog, int32_t open) {
    auto* h = H(dialog);
    if (!h || !h->widget) {
        return;
    }
    const bool wantOpen = open != 0;
    if (wantOpen == h->dialogOpen) {
        return;
    }
    h->dialogOpen = wantOpen;
    if (wantOpen) {
        if (QWidget* parent = QApplication::activeWindow()) {
            if (parent != h->widget) {
                h->widget->setParent(parent, Qt::Dialog);
            }
        }
        h->widget->show();
        h->widget->raise();
        h->widget->activateWindow();
    } else {
        h->widget->hide();
    }
}

extern "C" void kg_qt_dialog_free(void* dialog) {
    auto* h = H(dialog);
    if (!h) {
        return;
    }
    h->dialogOpen = false;
    h->dialogUd = nullptr;
    h->dialogNode = 0;
    delete h->widget;
    delete h;
}
