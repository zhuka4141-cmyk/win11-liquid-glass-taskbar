//! Private C ABI called only by the native Windhawk adapter. Pointers must
//! refer to aligned, initialized values for reads and writable values for
//! writes. State is exclusively borrowed for updates; lyric reads are shared.
#![allow(clippy::too_many_arguments)] // Flat scalar C ABI; see dynamic-glass-rust.h.

use crate::{geometry as g, lrc, media as m};
use std::{panic::catch_unwind, ptr, slice, str};

// Invalid/missing pointers are not passed by the adapter, but a null guard
// makes optional results deterministic. A non-null pointer is trusted.
unsafe fn output<T>(dest: *mut T, value: T) {
    if !dest.is_null() {
        // SAFETY: The caller provides writable properly aligned storage.
        unsafe { dest.write(value) };
    }
}

unsafe fn read<T: Copy + Default>(value: *const T) -> T {
    if value.is_null() {
        T::default()
    } else {
        // SAFETY: The caller provides initialized properly aligned storage.
        unsafe { value.read() }
    }
}

#[unsafe(no_mangle)]
extern "C" fn lg_glass_bounds(
    left: f64,
    top: f64,
    right: f64,
    bottom: f64,
    width: f64,
    height: f64,
    fraction: f64,
    extension: f64,
    dest: *mut g::GlassRect,
) {
    let value = g::glass_bounds(left, top, right, bottom, width, height, fraction, extension);
    // SAFETY: The adapter supplies the output pointer.
    unsafe { output(dest, value) };
}

#[unsafe(no_mangle)]
extern "C" fn lg_centered_dock(
    dock: *const g::GlassRect,
    width: f64,
    height: f64,
    maximize: f64,
    reveal: f64,
    extension: f64,
    dest: *mut g::CenteredDock,
) {
    // SAFETY: The adapter supplies the input/output pointers.
    unsafe {
        let value = g::centered_dock_bounds(read(dock), width, height, maximize, reveal, extension);
        output(dest, value);
    }
}

#[unsafe(no_mangle)]
extern "C" fn lg_counts_for_glass(
    visible: u8,
    maximized: u8,
    minimized: u8,
    cloaked: u8,
    on_monitor: u8,
    tool_window: u8,
) -> u8 {
    u8::from(g::counts_for_glass(
        visible != 0,
        maximized != 0,
        minimized != 0,
        cloaked != 0,
        on_monitor != 0,
        tool_window != 0,
    ))
}

#[unsafe(no_mangle)]
extern "C" fn lg_resize_sample(state: *const g::DockResizeMotion, now: u64, dest: *mut g::Edges) {
    // SAFETY: The adapter supplies the input/output pointers.
    unsafe { output(dest, read(state).sample(now)) };
}

#[unsafe(no_mangle)]
extern "C" fn lg_resize_active(state: *const g::DockResizeMotion, now: u64) -> u8 {
    // SAFETY: The adapter supplies the input pointer.
    u8::from(unsafe { read(state) }.active(now))
}

#[unsafe(no_mangle)]
extern "C" fn lg_resize_retarget(
    state: *mut g::DockResizeMotion,
    left: f64,
    right: f64,
    now: u64,
    animate: u8,
) -> u8 {
    // SAFETY: The adapter supplies an exclusive state pointer.
    unsafe { state.as_mut() }.map_or(0, |s| u8::from(s.retarget(left, right, now, animate != 0)))
}

#[unsafe(no_mangle)]
extern "C" fn lg_motion_sample(state: *const g::ResponsiveGlassMotion, now: u64) -> f64 {
    // SAFETY: The adapter supplies the input pointer.
    unsafe { read(state) }.sample(now)
}

#[unsafe(no_mangle)]
extern "C" fn lg_motion_retarget(
    state: *mut g::ResponsiveGlassMotion,
    expanded: u8,
    now: u64,
    animate: u8,
) {
    // SAFETY: The adapter supplies an exclusive state pointer.
    if let Some(state) = unsafe { state.as_mut() } {
        state.retarget(expanded != 0, now, animate != 0);
    }
}

#[unsafe(no_mangle)]
extern "C" fn lg_music_extension(dock_right: f64, slot_x: f64, slot_width: f64) -> f64 {
    g::music_extension(dock_right, slot_x, slot_width)
}

#[unsafe(no_mangle)]
extern "C" fn lg_music_placement(
    plate: *const g::GlassRect,
    animated_right: f64,
    native_right: f64,
    slot_x: f64,
    slot_width: f64,
    music_fraction: f64,
    maximize: f64,
    content_shift: f64,
    native_shift: f64,
    dest: *mut g::MusicPlacement,
) {
    // SAFETY: The adapter supplies the input/output pointers.
    unsafe {
        let value = g::music_placement(
            read(plate),
            animated_right,
            native_right,
            slot_x,
            slot_width,
            music_fraction,
            maximize,
            content_shift,
            native_shift,
        );
        output(dest, value);
    }
}

#[unsafe(no_mangle)]
extern "C" fn lg_fit_slot(dock_right: f64, host_width: f64, dock_height: f64, dest: *mut m::Slot) {
    // SAFETY: The adapter supplies the output pointer.
    unsafe { output(dest, m::fit_slot(dock_right, host_width, dock_height)) };
}

#[unsafe(no_mangle)]
extern "C" fn lg_slot_valid(slot: *const m::Slot) -> u8 {
    // SAFETY: The adapter supplies the input pointer.
    u8::from(unsafe { read(slot) }.valid())
}

#[unsafe(no_mangle)]
extern "C" fn lg_playback_fresh(now: u64, sampled_at: u64) -> u8 {
    u8::from(m::playback_sample_fresh(now, sampled_at))
}

#[unsafe(no_mangle)]
extern "C" fn lg_keep_track(playing: u8, now: u64, sampled_at: u64, last_track_at: u64) -> u8 {
    u8::from(m::keep_track_during_refresh(
        playing != 0,
        now,
        sampled_at,
        last_track_at,
    ))
}

#[unsafe(no_mangle)]
extern "C" fn lg_update_hold(
    state: *mut m::VisibilityHold,
    playing: u8,
    now: u64,
    sampled_at: u64,
) -> u8 {
    // SAFETY: The adapter supplies an exclusive state pointer.
    unsafe { state.as_mut() }.map_or(0, |s| u8::from(s.update(playing != 0, now, sampled_at)))
}

#[unsafe(no_mangle)]
extern "C" fn lg_make_slot(
    height: f64,
    width: f64,
    reveal: f64,
    cover: u8,
    dest: *mut m::ViewSlot,
) {
    // SAFETY: The adapter supplies the output pointer.
    unsafe { output(dest, m::make_slot(height, width, reveal, cover != 0)) };
}

#[unsafe(no_mangle)]
extern "C" fn lg_sample_timeline(
    start: i64,
    end: i64,
    position: i64,
    updated: i64,
    rejected: i64,
    now: i64,
    playing: u8,
    has_rate: u8,
    rate: f64,
    dest: *mut m::Timeline,
) -> u8 {
    let Some(value) = m::sample_timeline(
        start,
        end,
        position,
        updated,
        rejected,
        now,
        playing != 0,
        (has_rate != 0).then_some(rate),
    ) else {
        return 0;
    };
    // SAFETY: The adapter supplies the output pointer.
    unsafe { output(dest, value) };
    1
}

#[unsafe(no_mangle)]
extern "C" fn lg_position_at(
    duration: f64,
    position: f64,
    rate: f64,
    playing: u8,
    now: u64,
    sampled_at: u64,
    dest: *mut f64,
) -> u8 {
    let Some(value) = m::position_at(duration, position, rate, playing != 0, now, sampled_at)
    else {
        return 0;
    };
    // SAFETY: The adapter supplies the output pointer.
    unsafe { output(dest, value) };
    1
}

struct Lyrics(Vec<lrc::Line>);

#[unsafe(no_mangle)]
extern "C" fn lg_lrc_parse(input: *const u8, len: usize) -> *mut Lyrics {
    if input.is_null() || len == 0 || len > 1024 * 1024 {
        return ptr::null_mut();
    }
    // SAFETY: The adapter supplies a borrowed buffer for this call only.
    let bytes = unsafe { slice::from_raw_parts(input, len) };
    let Ok(text) = str::from_utf8(bytes) else {
        return ptr::null_mut();
    };
    // An unexpected parser unwind must not leave this call or Explorer would abort.
    catch_unwind(|| {
        let lines = lrc::parse(text);
        if lines.is_empty() {
            ptr::null_mut()
        } else {
            Box::into_raw(Box::new(Lyrics(lines)))
        }
    })
    .unwrap_or(ptr::null_mut())
}

#[unsafe(no_mangle)]
extern "C" fn lg_lrc_free(value: *mut Lyrics) {
    if !value.is_null() {
        // SAFETY: The owning adapter releases each live handle exactly once.
        drop(unsafe { Box::from_raw(value) });
    }
}

#[unsafe(no_mangle)]
extern "C" fn lg_lrc_current(value: *const Lyrics, seconds: f64, len: *mut usize) -> *const u8 {
    if len.is_null() {
        return ptr::null();
    }
    // SAFETY: The adapter holds the immutable timeline live while using the
    // returned string and supplies a writable output pointer.
    let text = unsafe { value.as_ref() }.map_or("", |value| lrc::current(&value.0, seconds));
    unsafe { output(len, text.len()) };
    if text.is_empty() {
        ptr::null()
    } else {
        text.as_ptr()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::mem::{align_of, offset_of, size_of};

    #[test]
    fn abi_matches_windhawk_x64_adapter() {
        assert_eq!(size_of::<g::GlassRect>(), 40);
        assert_eq!(size_of::<g::CenteredDock>(), 48);
        assert_eq!(size_of::<g::Edges>(), 16);
        assert_eq!(size_of::<g::DockResizeMotion>(), 48);
        assert_eq!(offset_of!(g::DockResizeMotion, initialized), 40);
        assert_eq!(size_of::<g::ResponsiveGlassMotion>(), 24);
        assert_eq!(offset_of!(g::ResponsiveGlassMotion, started_at), 16);
        assert_eq!(size_of::<m::VisibilityHold>(), 16);
        assert_eq!(offset_of!(m::VisibilityHold, state), 8);
        assert_eq!(size_of::<m::Slot>(), 16);
        assert_eq!(size_of::<g::MusicPlacement>(), 24);
        assert_eq!(size_of::<m::ViewSlot>(), 72);
        assert_eq!(offset_of!(m::ViewSlot, visible), 64);
        assert_eq!(size_of::<m::Timeline>(), 24);
        assert_eq!(align_of::<m::Timeline>(), 8);
    }
}
