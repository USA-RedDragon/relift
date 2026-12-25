//! TAP raw tapes: a 20-byte header (`C64-TAPE-RAW` or `C16-TAPE-RAW`,
//! version, machine, video standard, data length) and one byte per pulse.
//! In version 0 a zero byte is an overflow longer than 255 x 8 cycles; from
//! version 1 a zero byte is followed by the exact length in cycles as 24
//! bits. Version 2 stores half waves.

use crate::error::{Error, Result};

/// The header length.
pub const HEADER: usize = 20;

/// A TAP image.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Tap {
    /// The format version (0, 1 or 2).
    pub version: u8,
    /// The machine (0 C64, 1 VIC-20, 2 C16/Plus4, 3 PET, 4 C5x0, 5 C6x0/C7x0).
    pub machine: u8,
    /// The video standard (0 PAL, 1 NTSC, 2 old NTSC, 3 PAL-N).
    pub video: u8,
    /// The pulse data after the header.
    pub data: Vec<u8>,
    /// The header's data length differs from the bytes present.
    pub length_mismatch: bool,
}

impl Tap {
    /// Read a TAP.
    ///
    /// # Errors
    ///
    /// The header is short or unsigned, or the version is above 2.
    pub fn parse(bytes: &[u8]) -> Result<Tap> {
        Error::need("TAP", HEADER, bytes.len())?;
        if &bytes[..12] != b"C64-TAPE-RAW" && &bytes[..12] != b"C16-TAPE-RAW" {
            return Err(Error::Signature("TAP"));
        }
        let version = bytes[12];
        if version > 2 {
            return Err(Error::malformed("TAP", format!("version {version}")));
        }
        let stated = u32::from_le_bytes([bytes[16], bytes[17], bytes[18], bytes[19]]) as usize;
        let present = bytes.len() - HEADER;
        let len = stated.min(present);
        Ok(Tap {
            version,
            machine: bytes[13],
            video: bytes[14],
            data: bytes[HEADER..HEADER + len].to_vec(),
            length_mismatch: stated != present,
        })
    }

    /// The timer clock in Hz the pulse lengths count.
    #[must_use]
    pub fn clock(&self) -> u32 {
        match (self.machine, self.video) {
            (0 | 4, 0) => 985_248,
            (0 | 4, 3) => 1_023_440,
            (0 | 4, _) => 1_022_730,
            (1, 0) => 1_108_405,
            (1, _) => 1_022_727,
            (2, 0) => 886_724,
            (2, _) => 894_886,
            (3, _) => 1_000_000,
            (5, _) => 2_000_000,
            _ => 985_248,
        }
    }

    /// The pulse lengths in cycles, in order.
    ///
    /// # Errors
    ///
    /// A long pulse is cut off by the end of the data.
    pub fn pulses(&self) -> Result<Vec<u32>> {
        let mut out = Vec::with_capacity(self.data.len());
        let mut i = 0;
        while i < self.data.len() {
            let b = self.data[i];
            i += 1;
            if b != 0 {
                out.push(u32::from(b) * 8);
            } else if self.version == 0 {
                out.push(256 * 8);
            } else {
                let Some(l) = self.data.get(i..i + 3) else {
                    return Err(Error::malformed("TAP", "a long pulse is cut off"));
                };
                out.push(u32::from_le_bytes([l[0], l[1], l[2], 0]));
                i += 3;
            }
        }
        Ok(out)
    }

    /// The tape's play time in seconds.
    ///
    /// # Errors
    ///
    /// As [`Tap::pulses`].
    pub fn seconds(&self) -> Result<f64> {
        let cycles: u64 = self.pulses()?.iter().map(|&p| u64::from(p)).sum();
        Ok(cycles as f64 / f64::from(self.clock()))
    }
}
