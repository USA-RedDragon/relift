//! The `$100-$1FF` header.

use crate::error::{Error, Result};
use crate::region::RegionField;
use crate::system::SystemString;

/// Where the header starts.
pub const OFFSET: usize = 0x100;
/// The size of the vectors and the header.
pub const END: usize = 0x200;

/// The second byte of an EEPROM descriptor (`$20` for RAM).
const EEPROM_MARK: u8 = 0x40;

/// How the cartridge's extra RAM is wired to the data bus.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RamWidth {
    /// Both bytes of a word (type `$A0`, `$E0`).
    Word,
    /// Even addresses only (type `$B0`, `$F0`).
    Even,
    /// Odd addresses only (type `$B8`, `$F8`).
    Odd,
}

impl RamWidth {
    /// A short lowercase name, stable for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            RamWidth::Word => "16-bit",
            RamWidth::Even => "8-bit even",
            RamWidth::Odd => "8-bit odd",
        }
    }
}

/// The `RA` descriptor of the extra memory field.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RamDesc {
    /// The type byte at `$1B2`.
    pub type_byte: u8,
    /// The byte after it at `$1B3`.
    pub mark: u8,
    /// The memory keeps its data when the console is off.
    pub saves: bool,
    /// How it is wired, for SRAM and FRAM.
    pub width: RamWidth,
    /// The descriptor says EEPROM (second byte `$40`, or type `$E8`).
    pub eeprom: bool,
    /// The first address.
    pub start: u32,
    /// The last address.
    pub end: u32,
    /// The bytes of storage the range holds, if the range is sensible.
    pub size_bytes: Option<u32>,
}

/// What the extra memory field says.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ExtraMemory {
    /// Blank (spaces or zeros).
    None,
    /// An `RA` descriptor.
    Ram(RamDesc),
    /// Anything else; the twelve bytes as text.
    Unknown(String),
}

impl RamDesc {
    fn parse(f: &[u8]) -> Option<RamDesc> {
        if f.len() < 12 || &f[..2] != b"RA" {
            return None;
        }
        let t = f[2];
        if t & 0x80 == 0 {
            return None;
        }
        let eeprom = f[3] == EEPROM_MARK || t & 0x18 == 0x08;
        let width = match t & 0x18 {
            0x10 => RamWidth::Even,
            0x18 => RamWidth::Odd,
            _ => RamWidth::Word,
        };
        let start = be32(&f[4..8]);
        let end = be32(&f[8..12]);
        let span = end.checked_sub(start).map(|d| d + 1);
        let size_bytes = span.filter(|&s| s > 0).map(|s| match width {
            RamWidth::Word => s,
            _ if eeprom => s,
            _ => s.div_ceil(2),
        });
        Some(RamDesc {
            type_byte: t,
            mark: f[3],
            saves: t & 0x40 != 0,
            width,
            eeprom,
            start,
            end,
            size_bytes,
        })
    }

    /// Whether the range starts inside the `$200000-$3FFFFF` window that
    /// the SRAM toggle `$A130F1` maps over the upper cartridge space.
    #[must_use]
    pub fn in_sram_window(&self) -> bool {
        (0x20_0000..0x40_0000).contains(&self.start)
    }
}

/// The decoded header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Header {
    /// `$100`, trailing padding removed.
    pub system_type: String,
    /// The class of the system type.
    pub system_string: SystemString,
    /// `$110`.
    pub copyright: String,
    /// The publisher part of `(C)XXXX YYYY.ZZZ`, when the field has that form.
    pub publisher: Option<String>,
    /// The year part, when the field has that form.
    pub year: Option<String>,
    /// The month part, when the field has that form.
    pub month: Option<String>,
    /// `$120`, domestic title.
    pub domestic_title: String,
    /// `$150`, overseas title.
    pub overseas_title: String,
    /// `$180`, the 14 bytes of the serial number.
    pub serial: String,
    /// `XX` of `XX YYYYYYYY-ZZ`, when the field has that form.
    pub software_type: Option<String>,
    /// `YYYYYYYY` of the serial.
    pub serial_number: Option<String>,
    /// `ZZ` of the serial.
    pub revision: Option<String>,
    /// `$18E`.
    pub checksum: u16,
    /// The sum of the words from `$200` to the end of the ROM.
    pub computed_checksum: u16,
    /// The two agree.
    pub checksum_ok: bool,
    /// `$190`, as the letters it holds.
    pub devices: String,
    /// `$1A0`.
    pub rom_start: u32,
    /// `$1A4`.
    pub rom_end: u32,
    /// `$1A8`.
    pub ram_start: u32,
    /// `$1AC`.
    pub ram_end: u32,
    /// `$1B0`.
    pub extra_memory: ExtraMemory,
    /// `$1BC`, when the modem field is not blank.
    pub modem: Option<String>,
    /// `$1F0`.
    pub region: RegionField,
}

/// The name of a device support letter.
#[must_use]
pub fn device_name(c: char) -> &'static str {
    match c {
        'J' => "3-button controller",
        '6' => "6-button controller",
        '0' => "Master System controller",
        'A' => "analog joystick",
        '4' => "multitap",
        'G' => "lightgun",
        'L' => "activator",
        'M' => "mouse",
        'B' => "trackball",
        'T' => "tablet",
        'V' => "paddle",
        'K' => "keyboard or keypad",
        'R' => "RS-232",
        'P' => "printer",
        'C' => "CD-ROM",
        'F' => "floppy drive",
        'D' => "download",
        _ => "unknown",
    }
}

pub(crate) fn be32(b: &[u8]) -> u32 {
    u32::from_be_bytes([b[0], b[1], b[2], b[3]])
}

/// A field as text: printable ASCII kept, other bytes as `?`, padding spaces
/// and zeros removed at both ends.
#[must_use]
pub fn text(b: &[u8]) -> String {
    let s: String = b
        .iter()
        .map(|&c| {
            if (0x20..0x7F).contains(&c) {
                c as char
            } else if c == 0 {
                ' '
            } else {
                '?'
            }
        })
        .collect();
    s.trim().to_string()
}

/// The sum of the big-endian words of `rom` from `$200`; an odd last byte
/// counts as the high half of a word.
#[must_use]
pub fn compute_checksum(rom: &[u8]) -> u16 {
    let body = rom.get(END..).unwrap_or(&[]);
    let mut sum = 0u16;
    for w in body.chunks(2) {
        let hi = u16::from(w[0]);
        let lo = u16::from(*w.get(1).unwrap_or(&0));
        sum = sum.wrapping_add((hi << 8) | lo);
    }
    sum
}

fn copyright_parts(f: &[u8]) -> (Option<String>, Option<String>, Option<String>) {
    if f.len() == 16
        && &f[..3] == b"(C)"
        && f[7] == b' '
        && f[12] == b'.'
        && f[8..12].iter().all(u8::is_ascii_digit)
    {
        (
            Some(text(&f[3..7])),
            Some(text(&f[8..12])),
            Some(text(&f[13..16])),
        )
    } else {
        (None, None, None)
    }
}

fn serial_parts(f: &[u8]) -> (Option<String>, Option<String>, Option<String>) {
    if f.len() == 14 && f[2] == b' ' && f[11] == b'-' {
        (
            Some(text(&f[..2])),
            Some(text(&f[3..11])),
            Some(text(&f[12..14])),
        )
    } else {
        (None, None, None)
    }
}

impl Header {
    /// Decode the header of `rom`.
    ///
    /// # Errors
    ///
    /// The ROM has no bytes, or fewer than the 512 of the vectors and the
    /// header.
    pub fn parse(rom: &[u8]) -> Result<Header> {
        if rom.is_empty() {
            return Err(Error::Empty);
        }
        if rom.len() < END {
            return Err(Error::TooShort(rom.len()));
        }
        let at = |o: usize, n: usize| &rom[o..o + n];
        let system_type = text(at(0x100, 16));
        let (publisher, year, month) = copyright_parts(at(0x110, 16));
        let (software_type, serial_number, revision) = serial_parts(at(0x180, 14));
        let checksum = u16::from_be_bytes([rom[0x18E], rom[0x18F]]);
        let computed_checksum = compute_checksum(rom);
        let extra = at(0x1B0, 12);
        let extra_memory = if let Some(d) = RamDesc::parse(extra) {
            ExtraMemory::Ram(d)
        } else if extra.iter().all(|&c| c == b' ' || c == 0) {
            ExtraMemory::None
        } else {
            ExtraMemory::Unknown(text(extra))
        };
        let modem = text(at(0x1BC, 12));
        Ok(Header {
            system_string: SystemString::classify(&system_type),
            system_type,
            copyright: text(at(0x110, 16)),
            publisher,
            year,
            month,
            domestic_title: text(at(0x120, 48)),
            overseas_title: text(at(0x150, 48)),
            serial: text(at(0x180, 14)),
            software_type,
            serial_number,
            revision,
            checksum,
            computed_checksum,
            checksum_ok: checksum == computed_checksum,
            devices: text(at(0x190, 16)).replace(' ', ""),
            rom_start: be32(at(0x1A0, 4)),
            rom_end: be32(at(0x1A4, 4)),
            ram_start: be32(at(0x1A8, 4)),
            ram_end: be32(at(0x1AC, 4)),
            extra_memory,
            modem: if modem.is_empty() { None } else { Some(modem) },
            region: RegionField::parse(at(0x1F0, 3)),
        })
    }

    /// The RAM descriptor, when the extra memory field has one.
    #[must_use]
    pub fn ram(&self) -> Option<&RamDesc> {
        match &self.extra_memory {
            ExtraMemory::Ram(d) => Some(d),
            _ => None,
        }
    }

    /// The modem field names a supported modem (`MO...`).
    #[must_use]
    pub fn modem_supported(&self) -> bool {
        self.modem.as_deref().is_some_and(|m| m.starts_with("MO"))
    }
}
