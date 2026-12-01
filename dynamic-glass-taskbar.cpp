// ==WindhawkMod==
// @id              dynamic-glass-taskbar
// @name            Dynamic Glass Taskbar
// @description     animates the WindowGlass background and integrates NetEase music on the primary taskbar.
// @version         0.7.2
// @author          Local customization
// @include         explorer.exe
// @architecture    x86-64
// @compilerOptions -lcomctl32 -ldwmapi -lole32 -loleaut32 -lruntimeobject
// @license         GPL-3.0
// ==/WindhawkMod==

// Native taskbar button discovery adapted from Dynamic Taskbar Transparency
// by 11581 (GPL-3.0): https://github.com/ramensoftware/windhawk-mods/blob/c96bf5d1b4e2b26bde357541374fa13f46c1e7f7/mods/dynamic-taskbar-transparency.wh.cpp
#include <windhawk_utils.h>
#include <dwmapi.h>
#include <atomic>
#include <chrono>
#include <mutex>
#include <vector>
#undef GetCurrentTime  // Win32 macro collides with the C++/WinRT projection.
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include "dynamic-glass-animation.h"
#include "dynamic-glass-music-layout.h"
#include "dynamic-glass-music-source.h"
#include "dynamic-glass-music-view.h"

using namespace winrt;
using namespace Windows::Foundation;
using namespace Windows::UI;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using namespace Windows::UI::Xaml::Media;

namespace {
using ButtonMethod = void(WINAPI*)(void*);
ButtonMethod g_originalVisual, g_originalPadding;
using LoadedMethod = void(WINAPI*)(void*, IInspectable const&, RoutedEventArgs const&);
LoadedMethod g_originalLoaded;
std::atomic<bool> g_stopping{false};
std::atomic<HWND> g_hwnd{};
UINT g_controlMessage;
constexpr UINT_PTR kTimer = 0x4453474C;
constexpr UINT_PTR kSubclassId = 0x44474D53;
[[clang::no_destroy]] std::mutex g_attachLock;

// Opt-in trace: only write if an explicit probe file already exists in TEMP.
void Probe(const char* message) noexcept {
    wchar_t path[MAX_PATH];
    const auto len = GetTempPathW(ARRAYSIZE(path), path);
    constexpr wchar_t name[] = L"dynamic-glass-probe.txt";
    if (!len || len + ARRAYSIZE(name) > ARRAYSIZE(path)) return;
    std::copy(name, name + ARRAYSIZE(name), path + len);
    HANDLE file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written;
    WriteFile(file, message, lstrlenA(message), &written, nullptr);
    CloseHandle(file);
}

// A render transform moves both the native visuals and their hit regions
// without changing column widths, the taskbar HWND, or the work area.
struct NativeShift {
    weak_ref<FrameworkElement> node;
    TransformGroup installed{nullptr};
    TranslateTransform offset{nullptr};
    IInspectable local{nullptr};
    bool hadLocal = false, displacedByAnotherOwner = false;

    static bool CanAttach(FrameworkElement const& element) {
        const auto property = UIElement::RenderTransformProperty();
        const auto value = element.ReadLocalValue(property);
        // Reject bindings/non-restorable local values. If a VisualState or
        // animation masks our local value, apply() detects it and restores it.
        return value == DependencyProperty::UnsetValue() || (value && value.try_as<Transform>());
    }

    bool owns(FrameworkElement const& element) const {
        return installed && element.ReadLocalValue(UIElement::RenderTransformProperty())
                                .try_as<TransformGroup>() == installed;
    }

    void reset() {
        if (offset) offset.X(0);
        if (auto element = node.get(); element && installed) {
            if (owns(element)) {
                if (hadLocal) element.SetValue(UIElement::RenderTransformProperty(), local);
                else element.ClearValue(UIElement::RenderTransformProperty());
            } else {
                displacedByAnotherOwner = true;
            }
        }
        installed = nullptr;
        offset = nullptr;
        local = nullptr;
        hadLocal = false;
    }

    bool apply(double x) {
        if (x == 0.) { reset(); return true; }
        const auto element = node.get();
        if (!element || displacedByAnotherOwner) return false;
        if (!installed) {
            if (!CanAttach(element)) return false;
            const auto value = element.ReadLocalValue(UIElement::RenderTransformProperty());
            hadLocal = value != DependencyProperty::UnsetValue();
            if (hadLocal) local = value;
            TransformGroup group;
            if (auto previous = element.RenderTransform()) group.Children().Append(previous);
            TranslateTransform translation;
            translation.X(x);
            group.Children().Append(translation);
            element.RenderTransform(group);
            installed = group;
            offset = translation;
        } else {
            // Another owner may replace the property during shell relayout.
            if (!owns(element) || element.RenderTransform() != installed) return false;
            if (offset.X() != x) offset.X(x);
        }
        return element.RenderTransform() == installed;
    }
};

struct Scene {
    weak_ref<FrameworkElement> frame;
    weak_ref<Grid> host;
    Canvas layer{nullptr};
    Border plate{nullptr};
    std::vector<std::pair<Brush, double>> muted;
    ResponsiveGlassMotion motion, musicMotion;
    dock_music::VisibilityHold musicHold;
    dock_music::State musicState;
    dock_music::Slot musicSlot;
    dock_music::View musicView;
    dock_music::NativeTitleFade nativeTitleFade;
    GlassRect dock{};
    DockResizeMotion resize;
    NativeShift apps, tray;
    bool canShift = false, traySeparate = false;
    double fullWidth = 0, fullHeight = 0, lastFraction = -1, lastMusicFraction = -1;
    bool hasMaximizedWindow = false;
    ULONGLONG lastWindowScan = 0, lastLayout = 0, lastTrackAt = 0, lastTitlePrune = 0;
    bool lastHostFailure = false;
    bool loggedBounds = false;
    double loggedCompactLeft = -1, loggedCompactRight = -1;
    bool scannedTitleButtons = false, loggedShiftFailure = false;
    CompositionTarget::Rendering_revoker rendering;
    std::uint64_t renderTicks = 0;
};
// Normal unload explicitly releases the scene on its UI thread and joins the
// media worker. At process termination Windhawk doesn't call Wh_ModUninit;
// never revoke UI events or join a thread from a global destructor then.
[[clang::no_destroy]] Scene g_scene;  // Primary taskbar UI thread only.
[[clang::no_destroy]] dock_music::Source g_musicSource;

FrameworkElement FindNamed(DependencyObject root, std::wstring_view a,
                           std::wstring_view b, int depth) {
    if (!root || depth < 0) return nullptr;
    auto element = root.try_as<FrameworkElement>();
    if (element && (element.Name() == a || (!b.empty() && element.Name() == b))) return element;
    for (int i = 0, n = VisualTreeHelper::GetChildrenCount(root); i < n; ++i) {
        if (auto match = FindNamed(VisualTreeHelper::GetChild(root, i), a, b, depth - 1)) return match;
    }
    return nullptr;
}

bool ContainsVisual(DependencyObject const& ancestor, DependencyObject item) {
    if (!ancestor) return false;
    for (; item; item = VisualTreeHelper::GetParent(item)) {
        if (item == ancestor) return true;
    }
    return false;
}

Point ShiftInHost(FrameworkElement const& element, Grid const& host, double x) {
    const auto parent = VisualTreeHelper::GetParent(element).try_as<UIElement>();
    if (!parent || parent == host) return {static_cast<float>(x), 0};
    const auto transform = parent.TransformToVisual(host);
    const auto a = transform.TransformPoint({0, 0});
    const auto b = transform.TransformPoint({static_cast<float>(x), 0});
    return {b.X - a.X, b.Y - a.Y};
}

bool SupportsHostShift(FrameworkElement const& element, Grid const& host) {
    const auto delta = ShiftInHost(element, host, 64.);
    return std::abs(delta.X - 64) < .01 && std::abs(delta.Y) < .01;
}

Rect Bounds(FrameworkElement const& item, Grid const& host) {
    if (!item || item.Visibility() != Visibility::Visible) return {};
    auto bounds = item.TransformToVisual(host).TransformBounds(
        {0, 0, static_cast<float>(item.ActualWidth()), static_cast<float>(item.ActualHeight())});
    // Measure in native coordinates even while the tray is visually moving.
    for (auto const* shift : {&g_scene.apps, &g_scene.tray}) {
        if (auto node = shift->node.get(); shift->offset && node &&
            node.RenderTransform() == shift->installed && ContainsVisual(node, item)) {
            const auto delta = ShiftInHost(node, host, shift->offset.X());
            bounds.X -= delta.X;
            bounds.Y -= delta.Y;
        }
    }
    return bounds;
}

void RestoreBrushes() {
    for (auto const& [brush, opacity] : g_scene.muted) {
        if (brush.Opacity() == 0) brush.Opacity(opacity);
    }
    g_scene.muted.clear();
}

void MuteBrush(Brush const& brush) {
    if (brush && brush.Opacity() > 0) {
        g_scene.muted.emplace_back(brush, brush.Opacity());
        brush.Opacity(0);
    }
}

void ResetLayer() {
    g_scene.apps.reset();
    g_scene.tray.reset();
    g_scene.canShift = false;
    g_scene.musicView.reset();
    RestoreBrushes();
    if (auto host = g_scene.host.get(); host && g_scene.layer) {
        uint32_t index;
        if (host.Children().IndexOf(g_scene.layer, index)) host.Children().RemoveAt(index);
    }
    g_scene.host = {};
    g_scene.layer = nullptr;
    g_scene.plate = nullptr;
    g_scene.resize = {};
    g_scene.lastFraction = g_scene.lastMusicFraction = -1;
}

Border MakePlate() {
    Border wing;
    wing.Visibility(Visibility::Collapsed);
    AcrylicBrush glass;
    glass.BackgroundSource(AcrylicBackgroundSource::Backdrop);
    glass.TintColor(Color{255, 32, 32, 32});
    glass.TintOpacity(0.61);
    glass.FallbackColor(Color{255, 49, 49, 49});
    wing.Background(glass);
    wing.BorderBrush(SolidColorBrush(Color{75, 255, 255, 255}));
    wing.BorderThickness({0, 1, 0, 0});

    return wing;
}

void PlacePlate(Border const& wing, double x, double y, double width, double height) {
    if (width < 0.5) {
        wing.Visibility(Visibility::Collapsed);
        return;
    }
    Canvas::SetLeft(wing, x);
    Canvas::SetTop(wing, y);
    wing.Width(width);
    wing.Height(height);
    wing.Visibility(Visibility::Visible);
}

bool IsShellForeground(HWND active, HWND bar) {
    if (active == bar) return true;
    wchar_t name[96]{};
    GetClassNameW(active, name, ARRAYSIZE(name));
    // A shell surface temporarily takes foreground when the tray/start is clicked.
    // Never treat an ordinary Explorer folder window as shell chrome.
    return _wcsicmp(name, L"Shell_TrayWnd") == 0 ||
           _wcsicmp(name, L"Shell_SecondaryTrayWnd") == 0 ||
           _wcsicmp(name, L"Windows.UI.Core.CoreWindow") == 0 ||
           _wcsicmp(name, L"TopLevelWindowForOverflowXamlIsland") == 0 ||
           _wcsicmp(name, L"NotifyIconOverflowWindow") == 0 ||
           _wcsicmp(name, L"XamlExplorerHostIslandWindow") == 0 ||
           _wcsicmp(name, L"#32768") == 0;
}

struct WindowQuery { HWND bar; HMONITOR monitor; bool found; };

BOOL CALLBACK CheckWindow(HWND window, LPARAM data) {
    auto& query = *reinterpret_cast<WindowQuery*>(data);
    const bool visible = IsWindowVisible(window);
    const bool maximized = IsZoomed(window);
    const bool minimized = IsIconic(window);
    const bool onMonitor = MonitorFromWindow(window, MONITOR_DEFAULTTONULL) == query.monitor;
    const bool toolWindow = (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) != 0;
    if (!CountsForGlass(visible, maximized, minimized, false, onMonitor, toolWindow) ||
        IsShellForeground(window, query.bar)) return TRUE;
    DWORD cloaked = 0;
    DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    if (cloaked) return TRUE;
    query.found = true;
    return FALSE;
}

void DrawPlate(double fraction, double musicFraction, std::uint64_t now, bool force = false) {
    if (!force && fraction == g_scene.lastFraction && musicFraction == g_scene.lastMusicFraction) return;
    const auto edges = g_scene.resize.sample(now);
    const GlassRect d{edges.left, g_scene.dock.y, edges.right - edges.left, g_scene.dock.height, 0};
    const auto& slot = g_scene.musicSlot;
    const double dockRight = d.x + d.width;
    // A single acrylic surface extends behind both the system tray and the music
    // content. Leave room after the Next button for the glass's outer curve.
    constexpr double trailing = 8.;
    const double extension = slot.valid() ? slot.x - (g_scene.dock.x + g_scene.dock.width) + slot.width + trailing : 0.;
    auto layout = CenteredDockBounds(d, g_scene.fullWidth, g_scene.fullHeight,
                                 fraction, musicFraction, extension);
    // The chrome may ease toward a new width, but native hit regions must not
    // sample that moving rectangle back into the next native layout measurement.
    double nativeShift = CenteredDockBounds(g_scene.dock, g_scene.fullWidth, g_scene.fullHeight,
                                            fraction, musicFraction, extension).contentShift;
    if (!g_scene.canShift || !g_scene.apps.apply(nativeShift) ||
        (g_scene.traySeparate && !g_scene.tray.apply(nativeShift))) {
        // Do not leave half the row displaced if another mod takes ownership.
        if (layout.contentShift != 0. && !g_scene.loggedShiftFailure) {
            g_scene.loggedShiftFailure = true;
            Probe(g_scene.canShift ? "native shift: transform installation declined\n"
                                   : "native shift: unsupported row coordinates or local transform\n");
        }
        g_scene.apps.reset();
        g_scene.tray.reset();
        g_scene.canShift = false;
        nativeShift = layout.contentShift = 0.;
        layout.plate = GlassBounds(d.x, d.y, dockRight, d.y + d.height,
                                   g_scene.fullWidth, g_scene.fullHeight,
                                   fraction, extension * musicFraction);
    }
    const auto& box = layout.plate;
    if (!g_scene.resize.active(now) && fraction == 0. && musicFraction == 1. &&
        (std::abs(box.x - g_scene.loggedCompactLeft) > .5 ||
         std::abs(box.x + box.width - g_scene.loggedCompactRight) > .5)) {
        g_scene.loggedCompactLeft = box.x;
        g_scene.loggedCompactRight = box.x + box.width;
        char message[160];
        snprintf(message, sizeof(message),
                 "compact music: left=%.3f right=%.3f host=%.3f shift=%.3f native=%s\n",
                 box.x, box.x + box.width, g_scene.fullWidth, layout.contentShift,
                 !g_scene.canShift ? "unchanged" : g_scene.traySeparate ? "separate" : "nested");
        Probe(message);
    }
    g_scene.plate.CornerRadius({box.radius, box.radius, box.radius, box.radius});
    PlacePlate(g_scene.plate, box.x, box.y, box.width, box.height);
    if (slot.valid() && (musicFraction > 0. || g_scene.musicMotion.target > 0.)) {
        const double nativeRight = g_scene.dock.x + g_scene.dock.width;
        const double slotX = slot.x + (dockRight - nativeRight) + std::lerp(layout.contentShift, nativeShift, fraction);
        const double rightSpace = box.x + box.width - slotX - trailing;
        const double requested = slot.width * musicFraction;
        const double revealed = rightSpace >= requested - .001 ? requested : std::max(0., rightSpace);
        // Native apps rearrange immediately. During growth the delayed music
        // origin can overlap the real tray; clip its leading edge (including
        // hit regions) until the animated slot catches up.
        const double occluded = std::max(0., nativeRight + layout.contentShift - slotX);
        g_scene.musicView.draw(slotX, d.y, d.height, slot.width, revealed, occluded);
    } else {
        g_scene.musicView.reset();
    }
    g_scene.lastFraction = fraction;
    g_scene.lastMusicFraction = musicFraction;
}

std::uint64_t NowMs() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

void StopRendering() noexcept {
    g_scene.rendering.revoke();
    if (g_scene.renderTicks > 0) {
        char message[96];
        snprintf(message, sizeof(message), "animation render callbacks: %llu\n",
                 static_cast<unsigned long long>(g_scene.renderTicks));
        Probe(message);
        g_scene.renderTicks = 0;
    }
}

void DrawAnimationFrame() {
    const auto now = NowMs();
    const double fraction = g_scene.motion.sample(now);
    const double musicFraction = g_scene.musicMotion.sample(now);
    if (g_scene.layer) DrawPlate(fraction, musicFraction, now, true);
    if (musicFraction == 0. && g_scene.musicMotion.target == 0.) g_scene.musicState = {};
    if (fraction == g_scene.motion.target && musicFraction == g_scene.musicMotion.target &&
        !g_scene.resize.active(now)) StopRendering();
}

void StartRendering(std::uint64_t now) {
    if (g_scene.rendering || !g_scene.layer ||
        (!g_scene.resize.active(now) && g_scene.lastFraction == g_scene.motion.target &&
         g_scene.lastMusicFraction == g_scene.musicMotion.target)) return;
    g_scene.rendering = CompositionTarget::Rendering(winrt::auto_revoke,
        [](IInspectable const&, IInspectable const&) noexcept {
            if (g_stopping) { StopRendering(); return; }
            ++g_scene.renderTicks;
            try { DrawAnimationFrame(); } catch (...) {
                StopRendering();
                try { ResetLayer(); } catch (...) {}
            }
        });
}

void UpdateScene(HWND bar) {
    auto frame = g_scene.frame.get();
    if (!frame || !frame.XamlRoot()) {
        KillTimer(bar, kTimer);
        StopRendering();
        g_scene.nativeTitleFade.reset();
        ResetLayer();
        g_scene.frame = {};
        g_scene.motion = {};
        g_scene.musicMotion = {};
        g_scene.musicSlot = {};
        return;
    }
    const auto now = NowMs();
    BOOL animations = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animations, 0);
    if (now - g_scene.lastWindowScan >= 48) {
        WindowQuery query{bar, MonitorFromWindow(bar, MONITOR_DEFAULTTONEAREST), false};
        EnumWindows(CheckWindow, reinterpret_cast<LPARAM>(&query));
        g_scene.hasMaximizedWindow = query.found;
        g_scene.lastWindowScan = now;
    }
    g_scene.motion.retarget(g_scene.hasMaximizedWindow, now, animations);
    auto music = g_musicSource.snapshot();
    // Read a fresh time after snapshot(): the worker may publish between the
    // start of this UI tick and acquiring its short snapshot lock.
    const auto mediaNow = NowMs();
    const bool playing = music.playing && dock_music::playback_sample_fresh(mediaNow, music.sampled_at_ms);
    const auto sampledAt = music.sampled_at_ms;
    // Treat a stalled previously-playing worker as a local loss of playback.
    // An actual pause, by contrast, still needs a fresh post-deadline sample.
    const auto holdSampleAt = music.playing && !playing ? mediaNow : sampledAt;
    const bool keepMusic = g_scene.musicHold.update(playing, mediaNow, holdSampleAt);
    const bool presenting = g_scene.musicMotion.target > 0. || g_scene.musicMotion.sample(now) > 0.;
    if (music.track && (playing || (!music.playing && keepMusic && presenting))) {
        g_scene.musicState = std::move(music);
        g_scene.lastTrackAt = mediaNow;
    } else if (presenting) {
        // Only retain a prior title for a short refresh gap or the close
        // animation. A stalled provider must not pin stale media on the dock.
        g_scene.musicState.playing = false;
        g_scene.musicState.next = false;
        g_scene.musicState.duration = 0.;
    } else {
        g_scene.musicState = {};
    }
    const bool held = keepMusic && g_scene.musicState.track &&
        (!playing || dock_music::keep_track_during_refresh(playing, mediaNow, sampledAt, g_scene.lastTrackAt));
    const double fraction = g_scene.motion.sample(now);

    // XAML drives both transitions at the display frame cadence; this timer
    // only updates state and periodically remeasures the real tray geometry.
    const auto advance = [&] {
        bool ready = false;
        if (g_scene.musicSlot.valid() && g_scene.musicState.track && (held || g_scene.musicMotion.sample(now) > 0.)) {
            if (auto parent = g_scene.host.get()) {
                try {
                    ready = g_scene.musicView.ensure(parent, [](auto const& track) {
                        if (!g_stopping) g_musicSource.next(track);
                    });
                    if (ready && g_scene.musicView.update(g_scene.musicState, now)) {
                        Probe("music slot title fade started\n");
                    }
                } catch (...) {
                    g_scene.musicView.reset();
                    ready = false;
                }
            }
        }
        const double prior = g_scene.musicMotion.target;
        g_scene.musicMotion.retarget(held && ready, now, animations && ready);
        if (prior != g_scene.musicMotion.target) {
            Probe(g_scene.musicMotion.target ? "music reveal started\n" : "music collapse started\n");
        }
        const double musicFraction = g_scene.musicMotion.sample(now);
        if (g_scene.layer) {
            // Apply immediately when motion is disabled; otherwise the XAML
            // rendering event owns each intermediate frame.
            if (!g_scene.rendering) DrawPlate(fraction, musicFraction, now);
            StartRendering(now);
        }
    };
    if (now - g_scene.lastLayout < 64) { advance(); return; }
    g_scene.lastLayout = now;
    if (now - g_scene.lastTitlePrune >= 200) {
        g_scene.lastTitlePrune = now;
        g_scene.nativeTitleFade.prune();
    }

    RECT native{};
    if (!GetClientRect(bar, &native)) { ResetLayer(); return; }
    const auto dpi = GetDpiForWindow(bar);
    if (!dpi) { ResetLayer(); return; }
    const double hostWidth = (native.right - native.left) * 96.0 / dpi;
    if (hostWidth < 300 || native.bottom - native.top >= native.right - native.left) { ResetLayer(); return; }
    Grid host{nullptr};
    for (auto node = VisualTreeHelper::GetParent(frame); node; node = VisualTreeHelper::GetParent(node)) {
        auto candidate = node.try_as<Grid>();
        if (candidate && std::abs(candidate.ActualWidth() - hostWidth) < 4 &&
            candidate.ActualHeight() > 0 && candidate.ActualHeight() <= 100) {
            host = candidate;
            break;
        }
    }
    if (!host) { if (!g_scene.lastHostFailure) Probe("no full-width host\n"); g_scene.lastHostFailure = true; ResetLayer(); return; }

    const auto tray = FindNamed(host, L"SystemTrayFrameGrid", L"", 14);
    const auto root = FindNamed(frame, L"RootGrid", L"", 2);
    if (!g_scene.scannedTitleButtons) {
        if (auto repeater = FindNamed(root, L"TaskbarFrameRepeater", L"", 2)) {
            const int count = VisualTreeHelper::GetChildrenCount(repeater);
            g_scene.scannedTitleButtons = count > 0;
            for (int i = 0; i < count; ++i) {
                const auto child = VisualTreeHelper::GetChild(repeater, i).try_as<FrameworkElement>();
                if (child && winrt::get_class_name(child) == L"Taskbar.TaskListButton") {
                    g_scene.nativeTitleFade.observe(child, &Probe);
                }
            }
        }
    }
    const auto bg = FindNamed(root, L"BackgroundControl", L"", 2);
    // WindowGlass paints RootGrid when the tray is a sibling, and the
    // BackgroundControl's child grid when the tray is inside the repeater.
    bool trayInFrame = false;
    for (auto node = DependencyObject(tray); node && node != host;
         node = VisualTreeHelper::GetParent(node)) {
        if (node == frame) { trayInFrame = true; break; }
    }
    FrameworkElement paint = root;
    if (trayInFrame) {
        auto grid = bg && VisualTreeHelper::GetChildrenCount(bg) > 0
            ? VisualTreeHelper::GetChild(bg, 0).try_as<Grid>() : Grid{nullptr};
        paint = grid && grid.Background() ? grid : Grid{nullptr};
    }
    const auto a = Bounds(paint, host);
    const auto b = Bounds(tray, host);
    if (!g_scene.loggedBounds) {
        g_scene.loggedBounds = true;
        char message[160];
        snprintf(message, sizeof(message), "host %.0fx%.0f, paint %.0f,%.0f %.0fx%.0f, tray %.0f,%.0f %.0fx%.0f\n",
                 host.ActualWidth(), host.ActualHeight(), a.X, a.Y, a.Width, a.Height,
                 b.X, b.Y, b.Width, b.Height);
        Probe(message);
    }
    if (a.Width < 20 || a.Height < 10 || b.Width < 10 || b.Height < 10) { ResetLayer(); return; }
    const double lo = std::clamp<double>(std::min(a.X, b.X), 0, host.ActualWidth());
    const double hi = std::clamp<double>(std::max(a.X+a.Width, b.X+b.Width), lo, host.ActualWidth());
    if (hi - lo >= host.ActualWidth() - 8 || std::max(a.X, b.X) - std::min(a.X+a.Width, b.X+b.Width) > 18) {
        ResetLayer();
        return;
    }
    const double y = std::max<double>(0, a.Y);
    const double height = std::min<double>(a.Height, host.ActualHeight() - y);
    if (height < 10) { ResetLayer(); return; }

    if (g_scene.host.get() != host) ResetLayer();
    // The native frame clips its repeater to the original layout rectangle.
    // Translate the complete frame, not its repeater inside the clip. It is a
    // descendant of the fixed host; the original paint is already muted below.
    const auto appRow = frame;
    const bool nestedTray = trayInFrame;
    auto trayRow = tray;
    if (nestedTray) {
        trayRow = nullptr;
    } else if (auto parent = VisualTreeHelper::GetParent(tray).try_as<FrameworkElement>();
               parent && winrt::get_class_name(parent) == L"SystemTray.SystemTrayFrame") {
        trayRow = parent;
    }
    if (g_scene.apps.node.get() != appRow) {
        g_scene.apps.reset();
        g_scene.apps = {make_weak(appRow)};
    }
    if (g_scene.tray.node.get() != trayRow) {
        g_scene.tray.reset();
        g_scene.tray = {trayRow ? make_weak(trayRow) : weak_ref<FrameworkElement>{}};
    }
    g_scene.traySeparate = !nestedTray;
    g_scene.canShift = !ContainsVisual(trayRow, appRow) && NativeShift::CanAttach(appRow) &&
                      SupportsHostShift(appRow, host) &&
                      (nestedTray || (NativeShift::CanAttach(trayRow) && SupportsHostShift(trayRow, host)));
    g_scene.fullWidth = host.ActualWidth();
    g_scene.fullHeight = host.ActualHeight();
    g_scene.musicSlot = dock_music::fit_slot(hi, g_scene.fullWidth, height);
    if (g_scene.resize.retarget(lo, hi, now, animations)) {
        char message[144];
        snprintf(message, sizeof(message), "native taskbar layout ease started: %.2f..%.2f to %.2f..%.2f\n",
                 g_scene.resize.from.left, g_scene.resize.from.right, lo, hi);
        Probe(message);
    }
    if (!g_scene.layer) {
        g_scene.host = make_weak(host);
        g_scene.layer = Canvas();
        g_scene.layer.IsHitTestVisible(false);
        Canvas::SetZIndex(g_scene.layer, -100);
        Grid::SetColumnSpan(g_scene.layer, std::max(1u, host.ColumnDefinitions().Size()));
        Grid::SetRowSpan(g_scene.layer, std::max(1u, host.RowDefinitions().Size()));
        g_scene.plate = MakePlate();
        g_scene.layer.Children().Append(g_scene.plate);
        host.Children().Append(g_scene.layer);
    }
    for (auto const& node : {paint, tray}) {
        if (auto grid = node.try_as<Grid>()) {
            MuteBrush(grid.Background());
            MuteBrush(grid.BorderBrush());
        } else if (auto panel = node.try_as<StackPanel>()) {
            MuteBrush(panel.Background());
            MuteBrush(panel.BorderBrush());
        }
    }
    g_scene.dock = {lo, y, hi - lo, height, 0};
    g_scene.lastFraction = g_scene.lastMusicFraction = -1;
    advance();
}

LRESULT CALLBACK BarProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    if (msg == g_controlMessage || msg == WM_NCDESTROY) {
        // Both lifecycle paths run on the HWND owner. Remove the subclass in
        // the same call that revokes the render event and removes the visuals.
        RemoveWindowSubclass(hwnd, BarProc, kSubclassId);
        KillTimer(hwnd, kTimer);
        StopRendering();
        g_scene.nativeTitleFade.reset();
        try { ResetLayer(); } catch (...) {}
        g_scene.frame = {};
        g_scene.musicState = {};
        g_scene.musicHold = {};
        g_scene.musicSlot = {};
        g_scene.motion = {};
        g_scene.musicMotion = {};
        g_scene.lastLayout = 0;
        g_scene.lastWindowScan = 0;
        g_scene.lastTrackAt = 0;
        g_scene.lastTitlePrune = 0;
        g_scene.scannedTitleButtons = false;
        if (g_hwnd.load() == hwnd) g_hwnd = nullptr;
        if (msg == g_controlMessage) return TRUE;
    } else if (msg == WM_TIMER && wp == kTimer) {
        if (!g_stopping) {
            try { UpdateScene(hwnd); } catch (hresult_error const& ex) {
                Wh_Log(L"Taskbar layer stopped: %s", ex.message().c_str());
                KillTimer(hwnd, kTimer);
                StopRendering();
                try { ResetLayer(); } catch (...) {}
                g_scene.frame = {};
            } catch (...) {
                KillTimer(hwnd, kTimer);
                StopRendering();
                try { ResetLayer(); } catch (...) {}
                g_scene.frame = {};
            }
        }
        return 0;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

void ObserveButton(void* pThis, IInspectable const* sender = nullptr) noexcept {
    if (g_stopping) return;
    // Shell layout references must only be touched on their owner thread.
    HWND bar = g_hwnd.load();
    if (!bar) bar = FindWindowW(L"Shell_TrayWnd", nullptr);
    DWORD pid = 0;
    if (!bar || GetWindowThreadProcessId(bar, &pid) != GetCurrentThreadId() || pid != GetCurrentProcessId()) return;
    try {
        if (sender && g_scene.frame.get()) return;
        FrameworkElement item{nullptr};
        if (sender) {
            item = sender->try_as<FrameworkElement>();
        } else {
            Windows::Foundation::IUnknown abi;
            copy_from_abi(abi, static_cast<void**>(pThis) + 3);
            item = abi.try_as<FrameworkElement>();
        }
        if (g_scene.frame.get()) {
            if (item && ContainsVisual(g_scene.frame.get(), item)) g_scene.nativeTitleFade.observe(item, &Probe);
            return;
        }
        const auto button = sender ? FrameworkElement{nullptr} : item;
        for (int depth = 0; item && depth < 20; ++depth) {
            if (get_class_name(item) == L"Taskbar.TaskbarFrame") {
                std::scoped_lock guard(g_attachLock);
                if (g_stopping || (!g_hwnd && !SetWindowSubclass(bar, BarProc, kSubclassId, 0))) return;
                g_hwnd = bar;
                g_scene.frame = make_weak(item);
                Probe("bound taskbar frame\n");
                if (!SetTimer(bar, kTimer, 16, nullptr)) {
                    g_scene.frame = {};
                    Wh_Log(L"Could not start taskbar animation timer");
                } else {
                    if (button) g_scene.nativeTitleFade.observe(button, &Probe);
                    g_musicSource.start();
                }
                return;
            }
            item = VisualTreeHelper::GetParent(item).try_as<FrameworkElement>();
        }
    } catch (...) {}
}

void WINAPI OnVisual(void* self) {
    static std::atomic_flag seen;
    if (!seen.test_and_set()) Probe("visual callback entered\n");
    g_originalVisual(self);
    ObserveButton(self);
}
void WINAPI OnPadding(void* self) {
    static std::atomic_flag seen;
    if (!seen.test_and_set()) Probe("padding callback entered\n");
    g_originalPadding(self);
    ObserveButton(self);
}

void WINAPI OnLoaded(void* self, IInspectable const& sender, RoutedEventArgs const& args) {
    g_originalLoaded(self, sender, args);
    ObserveButton(nullptr, &sender);
}

bool HookButtons(HMODULE module) {
    const WindhawkUtils::SYMBOL_HOOK hooks[]{
        {{LR"(private: void __cdecl winrt::Taskbar::implementation::TaskbarFrame::OnLoaded(struct winrt::Windows::Foundation::IInspectable const &,struct winrt::Windows::UI::Xaml::RoutedEventArgs const &))"}, &g_originalLoaded, OnLoaded, true},
        {{LR"(private: void __cdecl winrt::Taskbar::implementation::TaskListButton::UpdateVisualStates(void))"}, &g_originalVisual, OnVisual, true},
        {{LR"(private: void __cdecl winrt::Taskbar::implementation::TaskListButton::UpdateButtonPadding(void))"}, &g_originalPadding, OnPadding, true},
    };
    return WindhawkUtils::HookSymbols(module, hooks, ARRAYSIZE(hooks)) && (g_originalVisual || g_originalPadding || g_originalLoaded);
}

using LoadLibraryFn = decltype(&LoadLibraryExW);
LoadLibraryFn g_loadOriginal;
std::atomic_flag g_loadClaimed{};
HMODULE FindView() {
    if (auto h = GetModuleHandleW(L"Taskbar.View.dll")) return h;
    return GetModuleHandleW(L"ExplorerExtensions.dll");
}
HMODULE WINAPI OnLoad(LPCWSTR path, HANDLE file, DWORD flags) {
    HMODULE module = g_loadOriginal(path, file, flags);
    if (!g_stopping && module && module == FindView() && !g_loadClaimed.test_and_set()) {
        if (HookButtons(module)) Wh_ApplyHookOperations();
        else Wh_Log(L"Taskbar symbols unavailable; WindowGlass unchanged");
    }
    return module;
}
}  // namespace

BOOL Wh_ModInit() {
    g_controlMessage = RegisterWindowMessageW(L"DSH.DynamicGlassTaskbar.Detach.01");
    if (!g_controlMessage) return FALSE;
    if (HMODULE module = FindView()) {
        const bool hooked = HookButtons(module);
        Probe(hooked ? "button hooks resolved\n" : "button hooks unavailable\n");
        return hooked;
    }
    auto kernel = GetModuleHandleW(L"kernelbase.dll");
    if (!kernel) return FALSE;
    auto load = reinterpret_cast<LoadLibraryFn>(GetProcAddress(kernel, "LoadLibraryExW"));
    return load && WindhawkUtils::SetFunctionHook(load, OnLoad, &g_loadOriginal);
}

void Wh_ModBeforeUninit() {
    // Serialize with attachment, then release the lock before calling into
    // the owner thread. The subclass removes itself during synchronous detach.
    HWND owner;
    {
        std::scoped_lock lock(g_attachLock);
        g_stopping = true;
        owner = g_hwnd.load();
    }
    if (owner) SendMessageW(owner, g_controlMessage, 0, 0);
}

void Wh_ModUninit() { g_musicSource.stop(); }
