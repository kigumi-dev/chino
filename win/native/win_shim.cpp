// chino Windows backend shim: WinUI 3 (Windows App SDK 2.x) / C++/WinRT.
//
// This file is compiled as C++ (cl / clang-cl) and linked into the Kigumi
// executable. It exports the C ABI that win/bindings.kg declares with the
// kg_win_ prefix, and calls back into the Kigumi-provided
// kg_chino_win_activate / kg_chino_win_render / kg_chino_win_event symbols.
//
// NOTE: this source has not been compiled on Windows in this repository's
// Linux check environment; see win/README.md for the assumed SDK/projection
// layout and build steps.

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>
#undef GetCurrentTime
#include <unknwn.h>

#if defined(CHINO_WIN_BOOTSTRAP)
#include <MddBootstrap.h>
#include <WindowsAppSDK-VersionInfo.h>
#endif

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Xaml.Interop.h>
#include <winrt/Microsoft.UI.Dispatching.h>
#include <winrt/Microsoft.UI.Text.h>
#include <winrt/Microsoft.UI.Windowing.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Input.h>
#include <winrt/Microsoft.UI.Xaml.Markup.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Xaml.XamlTypeInfo.h>
#include <winrt/Windows.System.h>

#include <atomic>
#include <mutex>
#include <cstdint>
#include <string>

namespace wf = winrt::Windows::Foundation;
namespace wug = winrt::Windows::Graphics;
namespace wu = winrt::Windows::UI;
namespace wux = winrt::Microsoft::UI::Xaml;
namespace wuxa = winrt::Microsoft::UI::Xaml::Automation;
namespace wuw = winrt::Microsoft::UI::Windowing;
namespace wuxc = winrt::Microsoft::UI::Xaml::Controls;
namespace wuxi = winrt::Microsoft::UI::Xaml::Input;
namespace wuxm = winrt::Microsoft::UI::Xaml::Media;
namespace wuxmarkup = winrt::Microsoft::UI::Xaml::Markup;
namespace wuxinfo = winrt::Microsoft::UI::Xaml::XamlTypeInfo;
namespace wdisp = winrt::Microsoft::UI::Dispatching;
namespace wutext = winrt::Microsoft::UI::Text;

// ---------------------------------------------------------------------------
// Kigumi-exported entry points (design doc §6/§7).
// ---------------------------------------------------------------------------
extern "C" {
int32_t kg_chino_win_activate(void* ud);
int32_t kg_chino_win_render(void* ud);
void kg_chino_win_event(void* ud, int64_t node, int32_t kind, int64_t iparam, const char* text);
}

// ---------------------------------------------------------------------------
// Process-wide UI state. All callbacks run on the UI thread.
// ---------------------------------------------------------------------------
static bool g_syncing = false;
static std::atomic<bool> g_closed{ false };
static std::atomic<bool> g_scheduled{ false };
static bool g_apartment_initialized = false;
static bool g_bootstrap_initialized = false;
static std::atomic<uint64_t> g_generation{ 0 };
static void* g_ud = nullptr;
static wdisp::DispatcherQueue g_dispatcher{ nullptr };
static std::mutex g_dispatcher_lock;
static wux::Application g_app{ nullptr };
static int32_t g_window_width = 800;
static int32_t g_window_height = 600;

// Every handle passed across the C ABI points at one of these heap objects.
// It owns one reference to the native control/window it wraps; kg_win_widget_free
// deletes it and releases that reference.
struct Widget {
    wux::UIElement element{ nullptr };
    wuxc::StackPanel panel{ nullptr };
    wux::Window window{ nullptr };
    wuxc::TextBlock titleText{ nullptr };
    wuxc::TextBlock descText{ nullptr };
    winrt::hstring label;
    bool checked = false;
    int32_t buttonStyle = 0;
};

static Widget* W(void* p) {
    return static_cast<Widget*>(p);
}

// ---------------------------------------------------------------------------
// UTF-8 <-> UTF-16 conversion (MultiByteToWideChar / WideCharToMultiByte).
// ---------------------------------------------------------------------------
static std::string ToUtf8(winrt::hstring const& s) {
    const int len = static_cast<int>(s.size());
    if (len <= 0) {
        return std::string();
    }
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), len, nullptr, 0, nullptr, nullptr);
    if (n <= 0) {
        return std::string();
    }
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), len, out.data(), n, nullptr, nullptr);
    return out;
}

static winrt::hstring ToHString(const char* utf8) {
    if (!utf8 || utf8[0] == '\0') {
        return winrt::hstring();
    }
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
    if (n <= 0) {
        return winrt::hstring();
    }
    std::wstring w(static_cast<size_t>(n), L'\0');
    int written = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w.data(), n);
    if (written <= 0) {
        return winrt::hstring();
    }
    w.resize(static_cast<size_t>(written - 1));
    return winrt::hstring(w);
}

static wf::IReference<bool> BoolRef(bool value) {
    return winrt::box_value(value).as<wf::IReference<bool>>();
}

// ---------------------------------------------------------------------------
// Application subclass. XamlControlsResources needs an IXamlMetadataProvider
// when there is no App.xaml (see win/README.md).
// ---------------------------------------------------------------------------
struct ChinoApp : wux::ApplicationT<ChinoApp, wuxmarkup::IXamlMetadataProvider> {
    void OnLaunched(wux::LaunchActivatedEventArgs const&);

    wuxmarkup::IXamlType GetXamlType(winrt::Windows::UI::Xaml::Interop::TypeName const& type) {
        return provider.GetXamlType(type);
    }
    wuxmarkup::IXamlType GetXamlType(winrt::hstring const& fullname) {
        return provider.GetXamlType(fullname);
    }
    winrt::com_array<wuxmarkup::XmlnsDefinition> GetXmlnsDefinitions() {
        return provider.GetXmlnsDefinitions();
    }

private:
    wuxinfo::XamlControlsXamlMetaDataProvider provider;
};

void ChinoApp::OnLaunched(wux::LaunchActivatedEventArgs const&) {
    Resources().MergedDictionaries().Append(wuxc::XamlControlsResources());
    g_app = wux::Application::Current();
    if (!g_dispatcher) {
        auto dq = wdisp::DispatcherQueue::GetForCurrentThread();
        if (dq) {
            std::lock_guard<std::mutex> lock(g_dispatcher_lock);
            g_dispatcher = dq;
        }
    }
    if (g_ud) {
        try {
            kg_chino_win_activate(g_ud);
        } catch (...) {
        }
    }
}

// ---------------------------------------------------------------------------
// Host loop.
// ---------------------------------------------------------------------------
extern "C" int32_t kg_win_run(void* ud) {
    g_generation.fetch_add(1, std::memory_order_acq_rel);
    g_ud = ud;
    g_closed.store(false);
    g_syncing = false;
    g_scheduled.store(false);

    try {
        winrt::init_apartment(winrt::apartment_type::single_threaded);
        g_apartment_initialized = true;
    } catch (...) {
        return 1;
    }

#if defined(CHINO_WIN_BOOTSTRAP)
    const HRESULT hr = MddBootstrapInitialize2(
        ::Microsoft::WindowsAppSDK::Release::MajorMinor,
        ::Microsoft::WindowsAppSDK::Release::VersionTag,
        PACKAGE_VERSION{ ::Microsoft::WindowsAppSDK::Runtime::Version::UInt64 },
        MddBootstrapInitializeOptions_OnNoMatch_ShowUI);
    if (FAILED(hr)) {
        return 1;
    }
    g_bootstrap_initialized = true;
#endif

    int32_t rc = 0;
    try {
        wux::Application::Start([](auto&&) {
            winrt::make<ChinoApp>();
        });
    } catch (...) {
        rc = 1;
    }

    g_app = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_dispatcher_lock);
        g_dispatcher = nullptr;
    }
    g_ud = nullptr;
    return rc;
}

extern "C" void kg_win_cleanup(void) {
    g_syncing = false;
    g_closed.store(true);
    g_scheduled.store(false);
    g_ud = nullptr;
    g_app = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_dispatcher_lock);
        g_dispatcher = nullptr;
    }
#if defined(CHINO_WIN_BOOTSTRAP)
    if (g_bootstrap_initialized) {
        MddBootstrapShutdown();
        g_bootstrap_initialized = false;
    }
#endif
    if (g_apartment_initialized) {
        winrt::uninit_apartment();
        g_apartment_initialized = false;
    }
}

extern "C" void kg_win_schedule(void* ud) {
    if (g_closed.load()) {
        return;
    }
    // Coalesce multiple dirty signals in the same turn into one render.
    if (g_scheduled.exchange(true)) {
        return;
    }
    wdisp::DispatcherQueue dq{ nullptr };
    {
        std::lock_guard<std::mutex> lock(g_dispatcher_lock);
        dq = g_dispatcher;
    }
    if (!dq) {
        g_scheduled.store(false);
        return;
    }
    const uint64_t generation = g_generation.load(std::memory_order_acquire);
    const bool ok = dq.TryEnqueue([ud, generation]() {
        if (g_generation.load(std::memory_order_acquire) != generation) {
            return;
        }
        g_scheduled.store(false);
        if (g_closed.load()) {
            return;
        }
        try {
            kg_chino_win_render(ud);
        } catch (...) {
        }
    });
    if (!ok) {
        g_scheduled.store(false);
    }
}

extern "C" void kg_win_sync_begin(void) {
    g_syncing = true;
}

extern "C" void kg_win_sync_end() {
    g_syncing = false;
}

extern "C" void kg_win_set_window_size(int32_t width, int32_t height) {
    g_window_width = width > 0 ? width : 800;
    g_window_height = height > 0 ? height : 600;
}

// ---------------------------------------------------------------------------
// Window.
// ---------------------------------------------------------------------------
extern "C" void* kg_win_window_new(void) {
    Widget* w = new Widget();
    w->window = wux::Window();
    try {
        auto appWindow = w->window.AppWindow();
        if (appWindow) {
            wug::SizeInt32 size{};
            size.Width = g_window_width;
            size.Height = g_window_height;
            appWindow.Resize(size);
        }
    } catch (...) {
    }
    w->window.Closed([](wf::IInspectable const&, wux::WindowEventArgs const&) {
        g_closed.store(true);
        if (g_app) {
            try {
                g_app.Exit();
            } catch (...) {
            }
        }
    });
    if (!g_dispatcher) {
        auto dq = w->window.DispatcherQueue();
        if (dq) {
            std::lock_guard<std::mutex> lock(g_dispatcher_lock);
            g_dispatcher = dq;
        }
    }
    return w;
}

extern "C" void kg_win_window_set_title(void* win, const char* utf8) {
    if (!win) {
        return;
    }
    Widget* w = W(win);
    auto h = ToHString(utf8);
    if (w->window.Title() != h) {
        w->window.Title(h);
    }
}

extern "C" void kg_win_window_set_content(void* win, void* child) {
    if (!win) {
        return;
    }
    Widget* w = W(win);
    if (child) {
        w->window.Content(W(child)->element);
    }
}

extern "C" void kg_win_window_present(void* win) {
    if (!win) {
        return;
    }
    W(win)->window.Activate();
}

extern "C" void kg_win_window_free(void* win) {
    if (!win) {
        return;
    }
    delete W(win);
}

// ---------------------------------------------------------------------------
// Box (StackPanel) and child collection operations.
// ---------------------------------------------------------------------------
static void BoxInsert(Widget* box, Widget* child, int32_t pos) {
    if (!box || !child) {
        return;
    }
    auto children = box->panel.Children();
    const uint32_t size = children.Size();
    uint32_t at = pos <= 0 ? 0u : static_cast<uint32_t>(pos);
    if (at > size) {
        at = size;
    }
    children.InsertAt(at, child->element);
}

static void BoxRemove(Widget* box, Widget* child) {
    if (!box || !child) {
        return;
    }
    auto children = box->panel.Children();
    uint32_t index = 0;
    if (children.IndexOf(child->element, index)) {
        children.RemoveAt(index);
    }
}

extern "C" void* kg_win_box_new(int32_t vertical, int32_t spacing) {
    Widget* w = new Widget();
    wuxc::StackPanel panel;
    panel.Orientation(vertical != 0 ? wuxc::Orientation::Vertical : wuxc::Orientation::Horizontal);
    panel.Spacing(static_cast<double>(spacing < 0 ? 0 : spacing));
    w->element = panel;
    w->panel = panel;
    return w;
}

extern "C" void kg_win_box_set_spacing(void* box, int32_t spacing) {
    if (!box) {
        return;
    }
    auto panel = W(box)->panel;
    const double value = static_cast<double>(spacing < 0 ? 0 : spacing);
    if (panel.Spacing() != value) {
        panel.Spacing(value);
    }
}

extern "C" void kg_win_box_set_vertical(void* box, int32_t vertical) {
    if (!box) {
        return;
    }
    auto panel = W(box)->panel;
    const auto orientation = vertical != 0 ? wuxc::Orientation::Vertical : wuxc::Orientation::Horizontal;
    if (panel.Orientation() != orientation) {
        panel.Orientation(orientation);
    }
}

extern "C" void kg_win_box_append(void* box, void* child) {
    if (!box || !child) {
        return;
    }
    W(box)->panel.Children().Append(W(child)->element);
}

extern "C" void kg_win_box_insert(void* box, void* child, int32_t pos) {
    if (!box || !child) {
        return;
    }
    BoxInsert(W(box), W(child), pos);
}

extern "C" void kg_win_box_remove(void* box, void* child) {
    if (!box || !child) {
        return;
    }
    BoxRemove(W(box), W(child));
}

extern "C" void kg_win_box_reorder(void* box, void* child, int32_t pos) {
    if (!box || !child) {
        return;
    }
    Widget* b = W(box);
    Widget* c = W(child);
    auto children = b->panel.Children();
    uint32_t count = children.Size();
    uint32_t current = 0;
    uint32_t at = pos <= 0 ? 0u : static_cast<uint32_t>(pos);
    if (children.IndexOf(c->element, current)) {
        if (count > 0 && at >= count) {
            at = count - 1;
        }
        if (current == at) {
            return;
        }
        children.RemoveAt(current);
    }
    count = children.Size();
    if (at > count) {
        at = count;
    }
    children.InsertAt(at, c->element);
}

// ---------------------------------------------------------------------------
// Scrolled.
// ---------------------------------------------------------------------------
extern "C" void* kg_win_scrolled_new(void) {
    Widget* w = new Widget();
    wuxc::ScrollViewer sv;
    sv.VerticalScrollBarVisibility(wuxc::ScrollBarVisibility::Auto);
    sv.HorizontalScrollBarVisibility(wuxc::ScrollBarVisibility::Auto);
    w->element = sv;
    return w;
}

extern "C" void kg_win_scrolled_set_child(void* scroll, void* child) {
    if (!scroll || !child) {
        return;
    }
    W(scroll)->element.as<wuxc::ScrollViewer>().Content(W(child)->element);
}

// ---------------------------------------------------------------------------
// Label.
// ---------------------------------------------------------------------------
extern "C" void* kg_win_label_new(const char* utf8) {
    Widget* w = new Widget();
    wuxc::TextBlock tb;
    tb.Text(ToHString(utf8));
    w->element = tb;
    return w;
}

extern "C" void kg_win_label_set_text(void* label, const char* utf8) {
    if (!label) {
        return;
    }
    auto tb = W(label)->element.as<wuxc::TextBlock>();
    auto h = ToHString(utf8);
    if (tb.Text() != h) {
        tb.Text(h);
    }
}

extern "C" void kg_win_label_set_selectable(void* label, int32_t selectable) {
    if (!label) {
        return;
    }
    auto tb = W(label)->element.as<wuxc::TextBlock>();
    tb.IsTextSelectionEnabled(selectable != 0);
}

// ---------------------------------------------------------------------------
// Button.
// ---------------------------------------------------------------------------
extern "C" void* kg_win_button_new(const char* utf8) {
    Widget* w = new Widget();
    wuxc::Button button;
    w->label = ToHString(utf8);
    button.Content(winrt::box_value(w->label));
    w->element = button;
    w->buttonStyle = 0;
    return w;
}

extern "C" void kg_win_button_set_label(void* btn, const char* utf8) {
    if (!btn) {
        return;
    }
    Widget* w = W(btn);
    auto h = ToHString(utf8);
    if (w->label != h) {
        w->label = h;
        w->element.as<wuxc::Button>().Content(winrt::box_value(h));
    }
}

extern "C" void kg_win_button_set_style(void* btn, int32_t style) {
    if (!btn) {
        return;
    }
    Widget* w = W(btn);
    if (w->buttonStyle == style) {
        return;
    }
    auto button = w->element.as<wuxc::Button>();
    if (style == 1) {
        // Suggested: WinUI's AccentButtonStyle from XamlControlsResources.
        try {
            auto resources = wux::Application::Current().Resources();
            auto obj = resources.Lookup(winrt::box_value(L"AccentButtonStyle"));
            button.Style(obj.as<wux::Style>());
        } catch (...) {
        }
    } else {
        // Default / Destructive / Flat: fall back to the default button style.
        button.Style(nullptr);
    }
    w->buttonStyle = style;
}

extern "C" void kg_win_button_on_click(void* btn, void* ud, int64_t node) {
    if (!btn) {
        return;
    }
    W(btn)->element.as<wuxc::Button>().Click(
        [ud, node](wf::IInspectable const&, wux::RoutedEventArgs const&) {
            if (g_syncing || g_closed.load()) {
                return;
            }
            kg_chino_win_event(ud, node, 0, 0, nullptr);
        });
}

// ---------------------------------------------------------------------------
// TextField (TextBox).
// ---------------------------------------------------------------------------
extern "C" void* kg_win_entry_new(const char* utf8, const char* placeholder) {
    Widget* w = new Widget();
    wuxc::TextBox tb;
    tb.Text(ToHString(utf8));
    tb.PlaceholderText(ToHString(placeholder));
    w->element = tb;
    return w;
}

extern "C" void kg_win_entry_set_text(void* entry, const char* utf8) {
    if (!entry) {
        return;
    }
    auto tb = W(entry)->element.as<wuxc::TextBox>();
    auto h = ToHString(utf8);
    // Only write when the native value differs, to preserve selection/cursor/IME.
    if (tb.Text() != h) {
        tb.Text(h);
    }
}

extern "C" const char* kg_win_entry_text(void* entry) {
    static thread_local std::string out;
    if (!entry) {
        out.clear();
        return out.c_str();
    }
    auto tb = W(entry)->element.as<wuxc::TextBox>();
    out = ToUtf8(tb.Text());
    return out.c_str();
}

extern "C" void kg_win_entry_set_placeholder(void* entry, const char* utf8) {
    if (!entry) {
        return;
    }
    auto tb = W(entry)->element.as<wuxc::TextBox>();
    auto h = ToHString(utf8);
    if (tb.PlaceholderText() != h) {
        tb.PlaceholderText(h);
    }
}

extern "C" void kg_win_entry_on_change(void* entry, void* ud, int64_t node) {
    if (!entry) {
        return;
    }
    W(entry)->element.as<wuxc::TextBox>().TextChanged(
        [ud, node](wf::IInspectable const& sender, wuxc::TextChangedEventArgs const&) {
            if (g_syncing || g_closed.load()) {
                return;
            }
            auto tb = sender.try_as<wuxc::TextBox>();
            if (!tb) {
                return;
            }
            std::string utf8 = ToUtf8(tb.Text());
            kg_chino_win_event(ud, node, 1, 0, utf8.c_str());
        });
}

extern "C" void kg_win_entry_on_submit(void* entry, void* ud, int64_t node) {
    if (!entry) {
        return;
    }
    W(entry)->element.as<wuxc::TextBox>().KeyDown(
        [ud, node](wf::IInspectable const& sender, wuxi::KeyRoutedEventArgs const& args) {
            if (args.Key() != winrt::Windows::System::VirtualKey::Enter) {
                return;
            }
            if (g_syncing || g_closed.load()) {
                return;
            }
            auto tb = sender.try_as<wuxc::TextBox>();
            if (!tb) {
                return;
            }
            std::string utf8 = ToUtf8(tb.Text());
            kg_chino_win_event(ud, node, 3, 0, utf8.c_str());
        });
}

// ---------------------------------------------------------------------------
// Checkbox.
// ---------------------------------------------------------------------------
extern "C" void* kg_win_check_new(const char* utf8, int32_t active) {
    Widget* w = new Widget();
    wuxc::CheckBox check;
    w->label = ToHString(utf8);
    check.Content(winrt::box_value(w->label));
    w->checked = active != 0;
    check.IsChecked(BoolRef(w->checked));
    w->element = check;
    return w;
}

extern "C" void kg_win_check_set_active(void* check, int32_t active) {
    if (!check) {
        return;
    }
    Widget* w = W(check);
    const bool want = active != 0;
    if (w->checked != want) {
        w->checked = want;
        w->element.as<wuxc::CheckBox>().IsChecked(BoolRef(want));
    }
}

extern "C" int32_t kg_win_check_active(void* check) {
    if (!check) {
        return 0;
    }
    return W(check)->checked ? 1 : 0;
}

extern "C" void kg_win_check_set_label(void* check, const char* utf8) {
    if (!check) {
        return;
    }
    Widget* w = W(check);
    auto h = ToHString(utf8);
    if (w->label != h) {
        w->label = h;
        w->element.as<wuxc::CheckBox>().Content(winrt::box_value(h));
    }
}

extern "C" void kg_win_check_on_toggle(void* check, void* ud, int64_t node) {
    if (!check) {
        return;
    }
    Widget* w = W(check);
    auto cb = w->element.as<wuxc::CheckBox>();
    cb.Checked([w, ud, node](wf::IInspectable const&, wux::RoutedEventArgs const&) {
        w->checked = true;
        if (g_syncing || g_closed.load()) {
            return;
        }
        kg_chino_win_event(ud, node, 2, 1, nullptr);
    });
    cb.Unchecked([w, ud, node](wf::IInspectable const&, wux::RoutedEventArgs const&) {
        w->checked = false;
        if (g_syncing || g_closed.load()) {
            return;
        }
        kg_chino_win_event(ud, node, 2, 0, nullptr);
    });
}

// ---------------------------------------------------------------------------
// StatusPage.
// ---------------------------------------------------------------------------
extern "C" void* kg_win_status_new(void) {
    Widget* w = new Widget();
    wuxc::StackPanel panel;
    panel.Orientation(wuxc::Orientation::Vertical);
    panel.Spacing(8.0);

    wuxc::TextBlock title;
    title.FontWeight(wutext::FontWeights::Bold());
    title.FontSize(24.0);

    wuxc::TextBlock desc;
    desc.TextWrapping(wux::TextWrapping::Wrap);

    panel.Children().Append(title);
    panel.Children().Append(desc);

    w->titleText = title;
    w->descText = desc;
    w->element = panel;
    return w;
}

extern "C" void kg_win_status_set_title(void* page, const char* utf8) {
    if (!page) {
        return;
    }
    Widget* w = W(page);
    if (!w->titleText) {
        return;
    }
    auto h = ToHString(utf8);
    if (w->titleText.Text() != h) {
        w->titleText.Text(h);
    }
}

extern "C" void kg_win_status_set_description(void* page, const char* utf8) {
    if (!page) {
        return;
    }
    Widget* w = W(page);
    if (!w->descText) {
        return;
    }
    auto h = ToHString(utf8);
    if (w->descText.Text() != h) {
        w->descText.Text(h);
    }
}

// ---------------------------------------------------------------------------
// Progress.
// ---------------------------------------------------------------------------
extern "C" void* kg_win_progress_new(void) {
    Widget* w = new Widget();
    wuxc::ProgressBar bar;
    bar.Minimum(0.0);
    bar.Maximum(1.0);
    bar.Value(0.0);
    w->element = bar;
    return w;
}

extern "C" void kg_win_progress_set_fraction(void* p, double fraction) {
    if (!p) {
        return;
    }
    double value = fraction;
    if (!(value >= 0.0)) {
        value = 0.0;
    } else if (value > 1.0) {
        value = 1.0;
    }
    auto bar = W(p)->element.as<wuxc::ProgressBar>();
    if (bar.Value() != value) {
        bar.Value(value);
    }
}

// ---------------------------------------------------------------------------
// Separator (1px Border; MenuFlyoutSeparator is not a general content widget).
// ---------------------------------------------------------------------------
extern "C" void* kg_win_separator_new(void) {
    Widget* w = new Widget();
    wuxc::Border border;
    border.Height(1.0);
    border.HorizontalAlignment(wux::HorizontalAlignment::Stretch);
    border.Background(wuxm::SolidColorBrush(wu::Colors::Gray()));
    w->element = border;
    return w;
}

// ---------------------------------------------------------------------------
// Common widget operations.
// ---------------------------------------------------------------------------
extern "C" void kg_win_widget_set_visible(void* w, int32_t visible) {
    if (!w) {
        return;
    }
    auto el = W(w)->element;
    if (!el) {
        return;
    }
    const auto value = visible != 0 ? wux::Visibility::Visible : wux::Visibility::Collapsed;
    if (el.Visibility() != value) {
        el.Visibility(value);
    }
}

extern "C" void kg_win_widget_set_enabled(void* w, int32_t enabled) {
    if (!w) {
        return;
    }
    auto el = W(w)->element;
    if (!el) {
        return;
    }
    if (auto control = el.try_as<wuxc::Control>()) {
        const bool want = enabled != 0;
        if (control.IsEnabled() != want) {
            control.IsEnabled(want);
        }
    }
}

extern "C" void kg_win_widget_focus(void* w) {
    if (!w) {
        return;
    }
    auto el = W(w)->element;
    if (!el) {
        return;
    }
    if (auto control = el.try_as<wuxc::Control>()) {
        control.Focus(wux::FocusState::Programmatic);
    }
}

extern "C" void kg_win_widget_set_accessible(void* w, const char* label, const char* description) {
    if (!w) {
        return;
    }
    auto el = W(w)->element;
    if (!el) {
        return;
    }
    wuxa::AutomationProperties::SetName(el, ToHString(label));
    wuxa::AutomationProperties::SetHelpText(el, ToHString(description));
}

extern "C" void kg_win_widget_free(void* w) {
    if (!w) {
        return;
    }
    delete W(w);
}
