//! Whole-image reading: header, size and banking.

use crate::error::{Error, Result};
use crate::header::Header;

/// The cartridge window: 0x0000-0x7FFF.
pub const WINDOW: usize = 0x8000;

/// How the image maps into the cartridge window.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Banking {
    /// Up to 32 KiB at 0x0000, the rest of the window open bus.
    Plain,
    /// 64 KiB: two 32 KiB banks, VIA PB6 selects which one the window shows.
    Pb6,
}

impl Banking {
    /// The name used in reports.
    pub fn name(self) -> &'static str {
        match self {
            Banking::Plain => "plain",
            Banking::Pb6 => "pb6",
        }
    }
}

/// A read image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Cartridge {
    /// The image length in bytes.
    pub len: usize,
    /// How the image maps.
    pub banking: Banking,
    /// The header of each bank, in bank order (one for a plain image). The
    /// executive reads the bank PB6 selects at reset.
    pub headers: Vec<Header>,
}

impl Cartridge {
    /// Read an image.
    ///
    /// # Errors
    ///
    /// The image is empty, larger than 64 KiB, between 32 and 64 KiB, or has
    /// no valid header in its first bank.
    pub fn parse(bytes: &[u8]) -> Result<Cartridge> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        let banking = match bytes.len() {
            n if n <= WINDOW => Banking::Plain,
            n if n == 2 * WINDOW => Banking::Pb6,
            n => {
                return Err(Error::Unsupported(format!(
                    "{n} bytes: a cartridge is at most 32 KiB, or 64 KiB in two PB6 banks"
                )));
            }
        };
        let mut headers = vec![Header::parse(bytes)?];
        if banking == Banking::Pb6
            && let Ok(h) = Header::parse(&bytes[WINDOW..])
        {
            headers.push(h);
        }
        Ok(Cartridge {
            len: bytes.len(),
            banking,
            headers,
        })
    }
}
