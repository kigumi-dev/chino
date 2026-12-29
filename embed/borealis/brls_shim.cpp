#include <borealis.hpp>
#include <yoga/Yoga.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

extern "C" {
int32_t kg_chino_tk_activate(void* ud);
int32_t kg_chino_tk_render(void* ud);
void kg_chino_tk_event(void* ud, int64_t node, int32_t kind, int64_t iparam, const char* text);
int32_t kg_chino_tk_can_close(void* ud);
void kg_chino_tk_teardown(void* ud);
}

namespace
{

enum EventKind : int32_t
{
    EVENT_CLICK  = 0,
    EVENT_TEXT   = 1,
    EVENT_TOGGLE = 2,
    EVENT_SUBMIT = 3,
};

std::atomic<bool> g_dirty{ false };
std::atomic<void*> g_ud{ nullptr };
int g_sync                    = 0;
bool g_tearing_down           = false;
brls::Activity* g_activity    = nullptr;
brls::View* g_shown          = nullptr;

bool syncing() { return g_sync > 0; }

brls::View* V(void* p) { return static_cast<brls::View*>(p); }

std::string str(const char* utf8) { return utf8 ? std::string(utf8) : std::string(); }

void emit(int64_t node, int32_t kind, int64_t iparam, const char* text)
{
    void* ud = g_ud.load(std::memory_order_acquire);
    if (syncing() || g_tearing_down || !ud)
        return;
    kg_chino_tk_event(ud, node, kind, iparam, text);
}

NVGcolor themeColor(const char* name) { return brls::Application::getTheme()[name]; }

class ChinoSplit : public brls::Box
{
  public:
    ChinoSplit(bool vertical, double fraction)
        : brls::Box(vertical ? brls::Axis::COLUMN : brls::Axis::ROW)
        , fraction(fraction)
    {
        this->setGrow(1.0f);
        this->setAlignItems(brls::AlignItems::STRETCH);
    }

    void relayout()
    {
        auto& kids = this->getChildren();
        bool vertical = this->getAxis() == brls::Axis::COLUMN;
        for (size_t i = 0; i < kids.size(); i++)
        {
            brls::View* kid = kids[i];
            if (i == 0)
            {
                kid->setGrow(0.0f);
                kid->setShrink(0.0f);
                if (vertical)
                    kid->setHeightPercentage((float)(fraction * 100.0));
                else
                    kid->setWidthPercentage((float)(fraction * 100.0));
            }
            else
            {
                kid->setGrow(1.0f);
            }
        }
    }

    double fraction;
};

class ChinoStatus : public brls::Box
{
  public:
    ChinoStatus()
        : brls::Box(brls::Axis::COLUMN)
    {
        this->setGrow(1.0f);
        this->setJustifyContent(brls::JustifyContent::CENTER);
        this->setAlignItems(brls::AlignItems::CENTER);
        this->setPadding(40.0f);

        title = new brls::Label();
        title->setFontSize(32.0f);
        title->setHorizontalAlign(brls::HorizontalAlign::CENTER);
        title->setMarginBottom(16.0f);
        this->addView(title);

        description = new brls::Label();
        description->setFontSize(20.0f);
        description->setTextColor(themeColor("brls/text_disabled"));
        description->setHorizontalAlign(brls::HorizontalAlign::CENTER);
        description->setIsWrapping(true);
        this->addView(description);
    }

    brls::Label* title;
    brls::Label* description;
};

class ChinoProgress : public brls::Box
{
  public:
    ChinoProgress()
        : brls::Box(brls::Axis::ROW)
    {
        this->setHeight(10.0f);
        this->setCornerRadius(5.0f);
        this->setBackgroundColor(themeColor("brls/sidebar/separator"));
        this->setMarginTop(8.0f);
        this->setMarginBottom(8.0f);

        fill = new brls::Rectangle(themeColor("brls/accent"));
        fill->setCornerRadius(5.0f);
        fill->setHeight(10.0f);
        fill->setWidthPercentage(0.0f);
        this->addView(fill);
    }

    void setFraction(double fraction)
    {
        double f = std::clamp(fraction, 0.0, 1.0);
        fill->setWidthPercentage((float)(f * 100.0));
    }

    brls::Rectangle* fill;
};

class ChinoInput : public brls::InputCell
{
  public:
    ChinoInput()
    {
        this->init(
            "", "", [this](std::string text) {
                if (!bound)
                    return;
                emit(node, EVENT_TEXT, 0, text.c_str());
                if (submitBound)
                    emit(node, EVENT_SUBMIT, 0, text.c_str());
            },
            "Not set", "", 1024);
    }

    bool bound        = false;
    bool submitBound  = false;
    int64_t node      = -1;
};

class ChinoTextArea : public brls::Box
{
  public:
    ChinoTextArea()
        : brls::Box(brls::Axis::COLUMN)
    {
        this->setFocusable(true);
        this->setPadding(12.0f, 16.0f, 12.0f, 16.0f);
        this->setCornerRadius(6.0f);
        this->setBackgroundColor(themeColor("brls/highlight/background"));
        this->setMarginTop(4.0f);
        this->setMarginBottom(4.0f);

        text = new brls::Label();
        text->setHorizontalAlign(brls::HorizontalAlign::LEFT);
        text->setIsWrapping(true);
        text->setFontSize(18.0f);
        this->addView(text);

        this->registerClickAction([this](brls::View*) {
            if (!editable || !bound)
                return false;
            brls::Application::getImeManager()->openForText(
                [this](std::string value) {
                    current = value;
                    emit(node, EVENT_TEXT, 0, value.c_str());
                },
                "", "", 4096, current);
            return true;
        });
    }

    std::string current;
    bool editable = true;
    bool bound    = false;
    int64_t node  = -1;
    brls::Label* text;
};

class ChinoCheck : public brls::BooleanCell
{
  public:
    explicit ChinoCheck(bool on)
    {
        this->init("", on, [this](bool value) {
            if (bound)
                emit(node, EVENT_TOGGLE, value ? 1 : 0, nullptr);
        });
    }

    bool bound   = false;
    int64_t node = -1;
};

class ChinoFrame : public brls::AppletFrame
{
  public:
    using brls::AppletFrame::setContentView;
};

brls::Box* asBox(void* p)
{
    return p ? dynamic_cast<brls::Box*>(V(p)) : nullptr;
}

size_t indexOf(brls::Box* box, brls::View* child)
{
    auto& kids = box->getChildren();
    auto it    = std::find(kids.begin(), kids.end(), child);
    return (size_t)(it - kids.begin());
}

void detach(brls::Box* box, brls::View* child)
{
    if (box->getLastFocusedView() == child)
        box->setLastFocusedView(nullptr);
    box->removeView(child, false);
    child->setParent(nullptr);
}

void relayoutIfSplit(brls::Box* box)
{
    if (auto* split = dynamic_cast<ChinoSplit*>(box))
        split->relayout();
}

void ensureFocus()
{
    if (brls::Application::getCurrentFocus() || !g_activity)
        return;
    if (brls::View* view = g_activity->getDefaultFocus())
        brls::Application::giveFocus(view);
}

struct ChinoDialogHandle;

class ChinoDialog : public brls::Dialog
{
  public:
    explicit ChinoDialog(const std::string& text)
        : brls::Dialog(text)
    {
    }

    void dismiss(std::function<void(void)> cb = [] {}) override;
    std::weak_ptr<ChinoDialogHandle> owner;
};

struct ChinoDialogHandle
{
    int32_t kind             = 1;
    std::string title;
    std::string message;
    std::string confirmLabel = "Confirm";
    std::string cancelLabel  = "Cancel";
    void* ud                 = nullptr;
    int64_t node             = -1;
    bool open                = false;
    ChinoDialog* active      = nullptr;
};

using ChinoDialogHandlePtr = std::shared_ptr<ChinoDialogHandle>;

std::vector<std::weak_ptr<ChinoDialogHandle>> g_pendingDialogs;

void sendDialogResult(const ChinoDialogHandlePtr& h, bool confirmed)
{
    if (!h || !h->open)
        return;
    h->open = false;
    void* ud   = h->ud;
    int64_t node = h->node;
    if (ud && node >= 0 && !syncing() && !g_tearing_down)
        kg_chino_tk_event(ud, node, 4, confirmed ? 1 : 0, nullptr);
}

void showDialog(const ChinoDialogHandlePtr& h)
{
    if (!h || !h->open || h->active)
        return;
    std::string text = h->title;
    if (!h->message.empty())
    {
        if (!text.empty())
            text += "\n\n";
        text += h->message;
    }
    if (text.empty())
        text = " ";

    auto* dlg   = new ChinoDialog(text);
    std::weak_ptr<ChinoDialogHandle> weak = h;
    dlg->owner  = weak;
    h->active   = dlg;
    if (h->kind == 0)
    {
        dlg->addButton(h->confirmLabel, [weak]() {
            if (auto locked = weak.lock())
                sendDialogResult(locked, true);
        });
    }
    else
    {
        dlg->addButton(h->cancelLabel, [weak]() {
            if (auto locked = weak.lock())
                sendDialogResult(locked, false);
        });
        dlg->addButton(h->confirmLabel, [weak]() {
            if (auto locked = weak.lock())
                sendDialogResult(locked, true);
        });
    }
    dlg->open();
}

void ChinoDialog::dismiss(std::function<void(void)> cb)
{
    std::weak_ptr<ChinoDialogHandle> weak = owner;
    owner.reset();
    if (auto h = weak.lock())
    {
        if (h->active == this)
            h->active = nullptr;
    }
    auto wrapped = [weak, cb]() {
        if (cb)
            cb();
        if (auto h = weak.lock())
        {
            if (h->open)
                sendDialogResult(h, false);
        }
    };
    brls::Dialog::dismiss(wrapped);
}

ChinoDialogHandlePtr lockDialogHandle(void* dialog)
{
    auto* holder = static_cast<ChinoDialogHandlePtr*>(dialog);
    if (!holder || !*holder)
        return nullptr;
    return *holder;
}

} // namespace

extern "C" {

int32_t kg_tk_run(void* ud, const char* title)
{
    if (g_ud.load(std::memory_order_acquire))
        return 2;
    if (!brls::Application::init())
        return 1;
    brls::Application::createWindow(str(title));

    g_ud.store(ud, std::memory_order_release);
    g_tearing_down = false;
    g_dirty.store(false);

    brls::Application::getExitEvent()->subscribe([ud] {
        g_tearing_down = true;
        g_sync++;
        kg_chino_tk_teardown(ud);
        g_sync--;
    });

    kg_chino_tk_activate(ud);
    ensureFocus();

    while (brls::Application::mainLoop())
    {
        if (g_dirty.exchange(false))
        {
            kg_chino_tk_render(ud);
            ensureFocus();
        }
    }

    g_ud.store(nullptr, std::memory_order_release);
    g_activity = nullptr;
    g_shown    = nullptr;
    return 0;
}

int32_t kg_tk_space_px(int32_t level)
{
    static const int32_t px[] = { 0, 10, 20, 30 };
    return level >= 0 && level < 4 ? px[level] : 0;
}

void kg_tk_schedule(void* ud)
{
    if (ud && ud == g_ud.load(std::memory_order_acquire))
        g_dirty.store(true, std::memory_order_release);
}

void kg_tk_quit() { brls::Application::quit(); }

void kg_tk_sync_begin() { g_sync++; }

void kg_tk_sync_end()
{
    if (g_sync > 0)
        g_sync--;
}

void* kg_tk_window_new()
{
    auto* frame = new ChinoFrame();
    frame->setFooterVisibility(brls::Visibility::VISIBLE);
    return frame;
}

void kg_tk_window_set_title(void* win, const char* utf8)
{
    if (auto* frame = dynamic_cast<brls::AppletFrame*>(V(win)))
        frame->setTitle(str(utf8));
}

void kg_tk_window_set_content(void* win, void* child)
{
    auto* frame = dynamic_cast<ChinoFrame*>(V(win));
    if (!frame || !child)
        return;
    frame->setContentView(V(child));
}

void kg_tk_window_present(void* win)
{
    auto* frame = dynamic_cast<brls::AppletFrame*>(V(win));
    if (!frame || g_tearing_down)
        return;
    if (!g_activity)
    {
        g_activity = new brls::Activity(frame);
        brls::Application::pushActivity(g_activity);
    }
    else
    {
        g_activity->setContentView(frame);
    }
    g_shown = frame;
    auto pending = std::move(g_pendingDialogs);
    g_pendingDialogs.clear();
    for (auto& weak : pending)
    {
        if (auto h = weak.lock())
            showDialog(h);
    }
}

void kg_tk_window_free(void* win)
{
    // The presented frame belongs to the activity; borealis frees it with the activity.
    if (!win || V(win) == g_shown || g_tearing_down)
        return;
    V(win)->freeView();
}

void* kg_tk_box_new(int32_t vertical, int32_t spacing)
{
    auto* box = new brls::Box(vertical ? brls::Axis::COLUMN : brls::Axis::ROW);
    box->setAlignItems(brls::AlignItems::STRETCH);
    YGNodeStyleSetGap(box->getYGNode(), YGGutterAll, (float)spacing);
    return box;
}

void kg_tk_box_insert(void* box, void* child, int32_t pos)
{
    brls::Box* b = asBox(box);
    if (!b || !child)
        return;
    size_t at = std::min((size_t)std::max(pos, 0), b->getChildren().size());
    b->addView(V(child), at);
    relayoutIfSplit(b);
}

void kg_tk_box_remove(void* box, void* child)
{
    brls::Box* b = asBox(box);
    if (!b || !child || g_tearing_down)
        return;
    if (indexOf(b, V(child)) >= b->getChildren().size())
        return;
    detach(b, V(child));
    relayoutIfSplit(b);
}

void kg_tk_box_reorder(void* box, void* child, int32_t pos)
{
    brls::Box* b = asBox(box);
    if (!b || !child)
        return;
    size_t current = indexOf(b, V(child));
    size_t target  = (size_t)std::max(pos, 0);
    if (current >= b->getChildren().size() || current == target)
        return;
    detach(b, V(child));
    b->addView(V(child), std::min(target, b->getChildren().size()));
    relayoutIfSplit(b);
}

void kg_tk_box_set_spacing(void* box, int32_t spacing)
{
    if (brls::Box* b = asBox(box))
    {
        YGNodeStyleSetGap(b->getYGNode(), YGGutterAll, (float)spacing);
        b->invalidate();
    }
}

void kg_tk_box_set_vertical(void* box, int32_t vertical)
{
    if (brls::Box* b = asBox(box))
        b->setAxis(vertical ? brls::Axis::COLUMN : brls::Axis::ROW);
}

void kg_tk_box_set_align(void* box, int32_t align)
{
    brls::Box* b = asBox(box);
    if (!b)
        return;
    switch (align)
    {
        case 0:
            b->setAlignItems(brls::AlignItems::FLEX_START);
            break;
        case 1:
            b->setAlignItems(brls::AlignItems::CENTER);
            break;
        case 2:
            b->setAlignItems(brls::AlignItems::FLEX_END);
            break;
        default:
            b->setAlignItems(brls::AlignItems::STRETCH);
            break;
    }
}

void kg_tk_box_set_margin(void* box, int32_t margin)
{
    if (brls::Box* b = asBox(box))
        b->setPadding((float)margin);
}

void* kg_tk_scrolled_new(int32_t vertical)
{
    (void)vertical;
    auto* scroll = new brls::ScrollingFrame();
    scroll->setGrow(1.0f);
    return scroll;
}

void kg_tk_scrolled_set_child(void* scroll, void* child)
{
    // Clearing is a no-op: the content stays owned by the frame and is freed with it.
    auto* frame = dynamic_cast<brls::ScrollingFrame*>(V(scroll));
    if (!frame || !child)
        return;
    frame->setContentView(V(child));
}

void* kg_tk_split_new(int32_t vertical, double fraction) { return new ChinoSplit(vertical != 0, fraction); }

void kg_tk_split_set(void* pane, int32_t vertical, double fraction, int32_t update_position)
{
    auto* split = dynamic_cast<ChinoSplit*>(V(pane));
    if (!split)
        return;
    split->setAxis(vertical ? brls::Axis::COLUMN : brls::Axis::ROW);
    if (update_position)
        split->fraction = fraction;
    split->relayout();
}

void* kg_tk_label_new()
{
    auto* label = new brls::Label();
    label->setHorizontalAlign(brls::HorizontalAlign::LEFT);
    label->setIsWrapping(true);
    return label;
}

void kg_tk_label_set_text(void* label, const char* utf8)
{
    if (auto* l = dynamic_cast<brls::Label*>(V(label)))
        l->setText(str(utf8));
}

void* kg_tk_button_new() { return new brls::Button(); }

void kg_tk_button_set_label(void* btn, const char* utf8)
{
    if (auto* b = dynamic_cast<brls::Button*>(V(btn)))
        b->setText(str(utf8));
}

void kg_tk_button_set_style(void* btn, int32_t style)
{
    auto* b = dynamic_cast<brls::Button*>(V(btn));
    if (!b)
        return;
    switch (style)
    {
        case 1:
            b->setStyle(&brls::BUTTONSTYLE_PRIMARY);
            break;
        case 2:
            b->setStyle(&brls::BUTTONSTYLE_BORDERED);
            b->setTextColor(nvgRGB(232, 72, 72));
            break;
        case 3:
            b->setStyle(&brls::BUTTONSTYLE_BORDERLESS);
            break;
        default:
            b->setStyle(&brls::BUTTONSTYLE_DEFAULT);
            break;
    }
}

void kg_tk_button_on_click(void* btn, void* ud, int64_t node)
{
    (void)ud;
    auto* b = dynamic_cast<brls::Button*>(V(btn));
    if (!b)
        return;
    b->registerClickAction([node](brls::View*) {
        emit(node, EVENT_CLICK, 0, nullptr);
        return true;
    });
}

void kg_tk_widget_set_enabled(void* w, int32_t enabled)
{
    brls::View* view = V(w);
    if (!view)
        return;
    if (auto* b = dynamic_cast<brls::Button*>(view))
    {
        b->setState(enabled ? brls::ButtonState::ENABLED : brls::ButtonState::DISABLED);
        return;
    }
    view->setFocusable(enabled != 0);
    view->setAlpha(enabled ? 1.0f : 0.5f);
}

void kg_tk_widget_set_grow(void* w, int32_t grow)
{
    brls::View* view = V(w);
    if (!view)
        return;
    view->setGrow(grow ? 1.0f : 0.0f);
}

void kg_tk_widget_free(void* w)
{
    // Views still attached (scroll content, window root) are freed by their owner.
    brls::View* view = V(w);
    if (!view || view->hasParent() || g_tearing_down)
        return;
    view->freeView();
}

void* kg_tk_entry_new() { return new ChinoInput(); }

void kg_tk_entry_set_text(void* entry, const char* utf8)
{
    if (auto* e = dynamic_cast<ChinoInput*>(V(entry)))
        e->setValue(str(utf8));
}

const char* kg_tk_entry_text(void* entry)
{
    static std::string buffer;
    auto* e = dynamic_cast<ChinoInput*>(V(entry));
    if (!e)
        return nullptr;
    buffer = e->getValue();
    return buffer.c_str();
}

void kg_tk_entry_set_placeholder(void* entry, const char* utf8)
{
    if (auto* e = dynamic_cast<ChinoInput*>(V(entry)))
    {
        e->setText(str(utf8));
        e->setHint(str(utf8));
    }
}

void kg_tk_entry_on_change(void* entry, void* ud, int64_t node)
{
    (void)ud;
    if (auto* e = dynamic_cast<ChinoInput*>(V(entry)))
    {
        e->node  = node;
        e->bound = true;
    }
}

void kg_tk_entry_on_submit(void* entry, void* ud, int64_t node)
{
    (void)ud;
    if (auto* e = dynamic_cast<ChinoInput*>(V(entry)))
    {
        e->node        = node;
        e->bound       = true;
        e->submitBound = true;
    }
}

void* kg_tk_text_area_new() { return new ChinoTextArea(); }

void kg_tk_text_area_set(void* area, const char* utf8, int32_t editable, int32_t monospace)
{
    (void)monospace;
    auto* a = dynamic_cast<ChinoTextArea*>(V(area));
    if (!a)
        return;
    a->current  = str(utf8);
    a->editable = editable != 0;
    a->text->setText(a->current);
}

const char* kg_tk_text_area_text(void* area)
{
    static std::string buffer;
    auto* a = dynamic_cast<ChinoTextArea*>(V(area));
    if (!a)
        return nullptr;
    buffer = a->current;
    return buffer.c_str();
}

void kg_tk_text_area_on_change(void* area, void* ud, int64_t node)
{
    (void)ud;
    if (auto* a = dynamic_cast<ChinoTextArea*>(V(area)))
    {
        a->node  = node;
        a->bound = true;
    }
}

void* kg_tk_check_new(int32_t active) { return new ChinoCheck(active != 0); }

void kg_tk_check_set_label(void* check, const char* utf8)
{
    if (auto* c = dynamic_cast<ChinoCheck*>(V(check)))
        c->setText(str(utf8));
}

int32_t kg_tk_check_active(void* check)
{
    auto* c = dynamic_cast<ChinoCheck*>(V(check));
    return c && c->isOn() ? 1 : 0;
}

void kg_tk_check_set_active(void* check, int32_t active)
{
    if (auto* c = dynamic_cast<ChinoCheck*>(V(check)))
        c->setOn(active != 0, false);
}

void kg_tk_check_on_toggle(void* check, void* ud, int64_t node)
{
    (void)ud;
    if (auto* c = dynamic_cast<ChinoCheck*>(V(check)))
    {
        c->node  = node;
        c->bound = true;
    }
}

void* kg_tk_status_new() { return new ChinoStatus(); }

void kg_tk_status_set_title(void* page, const char* utf8)
{
    if (auto* s = dynamic_cast<ChinoStatus*>(V(page)))
        s->title->setText(str(utf8));
}

void kg_tk_status_set_description(void* page, const char* utf8)
{
    if (auto* s = dynamic_cast<ChinoStatus*>(V(page)))
        s->description->setText(str(utf8));
}

void* kg_tk_progress_new() { return new ChinoProgress(); }

void kg_tk_progress_set_fraction(void* bar, double fraction)
{
    if (auto* p = dynamic_cast<ChinoProgress*>(V(bar)))
        p->setFraction(fraction);
}

void* kg_tk_separator_new()
{
    auto* sep = new brls::Rectangle(themeColor("brls/sidebar/separator"));
    sep->setHeight(1.0f);
    sep->setMarginTop(6.0f);
    sep->setMarginBottom(6.0f);
    return sep;
}

int32_t kg_tk_supports(int32_t feature)
{
    return feature == 0 || feature == 1 || feature == 2 ? 1 : 0;
}

void* kg_tk_dialog_new(int32_t kind)
{
    auto handle = std::make_shared<ChinoDialogHandle>();
    handle->kind = kind;
    return new ChinoDialogHandlePtr(handle);
}

void kg_tk_dialog_set(void* dialog, const char* title, const char* message, const char* confirm_label, const char* cancel_label)
{
    auto h = lockDialogHandle(dialog);
    if (!h)
        return;
    h->title        = str(title);
    h->message      = str(message);
    h->confirmLabel = (confirm_label && *confirm_label) ? confirm_label : "Confirm";
    h->cancelLabel  = (cancel_label && *cancel_label) ? cancel_label : "Cancel";
}

void kg_tk_dialog_on_result(void* dialog, void* ud, int64_t node)
{
    auto h = lockDialogHandle(dialog);
    if (!h)
        return;
    h->ud   = ud;
    h->node = node;
}

void kg_tk_dialog_set_open(void* dialog, int32_t open)
{
    auto h = lockDialogHandle(dialog);
    if (!h || h->open == (open != 0))
        return;
    if (!open)
    {
        h->open = false;
        auto* active = h->active;
        h->active    = nullptr;
        if (active)
        {
            active->owner.reset();
            active->dismiss();
        }
        return;
    }

    h->open = true;
    if (!g_activity)
    {
        g_pendingDialogs.emplace_back(h);
        return;
    }
    showDialog(h);
}

void kg_tk_dialog_free(void* dialog)
{
    auto* holder = static_cast<ChinoDialogHandlePtr*>(dialog);
    if (!holder)
        return;
    ChinoDialogHandlePtr h = *holder;
    delete holder;
    if (!h)
        return;
    h->open = false;
    auto* active = h->active;
    h->active    = nullptr;
    if (active)
    {
        active->owner.reset();
        active->dismiss();
    }
}

} // extern "C"
