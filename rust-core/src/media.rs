#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Slot {
    pub x: f64,
    pub width: f64,
}

impl Slot {
    pub fn valid(self) -> bool {
        self.width > 0.0
            && self.width <= f64::MAX
            && self.x >= 0.0
            && self.x <= f64::MAX - self.width
    }
}

pub fn fit_slot(dock_right: f64, host_width: f64, dock_height: f64) -> Slot {
    const INSET: f64 = 8.0;
    const PREFERRED_WIDTH: f64 = 224.0;
    const MIN_WIDTH: f64 = 92.0;
    const MIN_HEIGHT: f64 = 28.0;

    if !(dock_right >= 0.0
        && dock_right <= host_width
        && host_width <= f64::MAX
        && (MIN_HEIGHT..=f64::MAX).contains(&dock_height))
    {
        return Slot::default();
    }

    let x = dock_right + INSET;
    let available = (host_width - INSET) - x;
    if available < MIN_WIDTH || x <= dock_right {
        return Slot::default();
    }
    let width = available.min(PREFERRED_WIDTH);
    // At extreme coordinates an inset can disappear when rounded to a double.
    if x + width >= host_width {
        return Slot::default();
    }
    Slot { x, width }
}

pub fn playback_sample_fresh(now: u64, sampled_at: u64) -> bool {
    sampled_at != 0 && now.wrapping_sub(sampled_at) <= 750
}

pub fn keep_track_during_refresh(
    playing: bool,
    now: u64,
    sampled_at: u64,
    last_track_at: u64,
) -> bool {
    playing
        && playback_sample_fresh(now, sampled_at)
        && last_track_at != 0
        && now.wrapping_sub(last_track_at) < 3_500
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct VisibilityHold {
    pub hold_started_at: u64,
    pub state: u8,
}

impl VisibilityHold {
    const HIDDEN: u8 = 0;
    const PLAYING: u8 = 1;
    const HOLDING: u8 = 2;
    const HOLD_MS: u64 = 1_000;

    pub fn update(&mut self, playing: bool, now: u64, sampled_at: u64) -> bool {
        if playing {
            self.state = Self::PLAYING;
        } else {
            match self.state {
                Self::PLAYING => {
                    self.hold_started_at = now;
                    self.state = Self::HOLDING;
                }
                Self::HOLDING => {
                    let elapsed = now.wrapping_sub(self.hold_started_at);
                    // Fold only after a non-playing sample at or after this hold's deadline.
                    if elapsed >= Self::HOLD_MS
                        && now.wrapping_sub(sampled_at) <= elapsed - Self::HOLD_MS
                    {
                        self.state = Self::HIDDEN;
                    }
                }
                _ => self.state = Self::HIDDEN,
            }
        }
        self.state != Self::HIDDEN
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct ViewSlot {
    pub height: f64,
    pub top: f64,
    pub reveal: f64,
    pub cover_size: f64,
    pub button_x: f64,
    pub button_size: f64,
    pub text_x: f64,
    pub text_width: f64,
    pub visible: u8,
    pub expanded: u8,
    pub secondary: u8,
    pub progress: u8,
}

pub fn make_slot(height: f64, width: f64, reveal: f64, cover: bool) -> ViewSlot {
    if !height.is_finite()
        || !width.is_finite()
        || !reveal.is_finite()
        || height < 20.0
        || width < 64.0
        || reveal <= 0.0
    {
        return ViewSlot::default();
    }

    let slot_height = height.min(36.0);
    let button_size = slot_height.min(30.0);
    let button_x = width - 4.0 - button_size;
    let cover_size = if cover && width >= 132.0 && slot_height >= 28.0 {
        (slot_height - 4.0).min(32.0)
    } else {
        0.0
    };
    let text_x = if cover_size > 0.0 {
        4.0 + cover_size + 8.0
    } else {
        4.0
    };
    ViewSlot {
        height: slot_height,
        top: (height - slot_height) / 2.0,
        reveal: width.min(reveal),
        cover_size,
        button_x,
        button_size,
        text_x,
        text_width: button_x - 6.0 - text_x,
        visible: 1,
        expanded: u8::from(reveal >= width),
        secondary: u8::from(width >= 116.0 && slot_height >= 28.0),
        progress: u8::from(width >= 150.0 && slot_height >= 34.0),
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Timeline {
    pub duration: f64,
    pub position: f64,
    pub rate: f64,
}

#[allow(clippy::too_many_arguments)] // Raw WinRT timeline fields from the C ABI.
pub fn sample_timeline(
    start: i64,
    end: i64,
    position: i64,
    updated: i64,
    rejected: i64,
    now: i64,
    playing: bool,
    rate: Option<f64>,
) -> Option<Timeline> {
    const TICKS_PER_SECOND: i64 = 10_000_000;
    const MAX_AGE: i64 = 86_400 * TICKS_PER_SECOND;

    if updated <= 0
        || updated == rejected
        || updated > now
        || start < 0
        || end <= start
        || position < start
        || position > end
    {
        return None;
    }
    // These subtractions are bounded after the ordering and non-negativity checks above.
    let age = now - updated;
    if age > MAX_AGE {
        return None;
    }
    let rate = match rate {
        Some(rate) if rate.is_finite() && rate > 0.0 => rate,
        Some(_) if playing => return None,
        _ => 1.0,
    };
    let seconds = |ticks: i64| ticks as f64 / TICKS_PER_SECOND as f64;
    let duration = seconds(end - start);
    let elapsed = if playing { seconds(age) * rate } else { 0.0 };
    let position = seconds(position - start) + elapsed;
    if !position.is_finite() {
        return None;
    }
    Some(Timeline {
        duration,
        position: position.min(duration),
        rate,
    })
}

pub fn position_at(
    duration: f64,
    mut position: f64,
    rate: f64,
    playing: bool,
    now: u64,
    sampled_at: u64,
) -> Option<f64> {
    if !duration.is_finite() || duration <= 0.0 || !position.is_finite() {
        return None;
    }
    // The view must not extrapolate a backwards or wrapped display clock.
    if playing && rate.is_finite() && now > sampled_at {
        position += (now - sampled_at) as f64 / 1_000.0 * rate;
    }
    Some(position.clamp(0.0, duration))
}

#[cfg(test)]
mod tests {
    use super::*;

    const SECOND: i64 = 10_000_000;
    const DAY: i64 = 86_400 * SECOND;

    #[test]
    fn fit_slot_keeps_both_insets_and_minimum_height() {
        for (right, host, height, x, width) in [
            (410.5, 900.0, 48.0, 418.5, 224.0),
            (400.0, 640.0, 48.0, 408.0, 224.0),
            (100.5, 300.0, 28.0, 108.5, 183.5),
            (0.0, 108.0, 28.0, 8.0, 92.0),
        ] {
            let slot = fit_slot(right, host, height);
            assert!(slot.valid());
            assert_eq!(slot, Slot { x, width });
        }
    }

    #[test]
    fn fit_slot_rejects_invalid_and_rounded_away_insets() {
        let near_max = f64::MAX / 2.0;
        for (right, host, height) in [
            (100.0, 207.75, 48.0),
            (100.0, 900.0, 27.75),
            (900.0, 900.0, 48.0),
            (901.0, 900.0, 48.0),
            (-1.0, 900.0, 48.0),
            (0.0, -1.0, 48.0),
            (f64::NAN, 900.0, 48.0),
            (100.0, f64::NAN, 48.0),
            (100.0, 900.0, f64::NAN),
            (f64::INFINITY, 900.0, 48.0),
            (100.0, f64::INFINITY, 48.0),
            (100.0, 900.0, f64::INFINITY),
            (near_max, f64::MAX, 48.0),
        ] {
            assert_eq!(fit_slot(right, host, height), Slot::default());
        }
        for (x, width) in [
            (0.0, 0.0),
            (-1.0, 92.0),
            (8.0, -1.0),
            (f64::INFINITY, 92.0),
            (8.0, f64::INFINITY),
            (f64::MAX, f64::MAX),
            (f64::NAN, 92.0),
        ] {
            assert!(!Slot { x, width }.valid());
        }
    }

    #[test]
    fn freshness_boundary_accepts_tick_wrap_but_not_future_or_zero() {
        assert!(playback_sample_fresh(1_000, 250));
        assert!(!playback_sample_fresh(1_001, 250));
        assert!(playback_sample_fresh(499, u64::MAX - 250));
        assert!(!playback_sample_fresh(500, u64::MAX - 250));
        assert!(!playback_sample_fresh(100, 101));
        assert!(!playback_sample_fresh(100, 0));
    }

    #[test]
    fn refresh_grace_is_bounded_and_requires_playing_and_recent_track() {
        assert!(keep_track_during_refresh(true, 3_999, 3_980, 500));
        assert!(!keep_track_during_refresh(true, 4_000, 3_980, 500));
        assert!(!keep_track_during_refresh(true, 2_000, 1_200, 500));
        assert!(!keep_track_during_refresh(false, 2_000, 1_980, 500));
        assert!(!keep_track_during_refresh(true, 2_000, 1_980, 0));
        assert!(!keep_track_during_refresh(true, 2_000, 1_980, 2_001));
        assert!(keep_track_during_refresh(
            true,
            10,
            u64::MAX - 6,
            u64::MAX - 500
        ));
    }

    #[test]
    fn visibility_hold_restarts_after_play_and_waits_for_post_deadline_sample() {
        let mut hold = VisibilityHold::default();
        assert!(!hold.update(false, 0, 0));
        assert!(hold.update(true, 1_000, 990));
        assert!(hold.update(false, 1_016, 1_015));
        assert_eq!(hold.hold_started_at, 1_016);
        assert!(hold.update(false, 2_015, 2_015));
        assert!(hold.update(false, 2_016, 1_950));
        assert!(hold.update(true, 2_040, 2_030));
        assert!(hold.update(false, 3_000, 2_995));
        assert_eq!(hold.hold_started_at, 3_000);
        assert!(hold.update(false, 4_000, 3_999));
        assert!(hold.update(false, 4_000, 4_001));
        assert!(!hold.update(false, 4_028, 4_000));
        assert!(!hold.update(false, 4_040, 4_040));
        assert!(hold.update(true, 4_100, 4_100));
    }

    #[test]
    fn visibility_hold_elapsed_and_fresh_sample_wrap() {
        let start = u64::MAX - 499;
        let mut hold = VisibilityHold::default();
        assert!(hold.update(true, start - 1, start - 1));
        assert!(hold.update(false, start, start));
        assert!(hold.update(false, 0, start));
        assert!(hold.update(false, 499, 499));
        assert!(hold.update(false, 500, 499));
        assert!(!hold.update(false, 500, 500));
    }

    #[test]
    fn view_slot_cuts_to_reveal_and_positions_visible_elements() {
        assert_eq!(
            make_slot(48.0, 224.0, 80.0, true),
            ViewSlot {
                height: 36.0,
                top: 6.0,
                reveal: 80.0,
                cover_size: 32.0,
                button_x: 190.0,
                button_size: 30.0,
                text_x: 44.0,
                text_width: 140.0,
                visible: 1,
                expanded: 0,
                secondary: 1,
                progress: 1,
            },
        );
        let expanded = make_slot(48.0, 224.0, 300.0, false);
        assert_eq!((expanded.expanded, expanded.reveal), (1, 224.0));
        assert_eq!((expanded.cover_size, expanded.text_x), (0.0, 4.0));
    }

    #[test]
    fn view_slot_validates_limits_and_feature_thresholds() {
        for (height, width, reveal) in [
            (19.99, 224.0, 224.0),
            (48.0, 63.99, 63.0),
            (48.0, 224.0, 0.0),
            (f64::INFINITY, 224.0, 224.0),
            (48.0, f64::NAN, 224.0),
            (48.0, 224.0, f64::INFINITY),
        ] {
            assert_eq!(make_slot(height, width, reveal, true), ViewSlot::default());
        }
        let compact = make_slot(20.0, 64.0, 64.0, true);
        assert_eq!((compact.visible, compact.expanded), (1, 1));
        assert_eq!((compact.button_x, compact.text_width), (40.0, 30.0));
        assert_eq!(
            (compact.secondary, compact.progress, compact.cover_size),
            (0, 0, 0.0)
        );
        assert_eq!(make_slot(28.0, 116.0, 1.0, true).secondary, 1);
        assert_eq!(make_slot(28.0, 132.0, 1.0, true).cover_size, 24.0);
        assert_eq!(make_slot(34.0, 150.0, 1.0, true).progress, 1);
        assert_eq!(make_slot(33.99, 150.0, 1.0, true).progress, 0);
    }

    #[test]
    fn timeline_projects_from_relative_start_using_winrt_ticks() {
        let sample = |playing, rate| {
            sample_timeline(
                SECOND,
                11 * SECOND,
                3 * SECOND,
                SECOND,
                0,
                2 * SECOND,
                playing,
                rate,
            )
        };
        assert_eq!(
            sample(true, Some(1.5)),
            Some(Timeline {
                duration: 10.0,
                position: 3.5,
                rate: 1.5
            })
        );
        assert_eq!(
            sample(true, None),
            Some(Timeline {
                duration: 10.0,
                position: 3.0,
                rate: 1.0
            })
        );
        assert_eq!(
            sample(false, Some(1.5)),
            Some(Timeline {
                duration: 10.0,
                position: 2.0,
                rate: 1.5
            })
        );
        let partial = sample_timeline(0, SECOND, 0, 5, 0, 6, true, None).unwrap();
        assert!((partial.position - 1e-7).abs() < 1e-20);
    }

    #[test]
    fn timeline_bounds_age_and_clamps_valid_progress() {
        let sample = |updated, now| sample_timeline(0, SECOND, SECOND, updated, 0, now, true, None);
        assert_eq!(
            sample(1, DAY + 1),
            Some(Timeline {
                duration: 1.0,
                position: 1.0,
                rate: 1.0
            })
        );
        assert_eq!(sample(1, DAY + 2), None);
        assert_eq!(sample(0, 1), None);
        assert_eq!(sample(-1, i64::MAX), None);
        assert_eq!(sample(1, i64::MIN), None);
        assert_eq!(sample(i64::MAX - 1, i64::MAX).unwrap().position, 1.0);
        assert_eq!(
            sample_timeline(0, i64::MAX, i64::MAX, 1, 0, 1, false, None)
                .unwrap()
                .position,
            i64::MAX as f64 / SECOND as f64
        );
    }

    #[test]
    fn timeline_rejects_bad_range_samples_and_rates_without_fake_progress() {
        for (start, end, position, updated, rejected, now) in [
            (0, SECOND, 0, 10, 10, 11),
            (0, SECOND, 0, 12, 0, 11),
            (-1, SECOND, 0, 10, 0, 11),
            (0, 0, 0, 10, 0, 11),
            (SECOND, 0, 0, 10, 0, 11),
            (0, SECOND, -1, 10, 0, 11),
            (0, SECOND, SECOND + 1, 10, 0, 11),
        ] {
            assert_eq!(
                sample_timeline(start, end, position, updated, rejected, now, true, None),
                None
            );
        }
        let sample = |playing, rate| sample_timeline(0, SECOND, 0, 1, 0, 3 * SECOND, playing, rate);
        for invalid in [0.0, -1.0, f64::INFINITY, f64::NAN] {
            assert_eq!(sample(true, Some(invalid)), None);
            assert_eq!(
                sample(false, Some(invalid)),
                Some(Timeline {
                    duration: 1.0,
                    position: 0.0,
                    rate: 1.0
                })
            );
        }
        assert_eq!(sample(true, Some(f64::MAX)), None);
    }

    #[test]
    fn position_at_clamps_and_does_not_extrapolate_when_paused_or_tick_reverses() {
        assert_eq!(
            position_at(120.0, 12.0, 1.5, true, 2_500, 1_000),
            Some(14.25)
        );
        assert_eq!(
            position_at(120.0, 12.0, -1.0, true, 2_500, 1_000),
            Some(10.5)
        );
        assert_eq!(
            position_at(120.0, 12.0, 1.5, false, 2_500, 1_000),
            Some(12.0)
        );
        assert_eq!(position_at(120.0, 12.0, 1.5, true, 999, 1_000), Some(12.0));
        assert_eq!(position_at(120.0, 12.0, 1.5, true, 1, u64::MAX), Some(12.0));
        assert_eq!(
            position_at(120.0, 12.0, f64::NAN, true, 2_500, 1_000),
            Some(12.0)
        );
        assert_eq!(position_at(120.0, -1.0, 1.0, false, 0, 0), Some(0.0));
        assert_eq!(position_at(120.0, 119.0, 1.0, true, 2_000, 0), Some(120.0));
        assert_eq!(
            position_at(120.0, 119.0, f64::MAX, true, 2_000, 0),
            Some(120.0)
        );
        for (duration, position) in [
            (0.0, 0.0),
            (f64::INFINITY, 0.0),
            (f64::NAN, 0.0),
            (1.0, f64::NAN),
        ] {
            assert_eq!(position_at(duration, position, 1.0, true, 10, 1), None);
        }
    }
}
