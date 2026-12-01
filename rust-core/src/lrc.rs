use std::sync::Arc;

#[derive(Clone, Debug, PartialEq)]
pub struct Line {
    pub seconds: f64,
    pub text: Arc<str>,
}

fn trim(value: &str) -> &str {
    value.trim_matches([' ', '\t'])
}

fn decimal(value: &str) -> Option<i64> {
    if value.is_empty() {
        return None;
    }
    value.bytes().try_fold(0_i64, |number, ch| {
        if !ch.is_ascii_digit() {
            return None;
        }
        number.checked_mul(10)?.checked_add(i64::from(ch - b'0'))
    })
}

fn timestamp_millis(tag: &str) -> Option<i64> {
    let (minutes, seconds) = tag.split_once(':')?;
    let (whole, fraction) = match seconds.split_once(['.', ':']) {
        Some((whole, fraction)) => (whole, Some(fraction)),
        None => (seconds, None),
    };
    if whole.len() > 2 {
        return None;
    }
    let seconds = decimal(whole)?;
    if seconds >= 60 {
        return None;
    }
    let mut millis = seconds * 1_000;
    if let Some(fraction) = fraction {
        let scale = match fraction.len() {
            1 => 100,
            2 => 10,
            3 => 1,
            _ => return None,
        };
        millis += decimal(fraction)? * scale;
    }
    decimal(minutes)?.checked_mul(60_000)?.checked_add(millis)
}

fn offset_millis(row: &str) -> Option<i64> {
    const PREFIX: &str = "[offset:";
    let row = trim(row).strip_suffix(']')?;
    // Use a checked UTF-8 boundary before taking the rest of the row.
    let (prefix, value) = row.split_at_checked(PREFIX.len())?;
    if !prefix.eq_ignore_ascii_case(PREFIX) {
        return None;
    }
    let value = trim(value);
    if let Some(digits) = value.strip_prefix('-') {
        Some(-decimal(digits)?)
    } else {
        decimal(value.strip_prefix('+').unwrap_or(value))
    }
}

fn shifted_seconds(time: i64, offset: i64) -> f64 {
    // Do the signed addition exactly, even when it exceeds i64.
    let millis = i128::from(time) + i128::from(offset);
    if millis.unsigned_abs() <= (1 << f64::MANTISSA_DIGITS) {
        return millis as f64 / 1_000.0;
    }
    // For large values, divide in fixed point to avoid rounding the millisecond
    // count before the division. The scaled range is under 2^108, within i128.
    const FRACTION_BITS: u32 = 44;
    let scaled = (millis << FRACTION_BITS) / 1_000;
    scaled as f64 / (1_i64 << FRACTION_BITS) as f64
}

/// Parses decoded LRC text; the last valid offset applies to every entry.
pub fn parse(input: &str) -> Vec<Line> {
    let input = input.strip_prefix('\u{feff}').unwrap_or(input);
    let mut offset = 0;
    let mut entries = Vec::new();
    let mut row_times = Vec::new();
    let mut empty_text = None;
    // Splitting CRLF twice creates only an empty row, which is ignored.
    for row in input.split(['\r', '\n']) {
        if let Some(value) = offset_millis(row) {
            offset = value;
            continue;
        }
        let mut text = row.trim_start_matches([' ', '\t']);
        while let Some(tag) = text.strip_prefix('[') {
            let Some((tag, rest)) = tag.split_once(']') else {
                break;
            };
            let Some(millis) = timestamp_millis(tag) else {
                break;
            };
            row_times.push(millis);
            text = rest;
        }
        if !row_times.is_empty() {
            // All leading timestamps on a row share the same lyric allocation.
            let text = if trim(text).is_empty() {
                Arc::clone(empty_text.get_or_insert_with(|| Arc::<str>::from("")))
            } else {
                Arc::<str>::from(text)
            };
            entries.extend(
                row_times
                    .drain(..)
                    .map(|millis| (millis, Arc::clone(&text))),
            );
        }
    }
    let mut lines: Vec<_> = entries
        .into_iter()
        .map(|(millis, text)| Line {
            seconds: shifted_seconds(millis, offset),
            text,
        })
        .collect();
    // Sort the exposed times stably so that even equal rounded times retain
    // source order and the last one wins when queried.
    lines.sort_by(|a, b| {
        a.seconds
            .partial_cmp(&b.seconds)
            .expect("finite LRC timestamp")
    });
    lines
}

/// Selects the final line not later than `seconds`, including timed clears.
pub fn current(lines: &[Line], seconds: f64) -> &str {
    if !seconds.is_finite() {
        return "";
    }
    let next = lines.partition_point(|line| line.seconds <= seconds);
    if next == 0 { "" } else { &lines[next - 1].text }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn pairs(lines: &[Line]) -> Vec<(f64, &str)> {
        lines
            .iter()
            .map(|line| (line.seconds, line.text.as_ref()))
            .collect()
    }

    #[test]
    fn bom_mixed_newlines_and_utf8_text_preserve_original_spacing() {
        let lines =
            parse("\u{feff}[ar:歌手]\r\n \t[00:02.1]  你好 🎵 \t\r[00:01.25]副歌\n[00:03:125] 끝");
        assert_eq!(
            pairs(&lines),
            vec![(1.25, "副歌"), (2.1, "  你好 🎵 \t"), (3.125, " 끝")]
        );
        assert_eq!(current(&lines, 2.0), "副歌");
        assert_eq!(current(&lines, 2.1), "  你好 🎵 \t");
    }

    #[test]
    fn multiple_tags_stable_duplicates_and_empty_rows_clear() {
        let lines =
            parse("[00:04][00:01]chorus\n[00:01]later\r\n[00:02]\t  \r[00:03]again\n[00:04]");
        assert_eq!(
            pairs(&lines),
            vec![
                (1.0, "chorus"),
                (1.0, "later"),
                (2.0, ""),
                (3.0, "again"),
                (4.0, "chorus"),
                (4.0, "")
            ]
        );
        assert_eq!(current(&lines, 0.999), "");
        assert_eq!(current(&lines, 1.0), "later");
        assert_eq!(current(&lines, 2.0), "");
        assert_eq!(current(&lines, 2.999), "");
        assert_eq!(current(&lines, 3.0), "again");
        assert_eq!(current(&lines, 4.0), "");
        assert_eq!(current(&lines, 9.0), "");
    }

    #[test]
    fn last_valid_signed_offset_is_global_and_applied_in_milliseconds() {
        let lines = parse(
            "[offset: +250]\n[00:01.123]edge\n[00:00]pre\n\t[OfFsEt: -123\t]\r\n[offset: + 900]\n[offset:bogus]",
        );
        assert_eq!(pairs(&lines), vec![(-0.123, "pre"), (1.0, "edge")]);
        assert_eq!(current(&lines, -0.123), "pre");
        assert_eq!(current(&lines, 0.999_999_999), "pre");
        assert_eq!(current(&lines, 1.0), "edge");
        let lines = parse("[00:01.125]edge\n[offset:+125]");
        assert_eq!(pairs(&lines), vec![(1.25, "edge")]);
    }

    #[test]
    fn malformed_tags_cannot_create_times_but_following_text_is_kept() {
        let lines = parse(
            "[00:60]bad\n[00:001]bad\n[00:01.]bad\n[00:01:1234]bad\n[０:01]bad\n[+00:01]bad\n[00:-1]bad\n[ 0:1]bad\n[00:01][unclosed\n[00:02][99:60][00:03]literal\n[00:04] [00:09]literal\n[bad][00:10]ignored\n[01:2]valid",
        );
        assert_eq!(
            pairs(&lines),
            vec![
                (1.0, "[unclosed"),
                (2.0, "[99:60][00:03]literal"),
                (4.0, " [00:09]literal"),
                (62.0, "valid")
            ]
        );
    }

    #[test]
    fn signed_boundaries_never_wrap_and_offsets_can_cancel_exactly() {
        let lines = parse(
            "[153722867280912:55.807]max\n[153722867280912:55.806]below\n[153722867280912:55.808]timestamp overflow\n[9223372036854775808:00]minutes overflow\n[9223372036854775807:00]multiply overflow\n[offset:-9223372036854775807]\n[offset:-9223372036854775808]\n[offset:+9223372036854775808]",
        );
        assert_eq!(pairs(&lines), vec![(-0.001, "below"), (0.0, "max")]);
        assert_eq!(current(&lines, -0.001), "below");
        assert_eq!(current(&lines, 0.0), "max");
        let lines = parse("[153722867280912:55.807]max\n[offset:9223372036854775807]");
        assert_eq!(pairs(&lines), vec![(18_446_744_073_709_551.614, "max")]);
    }

    #[test]
    fn duplicates_after_float_conversion_stay_in_source_order() {
        let lines = parse("[153722867280912:55.807]first\n[153722867280912:55.806]second");
        assert_eq!(lines.len(), 2);
        assert_eq!(lines[0].seconds, lines[1].seconds);
        assert_eq!(current(&lines, lines[0].seconds), "second");
    }

    #[test]
    fn nonfinite_queries_and_input_without_times_do_not_show_lyrics() {
        assert!(parse("\u{feff}\r\n\t[ar:foo]\n[offset:2]\r text only").is_empty());
        assert_eq!(current(&[], 0.0), "");
        let lines = parse("[00:00]word");
        for seconds in [f64::NAN, f64::INFINITY, f64::NEG_INFINITY] {
            assert_eq!(current(&lines, seconds), "");
        }
        assert_eq!(current(&lines, f64::MAX), "word");
    }

    #[test]
    fn dense_tags_share_the_large_lyric_within_a_one_mib_input() {
        let tag_count = 8_192;
        let mut input = "[0:0]".repeat(tag_count);
        input.push_str(&"x".repeat((1 << 20) - input.len()));
        let lines = parse(&input);
        assert_eq!(lines.len(), tag_count);
        assert_eq!(lines[0].text.len(), (1 << 20) - 5 * tag_count);
        assert!(
            lines
                .iter()
                .all(|line| Arc::ptr_eq(&line.text, &lines[0].text))
        );
        assert_eq!(current(&lines, 0.0), &input[5 * tag_count..]);
    }
}
