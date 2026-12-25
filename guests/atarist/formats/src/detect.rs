//! Tell the inputs apart by their content: a GEMDOS executable, a cartridge
//! magic, a TOS ROM, and last a FAT12 volume by its boot sector.

use crate::error::{Error, Result, be16, be32};
use crate::prg::Program;
use crate::rom::{self, Cartridge, TosHeader};
use crate::sectors::Volume;

/// What an input is.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    /// A FAT12 volume: a floppy's sectors in order with a boot sector.
    Volume,
    /// A GEMDOS executable.
    Program,
    /// A cartridge image.
    Cartridge,
    /// A TOS ROM image.
    Tos,
}

impl Kind {
    /// The short name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Kind::Volume => "volume",
            Kind::Program => "prg",
            Kind::Cartridge => "cartridge",
            Kind::Tos => "tos",
        }
    }
}

/// A parsed input.
#[derive(Debug, Clone)]
pub enum Image<'a> {
    /// A FAT12 volume.
    Volume(Volume<'a>),
    /// A GEMDOS executable.
    Program(Program),
    /// A cartridge.
    Cartridge(Cartridge),
    /// A TOS ROM.
    Tos(TosHeader),
}

/// The kind of `b`, from content alone.
///
/// # Errors
///
/// The input is empty or matches nothing.
pub fn kind(b: &[u8]) -> Result<Kind> {
    if b.is_empty() {
        return Err(Error::Empty);
    }
    if b.len() >= 2 && be16(b, 0) == crate::prg::MAGIC {
        return Ok(Kind::Program);
    }
    let cart_at = match b.len() {
        n if n == rom::CART_SIZE => Some(0),
        n if n == rom::CART_SIZE + 4 => Some(4),
        _ => None,
    };
    if let Some(at) = cart_at
        && matches!(be32(b, at), rom::CART_APPLICATION | rom::CART_DIAGNOSTIC)
    {
        return Ok(Kind::Cartridge);
    }
    if rom::tos(b).is_ok() {
        return Ok(Kind::Tos);
    }
    if Volume::new(b).is_ok() {
        return Ok(Kind::Volume);
    }
    if cart_at.is_some() {
        return Ok(Kind::Cartridge);
    }
    Err(Error::Unrecognised)
}

/// Parse `b` as `kind`, or as what [`kind`] finds.
///
/// # Errors
///
/// The input does not parse as that kind.
pub fn parse(b: &[u8], kind_override: Option<Kind>) -> Result<Image<'_>> {
    let k = match kind_override {
        Some(k) => k,
        None => kind(b)?,
    };
    Ok(match k {
        Kind::Volume => Image::Volume(Volume::new(b)?),
        Kind::Program => Image::Program(Program::parse(b)?),
        Kind::Cartridge => Image::Cartridge(rom::cartridge(b)?),
        Kind::Tos => Image::Tos(rom::tos(b)?),
    })
}
