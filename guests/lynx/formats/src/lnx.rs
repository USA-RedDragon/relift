//! The 64-byte `.lnx` header.

use crate::error::{Error, Result};

/// The header length.
pub const HEADER_LEN: usize = 64;
/// The header's magic.
pub const MAGIC: &[u8; 4] = b"LYNX";

/// Which way the cartridge asks the screen to be turned.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Rotation {
    /// Not rotated.
    None,
    /// Rotated left.
    Left,
    /// Rotated right.
    Right,
    /// A value the format does not define.
    Unknown(u8),
}

impl Rotation {
    /// The name used in reports.
    pub fn name(self) -> String {
        match self {
            Rotation::None => "none".into(),
            Rotation::Left => "left".into(),
            Rotation::Right => "right".into(),
            Rotation::Unknown(v) => format!("unknown({v})"),
        }
    }
}

/// The EEPROM type byte of newer headers; bit 7 marks an SD-card-only title
/// in some dumps, so only the low bits are the type.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Eeprom {
    /// The raw byte.
    pub raw: u8,
}

impl Eeprom {
    /// The EEPROM family in the low three bits: 0 none, 1 93C46, 2 93C56,
    /// 3 93C66, 4 93C76, 5 93C86.
    pub fn kind(self) -> Option<&'static str> {
        match self.raw & 7 {
            0 => None,
            1 => Some("93C46"),
            2 => Some("93C56"),
            3 => Some("93C66"),
            4 => Some("93C76"),
            5 => Some("93C86"),
            _ => Some("unknown"),
        }
    }
}

/// A decoded `.lnx` header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Header {
    /// Bank 0 size in bytes (the header counts 256-byte pages).
    pub bank0: usize,
    /// Bank 1 size in bytes.
    pub bank1: usize,
    /// The header version.
    pub version: u16,
    /// The cartridge name.
    pub name: String,
    /// The manufacturer.
    pub manufacturer: String,
    /// The rotation.
    pub rotation: Rotation,
    /// Whether the audio-in pin is used (byte 59, newer headers).
    pub audin: bool,
    /// The EEPROM byte (byte 60, newer headers).
    pub eeprom: Eeprom,
}

impl Header {
    /// Whether `bytes` start with the `.lnx` magic.
    pub fn is_present(bytes: &[u8]) -> bool {
        bytes.starts_with(MAGIC)
    }

    /// Decode the header.
    ///
    /// # Errors
    ///
    /// The magic is missing or fewer than 64 bytes exist.
    pub fn parse(bytes: &[u8]) -> Result<Header> {
        if !Header::is_present(bytes) {
            return Err(Error::Unsupported("no LYNX magic".into()));
        }
        if bytes.len() < HEADER_LEN {
            return Err(Error::Truncated("LNX header"));
        }
        let u16le = |at: usize| usize::from(u16::from_le_bytes([bytes[at], bytes[at + 1]]));
        let text = |from: usize, to: usize| {
            let raw = &bytes[from..to];
            let end = raw.iter().position(|&b| b == 0).unwrap_or(raw.len());
            String::from_utf8_lossy(&raw[..end]).into_owned()
        };
        Ok(Header {
            bank0: u16le(4) * 256,
            bank1: u16le(6) * 256,
            version: u16le(8) as u16,
            name: text(10, 42),
            manufacturer: text(42, 58),
            rotation: match bytes[58] {
                0 => Rotation::None,
                1 => Rotation::Left,
                2 => Rotation::Right,
                v => Rotation::Unknown(v),
            },
            audin: bytes[59] & 1 != 0,
            eeprom: Eeprom { raw: bytes[60] },
        })
    }
}
