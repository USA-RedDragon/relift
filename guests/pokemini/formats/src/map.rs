//! The bus map of the Pokémon Mini and where cartridge bytes appear on it.
//!
//! The cartridge decodes 21 address bits and its offset 0 is bus address 0,
//! so the BIOS, RAM and I/O registers cover its first `$2100` bytes; those
//! bytes are reached only through mirrors. An image smaller than the bus
//! repeats every power of two at or above its size.

use crate::error::{Error, Result};

/// The end of the BIOS ROM.
pub const BIOS_END: u32 = 0x1000;
/// The end of RAM.
pub const RAM_END: u32 = 0x2000;
/// The end of the I/O registers.
pub const IO_END: u32 = 0x2100;
/// The end of the cartridge window.
pub const CART_END: u32 = 0x20_0000;
/// The largest image the bus reaches.
pub const MAX: usize = CART_END as usize;

/// What answers at a bus address.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Region {
    /// The 4 KiB BIOS ROM at `$0000`.
    Bios,
    /// The 4 KiB RAM at `$1000`, frame buffer at its start.
    Ram,
    /// The 256 I/O registers at `$2000`.
    Io,
    /// The cartridge, with the image offset it reads.
    Cart(u32),
    /// Above the 21-bit cartridge window: open bus.
    Open,
}

/// The size of an image and how it mirrors.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Layout {
    /// Image size in bytes.
    pub bytes: usize,
    /// The power of two the image repeats at, at least its size.
    pub span: usize,
}

impl Layout {
    /// The layout of an image of `len` bytes.
    ///
    /// # Errors
    ///
    /// `len` ends before the header or is larger than the bus.
    pub fn of(len: usize) -> Result<Layout> {
        if len < crate::header::END as usize {
            return Err(Error::TooShort(len));
        }
        if len > MAX {
            return Err(Error::TooLarge(len));
        }
        Ok(Layout {
            bytes: len,
            span: len.next_power_of_two(),
        })
    }

    /// What answers at bus address `addr` (24 bits).
    #[must_use]
    pub fn region(&self, addr: u32) -> Region {
        let addr = addr & 0x00FF_FFFF;
        if addr < BIOS_END {
            Region::Bios
        } else if addr < RAM_END {
            Region::Ram
        } else if addr < IO_END {
            Region::Io
        } else if addr < CART_END {
            Region::Cart(self.offset(addr))
        } else {
            Region::Open
        }
    }

    /// The image offset a cartridge address reads, after mirroring.
    #[must_use]
    pub fn offset(&self, addr: u32) -> u32 {
        addr & (CART_END - 1) & (self.span as u32 - 1)
    }

    /// The byte a cartridge address reads, or `0xFF` past the end of an
    /// image that is not a power of two.
    #[must_use]
    pub fn read(&self, image: &[u8], addr: u32) -> u8 {
        image
            .get(self.offset(addr) as usize)
            .copied()
            .unwrap_or(0xFF)
    }
}
