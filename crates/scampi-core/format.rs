//! Shared display formatting.

/// Format an elapsed duration the same way as Remmona.
pub fn format_duration(seconds: f64) -> String {
    let seconds = seconds.max(0.0) as i64;
    if seconds < 60 {
        return "< 1 min".to_owned();
    }
    let minutes = (seconds / 60) % 60;
    let hours = (seconds / 3600) % 24;
    let days = seconds / 86400;
    if days > 0 {
        return format!("{days} g {hours} h");
    }
    if hours > 0 {
        return format!("{hours} h {minutes:02} min");
    }
    format!("{minutes} min")
}

#[cfg(test)]
mod tests {
    use super::format_duration;

    #[test]
    fn matches_remmona_duration_cases() {
        for (seconds, expected) in [
            (0.0, "< 1 min"),
            (59.0, "< 1 min"),
            (60.0, "1 min"),
            (3599.0, "59 min"),
            (3600.0, "1 h 00 min"),
            (3660.0, "1 h 01 min"),
            (7.0 * 3600.0 + 5.0 * 60.0, "7 h 05 min"),
            (86400.0, "1 g 0 h"),
            (90000.0, "1 g 1 h"),
            (-5.0, "< 1 min"),
            (61.9, "1 min"),
        ] {
            assert_eq!(format_duration(seconds), expected, "seconds={seconds}");
        }
    }
}
