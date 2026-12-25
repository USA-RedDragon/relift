//! Palm dates: seconds since 1904-01-01 (the Palm and Mac OS epoch), and the
//! files whose writers used seconds since 1970-01-01 instead. A value with
//! the high bit set is read as unsigned seconds since 1904; a value with the
//! high bit clear as signed seconds since 1970 (no date since 1904 with the
//! high bit clear falls after 1972). Zero means never.

/// Seconds from 1904-01-01 to 1970-01-01.
pub const EPOCH_1904_TO_1970: i64 = 2_082_844_800;

/// Which epoch a date counts from.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Epoch {
    /// Unsigned seconds since 1904-01-01 (the high bit is set).
    Palm1904,
    /// Signed seconds since 1970-01-01 (the high bit is clear).
    Unix1970,
}

/// A date field as stored: 32 bits, big-endian in the file.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
pub struct PalmDate(pub u32);

impl PalmDate {
    /// The epoch this value counts from, or `None` for 0 (never).
    #[must_use]
    pub fn epoch(self) -> Option<Epoch> {
        match self.0 {
            0 => None,
            v if v & 0x8000_0000 != 0 => Some(Epoch::Palm1904),
            _ => Some(Epoch::Unix1970),
        }
    }

    /// Seconds since 1970-01-01 UTC, or `None` for 0 (never).
    ///
    /// coverage: palm/formats date.1904 date.1970
    #[must_use]
    pub fn unix_seconds(self) -> Option<i64> {
        self.epoch().map(|e| match e {
            Epoch::Palm1904 => i64::from(self.0) - EPOCH_1904_TO_1970,
            Epoch::Unix1970 => i64::from(self.0),
        })
    }

    /// The 1904-epoch value of a time given in seconds since 1970, or
    /// `None` when it does not fit the 1904 form (before 1972-01-19 03:14:08 or
    /// after 2040-02-06 06:28:15).
    #[must_use]
    pub fn from_unix(secs: i64) -> Option<PalmDate> {
        let v = u32::try_from(secs + EPOCH_1904_TO_1970).ok()?;
        (v & 0x8000_0000 != 0).then_some(PalmDate(v))
    }

    /// `YYYY-MM-DD hh:mm:ss` in UTC, or `never`.
    #[must_use]
    pub fn text(self) -> String {
        let Some(s) = self.unix_seconds() else {
            return "never".to_string();
        };
        let days = s.div_euclid(86_400);
        let t = s.rem_euclid(86_400);
        let (y, m, d) = civil(days);
        format!(
            "{y:04}-{m:02}-{d:02} {:02}:{:02}:{:02}",
            t / 3600,
            t / 60 % 60,
            t % 60
        )
    }
}

fn civil(days: i64) -> (i64, i64, i64) {
    let z = days + 719_468;
    let era = z.div_euclid(146_097);
    let doe = z.rem_euclid(146_097);
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    let y = yoe + era * 400 + i64::from(m <= 2);
    (y, m, d)
}
