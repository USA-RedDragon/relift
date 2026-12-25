//! The boot ROM image, supplied by the user like a game file.
//!
//! relift never ships, embeds, fetches or identifies a boot ROM: the user
//! names the file, it is copied into the project's import directory, and
//! the build lifts it from the reset vector like any other program. This
//! module only checks that the file has the shape of a boot ROM, from
//! public structure: the ROM is 2 MiB, it is mapped at physical address 0,
//! and the SH-4 reset vector `0xA0000000` is the uncached mirror of that
//! address, so the first instruction is at file offset 0 (SH-4 hardware
//! manual, power-on reset and the P0/P1/P2 address regions). No hash, byte string or table from any dump
//! is used here or in the tests.

use crate::error::{Error, Result};

/// The size of the boot ROM in bytes: 2 MiB.
pub const ROM_LEN: usize = 0x20_0000;

/// The physical address the ROM is mapped at.
pub const ROM_BASE: u32 = 0;

/// The address the SH-4 starts at after a power-on reset: P2 (uncached,
/// untranslated) mirror of physical 0, so file offset 0.
pub const RESET_ADDRESS: u32 = 0xA000_0000;

const MAX_BANNER: usize = 96;
const BANNER_KEY: &[u8] = b"Version ";

/// A boot ROM image that passed the structure check.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct BootRom {
    /// The text line that starts with `Version ` and sits first in the
    /// image, as the ROM carries it (version, date and the language or
    /// region words it names); read from the image, not looked up in any
    /// table. `None` when the image carries no such line.
    pub version: Option<String>,
}

impl BootRom {
    /// Check a boot ROM image by structure only.
    ///
    /// # Errors
    ///
    /// The image is not [`ROM_LEN`] bytes, is one repeated byte (erased or
    /// blank), or its first halfword (the reset vector's first
    /// instruction, little endian) is `0x0000` or `0xFFFF`, which no SH-4
    /// program starts with.
    pub fn check(image: &[u8]) -> Result<BootRom> {
        if image.len() != ROM_LEN {
            return Err(Error::RomSize(image.len()));
        }
        if image.iter().all(|b| *b == image[0]) {
            return Err(Error::RomBlank);
        }
        let first = u16::from_le_bytes([image[0], image[1]]);
        if first == 0x0000 || first == 0xFFFF {
            return Err(Error::RomEntry(first));
        }
        Ok(BootRom {
            version: banner(image),
        })
    }
}

/// The file offset of a guest address inside the ROM, if the address is in
/// the ROM's physical range through P0 (`0x0`), P1 (`0x8`) or P2 (`0xA`).
pub fn offset_of(address: u32) -> Option<usize> {
    match address >> 28 {
        0x0 | 0x8 | 0xA => {
            let physical = (address & 0x1FFF_FFFF) as usize;
            (physical < ROM_LEN).then_some(physical)
        }
        _ => None,
    }
}

fn banner(image: &[u8]) -> Option<String> {
    let at = image
        .windows(BANNER_KEY.len())
        .position(|w| w == BANNER_KEY)?;
    let text: String = image[at..]
        .iter()
        .take(MAX_BANNER)
        .take_while(|b| (0x20..0x7F).contains(*b))
        .map(|b| char::from(*b))
        .collect();
    let text = text.trim_end().to_string();
    (text.len() > BANNER_KEY.len()).then_some(text)
}
