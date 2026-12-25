//! Tell the format of an image: signatures first (ATR `$0296`, `CART`,
//! `AT8X`, `FUJI`, the `$FFFF` binary marker), then the file extension,
//! then the XFD sizes, then a raw ROM for a ROM-sized file. An explicit
//! kind skips the guess.

use crate::atr::{self, Disk};
use crate::atx::{self, Atx};
use crate::car::{self, Car, Rom};
use crate::cas::Cas;
use crate::error::{Error, Result};
use crate::xex::{self, Xex};

/// The formats the reader knows.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    /// An ATR disk.
    Atr,
    /// An XFD disk: sectors with no header.
    Xfd,
    /// An ATX (VAPI) disk.
    Atx,
    /// A binary load file.
    Xex,
    /// A CAS tape.
    Cas,
    /// A CAR cartridge.
    Car,
    /// A raw cartridge ROM.
    Rom,
}

impl Kind {
    /// Every kind.
    pub const ALL: [Kind; 7] = [
        Kind::Atr,
        Kind::Xfd,
        Kind::Atx,
        Kind::Xex,
        Kind::Cas,
        Kind::Car,
        Kind::Rom,
    ];

    /// The kind's name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Kind::Atr => "atr",
            Kind::Xfd => "xfd",
            Kind::Atx => "atx",
            Kind::Xex => "xex",
            Kind::Cas => "cas",
            Kind::Car => "car",
            Kind::Rom => "rom",
        }
    }

    /// The kind of a name.
    #[must_use]
    pub fn from_name(s: &str) -> Option<Kind> {
        Kind::ALL
            .into_iter()
            .find(|k| k.name().eq_ignore_ascii_case(s))
    }

    /// The kind a file extension suggests.
    #[must_use]
    pub fn from_extension(ext: &str) -> Option<Kind> {
        match ext.to_ascii_lowercase().as_str() {
            "atr" => Some(Kind::Atr),
            "xfd" => Some(Kind::Xfd),
            "atx" => Some(Kind::Atx),
            "xex" | "com" | "exe" | "obx" => Some(Kind::Xex),
            "cas" => Some(Kind::Cas),
            "car" => Some(Kind::Car),
            "rom" | "bin" => Some(Kind::Rom),
            _ => None,
        }
    }

    /// The kind the bytes have, with `ext` (the file extension) as a hint
    /// when no signature decides.
    ///
    /// # Errors
    ///
    /// No kind fits.
    pub fn guess(bytes: &[u8], ext: Option<&str>) -> Result<Kind> {
        if bytes.starts_with(&atr::MAGIC) && bytes.len() >= atr::HEADER_LEN {
            return Ok(Kind::Atr);
        }
        if bytes.starts_with(car::MAGIC) {
            return Ok(Kind::Car);
        }
        if bytes.starts_with(atx::MAGIC) {
            return Ok(Kind::Atx);
        }
        if bytes.starts_with(b"FUJI") {
            return Ok(Kind::Cas);
        }
        if bytes.starts_with(&xex::MARKER) {
            return Ok(Kind::Xex);
        }
        if let Some(k) = ext.and_then(Kind::from_extension) {
            return Ok(k);
        }
        if atr::XFD_SIZES.iter().any(|(n, _)| *n == bytes.len()) {
            return Ok(Kind::Xfd);
        }
        if car::TYPES.iter().any(|t| t.len() == bytes.len()) {
            return Ok(Kind::Rom);
        }
        Err(Error::Unknown)
    }
}

/// A read image of any kind.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Image {
    /// An ATR or XFD disk.
    Disk(Disk),
    /// An ATX disk.
    Atx(Atx),
    /// A binary load file.
    Xex(Xex),
    /// A tape.
    Cas(Cas),
    /// A CAR cartridge.
    Car(Car),
    /// A raw ROM.
    Rom(Rom),
}

impl Image {
    /// Read `bytes` as `kind`, or as the kind they look like.
    ///
    /// # Errors
    ///
    /// No kind fits, or the chosen reader fails.
    pub fn parse(bytes: &[u8], kind: Option<Kind>, ext: Option<&str>) -> Result<(Kind, Image)> {
        let kind = match kind {
            Some(k) => k,
            None => Kind::guess(bytes, ext)?,
        };
        let img = match kind {
            Kind::Atr => Image::Disk(Disk::parse_atr(bytes)?),
            Kind::Xfd => Image::Disk(Disk::parse_xfd(bytes)?),
            Kind::Atx => Image::Atx(Atx::parse(bytes)?),
            Kind::Xex => Image::Xex(Xex::parse(bytes)?),
            Kind::Cas => Image::Cas(Cas::parse(bytes)?),
            Kind::Car => Image::Car(Car::parse(bytes)?),
            Kind::Rom => Image::Rom(Rom::guess(bytes, None)?),
        };
        Ok((kind, img))
    }
}
