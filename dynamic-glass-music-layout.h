#pragma once

#include <cstdint>
#include <limits>

namespace dock_music {

struct Slot {
    double x{}, width{};

    constexpr bool valid() const noexcept {
        constexpr double max = (std::numeric_limits<double>::max)();
        return width > 0 && width <= max && x >= 0 && x <= max - width;
    }
};

constexpr Slot fit_slot(double dockRight, double hostWidth, double dockHeight) noexcept {
    constexpr double inset = 8;
    constexpr double preferredWidth = 224;
    constexpr double minimumWidth = 92;
    constexpr double minimumHeight = 28;
    constexpr double max = (std::numeric_limits<double>::max)();

    if (!(dockRight >= 0 && dockRight <= hostWidth && hostWidth <= max &&
          dockHeight >= minimumHeight && dockHeight <= max)) {
        return {};
    }

    const double x = dockRight + inset;
    const double available = (hostWidth - inset) - x;
    if (available < minimumWidth || x <= dockRight) {
        return {};
    }
    const double width = available < preferredWidth ? available : preferredWidth;
    // At extreme coordinates an inset can disappear when rounded to a double.
    if (x + width >= hostWidth) {
        return {};
    }
    return {x, width};
}

constexpr bool playback_sample_fresh(std::uint64_t now, std::uint64_t sampledAt) noexcept {
    return sampledAt != 0 && now - sampledAt <= 750;
}

constexpr bool keep_track_during_refresh(bool playing, std::uint64_t now, std::uint64_t sampledAt,
                                        std::uint64_t lastTrackAt) noexcept {
    // Metadata and artwork can require several requests while the same source
    // is still reporting playback. Keep the slot, but not stale controls or time.
    return playing && playback_sample_fresh(now, sampledAt) && lastTrackAt != 0 &&
           now - lastTrackAt < 3500;
}

struct VisibilityHold {
    static constexpr std::uint64_t ShowDelay = 1000;

    bool update(bool playing, std::uint64_t now) noexcept { return update(playing, now, now); }

    bool update(bool playing, std::uint64_t now, std::uint64_t sampledAt) noexcept {
        if (playing) {
            state_ = State::Playing;
        } else if (state_ == State::Playing) {
            holdStartedAt_ = now;
            state_ = State::Holding;
        } else if (state_ == State::Holding &&
                   static_cast<std::uint64_t>(now - holdStartedAt_) >= ShowDelay &&
                   static_cast<std::uint64_t>(now - sampledAt) <= now - holdStartedAt_ - ShowDelay) {
            state_ = State::Hidden;
        }
        return state_ != State::Hidden;
    }

private:
    enum class State { Hidden, Playing, Holding };
    State state_ = State::Hidden;
    std::uint64_t holdStartedAt_{};
};

}  // namespace dock_music
