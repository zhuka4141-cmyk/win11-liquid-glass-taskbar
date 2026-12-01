#pragma once

#include <windows.h>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#undef GetCurrentTime  // Win32 macro collides with the XAML projection.
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.UI.ViewManagement.h>
#include <winrt/Windows.UI.Xaml.Automation.h>
#include <winrt/Windows.UI.Xaml.Automation.Peers.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Media.Animation.h>
#include <winrt/Windows.UI.Xaml.Media.h>

namespace dock_music {
namespace title_fade_detail {
namespace xaml = winrt::Windows::UI::Xaml;
namespace animation = xaml::Media::Animation;
using xaml::FrameworkElement;
using xaml::Controls::TextBlock;
using xaml::Media::VisualTreeHelper;

inline bool AnimationsAllowed() noexcept {
    try {
        return winrt::Windows::UI::ViewManagement::UISettings().AnimationsEnabled();
    } catch (...) {
        BOOL enabled = FALSE;
        return SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0) && enabled;
    }
}

// The HWND comes from the button's AutomationId, never from its accessible name.
constexpr std::uintptr_t WindowHandleValue(std::wstring_view id) noexcept {
    constexpr std::wstring_view prefix = L"Window: 0x";
    if (!id.starts_with(prefix)) return 0;
    id.remove_prefix(prefix.size());
    if (id.empty() || id.size() > sizeof(std::uintptr_t) * 2) return 0;
    std::uintptr_t value = 0;
    for (const wchar_t c : id) {
        unsigned digit;
        if (c >= L'0' && c <= L'9') digit = c - L'0';
        else if (c >= L'a' && c <= L'f') digit = c - L'a' + 10;
        else if (c >= L'A' && c <= L'F') digit = c - L'A' + 10;
        else return 0;
        value = (value << 4) | digit;
    }
    return value;
}

inline HWND ButtonWindow(FrameworkElement const& button) {
    using xaml::Automation::AutomationProperties;
    using xaml::Automation::Peers::FrameworkElementAutomationPeer;
    if (const auto id = AutomationProperties::GetAutomationId(button); !id.empty()) {
        if (const auto hwnd = WindowHandleValue(id)) return reinterpret_cast<HWND>(hwnd);
    }
    // The shell can supply its AutomationId in GetAutomationIdCore instead of
    // an attached DP. Query its local XAML peer, not cross-process UI Automation.
    auto peer = FrameworkElementAutomationPeer::FromElement(button);
    if (!peer) peer = FrameworkElementAutomationPeer::CreatePeerForElement(button);
    return peer ? reinterpret_cast<HWND>(WindowHandleValue(peer.GetAutomationId())) : nullptr;
}

inline DWORD WindowPid(HWND hwnd) noexcept {
    DWORD pid = 0;
    return hwnd && GetWindowThreadProcessId(hwnd, &pid) ? pid : 0;
}

inline bool IsCloudMusic(HWND hwnd, DWORD pid) noexcept {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    wchar_t path[1024];
    DWORD length = static_cast<DWORD>(sizeof(path) / sizeof(path[0]));
    const BOOL success = QueryFullProcessImageNameW(process, 0, path, &length);
    CloseHandle(process);
    if (!success || WindowPid(hwnd) != pid) return false;
    std::wstring_view basename(path, length);
    if (const auto slash = basename.find_last_of(L"\\/"); slash != basename.npos) {
        basename.remove_prefix(slash + 1);
    }
    return CompareStringOrdinal(basename.data(), static_cast<int>(basename.size()),
                                L"cloudmusic.exe", -1, TRUE) == CSTR_EQUAL;
}

inline bool IsIconPanel(FrameworkElement const& panel) {
    return panel && panel.Name() == L"IconPanel" &&
        (panel.try_as<xaml::Controls::Grid>() ||
         winrt::get_class_name(panel) == L"Taskbar.TaskListLabeledButtonPanel");
}

inline TextBlock FindLabel(FrameworkElement const& node, int depth, int& remaining) {
    const bool iconPanel = IsIconPanel(node);
    if (!iconPanel && !depth) return nullptr;
    for (int i = 0, n = VisualTreeHelper::GetChildrenCount(node); i < n && remaining > 0; ++i) {
        --remaining;
        auto child = VisualTreeHelper::GetChild(node, i).try_as<FrameworkElement>();
        if (iconPanel) {
            if (auto text = child.try_as<TextBlock>(); text && text.Name() == L"LabelControl") return text;
        } else if (child && winrt::get_class_name(child) != L"Taskbar.TaskListButton") {
            if (auto found = FindLabel(child, depth - 1, remaining)) return found;
        }
    }
    return nullptr;
}

inline bool IsCurrentLabel(TextBlock const& label, FrameworkElement const& button) {
    if (!label || !button || !label.IsLoaded() || label.Name() != L"LabelControl") return false;
    auto panel = VisualTreeHelper::GetParent(label).try_as<FrameworkElement>();
    if (!IsIconPanel(panel)) return false;
    for (int i = 0; i < 6 && panel; ++i) {
        if (panel == button) return true;
        panel = VisualTreeHelper::GetParent(panel).try_as<FrameworkElement>();
    }
    return false;
}
}  // namespace title_fade_detail

// A one-shot visual-only fade. Create, play and stop on the target's XAML UI
// thread. Stop before detach; there is no Completion handler or queued work.
class TitleFade {
public:
    TitleFade() = default;
    ~TitleFade() { stop(); }
    TitleFade(TitleFade const&) = delete;
    TitleFade& operator=(TitleFade const&) = delete;

    bool play(title_fade_detail::xaml::UIElement const& element) noexcept {
        using namespace title_fade_detail;
        stop();
        try {
            if (!element || element.Visibility() != xaml::Visibility::Visible || !AnimationsAllowed()) return false;
            const double opacity = winrt::unbox_value_or<double>(
                element.GetAnimationBaseValue(xaml::UIElement::OpacityProperty()), 1.0);
            // Do not supersede an opacity animation already active on the label.
            if (!(opacity > 0.0) || element.Opacity() != opacity) return false;
            animation::DoubleAnimation fade;
            fade.From(winrt::box_value(opacity * 0.25).as<winrt::Windows::Foundation::IReference<double>>());
            fade.To(winrt::box_value(opacity).as<winrt::Windows::Foundation::IReference<double>>());
            fade.Duration(xaml::DurationHelper::FromTimeSpan(std::chrono::milliseconds(150)));
            animation::QuadraticEase ease;
            ease.EasingMode(animation::EasingMode::EaseOut);
            fade.EasingFunction(ease);
            // UIElement.Opacity is an independent animation; never opt into
            // dependent animations, which would run on the XAML layout thread.
            fade.FillBehavior(animation::FillBehavior::Stop);
            animation::Storyboard::SetTarget(fade, element);
            animation::Storyboard::SetTargetProperty(fade, L"(UIElement.Opacity)");
            m_storyboard = animation::Storyboard();
            m_storyboard.FillBehavior(animation::FillBehavior::Stop);
            m_storyboard.Children().Append(fade);
            m_storyboard.Begin();
            return true;
        } catch (...) {
            stop();
            return false;
        }
    }

    void stop() noexcept {
        if (!m_storyboard) return;
        try { m_storyboard.Stop(); } catch (...) {}
        m_storyboard = nullptr;
    }

private:
    title_fade_detail::animation::Storyboard m_storyboard{nullptr};
};

// All methods run on the primary taskbar UI thread. The owner must reset()
// synchronously on that thread before removing hooks/unloading this DLL.
class NativeTitleFade {
public:
    using Probe = void (*)(const char*) noexcept;

private:
    using FrameworkElement = title_fade_detail::FrameworkElement;
    using TextBlock = title_fade_detail::TextBlock;

    struct Binding {
        winrt::weak_ref<FrameworkElement> button;
        winrt::weak_ref<TextBlock> label;
        HWND hwnd;
        DWORD pid;
        Probe probe;
        bool active = false;
        std::optional<int64_t> textToken;
        std::optional<winrt::event_token> unloadedToken;
        TitleFade fade;

        Binding(FrameworkElement const& owner, TextBlock const& text, HWND window, DWORD process, Probe log)
            : button(winrt::make_weak(owner)), label(winrt::make_weak(text)), hwnd(window), pid(process), probe(log) {}
        ~Binding() { disconnect(); }

        void disconnect() noexcept {
            active = false;
            if (const auto text = label.get()) {
                if (textToken) {
                    try {
                        text.UnregisterPropertyChangedCallback(TextBlock::TextProperty(), *textToken);
                        textToken.reset();
                    } catch (...) {}
                }
                if (unloadedToken) {
                    text.Unloaded(*unloadedToken);
                    unloadedToken.reset();
                }
            }
            fade.stop();
        }

        void changed(TextBlock const& text) noexcept {
            using namespace title_fade_detail;
            try {
                const auto owner = button.get();
                if (active && IsCurrentLabel(text, owner) && !text.Text().empty() &&
                    WindowPid(hwnd) == pid && ButtonWindow(owner) == hwnd) {
                    if (fade.play(text) && probe) probe("native NetEase LabelControl title fade started\n");
                } else {
                    fade.stop();
                }
            } catch (...) { fade.stop(); }
        }
    };

public:
    NativeTitleFade() = default;
    NativeTitleFade(NativeTitleFade const&) = delete;
    NativeTitleFade& operator=(NativeTitleFade const&) = delete;

    // Pass the actual TaskListButton from a native XAML hook; there is no host
    // scan or LayoutUpdated subscription. Unsupported layouts are left alone.
    void observe(FrameworkElement const& item, Probe probe = nullptr) noexcept {
        using namespace title_fade_detail;
        try {
            if (!item || winrt::get_class_name(item) != L"Taskbar.TaskListButton") return;
            const HWND hwnd = ButtonWindow(item);
            const DWORD pid = WindowPid(hwnd);
            for (auto it = m_bindings.begin(); it != m_bindings.end(); ++it) {
                const auto& binding = *it;
                if (binding->button.get() != item) continue;
                if (binding->active && binding->hwnd == hwnd && binding->pid == pid &&
                    IsCurrentLabel(binding->label.get(), item)) return;
                binding->disconnect();
                if (binding->textToken && binding->label.get()) return; // retry removal; never double-register
                m_bindings.erase(it);
                break;
            }
            if (!pid || !IsCloudMusic(hwnd, pid)) return;
            int remaining = 64;
            const auto label = FindLabel(item, 5, remaining);
            if (!IsCurrentLabel(label, item)) return;
            auto binding = std::make_shared<Binding>(item, label, hwnd, pid, probe);
            m_bindings.push_back(binding);  // Allocate before installing any XAML callbacks.
            try {
                std::weak_ptr<Binding> weak(binding);
                binding->unloadedToken = label.Unloaded([weak](auto const&, auto const&) noexcept {
                    if (auto current = weak.lock()) current->disconnect();
                });
                binding->textToken = label.RegisterPropertyChangedCallback(TextBlock::TextProperty(),
                    [weak](xaml::DependencyObject const& sender, xaml::DependencyProperty const&) noexcept {
                        try {
                            if (auto current = weak.lock()) current->changed(sender.try_as<TextBlock>());
                        } catch (...) {}
                    });
                binding->active = true;
                if (probe) probe("native NetEase LabelControl title fade bound\n");
            } catch (...) {
                binding->disconnect();
            }
        } catch (...) {}
    }

    // Optional low-frequency maintenance; only visit tracked NetEase labels.
    void prune() noexcept {
        using namespace title_fade_detail;
        std::erase_if(m_bindings, [](auto const& binding) noexcept {
            try {
                const auto owner = binding->button.get();
                if (binding->active && IsCurrentLabel(binding->label.get(), owner) &&
                    WindowPid(binding->hwnd) == binding->pid && ButtonWindow(owner) == binding->hwnd) {
                    return false;
                }
            } catch (...) {}
            binding->disconnect();
            return !binding->textToken || !binding->label.get();
        });
    }

    bool has_binding() const noexcept {
        for (const auto& binding : m_bindings) {
            if (binding->active) return true;
        }
        return false;
    }

    void reset() noexcept { m_bindings.clear(); }

private:
    std::vector<std::shared_ptr<Binding>> m_bindings;
};
}  // namespace dock_music
