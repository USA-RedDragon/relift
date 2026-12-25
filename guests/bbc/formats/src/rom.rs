//! The header of a sideways ROM image (paged in at 0x8000, up to 16 KiB).
//!
//! Bytes 0-2 are the language entry and 3-5 the service entry (each a
//! `JMP`), byte 6 the ROM type, byte 7 the offset of the copyright string,
//! byte 8 the binary version, then the title, an optional version string and,
//! at the copyright offset, a NUL followed by `(C)`; the MOS only accepts a
//! ROM whose copyright string is there. A second processor relocation address
//! (4 bytes) follows the copyright string's NUL when type bit 5 is set.

use crate::error::{Error, Result};

/// The address sideways ROMs are paged in at.
pub const BASE: u16 = 0x8000;
/// The largest sideways ROM.
pub const MAX_LEN: usize = 16384;

/// The processor type in bits 0-3 of the ROM type byte.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Cpu {
    /// 6502 BASIC (the language is BASIC).
    Basic6502,
    /// 6502 code.
    Code6502,
    /// 68000 code.
    M68000,
    /// Z80 code.
    Z80,
    /// 32016 code.
    Ns32016,
    /// 80186 code.
    I80186,
    /// 80286 code.
    I80286,
    /// ARM code.
    Arm,
    /// A value the type byte does not define.
    Other(u8),
}

impl Cpu {
    fn from_bits(b: u8) -> Cpu {
        match b & 0x0F {
            0 => Cpu::Basic6502,
            2 => Cpu::Code6502,
            3 => Cpu::M68000,
            8 => Cpu::Z80,
            9 => Cpu::Ns32016,
            0x0B => Cpu::I80186,
            0x0C => Cpu::I80286,
            0x0D => Cpu::Arm,
            v => Cpu::Other(v),
        }
    }

    /// The processor's name.
    #[must_use]
    pub fn name(self) -> String {
        match self {
            Cpu::Basic6502 => "6502 basic".into(),
            Cpu::Code6502 => "6502".into(),
            Cpu::M68000 => "68000".into(),
            Cpu::Z80 => "z80".into(),
            Cpu::Ns32016 => "32016".into(),
            Cpu::I80186 => "80186".into(),
            Cpu::I80286 => "80286".into(),
            Cpu::Arm => "arm".into(),
            Cpu::Other(v) => format!("type-{v}"),
        }
    }
}

/// A sideways ROM header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RomHeader {
    /// The image length.
    pub len: usize,
    /// The ROM type byte.
    pub rom_type: u8,
    /// The processor the code is for.
    pub cpu: Cpu,
    /// Whether the ROM has a service entry (type bit 7).
    pub service: bool,
    /// Whether the ROM has a language entry (type bit 6).
    pub language: bool,
    /// Whether the ROM is Electron firmware (type bit 4).
    pub electron: bool,
    /// The second processor relocation address (type bit 5).
    pub relocation: Option<u32>,
    /// The binary version byte.
    pub version: u8,
    /// The title.
    pub title: String,
    /// The version string, if any.
    pub version_string: Option<String>,
    /// The copyright string after `(C)`'s NUL, including `(C)`.
    pub copyright: String,
    /// The service entry address, when the ROM has one.
    pub service_entry: Option<u16>,
    /// The language entry address, when the ROM has one.
    pub language_entry: Option<u16>,
}

impl RomHeader {
    /// Read the header of a sideways ROM image.
    ///
    /// # Errors
    ///
    /// The image is empty, longer than 16 KiB, or has no `(C)` string at its
    /// copyright offset.
    /// coverage: bbc/formats rom.header rom.type rom.title rom.copyright rom.relocation
    pub fn parse(bytes: &[u8]) -> Result<RomHeader> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        if bytes.len() > MAX_LEN {
            return Err(Error::TooLong {
                len: bytes.len(),
                max: MAX_LEN,
            });
        }
        if bytes.len() < 13 {
            return Err(Error::BadRom(format!("{} bytes", bytes.len())));
        }
        let off = usize::from(bytes[7]);
        if bytes.get(off..off + 4) != Some(b"\0(C)") {
            return Err(Error::BadRom(format!(
                "no \\0(C) at the copyright offset {off:#04x}"
            )));
        }
        let (title, after) = string(bytes, 9, off);
        let version_string = if after < off {
            Some(string(bytes, after, off).0)
        } else {
            None
        };
        let (copyright, cend) = string(bytes, off + 1, bytes.len());
        let rom_type = bytes[6];
        let relocation = if rom_type & 0x20 != 0 {
            let r = bytes
                .get(cend..cend + 4)
                .ok_or_else(|| Error::BadRom("the relocation address is past the end".into()))?;
            Some(u32::from_le_bytes([r[0], r[1], r[2], r[3]]))
        } else {
            None
        };
        let entry = |at: usize| match bytes[at] {
            0x4C => Some(u16::from_le_bytes([bytes[at + 1], bytes[at + 2]])),
            _ => Some(BASE + at as u16),
        };
        Ok(RomHeader {
            len: bytes.len(),
            rom_type,
            cpu: Cpu::from_bits(rom_type),
            service: rom_type & 0x80 != 0,
            language: rom_type & 0x40 != 0,
            electron: rom_type & 0x10 != 0,
            relocation,
            version: bytes[8],
            title,
            version_string,
            copyright,
            service_entry: if rom_type & 0x80 != 0 { entry(3) } else { None },
            language_entry: if rom_type & 0x40 != 0 { entry(0) } else { None },
        })
    }
}

fn string(bytes: &[u8], from: usize, limit: usize) -> (String, usize) {
    let limit = limit.min(bytes.len());
    let from = from.min(limit);
    let end = bytes[from..limit]
        .iter()
        .position(|&b| b == 0)
        .map_or(limit, |p| from + p);
    let s = bytes[from..end]
        .iter()
        .map(|&b| {
            if (0x20..0x7F).contains(&b) {
                char::from(b)
            } else {
                '?'
            }
        })
        .collect();
    (s, (end + 1).min(bytes.len()))
}
