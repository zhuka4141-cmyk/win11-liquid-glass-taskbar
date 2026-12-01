//! Geometry and animation policies for the taskbar's single glass plate.

const MUSIC_TRAILING: f64 = 8.0;
const DOCK_RESIZE_DURATION_MS: u64 = 140;

fn lerp(a: f64, b: f64, t: f64) -> f64 {
    // Match std::lerp: avoid overflow across zero and keep exact endpoints.
    if (a <= 0.0 && b >= 0.0) || (a >= 0.0 && b <= 0.0) {
        return t * b + (1.0 - t) * a;
    }
    if t == 1.0 {
        return b;
    }
    let x = a + t * (b - a);
    if (t > 1.0) == (b > a) {
        b.max(x)
    } else {
        b.min(x)
    }
}

fn ease_out(u: f64) -> f64 {
    u * (2.0 - u)
}

#[repr(C)]
#[derive(Copy, Clone, Debug, Default)]
pub struct GlassRect {
    pub x: f64,
    pub y: f64,
    pub width: f64,
    pub height: f64,
    pub radius: f64,
}

#[allow(clippy::too_many_arguments)] // Scalar geometry mirrors the C ABI.
pub fn glass_bounds(
    left: f64,
    top: f64,
    right: f64,
    bottom: f64,
    width: f64,
    height: f64,
    fraction: f64,
    right_extension: f64,
) -> GlassRect {
    let x = lerp(left, 0.0, fraction);
    let y = lerp(top, 0.0, fraction);
    let extended_right = width.min(right + 0.0_f64.max(right_extension));
    GlassRect {
        x,
        y,
        width: lerp(extended_right, width, fraction) - x,
        height: lerp(bottom, height, fraction) - y,
        radius: lerp(25.0_f64.min((bottom - top) / 2.0), 0.0, fraction),
    }
}

#[repr(C)]
#[derive(Copy, Clone, Debug, Default)]
pub struct CenteredDock {
    pub plate: GlassRect,
    pub content_shift: f64,
}

pub fn centered_dock_bounds(
    dock: GlassRect,
    width: f64,
    height: f64,
    maximize: f64,
    reveal: f64,
    music_extension: f64,
) -> CenteredDock {
    let right = dock.x + dock.width;
    let extension = music_extension.clamp(0.0, 0.0_f64.max(width - right));
    let open_shift = if extension > 0.0 {
        (width - dock.width - extension) / 2.0 - dock.x
    } else {
        0.0
    };
    let mut plate = glass_bounds(
        dock.x,
        dock.y,
        right,
        dock.y + dock.height,
        width,
        height,
        maximize,
        extension * reveal,
    );
    // Keep native asymmetry when closed and return to native alignment at full width.
    let content_shift = open_shift * reveal * (1.0 - maximize);
    plate.x += content_shift;
    CenteredDock {
        plate,
        content_shift,
    }
}

pub fn counts_for_glass(
    visible: bool,
    maximized: bool,
    minimized: bool,
    cloaked: bool,
    on_monitor: bool,
    tool_window: bool,
) -> bool {
    visible && maximized && !minimized && !cloaked && on_monitor && !tool_window
}

#[repr(C)]
#[derive(Copy, Clone, Debug, Default)]
pub struct Edges {
    pub left: f64,
    pub right: f64,
}

/// Follows native layout independently of maximize and music reveal.
#[repr(C)]
#[derive(Copy, Clone, Debug, Default)]
pub struct DockResizeMotion {
    pub from: Edges,
    pub to: Edges,
    pub started_at: u64,
    pub initialized: u8,
    pub running: u8,
}

impl DockResizeMotion {
    pub fn sample(&self, now: u64) -> Edges {
        if !self.active(now) {
            return self.to;
        }
        let u = now.wrapping_sub(self.started_at) as f64 / DOCK_RESIZE_DURATION_MS as f64;
        let eased = ease_out(u);
        Edges {
            left: lerp(self.from.left, self.to.left, eased),
            right: lerp(self.from.right, self.to.right, eased),
        }
    }

    pub fn active(&self, now: u64) -> bool {
        self.running != 0 && now.wrapping_sub(self.started_at) < DOCK_RESIZE_DURATION_MS
    }

    pub fn retarget(&mut self, left: f64, right: f64, now: u64, animate: bool) -> bool {
        if self.initialized == 0 || !animate {
            self.initialized = 1;
            self.running = 0;
            self.to = Edges { left, right };
            self.from = self.to;
            return false;
        }
        // Ignore up to two DIPs of XAML coordinate snapping on both edges.
        if (self.to.left - left).abs() <= 2.0 && (self.to.right - right).abs() <= 2.0 {
            return false;
        }
        self.from = self.sample(now);
        self.to = Edges { left, right };
        self.started_at = now;
        self.running = 1;
        true
    }
}

#[repr(C)]
#[derive(Copy, Clone, Debug, Default)]
pub struct ResponsiveGlassMotion {
    pub start: f64,
    pub target: f64,
    pub started_at: u64,
}

impl ResponsiveGlassMotion {
    pub fn sample(&self, now: u64) -> f64 {
        let duration = 55.0_f64.max(140.0 * (self.target - self.start).abs());
        let u = 1.0_f64.min(now.wrapping_sub(self.started_at) as f64 / duration);
        lerp(self.start, self.target, ease_out(u))
    }

    pub fn retarget(&mut self, expanded: bool, now: u64, animate: bool) {
        let next = if expanded { 1.0 } else { 0.0 };
        if !animate {
            self.start = next;
        } else if next != self.target {
            self.start = self.sample(now);
        } else {
            return;
        }
        self.target = next;
        self.started_at = now;
    }
}

/// Extra plate width for a valid slot, including room beyond the Next button.
pub fn music_extension(dock_right: f64, slot_x: f64, slot_width: f64) -> f64 {
    slot_x - dock_right + slot_width + MUSIC_TRAILING
}

#[repr(C)]
#[derive(Copy, Clone, Debug, Default)]
pub struct MusicPlacement {
    pub x: f64,
    pub revealed: f64,
    pub occluded: f64,
}

#[allow(clippy::too_many_arguments)] // Native and animated layout inputs are independent.
pub fn music_placement(
    plate: GlassRect,
    animated_right: f64,
    native_right: f64,
    slot_x: f64,
    slot_width: f64,
    music_fraction: f64,
    maximize: f64,
    content_shift: f64,
    native_shift: f64,
) -> MusicPlacement {
    let x = slot_x + (animated_right - native_right) + lerp(content_shift, native_shift, maximize);
    let right_space = plate.x + plate.width - x - MUSIC_TRAILING;
    let requested = slot_width * music_fraction;
    let revealed = if right_space >= requested - 0.001 {
        requested
    } else {
        0.0_f64.max(right_space)
    };
    // The native tray moves immediately; clip the leading edge of the delayed music slot.
    let occluded = 0.0_f64.max(native_right + content_shift - x);
    MusicPlacement {
        x,
        revealed,
        occluded,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const NATIVE_DOCK: GlassRect = GlassRect {
        x: 452.0,
        y: 2.0,
        width: 1027.0,
        height: 44.0,
        radius: 0.0,
    };

    fn rect(rect: GlassRect) -> [f64; 5] {
        [rect.x, rect.y, rect.width, rect.height, rect.radius]
    }

    fn edges(edges: Edges) -> [f64; 2] {
        [edges.left, edges.right]
    }

    #[test]
    fn glass_morphs_between_capsule_and_full_taskbar() {
        let middle = glass_bounds(452.0, 2.0, 1479.0, 46.0, 1920.0, 48.0, 0.5, 0.0);
        assert_eq!(rect(middle), [226.0, 1.0, 1473.5, 46.0, 11.0]);
        let full = glass_bounds(452.0, 2.0, 1479.0, 46.0, 1920.0, 48.0, 1.0, 0.0);
        assert_eq!(rect(full), [0.0, 0.0, 1920.0, 48.0, 0.0]);
        let tall = glass_bounds(20.0, 0.0, 80.0, 60.0, 100.0, 60.0, 0.0, 0.0);
        assert_eq!(tall.radius, 25.0);
    }

    #[test]
    fn glass_extends_the_same_plate_and_clamps_its_right_edge() {
        let bounds = |fraction, extension| {
            glass_bounds(452.0, 2.0, 1479.0, 46.0, 1920.0, 48.0, fraction, extension)
        };
        assert_eq!(rect(bounds(0.0, 240.0)), [452.0, 2.0, 1267.0, 44.0, 22.0]);
        assert_eq!(rect(bounds(1.0, 240.0)), [0.0, 0.0, 1920.0, 48.0, 0.0]);
        let limited = bounds(0.0, 900.0);
        assert_eq!(limited.x + limited.width, 1920.0);
        let shrinking = bounds(0.5, 120.0);
        assert_eq!(shrinking.x, 226.0);
        assert_eq!(shrinking.x + shrinking.width, 1759.5);
        assert_eq!(rect(bounds(0.0, -8.0)), rect(bounds(0.0, 0.0)));
    }

    #[test]
    fn music_reveal_centers_the_capsule_but_preserves_native_closed_edges() {
        let bounds = |maximize, reveal, extension| {
            centered_dock_bounds(NATIVE_DOCK, 1920.0, 48.0, maximize, reveal, extension)
        };
        let hidden = bounds(0.0, 0.0, 240.0);
        assert_eq!(hidden.content_shift, 0.0);
        assert_eq!(rect(hidden.plate), [452.0, 2.0, 1027.0, 44.0, 22.0]);
        let half = bounds(0.0, 0.5, 240.0);
        assert_eq!((half.content_shift, half.plate.x), (-62.75, 389.25));
        assert_eq!((half.plate.width, half.plate.radius), (1147.0, 22.0));
        let open = bounds(0.0, 1.0, 240.0);
        assert_eq!((open.content_shift, open.plate.x), (-125.5, 326.5));
        assert_eq!(open.plate.x + open.plate.width / 2.0, 960.0);
        let maximizing = bounds(0.5, 1.0, 240.0);
        assert_eq!(maximizing.content_shift, -62.75);
        assert_eq!(maximizing.plate.x + maximizing.plate.width / 2.0, 960.0);
        let full = bounds(1.0, 1.0, 240.0);
        assert_eq!(full.content_shift, 0.0);
        assert_eq!(rect(full.plate), [0.0, 0.0, 1920.0, 48.0, 0.0]);
        let no_slot = bounds(0.0, 1.0, 0.0);
        assert_eq!(no_slot.content_shift, 0.0);
        assert_eq!(rect(no_slot.plate), rect(hidden.plate));
        let limited = bounds(0.0, 1.0, 900.0);
        assert_eq!(limited.plate.x, 226.0);
        assert_eq!(limited.plate.x + limited.plate.width / 2.0, 960.0);
    }

    #[test]
    fn only_eligible_windows_expand_the_glass() {
        assert!(counts_for_glass(true, true, false, false, true, false));
        assert!(!counts_for_glass(true, true, true, false, true, false));
        assert!(!counts_for_glass(true, true, false, true, true, false));
        assert!(!counts_for_glass(true, true, false, false, false, false));
        assert!(!counts_for_glass(true, true, false, false, true, true));
        assert!(!counts_for_glass(false, true, false, false, true, false));
        assert!(!counts_for_glass(true, false, false, false, true, false));
    }

    #[test]
    fn dock_resize_eases_and_retargets_without_jumps() {
        let mut resize = DockResizeMotion::default();
        assert!(!resize.retarget(400.0, 1480.0, 100, true));
        assert_eq!(edges(resize.sample(100)), [400.0, 1480.0]);
        assert!(!resize.active(100));
        assert!(resize.retarget(310.0, 1570.0, 120, true));
        assert!(!resize.retarget(310.0, 1570.0, 130, true));
        assert_eq!(resize.started_at, 120);
        let grow = edges(resize.sample(190));
        assert_eq!(grow, [332.5, 1547.5]);
        assert!(resize.active(190));
        assert!(resize.retarget(400.0, 1480.0, 190, true));
        assert_eq!(edges(resize.sample(190)), grow);
        assert!(resize.active(329));
        assert!(!resize.active(330));
        assert_eq!(edges(resize.sample(330)), [400.0, 1480.0]);
        assert!(!resize.retarget(300.0, 1580.0, 340, false));
        assert_eq!(edges(resize.sample(340)), [300.0, 1580.0]);
        assert!(!resize.retarget(299.25, 1581.0, 345, true));
        assert!(!resize.retarget(298.0, 1582.0, 346, true));
        assert!(resize.retarget(300.0, 1582.25, 347, true));
    }

    #[test]
    fn dock_resize_preserves_unsigned_tick_math() {
        let mut resize = DockResizeMotion::default();
        assert!(!resize.retarget(100.0, 200.0, u64::MAX - 90, true));
        assert!(resize.retarget(80.0, 220.0, u64::MAX - 60, true));
        assert!(resize.active(9));
        assert_eq!(edges(resize.sample(9)), [85.0, 215.0]);
        assert!(!resize.active(79));
    }

    #[test]
    fn responsive_glass_eases_reverses_and_snaps() {
        let mut motion = ResponsiveGlassMotion::default();
        motion.retarget(true, 1000, true);
        assert_eq!(motion.sample(1000), 0.0);
        assert_eq!(motion.sample(1070), 0.75);
        assert!(motion.sample(1139) < 1.0);
        assert_eq!(motion.sample(1140), 1.0);
        motion.retarget(false, 1150, true);
        let reversing = motion.sample(1185);
        assert_eq!(reversing, 0.5625);
        motion.retarget(true, 1185, true);
        assert_eq!(motion.sample(1185), reversing);
        assert!(motion.sample(1246) < 1.0);
        assert_eq!(motion.sample(1247), 1.0);
        motion.retarget(false, 1330, false);
        assert_eq!(motion.sample(1330), 0.0);
        assert_eq!(motion.started_at, 1330);
    }

    #[test]
    fn short_responsive_motion_uses_a_55ms_floor_without_restarting() {
        let mut motion = ResponsiveGlassMotion::default();
        motion.retarget(true, 1000, true);
        motion.retarget(false, 1014, true);
        let before = motion.sample(1030);
        motion.retarget(false, 1030, true);
        assert_eq!(motion.started_at, 1014);
        assert_eq!(motion.sample(1030), before);
        assert!(motion.sample(1068) > 0.0);
        assert_eq!(motion.sample(1069), 0.0);
    }

    #[test]
    fn music_extension_reserves_trailing_space_and_reveal_respects_plate() {
        let native_right = 1479.0;
        let slot_x = 1503.0;
        let slot_width = 208.0;
        let extension = music_extension(native_right, slot_x, slot_width);
        assert_eq!(extension, 240.0);
        let draw = |reveal| {
            let layout = centered_dock_bounds(NATIVE_DOCK, 1920.0, 48.0, 0.0, reveal, extension);
            music_placement(
                layout.plate,
                native_right,
                native_right,
                slot_x,
                slot_width,
                reveal,
                0.0,
                layout.content_shift,
                layout.content_shift,
            )
        };
        let open = draw(1.0);
        assert_eq!((open.x, open.revealed, open.occluded), (1377.5, 208.0, 0.0));
        let half = draw(0.5);
        assert_eq!((half.x, half.revealed, half.occluded), (1440.25, 88.0, 0.0));
        let hidden = draw(0.0);
        assert_eq!(
            (hidden.x, hidden.revealed, hidden.occluded),
            (1503.0, 0.0, 0.0)
        );
    }

    #[test]
    fn music_tracks_animated_width_and_clips_against_native_tray() {
        let plate = GlassRect {
            x: 300.0,
            width: 1220.0,
            ..GlassRect::default()
        };
        let drawing = music_placement(
            plate, 1440.0, 1479.0, 1503.0, 208.0, 0.75, 0.5, -125.0, -115.0,
        );
        assert_eq!(
            (drawing.x, drawing.revealed, drawing.occluded),
            (1344.0, 156.0, 10.0)
        );
        let ahead = music_placement(
            plate, 1490.0, 1479.0, 1503.0, 208.0, 0.75, 0.5, -125.0, -115.0,
        );
        assert_eq!(
            (ahead.x, ahead.revealed, ahead.occluded),
            (1394.0, 118.0, 0.0)
        );
    }

    #[test]
    fn music_reveal_allows_subpixel_rounding_but_not_negative_space() {
        let draw = |width| {
            let plate = GlassRect {
                x: 10.0,
                width,
                ..GlassRect::default()
            };
            music_placement(plate, 12.0, 12.0, 12.0, 40.0, 1.0, 1.0, 0.0, 0.0)
        };
        assert_eq!(draw(49.9995).revealed, 40.0);
        assert_eq!(draw(49.5).revealed, 39.5);
        assert_eq!(draw(9.0).revealed, 0.0);
    }
}
