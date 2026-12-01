#pragma once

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

#include "music-card/lrc.h"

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
