//! Whole-image detection.

use crate::abs::Abs;
use crate::coff::Coff;
use crate::error::{Error, Result};

/// Where cartridge ROM appears in the console's address space.
pub const ROM_BASE: u32 = 0x80_0000;
/// The conventional ROM entry: the first 8 KiB hold the header area.
pub const ROM_ENTRY: u32 = 0x80_2000;
/// The largest cartridge ROM: `$800000` to `$DFFFFF`.
pub const ROM_MAX: usize = 0x60_0000;
/// The offset of the header area string in a cartridge ROM.
pub const HEADER_AT: usize = 0x400;
/// The header area's marker.
pub const HEADER_MARKER: &[u8] = b"ATARI APPROVED DATA HEADER ATRI";

/// What the image is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// A cartridge ROM image.
    Rom,
    /// A DRI ABS executable.
    Abs,
    /// A COFF executable.
    Coff,
    /// A raw binary with a load address given by the caller.
    Raw,
}

impl Kind {
    /// The name used in reports.
    pub fn name(self) -> &'static str {
        match self {
            Kind::Rom => "rom",
            Kind::Abs => "abs",
            Kind::Coff => "coff",
            Kind::Raw => "raw",
        }
    }
}

/// Cartridge ROM facts.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Rom {
    /// The load address.
    pub base: u32,
    /// The entry address.
    pub entry: u32,
    /// The image length.
    pub len: usize,
    /// Whether the header marker is at `$400`.
    pub header_marker: bool,
}

/// A read image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Image {
    /// What the image is.
    pub kind: Kind,
    /// Cartridge facts (ROM only).
    pub rom: Option<Rom>,
    /// The ABS header, if any.
    pub abs: Option<Abs>,
    /// The COFF headers, if any.
    pub coff: Option<Coff>,
    /// The load address (raw only).
    pub raw_load: Option<u32>,
    /// The address execution starts at, when the format says.
    pub entry: Option<u32>,
}

impl Image {
    /// Read an image; `ext` is the lower-case file extension and `load` the
    /// load address for a raw binary.
    ///
    /// # Errors
    ///
    /// The image is empty, truncated, too large for the cartridge window, or
    /// of an unknown layout.
    pub fn parse(bytes: &[u8], ext: Option<&str>, load: Option<u32>) -> Result<Image> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        let blank = Image {
            kind: Kind::Raw,
            rom: None,
            abs: None,
            coff: None,
            raw_load: None,
            entry: None,
        };
        if Abs::is_present(bytes) {
            let a = Abs::parse(bytes)?;
            return Ok(Image {
                kind: Kind::Abs,
                entry: Some(a.text_start),
                abs: Some(a),
                ..blank
            });
        }
        if Coff::is_present(bytes) {
            let c = Coff::parse(bytes)?;
            return Ok(Image {
                kind: Kind::Coff,
                entry: c.entry,
                coff: Some(c),
                ..blank
            });
        }
        if matches!(ext, Some("j64" | "rom")) {
            if bytes.len() > ROM_MAX {
                return Err(Error::Unsupported(format!(
                    "{} bytes does not fit the 6 MiB cartridge window",
                    bytes.len()
                )));
            }
            let marker = bytes
                .get(HEADER_AT..HEADER_AT + HEADER_MARKER.len())
                .is_some_and(|m| m == HEADER_MARKER);
            return Ok(Image {
                kind: Kind::Rom,
                entry: Some(ROM_ENTRY),
                rom: Some(Rom {
                    base: ROM_BASE,
                    entry: ROM_ENTRY,
                    len: bytes.len(),
                    header_marker: marker,
                }),
                ..blank
            });
        }
        match load {
            Some(l) => Ok(Image {
                raw_load: Some(l),
                entry: Some(l),
                ..blank
            }),
            None => Err(Error::Unsupported(
                "not an ABS or COFF file or a .j64/.rom cartridge; a raw binary needs a load address"
                    .into(),
            )),
        }
    }
}
