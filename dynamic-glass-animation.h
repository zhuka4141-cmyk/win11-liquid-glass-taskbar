#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

struct GlassRect { double x, y, width, height, radius; };

inline GlassRect GlassBounds(double left, double top, double right, double bottom,
                             double width, double height, double fraction, double rightExtension = 0.) {
    const auto x = std::lerp(left, 0., fraction);
    const auto y = std::lerp(top, 0., fraction);
    const auto extendedRight = std::min(width, right + std::max(0., rightExtension));
    return {x, y, std::lerp(extendedRight, width, fraction) - x,
            std::lerp(bottom, height, fraction) - y,
            std::lerp(std::min(25., (bottom - top) / 2), 0., fraction)};
}

struct CenteredDock { GlassRect plate; double contentShift; };

inline CenteredDock CenteredDockBounds(GlassRect const& dock, double width, double height,
                                       double maximize, double reveal, double musicExtension) {
    const double right = dock.x + dock.width;
    const double extension = std::clamp(musicExtension, 0., std::max(0., width - right));
    const double openShift = extension > 0. ? (width - dock.width - extension) / 2 - dock.x : 0.;
    auto plate = GlassBounds(dock.x, dock.y, right, dock.y + dock.height,
                             width, height, maximize, extension * reveal);
    // Keep the native closed positions (including any slight theme asymmetry).
    // In full-width mode there is no capsule to center, so return to native
    // alignment using the same maximize fraction as the glass edges.
    const double shift = openShift * reveal * (1 - maximize);
    plate.x += shift;
    return {plate, shift};
}

inline bool CountsForGlass(bool visible, bool maximized, bool minimized,
                           bool cloaked, bool onMonitor, bool toolWindow) {
    return visible && maximized && !minimized && !cloaked && onMonitor && !toolWindow;
}

// Follow native layout changes independently of maximize and music reveal.
struct DockResizeMotion {
    struct Edges { double left{}, right{}; };
    Edges from{}, to{};
    std::uint64_t startedAt{};
    bool initialized{};
    bool running{};
    static constexpr std::uint64_t duration = 140;

    Edges sample(std::uint64_t now) const {
        if (!active(now)) return to;
        const double u = static_cast<double>(now - startedAt) / duration;
        const double eased = u * (2 - u);
        return {std::lerp(from.left, to.left, eased), std::lerp(from.right, to.right, eased)};
    }

    bool active(std::uint64_t now) const { return running && now - startedAt < duration; }

    bool retarget(double left, double right, std::uint64_t now, bool animate) {
        if (!initialized || !animate) {
            initialized = true;
            running = false;
            from = to = {left, right};
            return false;
        }
        // XAML snaps transformed coordinates to physical pixels. Ignore up to
        // two DIPs of rounding noise so the same native layout cannot retrigger.
        if (std::abs(to.left - left) <= 2. && std::abs(to.right - right) <= 2.) return false;
        from = sample(now);
        to = {left, right};
        startedAt = now;
        running = true;
        return true;
    }
};

struct ResponsiveGlassMotion {
    double start = 0, target = 0;
    std::uint64_t startedAt = 0;

    double sample(std::uint64_t now) const {
        const double duration = std::max(55., 140. * std::abs(target - start));
        const double u = std::min(1., static_cast<double>(now - startedAt) / duration);
        return std::lerp(start, target, u * (2 - u));
    }

    void retarget(bool expanded, std::uint64_t now, bool animate) {
        const double next = expanded ? 1. : 0.;
        if (!animate) {
            start = target = next;
        } else if (next != target) {
            start = sample(now);
            target = next;
        } else {
            return;
        }
        startedAt = now;
    }
};

struct GlassMotion {
    static constexpr double durationMs = 220;
    double start = 0;
    double target = 0;
    std::uint64_t startedAt = 0;

    double sample(std::uint64_t now) const {
        const double traveled = static_cast<double>(now - startedAt) / durationMs;
        return start + std::copysign(std::min(std::abs(target - start), traveled), target - start);
    }

    void retarget(bool expanded, std::uint64_t now, bool animate) {
        const double next = expanded ? 1 : 0;
        if (!animate) {
            start = target = next;
            startedAt = now;
        } else if (next != target) {
            start = sample(now);
            target = next;
            startedAt = now;
        }
    }
};
