//! Tell the format of an image from its bytes: signatures first (CRT, G64,
//! TAP, P00, T64), then the D64 sizes, then a PRG as the fallback for
//! anything with a load address. An explicit kind skips the guess.

use crate::crt::Cartridge;
use crate::d64::{D64, Geometry};
use crate::error::{Error, Result};
use crate::g64::{self, G64};
use crate::prg::{P00, P00_MAGIC, Prg};
use crate::t64::T64;
use crate::tap::Tap;

/// The formats the reader knows.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    /// A program file.
    Prg,
    /// A PC64 wrapped file.
    P00,
    /// A tape container.
    T64,
    /// A raw tape.
    Tap,
    /// A sector disk image.
    D64,
    /// A GCR disk image.
    G64,
    /// A cartridge image.
    Crt,
}

impl Kind {
    /// Every kind.
    pub const ALL: [Kind; 7] = [
        Kind::Prg,
        Kind::P00,
        Kind::T64,
        Kind::Tap,
        Kind::D64,
        Kind::G64,
        Kind::Crt,
    ];

    /// The kind's name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Kind::Prg => "prg",
            Kind::P00 => "p00",
            Kind::T64 => "t64",
            Kind::Tap => "tap",
            Kind::D64 => "d64",
            Kind::G64 => "g64",
            Kind::Crt => "crt",
        }
    }

    /// The kind of a name.
    #[must_use]
    pub fn from_name(s: &str) -> Option<Kind> {
        Kind::ALL
            .into_iter()
            .find(|k| k.name().eq_ignore_ascii_case(s))
    }

    /// The kind the bytes have.
    ///
    /// # Errors
    ///
    /// No kind fits.
    pub fn guess(bytes: &[u8]) -> Result<Kind> {
        if bytes.starts_with(crate::crt::MAGIC)
            || crate::crt::OTHER.iter().any(|(m, _)| bytes.starts_with(*m))
        {
            return Ok(Kind::Crt);
        }
        if bytes.starts_with(g64::MAGIC) {
            return Ok(Kind::G64);
        }
        if bytes.starts_with(b"C64-TAPE-RAW") || bytes.starts_with(b"C16-TAPE-RAW") {
            return Ok(Kind::Tap);
        }
        if bytes.starts_with(P00_MAGIC) {
            return Ok(Kind::P00);
        }
        if bytes.len() >= 64 && bytes.starts_with(b"C64") {
            return Ok(Kind::T64);
        }
        if Geometry::from_len(bytes.len()).is_some() {
            return Ok(Kind::D64);
        }
        if bytes.len() >= 2 && bytes.len() <= 0x1_0002 {
            return Ok(Kind::Prg);
        }
        Err(Error::Unknown)
    }
}

/// A read image of any kind.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Image {
    /// A program file.
    Prg(Prg),
    /// A PC64 wrapped file.
    P00(P00),
    /// A tape container.
    T64(T64),
    /// A raw tape.
    Tap(Tap),
    /// A sector disk image.
    D64(D64),
    /// A GCR disk image.
    G64(G64),
    /// A cartridge image.
    Crt(Cartridge),
}

impl Image {
    /// Read `bytes` as `kind`, or as the kind they look like.
    ///
    /// # Errors
    ///
    /// No kind fits, or the chosen reader fails.
    pub fn parse(bytes: &[u8], kind: Option<Kind>) -> Result<Image> {
        Ok(match kind.map_or_else(|| Kind::guess(bytes), Ok)? {
            Kind::Prg => Image::Prg(Prg::parse(bytes)?),
            Kind::P00 => Image::P00(P00::parse(bytes)?),
            Kind::T64 => Image::T64(T64::parse(bytes)?),
            Kind::Tap => Image::Tap(Tap::parse(bytes)?),
            Kind::D64 => Image::D64(D64::parse(bytes)?),
            Kind::G64 => Image::G64(G64::parse(bytes)?),
            Kind::Crt => Image::Crt(Cartridge::parse(bytes)?),
        })
    }

    /// The image's kind.
    #[must_use]
    pub fn kind(&self) -> Kind {
        match self {
            Image::Prg(_) => Kind::Prg,
            Image::P00(_) => Kind::P00,
            Image::T64(_) => Kind::T64,
            Image::Tap(_) => Kind::Tap,
            Image::D64(_) => Kind::D64,
            Image::G64(_) => Kind::G64,
            Image::Crt(_) => Kind::Crt,
        }
    }

    /// The program the image starts, when it holds one directly: the PRG,
    /// the wrapped file, the first tape file or the first disk PRG.
    ///
    /// # Errors
    ///
    /// The container's program cannot be read.
    pub fn program(&self) -> Result<Option<Prg>> {
        Ok(match self {
            Image::Prg(p) => Some(p.clone()),
            Image::P00(p) => Some(p.prg()?),
            Image::T64(t) => t.entries.first().map(crate::t64::Entry::prg),
            Image::D64(d) => Some(d.first_prg()?.1),
            Image::Tap(_) | Image::G64(_) | Image::Crt(_) => None,
        })
    }
}
