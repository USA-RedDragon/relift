//! The header of a raw 2352-byte sector: the sync pattern, the time
//! address and the mode byte, and for Mode 2 the sub-header's form.

use crate::msf::Msf;

/// The 12-byte sync pattern that starts every raw data sector.
pub const SYNC: [u8; 12] = [0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0];

/// The data mode a raw sector's header states.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SectorMode {
    /// Mode 0: 2336 zero bytes.
    Mode0,
    /// Mode 1: 2048 user bytes with error detection and correction.
    Mode1,
    /// Mode 2 form 1: 2048 user bytes behind an 8-byte sub-header.
    Mode2Form1,
    /// Mode 2 form 2: 2324 user bytes behind an 8-byte sub-header.
    Mode2Form2,
}

impl SectorMode {
    /// A short name.
    pub fn name(self) -> &'static str {
        match self {
            SectorMode::Mode0 => "mode0",
            SectorMode::Mode1 => "mode1",
            SectorMode::Mode2Form1 => "mode2/form1",
            SectorMode::Mode2Form2 => "mode2/form2",
        }
    }
}

/// A raw sector's header.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct RawHeader {
    /// The time address, when its digits are decimal.
    pub msf: Option<Msf>,
    /// The mode.
    pub mode: SectorMode,
}

impl RawHeader {
    /// Decode the first 24 bytes of a raw sector; `None` when there is no
    /// sync pattern (an audio sector) or the mode byte is not 0, 1 or 2.
    pub fn parse(raw: &[u8]) -> Option<RawHeader> {
        if raw.len() < 24 || raw[..12] != SYNC {
            return None;
        }
        let mode = match raw[15] {
            0 => SectorMode::Mode0,
            1 => SectorMode::Mode1,
            2 if raw[18] & 0x20 != 0 => SectorMode::Mode2Form2,
            2 => SectorMode::Mode2Form1,
            _ => return None,
        };
        Some(RawHeader {
            msf: Msf::from_bcd([raw[12], raw[13], raw[14]]),
            mode,
        })
    }
}
