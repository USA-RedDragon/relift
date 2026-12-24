//! Whole-image detection: `.lnx`, headerless, or BLL.

use crate::bll::{self, Bll};
use crate::error::{Error, Result};
use crate::lnx::{self, Header};

/// The size of the encrypted loader block that is located and never read:
/// the boot ROM takes its blocks from the start of bank 0, and at most 256
/// bytes of it.
pub const LOADER_BLOCK: usize = 256;

/// What the image is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// A `.lnx` file with its 64-byte header.
    Lnx,
    /// A bare cartridge image sized as a bank.
    Headerless,
    /// A BLL homebrew program.
    Bll,
}

impl Kind {
    /// The name used in reports.
    pub fn name(self) -> &'static str {
        match self {
            Kind::Lnx => "lnx",
            Kind::Headerless => "headerless",
            Kind::Bll => "bll",
        }
    }
}

/// A byte range of the image.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Region {
    /// The first byte, from the start of the image file.
    pub offset: usize,
    /// The length.
    pub len: usize,
}

/// A read image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Cartridge {
    /// What the image is.
    pub kind: Kind,
    /// The `.lnx` header, if any.
    pub header: Option<Header>,
    /// The BLL header, if any.
    pub bll: Option<Bll>,
    /// Bank 0 and bank 1 contents (cartridge kinds only).
    pub banks: [Region; 2],
    /// The encrypted loader block at the start of bank 0, located only
    /// (cartridge kinds only).
    pub encrypted_loader: Option<Region>,
    /// The BLL program data (BLL only).
    pub program: Option<Region>,
}

/// The bank size a headerless image of `len` bytes is read as: the whole
/// image as bank 0 when its size is a power of two from 128 KiB to 512 KiB.
fn headerless_bank(len: usize) -> Option<usize> {
    (len.is_power_of_two() && (0x20000..=0x80000).contains(&len)).then_some(len)
}

impl Cartridge {
    /// Read an image; `ext` is the lower-case file extension, if known.
    ///
    /// # Errors
    ///
    /// The image is empty, truncated, or neither a `.lnx` file, a BLL program
    /// nor a power-of-two cartridge dump.
    pub fn parse(bytes: &[u8], ext: Option<&str>) -> Result<Cartridge> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        if Header::is_present(bytes) {
            let h = Header::parse(bytes)?;
            let b0 = Region {
                offset: lnx::HEADER_LEN,
                len: h.bank0.min(bytes.len() - lnx::HEADER_LEN),
            };
            let b1 = Region {
                offset: lnx::HEADER_LEN + h.bank0,
                len: h
                    .bank1
                    .min(bytes.len().saturating_sub(lnx::HEADER_LEN + h.bank0)),
            };
            return Ok(Cartridge::cart(Kind::Lnx, Some(h), [b0, b1]));
        }
        if Bll::is_present(bytes) {
            let b = Bll::parse(bytes)?;
            return Ok(Cartridge {
                kind: Kind::Bll,
                header: None,
                bll: Some(b),
                banks: [Region { offset: 0, len: 0 }; 2],
                encrypted_loader: None,
                program: Some(Region {
                    offset: bll::HEADER_LEN,
                    len: b.payload,
                }),
            });
        }
        match headerless_bank(bytes.len()) {
            Some(n) => Ok(Cartridge::cart(
                Kind::Headerless,
                None,
                [Region { offset: 0, len: n }, Region { offset: n, len: 0 }],
            )),
            None => Err(Error::Unsupported(format!(
                "{} bytes is not a .lnx file, a BLL program or a 128, 256 or 512 KiB cartridge dump{}",
                bytes.len(),
                ext.map_or(String::new(), |e| format!(" (extension .{e})"))
            ))),
        }
    }

    fn cart(kind: Kind, header: Option<Header>, banks: [Region; 2]) -> Cartridge {
        let loader = Region {
            offset: banks[0].offset,
            len: banks[0].len.min(LOADER_BLOCK),
        };
        Cartridge {
            kind,
            header,
            bll: None,
            banks,
            encrypted_loader: Some(loader).filter(|r| r.len > 0),
            program: None,
        }
    }
}
