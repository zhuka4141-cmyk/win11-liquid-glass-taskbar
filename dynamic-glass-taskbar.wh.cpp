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


#include <windows.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>


#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lyrics {

struct Line {
    double seconds;
    std::wstring text;
};

namespace detail {

inline constexpr auto maxMillis = (std::numeric_limits<std::int64_t>::max)();

inline std::wstring_view trim(std::wstring_view value) {
    const auto first = value.find_first_not_of(L" \t");
    if (first == value.npos) {
        return {};
    }
    return value.substr(first, value.find_last_not_of(L" \t") - first + 1);
}

inline std::optional<std::int64_t> unsignedDecimal(std::wstring_view value) {
    if (value.empty()) {
        return std::nullopt;
    }
    std::int64_t number = 0;
    for (const auto ch : value) {
        if (ch < L'0' || ch > L'9' || number > (maxMillis - (ch - L'0')) / 10) {
            return std::nullopt;
        }
        number = number * 10 + (ch - L'0');
    }
    return number;
}

inline std::optional<std::int64_t> timestampMillis(std::wstring_view tag) {
    const auto colon = tag.find(L':');
    if (colon == tag.npos) {
        return std::nullopt;
    }
    const auto minutes = unsignedDecimal(tag.substr(0, colon));
    tag.remove_prefix(colon + 1);
    const auto separator = tag.find_first_of(L".:");
    const auto whole = tag.substr(0, separator);
    const auto seconds = unsignedDecimal(whole);
    if (!minutes || !seconds || whole.size() > 2 || *seconds >= 60) {
        return std::nullopt;
    }
    auto millis = *seconds * 1000;
    if (separator != tag.npos) {
        const auto fraction = tag.substr(separator + 1);
        const auto digits = unsignedDecimal(fraction);
        if (!digits || fraction.size() > 3) {
            return std::nullopt;
        }
        millis += *digits * (fraction.size() == 1 ? 100 : fraction.size() == 2 ? 10 : 1);
    }
    if (*minutes > (maxMillis - millis) / 60000) {
        return std::nullopt;
    }
    return *minutes * 60000 + millis;
}

inline std::optional<std::int64_t> offsetMillis(std::wstring_view row) {
    constexpr std::wstring_view prefix = L"[offset:";
    row = trim(row);
    if (row.size() <= prefix.size() || row.back() != L']') {
        return std::nullopt;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        const auto ch = row[i];
        if ((ch >= L'A' && ch <= L'Z' ? ch + (L'a' - L'A') : ch) != prefix[i]) {
            return std::nullopt;
        }
    }
    auto value = trim(row.substr(prefix.size(), row.size() - prefix.size() - 1));
    const bool negative = value.starts_with(L'-');
    if (negative || value.starts_with(L'+')) {
        value.remove_prefix(1);
    }
    const auto number = unsignedDecimal(value);
    if (!number) {
        return std::nullopt;
    }
    return negative ? -*number : *number;
}

}  // namespace detail

// Parse already-decoded LRC text. The last valid offset shifts all timestamps
// by its signed millisecond value. Equal timestamps stay in source order.
inline std::vector<Line> parse(std::wstring_view input) {
    if (input.starts_with(L'\uFEFF')) {
        input.remove_prefix(1);
    }
    std::vector<Line> lines;
    std::vector<std::int64_t> times;
    std::int64_t offset = 0;
    while (!input.empty()) {
        const auto end = input.find_first_of(L"\r\n");
        auto row = input.substr(0, end);
        if (end == input.npos) {
            input = {};
        } else {
            const bool crlf = input[end] == L'\r' && input.substr(end + 1).starts_with(L'\n');
            input.remove_prefix(end + (crlf ? 2 : 1));
        }
        if (const auto value = detail::offsetMillis(row)) {
            offset = *value;
            continue;
        }
        const auto start = row.find_first_not_of(L" \t");
        if (start == row.npos) {
            continue;
        }
        row.remove_prefix(start);
        const auto firstTime = times.size();
        while (row.starts_with(L'[')) {
            const auto close = row.find(L']', 1);
            if (close == row.npos) {
                break;
            }
            const auto time = detail::timestampMillis(row.substr(1, close - 1));
            if (!time) {
                break;
            }
            times.push_back(*time);
            row.remove_prefix(close + 1);
        }
        if (detail::trim(row).empty()) {
            row = {};
        }
        for (auto i = firstTime; i < times.size(); ++i) {
            lines.push_back({0, std::wstring(row)});
        }
    }
    for (std::size_t i = 0; i < lines.size(); ++i) {
        // Add as milliseconds before conversion to avoid common boundary
        // rounding errors and handle extreme offsets without signed overflow.
        const auto shifted = static_cast<long double>(times[i]) + offset;
        lines[i].seconds = static_cast<double>(shifted / 1000.0L);
    }
    std::stable_sort(lines.begin(), lines.end(), [](const Line& left, const Line& right) {
        return left.seconds < right.seconds;
    });
    return lines;
}

// Takes the sorted timeline returned by parse. An empty timed row clears it.
inline std::wstring current(const std::vector<Line>& lines, double seconds) {
    if (!std::isfinite(seconds)) {
        return {};
    }
    const auto next = std::upper_bound(lines.begin(), lines.end(), seconds,
                                       [](double time, const Line& line) { return time < line.seconds; });
    return next == lines.begin() ? std::wstring{} : (next - 1)->text;
}

}  // namespace lyrics


namespace dock_music {

struct Track {
    std::wstring title, artist;
    std::vector<std::uint8_t> cover;
    std::vector<lyrics::Line> lines;
};

struct State {
    std::shared_ptr<const Track> track;
    bool playing{}, next{};
    double duration{}, position{}, rate{1.};
    std::uint64_t sampled_at_ms{};
};

class Source {
public:
    ~Source() { stop(); }

    void start() noexcept {
        std::lock_guard guard(mutex_);
        if (worker_.joinable() || joining_) return;
        quit_ = false;
        try {
            worker_ = std::thread([this] { run(); });
        } catch (...) {
            quit_ = true;
            state_.sampled_at_ms = nowMs();
        }
    }

    void stop() noexcept {
        std::thread worker;
        State previous;
        std::shared_ptr<const Track> pending;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] { return !joining_; });
            if (!worker_.joinable()) return;
            joining_ = true;
            quit_ = true;
            worker = std::move(worker_);
            std::swap(previous, state_);
            state_.sampled_at_ms = nowMs();
            pending.swap(pending_);
        }
        wake_.notify_all();
        worker.join();
        {
            std::lock_guard guard(mutex_);
            joining_ = false;
        }
        wake_.notify_all();
    }

    [[nodiscard]] State snapshot() const {
        std::lock_guard guard(mutex_);
        return state_;
    }

    void next(std::shared_ptr<const Track> const& target) noexcept {
        {
            std::lock_guard guard(mutex_);
            if (quit_ || !target || target != state_.track || !state_.playing || !state_.next) return;
            pending_ = target;
        }
        wake_.notify_all();
    }

private:
    using Clock = std::chrono::steady_clock;
    using Millis = std::chrono::milliseconds;
    using Seconds = std::chrono::duration<double>;
    using AsyncStatus = winrt::Windows::Foundation::AsyncStatus;
    using Session = winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSession;
    using Manager = winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionManager;
    using PlaybackInfo = winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionPlaybackInfo;
    using PlaybackStatus = winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionPlaybackStatus;
    using Properties = winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionMediaProperties;
    using DataReader = winrt::Windows::Storage::Streams::DataReader;

    static constexpr std::uint32_t MaxAssetBytes = 1024 * 1024;
    static constexpr Millis PlaybackPulse{80};
    static constexpr Millis SkipGuardDuration{1250};

    struct Selection {
        Session session{nullptr};
        PlaybackInfo info{nullptr};
    };

    struct MediaKey {
        std::wstring title, artist, album;
        std::int32_t number;
        bool operator==(MediaKey const&) const = default;
    };

    struct SkipGuard {
        Session session;
        MediaKey key;
        Clock::time_point until;
    };

    struct TimelineAnchor {
        winrt::Windows::Foundation::DateTime used{}, rejected{};

        void retire() noexcept {
            if (used.time_since_epoch().count() > 0) rejected = std::exchange(used, {});
        }
    };

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::thread worker_;
    std::atomic_bool quit_{true};
    bool joining_{};
    State state_;
    std::shared_ptr<const Track> pending_;

    void publish(State value) noexcept {
        if (!value.sampled_at_ms) value.sampled_at_ms = nowMs();
        std::shared_ptr<const Track> discarded;
        {
            std::lock_guard guard(mutex_);
            if (quit_) return;
            std::swap(state_, value);
            if (!state_.playing || !state_.next || pending_ != state_.track) discarded.swap(pending_);
        }
    }

    std::shared_ptr<const Track> takeNext() {
        std::lock_guard guard(mutex_);
        return std::exchange(pending_, {});
    }

    void idle(Millis delay) {
        std::unique_lock lock(mutex_);
        wake_.wait_for(lock, delay, [this] { return quit_ || pending_; });
    }

    template <typename Operation, typename Pulse>
    bool await(Operation const& op, Millis timeout, Pulse& pulse) {
        if (!op) return false;
        // C++/WinRT's async wait_for installs a completion delegate. Poll instead:
        // a timed-out operation must not retain any callback into the unloadable mod.
        const auto deadline = Clock::now() + timeout;
        while (!quit_) {
            const auto status = op.Status();
            if (status != AsyncStatus::Started) return !quit_ && status == AsyncStatus::Completed;
            if (Clock::now() >= deadline) break;
            const auto nextPulse = pulse();
            if (!nextPulse) break;
            const auto remaining = (std::min)(deadline, *nextPulse) - Clock::now();
            if (remaining <= Clock::duration::zero()) continue;
            constexpr auto step = std::chrono::duration_cast<Clock::duration>(Millis{20});
            std::unique_lock lock(mutex_);
            wake_.wait_for(lock, (std::min)(remaining, step), [this] { return quit_.load(); });
        }
        try { op.Cancel(); } catch (...) {}
        return false;
    }

    static bool isNetease(winrt::hstring const& id) {
        std::wstring folded(id);
        for (auto& c : folded) {
            if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
        }
        std::wstring_view name(folded);
        if (const auto slash = name.find_last_of(L"/\\"); slash != name.npos) {
            // Unpackaged sessions can expose an executable path rather than an app ID.
            return name.substr(slash + 1) == L"cloudmusic.exe";
        }
        return name == L"cloudmusic.exe" || name == L"cloudmusic" ||
               name == L"netease.music" || name == L"netease.cloudmusic" ||
               ((name.starts_with(L"netease.music_") || name.starts_with(L"netease.cloudmusic_")) &&
                name.find(L'!') != name.npos);
    }

    static Selection select(Manager const& manager, Session const& previous) {
        Selection parked;
        const auto sessions = manager.GetSessions();
        if (!sessions) return parked;
        for (auto const& item : sessions) {
            try {
                if (!item || !isNetease(item.SourceAppUserModelId())) continue;
                const auto info = item.GetPlaybackInfo();
                if (!info) continue;
                if (info.PlaybackStatus() == PlaybackStatus::Playing) return {item, info};
                if (!parked.session || item == previous) parked = {item, info};
            } catch (...) {
                // A session can disappear while the snapshot is being walked.
            }
        }
        return parked;
    }

    static bool canSkip(PlaybackInfo const& info) noexcept {
        try {
            if (info && info.PlaybackStatus() == PlaybackStatus::Playing) {
                const auto controls = info.Controls();
                return controls && controls.IsNextEnabled();
            }
        } catch (...) {}
        return false;
    }

    static std::uint64_t nowMs() noexcept {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<Millis>(Clock::now().time_since_epoch()).count());
    }

    static State sample(Selection const& selected, std::shared_ptr<const Track> const& track,
                        TimelineAnchor& anchor) {
        State value;
        if (!selected.session || !selected.info) return value;
        value.track = track;
        value.playing = selected.info.PlaybackStatus() == PlaybackStatus::Playing;
        value.next = value.playing && track && canSkip(selected.info);
        value.sampled_at_ms = nowMs();
        if (!track) return value;
        try {
            const auto timeline = selected.session.GetTimelineProperties();
            if (!timeline) return value;
            const auto start = timeline.StartTime();
            const auto end = timeline.EndTime();
            const auto position = timeline.Position();
            const auto updated = timeline.LastUpdatedTime();
            const auto rate = selected.info.PlaybackRate();
            const auto wallNow = winrt::clock::now();
            value.sampled_at_ms = nowMs();
            // WinRT DateTime tick zero is 1601-01-01 UTC, not a playback anchor.
            if (updated.time_since_epoch().count() <= 0 || updated == anchor.rejected || updated > wallNow ||
                start.count() < 0 || end <= start || position < start || position > end) return value;
            const auto age = wallNow - updated;
            if (age > std::chrono::hours{24}) return value;
            if (rate) {
                const double reported = rate.Value();
                if (std::isfinite(reported) && reported > 0) value.rate = reported;
                else if (value.playing) return value;
            }
            const double duration = Seconds(end - start).count();
            const double elapsed = value.playing ? Seconds(age).count() * value.rate : 0.0;
            const double atSample = Seconds(position - start).count() + elapsed;
            if (!std::isfinite(atSample)) return value;
            value.duration = duration;
            value.position = (std::min)(atSample, duration);
            anchor.used = updated;
        } catch (...) {
            // Playback controls still work on sessions without a readable clock.
        }
        return value;
    }

    static std::vector<lyrics::Line> loadLyrics(std::wstring title, std::wstring artist) {
        auto clean = [](std::wstring& value) {
            for (auto& c : value) {
                if (c < L' ' || std::wstring_view(L"<>:\"/\\|?*").find(c) != std::wstring_view::npos) c = L'_';
            }
        };
        clean(title);
        clean(artist);

        const DWORD capacity = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
        if (capacity <= 1 || capacity > 32768) return {};
        std::wstring root(capacity, L'\0');
        const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", root.data(), capacity);
        if (!length || length >= capacity) return {};
        root.resize(length);
        const auto folder = (std::filesystem::path(root) / L"NeteaseMusicGlassCard" / L"lyrics").lexically_normal();
        const auto drive = folder.root_name().native();
        if (!folder.is_absolute() || drive.size() != 2 || drive[1] != L':' ||
            GetDriveTypeW(folder.root_path().c_str()) != DRIVE_FIXED) return {};
        // Do not follow redirected directories (including junctions to shares).
        auto path = folder.root_path();
        for (auto const& part : folder.relative_path()) {
            path /= part;
            const DWORD attrs = GetFileAttributesW(path.c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT) ||
                !(attrs & FILE_ATTRIBUTE_DIRECTORY)) return {};
        }
        path /= artist + L" - " + title + L".lrc";
        const DWORD skip = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE;
        const DWORD attrs = GetFileAttributesW(path.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & skip)) return {};
        const HANDLE opened = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                          FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL, nullptr);
        if (opened == INVALID_HANDLE_VALUE) return {};
        const winrt::handle file{opened};
        BY_HANDLE_FILE_INFORMATION info{};
        if (GetFileType(file.get()) != FILE_TYPE_DISK || !GetFileInformationByHandle(file.get(), &info) ||
            (info.dwFileAttributes & skip) || info.nFileSizeHigh ||
            !info.nFileSizeLow || info.nFileSizeLow > MaxAssetBytes) return {};
        std::string text(info.nFileSizeLow, '\0');
        DWORD read{};
        if (!ReadFile(file.get(), text.data(), info.nFileSizeLow, &read, nullptr) || read != info.nFileSizeLow) return {};
        return lyrics::parse(winrt::to_hstring(text));
    }

    template <typename Pulse>
    std::vector<std::uint8_t> loadCover(Properties const& properties, Pulse& pulse) {
        const auto thumbnail = properties.Thumbnail();
        if (!thumbnail || quit_) return {};
        const auto open = thumbnail.OpenReadAsync();
        if (!await(open, Millis{450}, pulse)) return {};
        const auto stream = open.GetResults();
        if (!stream) return {};
        const auto size = stream.Size();
        if (!size || size > MaxAssetBytes || quit_) return {};
        const DataReader reader(stream.GetInputStreamAt(0));
        const auto load = reader.LoadAsync(static_cast<std::uint32_t>(size));
        if (!await(load, Millis{450}, pulse) || load.GetResults() != size) return {};
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
        reader.ReadBytes(bytes);
        return bytes;
    }

    template <typename Pulse>
    Properties readProperties(Session const& session, Pulse& pulse) {
        if (quit_) return nullptr;
        const auto op = session.TryGetMediaPropertiesAsync();
        return await(op, Millis{500}, pulse) ? op.GetResults() : Properties{nullptr};
    }

    static MediaKey mediaKey(Properties const& properties) {
        return {std::wstring(properties.Title()), std::wstring(properties.Artist()),
                std::wstring(properties.AlbumTitle()), properties.TrackNumber()};
    }

    void watch(Manager const& manager, std::vector<SkipGuard>& recentSkips, TimelineAnchor& anchor) {
        Session session{nullptr};
        Selection selected;
        std::shared_ptr<const Track> track;
        std::optional<MediaKey> key;
        Clock::time_point refreshAt{}, pulseAt{};
        auto clearTrack = [&] {
            track.reset();
            key.reset();
            anchor.retire();
        };
        auto skipGuarded = [&] {
            const auto now = Clock::now();
            std::erase_if(recentSkips, [&](const SkipGuard& guard) { return now >= guard.until; });
            return key && std::any_of(recentSkips.begin(), recentSkips.end(), [&](const SkipGuard& guard) {
                return guard.session == session && guard.key == *key;
            });
        };
        auto observe = [&] {
            selected = select(manager, session);
            if (selected.session != session) {
                session = selected.session;
                clearTrack();
                refreshAt = {};
            }
            auto value = sample(selected, track, anchor);
            if (skipGuarded()) value.next = false;
            publish(std::move(value));
            pulseAt = Clock::now() + PlaybackPulse;
        };
        while (!quit_) {
            observe();
            const auto active = session;
            // The same lightweight pulse services long waits without re-entering
            // metadata/cover retrieval. A switch invalidates the in-flight work.
            auto pulse = [&]() -> std::optional<Clock::time_point> {
                if (quit_) return std::nullopt;
                if (Clock::now() >= pulseAt) observe();
                if (active != session) return std::nullopt;
                return pulseAt;
            };
            const auto requested = takeNext();
            const bool checkCommand = requested && requested == track && !skipGuarded() && canSkip(selected.info);
            if (active && (checkCommand || Clock::now() >= refreshAt)) {
                const auto properties = readProperties(active, pulse);
                if (quit_) return;
                if (active != session) continue;
                refreshAt = Clock::now() + Millis{650};
                if (!properties) {
                    clearTrack();
                } else if (auto observed = mediaKey(properties); observed.title.empty()) {
                    clearTrack();
                } else if (!key || *key != observed) {
                    clearTrack();
                    observe();
                    if (active != session) continue;
                    auto candidate = std::make_shared<Track>();
                    candidate->title = observed.title;
                    candidate->artist = observed.artist;
                    try { candidate->cover = loadCover(properties, pulse); } catch (...) {}
                    if (quit_) return;
                    if (active != session) continue;
                    try { candidate->lines = loadLyrics(candidate->title, candidate->artist); } catch (...) {}
                    if (!pulse()) continue;
                    // Discard assets if the item changed during either I/O operation.
                    const auto confirmation = readProperties(active, pulse);
                    if (quit_) return;
                    if (active != session) continue;
                    if (confirmation && mediaKey(confirmation) == observed) {
                        key.emplace(std::move(observed));
                        track = std::move(candidate);
                    } else {
                        refreshAt = {};
                    }
                } else if (checkCommand) {
                    // Recheck the same COM session as well as its current playback and
                    // controls after the fresh metadata query, just before submitting.
                    observe();
                    if (!quit_ && active == session && requested == track && !skipGuarded() && canSkip(selected.info)) {
                        constexpr Millis skipTimeout{500};
                        // Start the guard before dispatch: even a timeout or an
                        // indeterminate result may already have advanced this item.
                        recentSkips.push_back({active, *key, Clock::time_point::max()});
                        clearTrack();
                        publish(sample(selected, {}, anchor));
                        if (quit_) return;
                        try {
                            const auto skip = active.TrySkipNextAsync();
                            if (await(skip, skipTimeout, pulse)) (void)skip.GetResults();
                        } catch (...) {}
                        recentSkips.back().until = Clock::now() + SkipGuardDuration;
                        refreshAt = {};
                    }
                }
                if (quit_) return;
                observe();
            }
            idle(PlaybackPulse);
        }
    }

    void run() noexcept {
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            struct ApartmentEnd {
                ~ApartmentEnd() { winrt::uninit_apartment(); }
            } apartment;
            TimelineAnchor anchor;
            std::vector<SkipGuard> recentSkips;
            auto waitingForManager = [] { return std::optional{Clock::time_point::max()}; };
            while (!quit_) {
                try {
                    const auto op = Manager::RequestAsync();
                    if (await(op, Millis{950}, waitingForManager)) {
                        if (const auto manager = op.GetResults()) watch(manager, recentSkips, anchor);
                    }
                } catch (...) {
                    // The broker or the app may vanish; fail closed and reacquire.
                }
                anchor.retire();
                publish({});
                if (!quit_) idle(Millis{750});
            }
        } catch (...) {
            publish({});
        }
    }
};

}  // namespace dock_music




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
