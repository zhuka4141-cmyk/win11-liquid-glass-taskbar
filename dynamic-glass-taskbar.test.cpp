#include <cassert>
#include <cmath>
#include "dynamic-glass-animation.h"

int main() {
    GlassMotion motion;
    assert(motion.sample(0) == 0);
    motion.retarget(true, 10, true);
    assert(motion.sample(65) == .25);
    assert(motion.sample(120) == .5);
    assert(motion.sample(230) == 1);
    motion.retarget(false, 300, true);
    assert(motion.sample(355) == .75);
    motion.retarget(true, 355, true);
    assert(motion.sample(355) == .75);
    assert(motion.sample(410) == 1);
    motion.retarget(false, 420, false);
    assert(motion.sample(420) == 0);
    const auto middle = GlassBounds(452, 2, 1479, 46, 1920, 48, .5);
    assert(middle.x == 226 && middle.y == 1);
    assert(middle.width == 1473.5 && middle.height == 46);
    const auto full = GlassBounds(452, 2, 1479, 46, 1920, 48, 1);
    assert(full.x == 0 && full.y == 0 && full.width == 1920 && full.height == 48);
    assert(full.radius == 0);
    // The music segment extends the same plate, never adds a second rectangle.
    const auto playing = GlassBounds(452, 2, 1479, 46, 1920, 48, 0, 240);
    assert(playing.x == 452 && playing.width == 1267 && playing.height == 44);
    assert(playing.radius == 22);
    const auto playingFull = GlassBounds(452, 2, 1479, 46, 1920, 48, 1, 240);
    assert(playingFull.x == 0 && playingFull.width == 1920 && playingFull.height == 48);
    const auto limited = GlassBounds(452, 2, 1479, 46, 1920, 48, 0, 900);
    assert(limited.x + limited.width == 1920);
    const auto shrinking = GlassBounds(452, 2, 1479, 46, 1920, 48, .5, 120);
    assert(shrinking.x == 226 && shrinking.x + shrinking.width == 1759.5);
    // Native edges are slightly off-center when closed. They stay put until
    // reveal starts, then the entire expanded capsule ends exactly at screen center.
    const GlassRect nativeDock{452, 2, 1027, 44, 0};
    const auto hiddenDock = CenteredDockBounds(nativeDock, 1920, 48, 0, 0, 240);
    assert(hiddenDock.contentShift == 0 && hiddenDock.plate.x == 452 && hiddenDock.plate.width == 1027);
    const auto halfDock = CenteredDockBounds(nativeDock, 1920, 48, 0, .5, 240);
    assert(halfDock.contentShift == -62.75 && halfDock.plate.x == 389.25);
    assert(halfDock.plate.width == 1147 && halfDock.plate.radius == 22);
    const auto openDock = CenteredDockBounds(nativeDock, 1920, 48, 0, 1, 240);
    assert(openDock.contentShift == -125.5 && openDock.plate.x == 326.5);
    assert(openDock.plate.x + openDock.plate.width / 2 == 960);
    const auto maximizingDock = CenteredDockBounds(nativeDock, 1920, 48, .5, 1, 240);
    assert(maximizingDock.contentShift == -62.75);
    assert(maximizingDock.plate.x + maximizingDock.plate.width / 2 == 960);
    const auto fullDock = CenteredDockBounds(nativeDock, 1920, 48, 1, 1, 240);
    assert(fullDock.contentShift == 0 && fullDock.plate.x == 0 && fullDock.plate.width == 1920);
    assert(fullDock.plate.y == 0 && fullDock.plate.height == 48 && fullDock.plate.radius == 0);
    const auto noMusicSlot = CenteredDockBounds(nativeDock, 1920, 48, 0, 1, 0);
    assert(noMusicSlot.contentShift == 0 && noMusicSlot.plate.x == 452 && noMusicSlot.plate.width == 1027);
    const auto limitedDock = CenteredDockBounds(nativeDock, 1920, 48, 0, 1, 900);
    assert(limitedDock.plate.x == 226 && limitedDock.plate.x + limitedDock.plate.width / 2 == 960);
    DockResizeMotion resize;
    assert(!resize.retarget(400, 1480, 100, true)); // First layout is not animated.
    assert(resize.retarget(310, 1570, 120, true)); // A new app is added.
    assert(!resize.retarget(310, 1570, 130, true)); // Sampling the same layout does not restart it.
    const auto grow = resize.sample(190);
    assert(grow.left == 332.5 && grow.right == 1547.5);
    assert(resize.active(190));
    assert(resize.retarget(400, 1480, 190, true)); // The app closes mid-flight.
    const auto turn = resize.sample(190);
    assert(turn.left == grow.left && turn.right == grow.right);
    const auto done = resize.sample(330);
    assert(done.left == 400 && done.right == 1480 && !resize.active(330));
    assert(!resize.retarget(300, 1580, 340, false)); // Reduced motion applies immediately.
    const auto immediate = resize.sample(340);
    assert(immediate.left == 300 && immediate.right == 1580);
    assert(!resize.retarget(299.25, 1581, 345, true)); // Ignore XAML pixel snapping.
    ResponsiveGlassMotion responsive;
    responsive.retarget(true, 1000, true);
    assert(responsive.sample(1000) == 0);
    const double halfway = responsive.sample(1070);
    assert(halfway > .60 && halfway < .90);
    assert(responsive.sample(1139) < 1 && responsive.sample(1140) == 1);
    responsive.retarget(false, 1150, true);
    const auto reversing = responsive.sample(1185);
    assert(reversing > 0 && reversing < 1);
    responsive.retarget(true, 1185, true);
    assert(responsive.sample(1185) == reversing);
    assert(responsive.sample(1325) == 1);
    responsive.retarget(false, 1330, false);
    assert(responsive.sample(1330) == 0);
    assert(CountsForGlass(true, true, false, false, true, false));
    assert(!CountsForGlass(true, true, true, false, true, false));
    assert(!CountsForGlass(true, true, false, true, true, false));
    assert(!CountsForGlass(true, true, false, false, false, false));
    assert(!CountsForGlass(true, true, false, false, true, true));
    assert(!CountsForGlass(false, true, false, false, true, false));
    assert(!CountsForGlass(true, false, false, false, true, false));
    return 0;
}
