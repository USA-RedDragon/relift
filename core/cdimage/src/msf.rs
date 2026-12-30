//! Minutes, seconds and frames: the CD time address and its conversion to
//! and from a sector number.
//!
//! A disc's time addresses start at 00:02:00 for the first stored sector,
//! so an MSF is the LBA plus [`LEAD_IN`] frames.

use std::fmt;

/// Frames per second on a CD.
pub const FRAMES: u32 = 75;
/// The two seconds of lead-in the time address counts before LBA 0.
pub const LEAD_IN: u32 = 150;

/// A time address.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct Msf {
    /// Minutes.
    pub minute: u8,
    /// Seconds, 0 to 59.
    pub second: u8,
    /// Frames, 0 to 74.
    pub frame: u8,
}

impl Msf {
    /// The address of a sector.
    pub fn from_lba(lba: u32) -> Msf {
        Msf::from_frames(lba.saturating_add(LEAD_IN))
    }

    /// The address that is `frames` frames from 00:00:00.
    pub fn from_frames(frames: u32) -> Msf {
        Msf {
            minute: u8::try_from(frames / (FRAMES * 60)).unwrap_or(u8::MAX),
            second: (frames / FRAMES % 60) as u8,
            frame: (frames % FRAMES) as u8,
        }
    }

    /// The frames from 00:00:00.
    pub fn frames(self) -> u32 {
        (u32::from(self.minute) * 60 + u32::from(self.second)) * FRAMES + u32::from(self.frame)
    }

    /// The sector of the address, or `None` for an address inside the
    /// lead-in or one whose seconds or frames are out of range.
    pub fn to_lba(self) -> Option<u32> {
        if self.second >= 60 || u32::from(self.frame) >= FRAMES {
            return None;
        }
        self.frames().checked_sub(LEAD_IN)
    }

    /// The address from two BCD digits per field, as a sector header or the
    /// Q channel stores it; `None` when a digit is not decimal.
    pub fn from_bcd(b: [u8; 3]) -> Option<Msf> {
        let d = |v: u8| (v >> 4 < 10 && v & 15 < 10).then_some((v >> 4) * 10 + (v & 15));
        Some(Msf {
            minute: d(b[0])?,
            second: d(b[1])?,
            frame: d(b[2])?,
        })
    }

    /// The BCD bytes of the address.
    pub fn to_bcd(self) -> [u8; 3] {
        let e = |v: u8| ((v / 10) << 4) | (v % 10);
        [e(self.minute), e(self.second), e(self.frame)]
    }
}

impl fmt::Display for Msf {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{:02}:{:02}:{:02}", self.minute, self.second, self.frame)
    }
}
