#pragma once

#include "dynamic-glass-music-source.h"
#include "dynamic-glass-title-fade.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.UI.Text.h>

#pragma push_macro("GetCurrentTime")
#undef GetCurrentTime  // Win32 macro collides with the XAML animation projection.
#include <winrt/Windows.UI.Xaml.Automation.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Controls.Primitives.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Media.Imaging.h>
#include <winrt/Windows.UI.Xaml.Shapes.h>
#pragma pop_macro("GetCurrentTime")

namespace dock_music {

namespace view_detail {
namespace xaml = winrt::Windows::UI::Xaml;
namespace controls = xaml::Controls;
namespace media = xaml::Media;

struct Slot {
    bool visible{}, expanded{}, secondary{}, progress{};
    double height{}, top{}, reveal{}, coverSize{}, buttonX{}, buttonSize{}, textX{}, textWidth{};
};

inline Slot MakeSlot(double height, double width, double reveal, bool cover) noexcept {
    if (!std::isfinite(height) || !std::isfinite(width) || !std::isfinite(reveal) ||
        height < 20 || width < 64 || reveal <= 0) {
        return {};
    }
    Slot slot;
    slot.visible = true;
    slot.expanded = reveal >= width;
    slot.reveal = (std::min)(width, reveal);
    slot.height = (std::min)(36.0, height);
    slot.top = (height - slot.height) / 2;
    slot.buttonSize = (std::min)(30.0, slot.height);
    slot.buttonX = width - 4 - slot.buttonSize;
    slot.coverSize = cover && width >= 132 && slot.height >= 28
        ? (std::min)(32.0, slot.height - 4) : 0;
    slot.textX = slot.coverSize > 0 ? 4 + slot.coverSize + 8 : 4;
    slot.textWidth = slot.buttonX - 6 - slot.textX;
    slot.secondary = width >= 116 && slot.height >= 28;
    slot.progress = width >= 150 && slot.height >= 34;
    return slot;
}

inline std::optional<double> PositionAt(State const& state, std::uint64_t nowMs) noexcept {
    if (!std::isfinite(state.duration) || state.duration <= 0 || !std::isfinite(state.position)) {
        return {};
    }
    double position = state.position;
    if (state.playing && std::isfinite(state.rate) && nowMs > state.sampled_at_ms) {
        position += static_cast<double>(nowMs - state.sampled_at_ms) / 1000.0 * state.rate;
    }
    return std::clamp(position, 0.0, state.duration);
}

inline void Place(xaml::FrameworkElement const& element, double x, double y) {
    controls::Canvas::SetLeft(element, x);
    controls::Canvas::SetTop(element, y);
}

inline controls::TextBlock MakeText(double size, winrt::Windows::UI::Color color) {
    controls::TextBlock text;
    text.IsHitTestVisible(false);
    text.IsTextScaleFactorEnabled(false);
    text.FontSize(size);
    text.Foreground(media::SolidColorBrush(color));
    text.TextWrapping(xaml::TextWrapping::NoWrap);
    text.TextTrimming(xaml::TextTrimming::CharacterEllipsis);
    text.MaxLines(1);
    return text;
}
}  // namespace view_detail

// The owner calls all methods (including reset on detach/unload) on the host's UI thread.
class View {
    using Canvas = winrt::Windows::UI::Xaml::Controls::Canvas;
    using Grid = winrt::Windows::UI::Xaml::Controls::Grid;
    using Button = winrt::Windows::UI::Xaml::Controls::Button;
    using Visibility = winrt::Windows::UI::Xaml::Visibility;
    using Rectangle = winrt::Windows::UI::Xaml::Shapes::Rectangle;
    using RectangleGeometry = winrt::Windows::UI::Xaml::Media::RectangleGeometry;
    using CoverStream = winrt::Windows::Storage::Streams::IRandomAccessStream;

public:
    using NextCallback = std::function<void(std::shared_ptr<const Track> const&)>;

    View() noexcept = default;
    ~View() noexcept { reset(); }
    View(View const&) = delete;
    View& operator=(View const&) = delete;

    bool ensure(Grid const& host, NextCallback callback) {
        using namespace view_detail;
        try {
            if (host && m_layer && m_host.get() == host) {
                m_click->callback = std::move(callback);
                RefreshClick();
                return true;
            }
            reset();
            if (!host) return false;

            m_host = winrt::make_weak(host);
            m_layer = Canvas();
            m_surface = Canvas();
            m_surface.Visibility(Visibility::Collapsed);
            m_clip = RectangleGeometry();
            m_surface.Clip(m_clip);
            // A zero-desired-size foreground overlay: neither Canvas has a Background.
            Canvas::SetZIndex(m_layer, 1);
            Grid::SetColumnSpan(m_layer, (std::max)(1u, host.ColumnDefinitions().Size()));
            Grid::SetRowSpan(m_layer, (std::max)(1u, host.RowDefinitions().Size()));
            m_layer.Children().Append(m_surface);

            m_image = controls::Image();
            m_image.IsHitTestVisible(false);
            m_image.Stretch(media::Stretch::UniformToFill);
            m_title = MakeText(12, {255, 255, 255, 255});
            m_title.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
            m_subtitle = MakeText(10, {255, 201, 207, 216});
            m_progress = Canvas();
            m_progress.Height(2);
            m_progress.IsHitTestVisible(false);
            m_progress.Visibility(Visibility::Collapsed);
            m_progressTrack = Rectangle();
            m_progressTrack.Height(2);
            m_progressTrack.RadiusX(1);
            m_progressTrack.RadiusY(1);
            m_progressTrack.Fill(media::SolidColorBrush({72, 222, 225, 231}));
            m_progressFill = Rectangle();
            m_progressFill.Height(2);
            m_progressFill.RadiusX(1);
            m_progressFill.RadiusY(1);
            m_progressFill.Fill(media::SolidColorBrush({215, 255, 255, 255}));
            m_progress.Children().Append(m_progressTrack);
            m_progress.Children().Append(m_progressFill);

            m_button = Button();
            m_button.Background(media::SolidColorBrush({0, 0, 0, 0}));
            m_button.BorderThickness({0, 0, 0, 0});
            m_button.Padding({0, 0, 0, 0});
            m_button.MinWidth(0);
            m_button.MinHeight(0);
            m_button.HorizontalContentAlignment(xaml::HorizontalAlignment::Center);
            m_button.VerticalContentAlignment(xaml::VerticalAlignment::Center);
            m_button.IsTabStop(false);
            // The Windhawk SDK projects this as IFrameworkElement4. Query the runtime
            // interface so an older host can still display the button.
            if (auto focus = m_button.try_as<xaml::IFrameworkElement4>()) {
                focus.AllowFocusOnInteraction(false);
            }
            m_button.IsEnabled(false);
            m_button.IsHitTestVisible(false);
            xaml::Automation::AutomationProperties::SetName(m_button, L"\u4e0b\u4e00\u9996");
            xaml::Automation::AutomationProperties::SetAutomationId(m_button, L"DynamicGlassMusicNext");
            controls::SymbolIcon next(controls::Symbol::Next);
            next.IsHitTestVisible(false);
            next.Foreground(media::SolidColorBrush({255, 245, 247, 250}));
            next.RenderTransformOrigin({0.5f, 0.5f});
            media::ScaleTransform iconScale;
            iconScale.ScaleX(0.72);
            iconScale.ScaleY(0.72);
            next.RenderTransform(iconScale);
            m_button.Content(next);

            m_click = std::make_shared<ClickState>();
            m_click->callback = std::move(callback);
            m_clickRevoker = m_button.Click(winrt::auto_revoke,
                [weak = std::weak_ptr<ClickState>(m_click)](auto const&, auto const&) noexcept {
                    try {
                        if (const auto click = weak.lock(); click && click->enabled) {
                            auto track = click->track;
                            const auto invoke = click->callback;
                            if (track && invoke) invoke(track);
                        }
                    } catch (...) { /* Keep exceptions inside the routed handler. */ }
                });

            const auto children = m_surface.Children();
            children.Append(m_image);
            children.Append(m_title);
            children.Append(m_subtitle);
            children.Append(m_progress);
            children.Append(m_button);
            host.Children().Append(m_layer);
            return true;
        } catch (...) {
            reset();
            return false;
        }
    }

    // Returns true only when a changed track title actually begins easing in.
    bool update(State const& state, std::uint64_t now_ms) {
        if (!m_layer) return false;
        bool titleFaded = false;
        const auto& track = state.track;
        if (m_click->track != track) {
            if (track) {
                const auto title = track->title.empty() ? winrt::hstring(L"\u672a\u77e5\u6b4c\u66f2")
                                                      : winrt::hstring(track->title);
                if (m_title.Text() != title) {
                    m_title.Text(title);
                    if (m_click->track && m_slot.expanded) titleFaded = m_titleFade.play(m_title);
                }
            }
            // A lyrics-only metadata refresh may publish a new Track with the same artwork.
            const auto& prior = m_click->track;
            if (!track || !prior || prior->cover != track->cover) LoadCover(track.get());
            m_click->track = track;
        }
        PollCover();
        m_canSkip = state.playing && state.next;
        const auto position = track ? view_detail::PositionAt(state, now_ms) : std::nullopt;
        m_fraction = position ? std::optional<double>{*position / state.duration} : std::nullopt;
        const auto lyric = position && !track->lines.empty() ? lyrics::current(track->lines, *position)
                                                            : std::wstring{};
        const std::wstring_view subtitle = !lyric.empty() ? std::wstring_view(lyric)
            : track ? std::wstring_view(track->artist) : std::wstring_view{};
        if (m_subtitleText != subtitle) {
            m_subtitle.Text(winrt::hstring(subtitle));
            m_subtitleText = subtitle;
        }
        Arrange();
        return titleFaded;
    }

    void draw(double x, double y, double height, double full_width, double reveal_width, double occluded = 0.) {
        if (!m_layer) return;
        m_bounds = {x, y, height, full_width, reveal_width, occluded};
        Arrange();
    }

    void reset() noexcept {
        // Disarm first, then revoke synchronously before detaching the visual tree.
        if (m_click) m_click->enabled = false;
        m_clickRevoker.revoke();
        m_click.reset();
        CancelCover();
        m_titleFade.stop();
        try { if (m_surface) m_surface.Visibility(Visibility::Collapsed); } catch (...) {}
        try {
            if (const auto host = m_host.get(); host && m_layer) {
                std::uint32_t index = 0;
                const auto children = host.Children();
                if (children.IndexOf(m_layer, index)) children.RemoveAt(index);
            }
        } catch (...) { /* The shell may already be tearing down the XAML tree. */ }
        m_host = {};
        m_layer = nullptr;
        m_surface = nullptr;
        m_clip = nullptr;
        m_image = nullptr;
        m_title = nullptr;
        m_subtitle = nullptr;
        m_progress = nullptr;
        m_progressTrack = nullptr;
        m_progressFill = nullptr;
        m_button = nullptr;
        m_bounds = {};
        m_slot = {};
        m_arrangedWidth = m_arrangedX = m_arrangedY = 0;
        m_subtitleText.clear();
        m_fraction.reset();
        m_fillWidth.reset();
        m_hasCover = m_canSkip = m_showProgress = false;
    }

private:
    struct ClickState {
        NextCallback callback;
        std::shared_ptr<const Track> track;
        bool enabled{};
    };
    struct Bounds { double x{}, y{}, height{}, width{}, reveal{}, occluded{}; };

    void RefreshClick() {
        const bool enabled = m_slot.visible && m_slot.expanded && m_bounds.occluded == 0. &&
                             m_canSkip && m_click->track &&
                             static_cast<bool>(m_click->callback);
        if (enabled != m_click->enabled) {
            m_click->enabled = false;
            m_button.IsHitTestVisible(enabled);
            m_button.IsEnabled(enabled);
            m_click->enabled = enabled;
        }
    }

    void Arrange() {
        using namespace view_detail;
        const auto& [x, y, height, width, reveal, occluded] = m_bounds;
        const view_detail::Slot slot = m_click->track && std::isfinite(x) && std::isfinite(y) && reveal > occluded
            ? MakeSlot(height, width, reveal, m_hasCover) : view_detail::Slot{};
        const bool wasVisible = m_slot.visible;
        if (slot.visible) {
            const double top = y + slot.top;
            if (!wasVisible || x != m_arrangedX || top != m_arrangedY) {
                Place(m_surface, x, top);
                m_arrangedX = x;
                m_arrangedY = top;
            }
            const winrt::Windows::Foundation::Rect clip{static_cast<float>(occluded), 0,
                static_cast<float>(std::max(0., slot.reveal - occluded)), static_cast<float>(slot.height)};
            if (!wasVisible || m_clip.Rect() != clip) m_clip.Rect(clip);
            if (!wasVisible || width != m_arrangedWidth || slot.height != m_slot.height ||
                slot.coverSize != m_slot.coverSize) {
                ArrangeContent(slot, width);
                m_arrangedWidth = width;
            }
        }
        m_slot = slot;
        if (slot.visible != wasVisible) {
            m_surface.Visibility(slot.visible ? Visibility::Visible : Visibility::Collapsed);
        }
        RefreshClick();
        const bool showProgress = slot.progress && m_fraction.has_value();
        if (showProgress != m_showProgress) {
            m_progress.Visibility(showProgress ? Visibility::Visible : Visibility::Collapsed);
            m_showProgress = showProgress;
        }
        if (showProgress) {
            const double fillWidth = slot.textWidth * *m_fraction;
            if (m_fillWidth != fillWidth) {
                m_progressFill.Width(fillWidth);
                m_fillWidth = fillWidth;
            }
        }
    }

    void ArrangeContent(view_detail::Slot const& slot, double width) {
        using view_detail::Place;
        // The inner Canvas is absolutely arranged; these dimensions never size the host Grid.
        m_surface.Width(width);
        m_surface.Height(slot.height);
        m_image.Visibility(slot.coverSize > 0 ? Visibility::Visible : Visibility::Collapsed);
        if (slot.coverSize > 0) {
            Place(m_image, 4, (slot.height - slot.coverSize) / 2);
            m_image.Width(slot.coverSize);
            m_image.Height(slot.coverSize);
        }
        Place(m_title, slot.textX, slot.secondary ? (slot.progress ? 1 : (slot.height - 29) / 2)
                                                  : (slot.height - 16) / 2);
        m_title.Width(slot.textWidth);
        m_subtitle.Visibility(slot.secondary ? Visibility::Visible : Visibility::Collapsed);
        if (slot.secondary) {
            Place(m_subtitle, slot.textX, slot.progress ? 16 : (slot.height - 29) / 2 + 16);
            m_subtitle.Width(slot.textWidth);
        }
        if (slot.progress) {
            Place(m_progress, slot.textX, slot.height - 4);
            m_progressTrack.Width(slot.textWidth);
        }
        Place(m_button, slot.buttonX, (slot.height - slot.buttonSize) / 2);
        m_button.Width(slot.buttonSize);
        m_button.Height(slot.buttonSize);
    }

    void CancelCover() noexcept {
        try { if (m_coverWrite) m_coverWrite.Cancel(); } catch (...) {}
        try { if (m_coverLoad) m_coverLoad.Cancel(); } catch (...) {}
        m_coverWrite = nullptr;
        m_coverLoad = nullptr;
        m_coverInput = nullptr;  // Release; do not close a stream the decoder may still hold.
    }

    void LoadCover(Track const* track) {
        using namespace winrt::Windows::Storage::Streams;
        CancelCover();
        m_image.Source(nullptr);
        m_hasCover = false;
        if (!track || track->cover.empty() || track->cover.size() > 4 * 1024 * 1024) return;
        try {
            DataWriter writer;
            writer.WriteBytes(track->cover);
            const auto bytes = writer.DetachBuffer();
            m_coverLength = bytes.Length();
            m_coverInput = InMemoryRandomAccessStream();
            m_coverWrite = m_coverInput.WriteAsync(bytes);
            m_hasCover = true;
        } catch (...) {
            CancelCover();
        }
    }

    void PollCover() {
        using winrt::Windows::Foundation::AsyncStatus;
        if (!m_coverWrite && !m_coverLoad) return;
        // The normal UI update advances two OS-owned async operations. No mod
        // coroutine, completion delegate, or blocking wait can survive reset().
        try {
            if (m_coverWrite) {
                const auto status = m_coverWrite.Status();
                if (status == AsyncStatus::Started) return;
                if (status == AsyncStatus::Completed && m_coverWrite.GetResults() == m_coverLength) {
                    m_coverInput.Seek(0);
                    winrt::Windows::UI::Xaml::Media::Imaging::BitmapImage bitmap;
                    bitmap.DecodePixelWidth(64);
                    m_coverLoad = bitmap.SetSourceAsync(m_coverInput);
                    m_image.Source(bitmap);
                }
                m_coverWrite = nullptr;
            }
            if (m_coverLoad) {
                const auto status = m_coverLoad.Status();
                if (status == AsyncStatus::Started) return;
                if (status == AsyncStatus::Completed) {
                    m_coverLoad = nullptr;
                    m_coverInput = nullptr;
                    return;
                }
            }
        } catch (...) { /* Malformed or unavailable artwork should not stop the view. */ }
        CancelCover();
        m_image.Source(nullptr);
        m_hasCover = false;
    }

    winrt::weak_ref<Grid> m_host;
    Canvas m_layer{nullptr}, m_surface{nullptr}, m_progress{nullptr};
    RectangleGeometry m_clip{nullptr};
    winrt::Windows::UI::Xaml::Controls::Image m_image{nullptr};
    winrt::Windows::UI::Xaml::Controls::TextBlock m_title{nullptr}, m_subtitle{nullptr};
    TitleFade m_titleFade;
    Rectangle m_progressTrack{nullptr}, m_progressFill{nullptr};
    Button m_button{nullptr};
    Button::Click_revoker m_clickRevoker;
    std::shared_ptr<ClickState> m_click;
    winrt::Windows::Foundation::IAsyncOperationWithProgress<std::uint32_t, std::uint32_t> m_coverWrite{nullptr};
    winrt::Windows::Foundation::IAsyncAction m_coverLoad{nullptr};
    CoverStream m_coverInput{nullptr};
    std::uint32_t m_coverLength{};
    Bounds m_bounds;
    view_detail::Slot m_slot;
    double m_arrangedWidth{}, m_arrangedX{}, m_arrangedY{};
    std::wstring m_subtitleText;
    std::optional<double> m_fraction, m_fillWidth;
    bool m_hasCover{}, m_canSkip{}, m_showProgress{};
};

}  // namespace dock_music
