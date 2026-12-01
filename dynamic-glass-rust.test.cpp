#include "dynamic-glass-rust.h"

#include <cassert>
#include <cmath>
#include <limits>
#include <utility>

int main() {
    const GlassRect dock{452, 2, 1027, 44, 0};
    const auto open = CenteredDockBounds(dock, 1920, 48, 0, 1, 240);
    assert(open.contentShift == -125.5 && open.plate.x + open.plate.width / 2 == 960);
    const auto full = CenteredDockBounds(dock, 1920, 48, 1, 1, 240);
    assert(full.plate.x == 0 && full.plate.width == 1920 && full.plate.radius == 0);
    assert(CountsForGlass(true, true, false, false, true, false));
    assert(!CountsForGlass(true, true, false, true, true, false));
    assert(!CountsForGlass(true, true, true, false, true, false));

    DockResizeMotion resize;
    assert(!resize.retarget(400, 1480, 100, true));
    assert(resize.retarget(310, 1570, 120, true));
    assert(resize.sample(190).left == 332.5);
    assert(resize.retarget(400, 1480, 190, true));
    assert(resize.from().left == 332.5 && resize.active(190));
    assert(!resize.active(330) && resize.sample(330).right == 1480);
    assert(!resize.retarget(401, 1481, 331, true));
    ResponsiveGlassMotion motion;
    motion.retarget(true, 1000, true);
    assert(motion.sample(1070) == .75 && motion.target() == 1);
    motion.retarget(false, 1070, true);
    assert(motion.sample(1070) == .75 && motion.target() == 0);
    motion.retarget(true, 1080, false);
    assert(motion.sample(1080) == 1);

    const auto music = dock_music::fit_slot(1479, 1920, 48);
    assert(music.valid() && music.x == 1487 && music.width == 224);
    assert(dock_music::music_extension(1479, music) == 240);
    const auto place = dock_music::music_placement(open.plate, 1479, 1479, music, 1, 0,
                                                  open.contentShift, open.contentShift);
    assert(place.x == 1361.5 && place.revealed == 224 && place.occluded == 0);
    const auto view = glass_core::make_slot(48, music.width, music.width, true);
    assert(view.expanded && view.visible && view.secondary && view.progress && view.coverSize == 32);
    const auto clipped = glass_core::make_slot(48, music.width, 100, true);
    assert(clipped.visible && !clipped.expanded && clipped.reveal == 100);

    dock_music::VisibilityHold hold;
    assert(hold.update(true, 1000, 990));
    assert(hold.update(false, 1016, 1015));
    assert(hold.update(false, 2016, 1950));
    assert(hold.update(true, 2040, 2030));
    assert(hold.update(false, 3000, 2995));
    assert(!hold.update(false, 4028, 4020));
    assert(dock_music::keep_track_during_refresh(true, 2000, 1980, 500));
    assert(!dock_music::playback_sample_fresh(2000, 1200));

    const auto invalid = glass_core::sample_timeline(0, 50000000, 10000000, 0, 0, 10000000, true, {});
    assert(!invalid);
    const auto timeline = glass_core::sample_timeline(0, 50000000, 10000000, 10000000, 0, 20000000, true, 2.0);
    assert(timeline && timeline->duration == 5 && timeline->position == 3 && timeline->rate == 2);
    assert(glass_core::position_at(5, 3, 2, true, 2000, 1000) == 5);
    assert(!glass_core::position_at(0, 3, 2, true, 2000, 1000));

    auto lyrics = glass_core::LyricsHandle::parse("\xEF\xBB\xBF[offset:+500]\n[00:00]first\n"
        "[00:01][00:02]\xE6\xAD\x8C\xE8\xAF\x8D\n[00:03]\n");
    assert(lyrics.current(.499).empty() && lyrics.current(.5) == "first");
    assert(lyrics.current(1.5) == "\xE6\xAD\x8C\xE8\xAF\x8D");
    auto moved = std::move(lyrics);
    assert(lyrics.current(.5).empty() && moved.current(3).size() == 6 && moved.current(3.5).empty());
    assert(moved.current(std::numeric_limits<double>::quiet_NaN()).empty());
    moved = glass_core::LyricsHandle::parse("\xFF");
    assert(moved.current(0).empty());
}
