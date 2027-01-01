//! A parsed cartridge image.

use crate::error::{Error, Result};

/// The bank size.
pub const BANK: usize = 0x4000;

/// The largest known cartridge layout, including MAGNUM boards.
pub const MAX_LEN: usize = 32 * BANK;

/// The 65C02 vectors as the console sees them: from the image's last bank,
/// at `0xFFFA-0xFFFF`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Vectors {
    /// `NMI` at `0xFFFA`.
    pub nmi: u16,
    /// `RESET` at `0xFFFC`.
    pub reset: u16,
    /// `IRQ`/`BRK` at `0xFFFE`.
    pub irq: u16,
}

/// An image with its bank layout.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Cartridge {
    /// The image length in bytes.
    pub len: usize,
    /// The number of 16 KiB banks in the image (an image under
    /// 16 KiB counts as one, mirrored).
    pub banks: usize,
    /// The bank fixed at `0xC000`: the image's last.
    pub fixed_bank: usize,
    /// The vectors.
    pub vectors: Vectors,
}

impl Cartridge {
    /// Whether a headerless file has both the cartridge extension and a valid size.
    #[must_use]
    pub fn matches(path: &std::path::Path, len: u64) -> bool {
        path.extension()
            .is_some_and(|e| e.eq_ignore_ascii_case("sv"))
            && Self::check_size(len).is_ok()
    }

    /// Check a cartridge size without reading the image.
    ///
    /// # Errors
    ///
    /// The image cannot hold a vector, exceeds 512 KiB, or is neither whole
    /// banks nor a smaller power of two.
    pub fn check_size(bytes: u64) -> Result<()> {
        let len = usize::try_from(bytes).unwrap_or(usize::MAX);
        if len == 0 {
            return Err(Error::Empty);
        }
        if len > MAX_LEN {
            return Err(Error::TooLarge(len));
        }
        let whole = len.is_multiple_of(BANK);
        if !whole && !((2..BANK).contains(&len) && len.is_power_of_two()) {
            return Err(Error::UnknownSize(len));
        }
        Ok(())
    }

    /// Parse an image.
    ///
    /// # Errors
    ///
    /// The image fails [`Self::check_size`].
    pub fn parse(image: &[u8]) -> Result<Cartridge> {
        let len = image.len();
        Self::check_size(len as u64)?;
        let banks = len.div_ceil(BANK);
        let word = |a: usize| {
            let off = if len >= BANK {
                (len - BANK) + (a - 0xC000)
            } else {
                a % len
            };
            u16::from_le_bytes([image[off], image[off + 1]])
        };
        Ok(Cartridge {
            len,
            banks,
            fixed_bank: banks - 1,
            vectors: Vectors {
                nmi: word(0xFFFA),
                reset: word(0xFFFC),
                irq: word(0xFFFE),
            },
        })
    }

    /// The image offset the CPU reads at `addr` (`0x8000-0xFFFF`) with bank
    /// register value `bank` in the switchable window.
    #[must_use]
    pub fn offset(&self, addr: u16, bank: usize) -> Option<usize> {
        let a = usize::from(addr);
        let b = match a {
            0x8000..=0xBFFF => bank % self.banks,
            0xC000..=0xFFFF => self.fixed_bank,
            _ => return None,
        };
        Some((b * BANK + (a & (BANK - 1))) % self.len)
    }
}
