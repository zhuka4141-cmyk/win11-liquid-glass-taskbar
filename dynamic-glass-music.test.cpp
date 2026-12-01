#include "dynamic-glass-music-layout.h"

#include <cstdio>
#include <limits>

namespace {

int failures = 0;

void check(bool condition, const char* expectation) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", expectation);
        ++failures;
    }
}

void check_slot(dock_music::Slot slot, double x, double width,
                const char* expectation) {
    check(slot.valid() && slot.x == x && slot.width == width, expectation);
}

void test_layout() {
    using dock_music::fit_slot;
    using dock_music::Slot;

    static_assert(!Slot{}.valid());
    constexpr auto preferred = fit_slot(410.5, 900, 48);
    check_slot(preferred, 418.5, 224, "slot starts 8 DIP after the dock and caps at 224 DIP");
    check_slot(fit_slot(400, 640, 48), 408, 224, "224 DIP fits with exactly 8 DIP at the edge");
    check_slot(fit_slot(100.5, 300, 28), 108.5, 183.5, "slot shrinks and keeps the edge inset");
    check_slot(fit_slot(0, 108, 28), 8, 92, "exact minimum width and height remain visible");
    check(!fit_slot(100, 207.75, 48).valid(), "usable width below 92 DIP hides the slot");
    check(!fit_slot(100, 900, 27.75).valid(), "height below 28 DIP hides the slot");
    check(!fit_slot(900, 900, 48).valid(), "there is no room after a dock at the host edge");
    check(!fit_slot(901, 900, 48).valid(), "a dock beyond the host edge is invalid");
    check(!fit_slot(-1, 900, 48).valid(), "negative dock right is invalid");
    check(!fit_slot(0, -1, 48).valid(), "negative host width is invalid");

    constexpr double nan = std::numeric_limits<double>::quiet_NaN();
    constexpr double inf = std::numeric_limits<double>::infinity();
    check(!fit_slot(nan, 900, 48).valid(), "NaN dock right is invalid");
    check(!fit_slot(100, nan, 48).valid(), "NaN host width is invalid");
    check(!fit_slot(100, 900, nan).valid(), "NaN dock height is invalid");
    check(!fit_slot(inf, 900, 48).valid(), "infinite dock right is invalid");
    check(!fit_slot(100, inf, 48).valid(), "infinite host width is invalid");
    check(!fit_slot(100, 900, inf).valid(), "infinite dock height is invalid");
    check(!Slot{-1, 92}.valid(), "a slot with a negative origin is invalid");
    check(!Slot{8, -1}.valid(), "a slot with negative width is invalid");
    check(!Slot{inf, 92}.valid(), "a slot with an infinite origin is invalid");
    check(!Slot{8, inf}.valid(), "a slot with infinite width is invalid");
}

void test_visibility_hold() {
    dock_music::VisibilityHold hold;
    check(!hold.update(false, 0), "initial non-playing is hidden");
    check(!hold.update(false, 8'000), "non-playing without past playback stays hidden");
    check(hold.update(true, 8'001), "playing shows immediately");
    check(hold.update(true, 10'000), "continued playback remains visible");
    check(hold.update(false, 20'000), "first non-playing notification begins the hold");
    check(hold.update(false, 20'000), "a repeated notification at the same time remains visible");
    check(hold.update(false, 20'300), "repeated non-playing stays visible during the hold");
    check(hold.update(false, 20'999), "still visible at 999 ms");
    check(!hold.update(false, 21'000), "repeated non-playing does not extend the 1,000 ms hold");
    check(!hold.update(false, 22'002), "non-playing after expiry stays hidden");
    check(hold.update(true, 22'003), "playing after expiry shows immediately");
}

void test_rapid_reversals() {
    dock_music::VisibilityHold hold;
    check(hold.update(true, 100), "first play shows");
    check(hold.update(false, 101), "first interruption holds");
    check(hold.update(true, 102), "play cancels the first hold");
    check(hold.update(false, 103), "next interruption starts a new hold");
    check(hold.update(true, 104), "play cancels the second hold");
    check(hold.update(false, 105), "third interruption starts a new hold");
    check(hold.update(false, 1'101), "first cancelled deadline cannot hide the slot");
    check(hold.update(false, 1'103), "second cancelled deadline cannot hide the slot");
    check(hold.update(false, 1'104), "new hold remains visible until its own deadline");
    check(!hold.update(false, 1'105), "new hold expires at its own deadline");
}

void test_tick_wrap() {
    constexpr auto start = std::numeric_limits<std::uint64_t>::max() - 499;
    dock_music::VisibilityHold hold;
    check(hold.update(true, start - 1), "playing before tick wrap shows");
    check(hold.update(false, start), "hold starts even when its deadline crosses tick wrap");
    check(hold.update(false, 0), "hold remains visible across tick wrap");
    check(hold.update(false, 499), "wrapped elapsed time of 999 ms remains visible");
    check(!hold.update(false, 500), "wrapped elapsed time of 1,000 ms expires the hold");
}

void test_switching_track_keeps_the_dock_open() {
    using dock_music::keep_track_during_refresh;
    check(keep_track_during_refresh(true, 2000, 1980, 500),
          "a recent playing heartbeat survives a 1.5 second track swap");
    check(!keep_track_during_refresh(true, 2000, 1200, 500),
          "a stalled playback worker does not keep the dock open");
    check(!keep_track_during_refresh(true, 4500, 4490, 500),
          "a permanently missing track does not keep showing the old title");
    check(!keep_track_during_refresh(false, 2000, 1980, 500),
          "the refresh grace cannot extend an actual pause");
}

void test_stale_playback_snapshot() {
    dock_music::VisibilityHold hold;
    check(hold.update(true, 1'000, 990), "a playing sample opens the slot");
    check(hold.update(false, 1'016, 1'015), "pause begins the hold");
    check(hold.update(false, 2'016, 1'950), "a stale sample cannot collapse on the deadline");
    check(hold.update(true, 2'040, 2'030), "a near-deadline resume cancels the pending fold");
    check(hold.update(false, 3'000, 2'995), "another pause starts a separate hold");
    check(hold.update(false, 4'000, 3'999), "previously observed pause still waits for a fresh sample");
    check(!hold.update(false, 4'028, 4'020), "fresh non-playback sample allows the fold");
}

}  // namespace

int main() {
    test_layout();
    test_visibility_hold();
    test_rapid_reversals();
    test_tick_wrap();
    test_stale_playback_snapshot();
    test_switching_track_keeps_the_dock_open();
    return failures == 0 ? 0 : 1;
}
