//! Sector layouts: a plain image of 2048-byte blocks, or raw Mode 1
//! sectors of 2352 bytes with the user data after a 16-byte prefix.

use crate::error::{Error, Result};

/// The user data bytes of a block.
pub const BLOCK: usize = 2048;
/// The bytes of a raw sector.
pub const RAW_SECTOR: usize = 2352;
/// The prefix of a raw Mode 1 sector: 12 sync bytes and a 4-byte header.
pub const RAW_PREFIX: usize = 16;
/// The sync pattern that opens every raw sector.
pub const SYNC: [u8; 12] = [0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0];

/// How an image stores its blocks.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SectorLayout {
    /// 2048 bytes per block, nothing else.
    Cooked,
    /// 2352 bytes per sector, Mode 1, data at offset 16.
    RawMode1,
}

impl SectorLayout {
    /// A short name for reports.
    pub fn name(self) -> &'static str {
        match self {
            SectorLayout::Cooked => "2048",
            SectorLayout::RawMode1 => "2352",
        }
    }
}

/// An image as a sequence of 2048-byte blocks.
#[derive(Debug, Clone, Copy)]
pub struct Image<'a> {
    bytes: &'a [u8],
    layout: SectorLayout,
}

impl<'a> Image<'a> {
    /// Detect the layout of `bytes`: raw when the length is a multiple of
    /// 2352 and the first sector opens with the sync pattern, otherwise
    /// plain when the length is a multiple of 2048.
    ///
    /// # Errors
    ///
    /// [`Error::TooShort`] for an empty image, [`Error::BadImageSize`] when
    /// neither layout fits.
    pub fn new(bytes: &'a [u8]) -> Result<Self> {
        if bytes.is_empty() {
            return Err(Error::TooShort(0));
        }
        let raw = bytes.len().is_multiple_of(RAW_SECTOR) && bytes.starts_with(&SYNC);
        let layout = if raw {
            SectorLayout::RawMode1
        } else if bytes.len().is_multiple_of(BLOCK) {
            SectorLayout::Cooked
        } else {
            return Err(Error::BadImageSize(bytes.len()));
        };
        if layout == SectorLayout::RawMode1 && bytes[15] != 1 {
            return Err(Error::UnsupportedMode(bytes[15]));
        }
        Ok(Self { bytes, layout })
    }

    /// The layout found.
    pub fn layout(&self) -> SectorLayout {
        self.layout
    }

    /// The number of blocks.
    pub fn blocks(&self) -> usize {
        match self.layout {
            SectorLayout::Cooked => self.bytes.len() / BLOCK,
            SectorLayout::RawMode1 => self.bytes.len() / RAW_SECTOR,
        }
    }

    /// The 2048 data bytes of block `n`, if it is in the image.
    pub fn block(&self, n: u32) -> Option<&'a [u8]> {
        let n = usize::try_from(n).ok()?;
        if n >= self.blocks() {
            return None;
        }
        let start = match self.layout {
            SectorLayout::Cooked => n * BLOCK,
            SectorLayout::RawMode1 => n * RAW_SECTOR + RAW_PREFIX,
        };
        self.bytes.get(start..start + BLOCK)
    }
}
