//! Kickstart and extended ROM identification. relift never ships a ROM:
//! a player who wants the original operating system supplies their own
//! dump, imported like a game file, and this reads what it is. A ROM
//! starts with `$1111` (256 KiB) or `$1114` (512 KiB and up) and a `JMP`
//! to its entry; the end-around-carry sum of all its longwords is
//! `$FFFFFFFF`; the version and revision are the words at offset 12. An
//! encrypted ROM file (the `AMIROMTYPE1` container) is refused: relift
//! reads only decrypted dumps and never decrypts.

use crate::be::{carry_sum, u16_at, u32_at};
use crate::error::{Error, Result};

/// The prefix of an encrypted ROM file.
pub const ENCRYPTED: &[u8; 11] = b"AMIROMTYPE1";

/// Where in the address space the ROM goes.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Slot {
    /// The main ROM at `$F80000` (512 KiB) or `$FC0000` (256 KiB, also
    /// mirrored at `$F80000`).
    Main,
    /// An extended ROM at `$E00000` (the CD32 and CDTV extension) or
    /// `$F00000`.
    Extended,
    /// A 1 MiB ROM: `$E00000` and `$F80000` halves (the CD32's combined
    /// dump, or a 1 MiB Kickstart).
    Combined,
}

impl Slot {
    /// The name used in reports.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Slot::Main => "main",
            Slot::Extended => "extended",
            Slot::Combined => "combined",
        }
    }
}

/// What a ROM dump is.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Kickstart {
    /// Its size in bytes.
    pub size: usize,
    /// Where it goes.
    pub slot: Slot,
    /// The base address the ROM's code expects.
    pub base: u32,
    /// The initial SSP and PC longwords as the CPU sees them at reset
    /// (offset 0 and 4 of the main half).
    pub reset: (u32, u32),
    /// The version and revision words at offset 12.
    pub version: (u16, u16),
    /// Whether the end-around-carry sum is `$FFFFFFFF`.
    pub checksum_ok: bool,
    /// Whether the ROM's strings name AROS, the open replacement.
    pub aros: bool,
}

impl Kickstart {
    /// Identify a ROM dump.
    pub fn identify(b: &[u8]) -> Result<Kickstart> {
        if b.is_empty() {
            return Err(Error::Empty);
        }
        if b.starts_with(ENCRYPTED) {
            return Err(Error::EncryptedRom);
        }
        let size = b.len();
        if !matches!(size, 0x4_0000 | 0x8_0000 | 0x10_0000) {
            return Err(Error::NotThisFormat(
                "a Kickstart ROM is 256 KiB, 512 KiB or 1 MiB",
            ));
        }
        let starts = |h: &[u8]| matches!(u16_at(h, 0), 0x1111 | 0x1114) && u16_at(h, 2) == 0x4EF9;
        let main = if size == 0x10_0000 {
            [&b[0x8_0000..], &b[..0x8_0000]]
                .into_iter()
                .find(|h| starts(h) && u32_at(h, 4) & 0xFF_0000 == 0xF8_0000)
                .unwrap_or(b)
        } else {
            b
        };
        if !starts(main) {
            return Err(Error::NotThisFormat(
                "no $1111 or $1114 magic and JMP at the start (a byte-swapped or split dump?)",
            ));
        }
        let magic = u16_at(main, 0);
        let entry = u32_at(main, 4);
        let (slot, base) = match size {
            0x10_0000 => (Slot::Combined, 0xE0_0000),
            _ if entry & 0xFF_0000 >= 0xF8_0000 && magic == 0x1114 => (Slot::Main, 0xF8_0000),
            _ if size == 0x4_0000 && entry & 0xFF_0000 >= 0xFC_0000 => (Slot::Main, 0xFC_0000),
            _ => (Slot::Extended, entry & 0xFF_0000 & !0x7_FFFF),
        };
        Ok(Kickstart {
            size,
            slot,
            base,
            reset: (u32_at(main, 0), entry),
            version: (u16_at(main, 12), u16_at(main, 14)),
            checksum_ok: carry_sum(b, usize::MAX) == 0xFFFF_FFFF,
            aros: b.windows(4).any(|w| w == b"AROS"),
        })
    }
}

/// The longword to store at `size - 24` so that the sum of `rom` is
/// `$FFFFFFFF`, the way the ROM build tools write it.
#[must_use]
pub fn checksum(rom: &[u8]) -> u32 {
    !carry_sum(rom, rom.len() - 24)
}
