//! SBT: a bootable SAM CODE file, loaded at 0x8000 in page 1 and started at
//! its first byte by the disk boot. The file is the bare code; `BOOT` at
//! byte 247 (byte 256 of the first sector, after the 9-byte header) marks
//! it bootable.

use crate::error::{Error, Result};

/// The largest SBT that fits on an MGT disk.
pub const MAX_SIZE: usize = (80 * 2 - 4) * 10 * 510 - 9;

/// A read SBT file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Sbt {
    /// The code length.
    pub length: usize,
    /// Whether the `BOOT` signature is present.
    pub signed: bool,
    /// The load and execution address in the 512K space (page 1, 0x8000).
    pub load: u32,
}

impl Sbt {
    /// Read `bytes`.
    ///
    /// # Errors
    ///
    /// The file is empty or too large for a disk.
    pub fn parse(bytes: &[u8]) -> Result<Sbt> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        if bytes.len() > MAX_SIZE {
            return Err(Error::Unsupported(format!(
                "{} bytes do not fit on a SAM disk",
                bytes.len()
            )));
        }
        let signed = bytes
            .get(0x100 - 9..0x100 - 9 + 4)
            .is_some_and(|b| b.iter().zip(b"BOOT").all(|(x, y)| x & 0x5f == *y));
        Ok(Sbt {
            length: bytes.len(),
            signed,
            load: 0x8000,
        })
    }
}
