#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>

// Synchronous in-process C ABI. No C++ or Rust object crosses the ABI by value.
// The POD values have matching #[repr(C)] definitions in rust-core. The sole
// Rust-owned object, the lyric timeline, is read-only and freed by its creator.
namespace glass_core {

struct Rect { double x, y, width, height, radius; };
struct Dock { Rect plate; double contentShift; };
struct Edges { double left, right; };
struct Resize { Edges from, to; std::uint64_t startedAt; std::uint8_t initialized, running; };
struct Motion { double start, target; std::uint64_t startedAt; };
struct Hold { std::uint64_t holdStartedAt; std::uint8_t state; };
struct MusicSlot { double x{}, width{}; };
struct Placement { double x, revealed, occluded; };
struct ViewSlot {
    double height{}, top{}, reveal{}, coverSize{}, buttonX{}, buttonSize{}, textX{}, textWidth{};
    std::uint8_t visible{}, expanded{}, secondary{}, progress{};
};
struct Timeline { double duration, position, rate; };
struct Lyrics;

static_assert(sizeof(void*) == 8 && sizeof(double) == 8);
static_assert(sizeof(Rect) == 40 && sizeof(Dock) == 48 && sizeof(Edges) == 16);
static_assert(sizeof(Resize) == 48 && offsetof(Resize, initialized) == 40);
static_assert(sizeof(Motion) == 24 && offsetof(Motion, startedAt) == 16);
static_assert(sizeof(Hold) == 16 && offsetof(Hold, state) == 8);
static_assert(sizeof(MusicSlot) == 16 && sizeof(Placement) == 24);
static_assert(sizeof(ViewSlot) == 72 && offsetof(ViewSlot, visible) == 64);
static_assert(sizeof(Timeline) == 24 && alignof(Timeline) == 8);

extern "C" {
void lg_glass_bounds(double, double, double, double, double, double, double, double, Rect*) noexcept;
void lg_centered_dock(const Rect*, double, double, double, double, double, Dock*) noexcept;
std::uint8_t lg_counts_for_glass(std::uint8_t, std::uint8_t, std::uint8_t, std::uint8_t,
                               std::uint8_t, std::uint8_t) noexcept;
void lg_resize_sample(const Resize*, std::uint64_t, Edges*) noexcept;
std::uint8_t lg_resize_active(const Resize*, std::uint64_t) noexcept;
std::uint8_t lg_resize_retarget(Resize*, double, double, std::uint64_t, std::uint8_t) noexcept;
double lg_motion_sample(const Motion*, std::uint64_t) noexcept;
void lg_motion_retarget(Motion*, std::uint8_t, std::uint64_t, std::uint8_t) noexcept;
double lg_music_extension(double, double, double) noexcept;
void lg_music_placement(const Rect*, double, double, double, double, double, double,
                        double, double, Placement*) noexcept;
void lg_fit_slot(double, double, double, MusicSlot*) noexcept;
std::uint8_t lg_slot_valid(const MusicSlot*) noexcept;
std::uint8_t lg_playback_fresh(std::uint64_t, std::uint64_t) noexcept;
std::uint8_t lg_keep_track(std::uint8_t, std::uint64_t, std::uint64_t, std::uint64_t) noexcept;
std::uint8_t lg_update_hold(Hold*, std::uint8_t, std::uint64_t, std::uint64_t) noexcept;
void lg_make_slot(double, double, double, std::uint8_t, ViewSlot*) noexcept;
std::uint8_t lg_sample_timeline(std::int64_t, std::int64_t, std::int64_t, std::int64_t,
    std::int64_t, std::int64_t, std::uint8_t, std::uint8_t, double, Timeline*) noexcept;
std::uint8_t lg_position_at(double, double, double, std::uint8_t, std::uint64_t,
                           std::uint64_t, double*) noexcept;
Lyrics* lg_lrc_parse(const std::uint8_t*, std::size_t) noexcept;
void lg_lrc_free(Lyrics*) noexcept;
const std::uint8_t* lg_lrc_current(const Lyrics*, double, std::size_t*) noexcept;
}

class LyricsHandle {
public:
    LyricsHandle() noexcept = default;
    ~LyricsHandle() { lg_lrc_free(value_); }
    LyricsHandle(const LyricsHandle&) = delete;
    LyricsHandle& operator=(const LyricsHandle&) = delete;
    LyricsHandle(LyricsHandle&& other) noexcept : value_(std::exchange(other.value_, nullptr)) {}
    LyricsHandle& operator=(LyricsHandle&& other) noexcept {
        if (this != &other) {
            lg_lrc_free(value_);
            value_ = std::exchange(other.value_, nullptr);
        }
        return *this;
    }

    static LyricsHandle parse(std::string_view text) noexcept {
        return LyricsHandle(lg_lrc_parse(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
    }

    // The borrowed view is used before the Track releases this handle.
    std::string_view current(double seconds) const noexcept {
        if (!value_) return {};
        std::size_t length{};
        const auto* text = lg_lrc_current(value_, seconds, &length);
        return length ? std::string_view(reinterpret_cast<const char*>(text), length) : std::string_view{};
    }

private:
    explicit LyricsHandle(Lyrics* value) noexcept : value_(value) {}
    Lyrics* value_{};
};

inline ViewSlot make_slot(double height, double width, double reveal, bool cover) noexcept {
    ViewSlot result{};
    lg_make_slot(height, width, reveal, cover, &result);
    return result;
}

inline std::optional<Timeline> sample_timeline(std::int64_t start, std::int64_t end,
    std::int64_t position, std::int64_t updated, std::int64_t rejected, std::int64_t now,
    bool playing, std::optional<double> rate) noexcept {
    Timeline result{};
    if (!lg_sample_timeline(start, end, position, updated, rejected, now, playing,
                            rate.has_value(), rate.value_or(1.), &result)) return {};
    return result;
}

inline std::optional<double> position_at(double duration, double position, double rate,
    bool playing, std::uint64_t now, std::uint64_t sampledAt) noexcept {
    double result{};
    if (!lg_position_at(duration, position, rate, playing, now, sampledAt, &result)) return {};
    return result;
}

} // namespace glass_core

using GlassRect = glass_core::Rect;
using CenteredDock = glass_core::Dock;

inline GlassRect GlassBounds(double left, double top, double right, double bottom,
    double width, double height, double fraction, double rightExtension = 0.) noexcept {
    GlassRect result{};
    glass_core::lg_glass_bounds(left, top, right, bottom, width, height, fraction, rightExtension, &result);
    return result;
}

inline CenteredDock CenteredDockBounds(const GlassRect& dock, double width, double height,
    double maximize, double reveal, double extension) noexcept {
    CenteredDock result{};
    glass_core::lg_centered_dock(&dock, width, height, maximize, reveal, extension, &result);
    return result;
}

inline bool CountsForGlass(bool visible, bool maximized, bool minimized, bool cloaked,
                          bool onMonitor, bool toolWindow) noexcept {
    return glass_core::lg_counts_for_glass(visible, maximized, minimized, cloaked, onMonitor, toolWindow) != 0;
}

struct DockResizeMotion {
    using Edges = glass_core::Edges;
    Edges sample(std::uint64_t now) const noexcept {
        Edges result{};
        glass_core::lg_resize_sample(&state_, now, &result);
        return result;
    }
    bool active(std::uint64_t now) const noexcept { return glass_core::lg_resize_active(&state_, now) != 0; }
    bool retarget(double left, double right, std::uint64_t now, bool animate) noexcept {
        return glass_core::lg_resize_retarget(&state_, left, right, now, animate) != 0;
    }
    Edges from() const noexcept { return state_.from; }
private:
    glass_core::Resize state_{};
};

struct ResponsiveGlassMotion {
    double sample(std::uint64_t now) const noexcept { return glass_core::lg_motion_sample(&state_, now); }
    void retarget(bool expanded, std::uint64_t now, bool animate) noexcept {
        glass_core::lg_motion_retarget(&state_, expanded, now, animate);
    }
    double target() const noexcept { return state_.target; }
private:
    glass_core::Motion state_{};
};

namespace dock_music {

struct Slot {
    double x{}, width{};
    bool valid() const noexcept {
        const glass_core::MusicSlot slot{x, width};
        return glass_core::lg_slot_valid(&slot) != 0;
    }
};

inline Slot fit_slot(double dockRight, double hostWidth, double dockHeight) noexcept {
    glass_core::MusicSlot result{};
    glass_core::lg_fit_slot(dockRight, hostWidth, dockHeight, &result);
    return {result.x, result.width};
}

inline bool playback_sample_fresh(std::uint64_t now, std::uint64_t sampledAt) noexcept {
    return glass_core::lg_playback_fresh(now, sampledAt) != 0;
}

inline bool keep_track_during_refresh(bool playing, std::uint64_t now,
    std::uint64_t sampledAt, std::uint64_t lastTrackAt) noexcept {
    return glass_core::lg_keep_track(playing, now, sampledAt, lastTrackAt) != 0;
}

struct VisibilityHold {
    bool update(bool playing, std::uint64_t now) noexcept { return update(playing, now, now); }
    bool update(bool playing, std::uint64_t now, std::uint64_t sampledAt) noexcept {
        return glass_core::lg_update_hold(&state_, playing, now, sampledAt) != 0;
    }
private:
    glass_core::Hold state_{};
};

inline double music_extension(double dockRight, Slot slot) noexcept {
    return slot.valid() ? glass_core::lg_music_extension(dockRight, slot.x, slot.width) : 0.;
}

inline glass_core::Placement music_placement(const GlassRect& plate, double animatedRight,
    double nativeRight, Slot slot, double musicFraction, double fraction, double contentShift,
    double nativeShift) noexcept {
    glass_core::Placement result{};
    glass_core::lg_music_placement(&plate, animatedRight, nativeRight, slot.x, slot.width,
                                  musicFraction, fraction, contentShift, nativeShift, &result);
    return result;
}

} // namespace dock_music
