//! The ROM as the CPU sees it and the machine's address map.

use relift_ir::{AddrClass, IoMap, IoRange};

/// The ROM window.
pub const ROM: u32 = 0x0700_0000;
/// Its size: the image repeats through it.
pub const ROM_WINDOW: u32 = 0x0100_0000;
/// Work RAM.
pub const WRAM: u32 = 0x0500_0000;
/// Work RAM's size.
pub const WRAM_SIZE: u32 = 0x1_0000;
/// The VIP memory lifted code reaches without a call.
pub const VRAM_PLAIN: u32 = 0x4_0000;
/// The reset address.
pub const RESET: u32 = 0xFFFF_FFF0;
/// The stack an interrupt handler root starts with: in the cartridge
/// expansion area, which no code uses, so its bytes are the path's own.
pub const ROOT_STACK: u32 = 0x0400_8000;

/// The address bits the CPU decodes.
const DECODED: u32 = 0x07FF_FFFF;

/// The address map of the console: VIP memory below its registers' page and
/// the first 64 KiB of work RAM are memory, the ROM window reads as memory
/// and writes to a device (it is read only), and everything else, mirrors
/// included, is a device the runtime serves (`runtime/guests/vb`).
#[must_use]
pub fn io_map() -> IoMap {
    let r = |first: u64, last: u64, read: AddrClass, write: AddrClass| IoRange {
        first,
        last,
        read,
        write,
    };
    IoMap {
        ranges: vec![
            r(
                0,
                u64::from(VRAM_PLAIN) - 1,
                AddrClass::Memory,
                AddrClass::Memory,
            ),
            r(
                u64::from(WRAM),
                u64::from(WRAM + WRAM_SIZE) - 1,
                AddrClass::Memory,
                AddrClass::Memory,
            ),
            r(
                u64::from(ROM),
                u64::from(ROM + ROM_WINDOW) - 1,
                AddrClass::Memory,
                AddrClass::Device,
            ),
        ],
        default: AddrClass::Device,
    }
}

/// The vector slots besides reset, in address order: the five interrupt
/// sources and the exceptions (`relift_vb_formats::header::VECTORS`).
#[must_use]
pub fn vector_roots() -> Vec<u32> {
    let mut v: Vec<u32> = (0..5).map(|l| 0xFFFF_FE00 + 16 * l).collect();
    v.extend([
        0xFFFF_FF60,
        0xFFFF_FF80,
        0xFFFF_FF90,
        0xFFFF_FFA0,
        0xFFFF_FFB0,
        0xFFFF_FFC0,
        0xFFFF_FFD0,
    ]);
    v
}

/// A cartridge image.
#[derive(Clone, Copy, Debug)]
pub struct Image<'a> {
    rom: &'a [u8],
}

impl<'a> Image<'a> {
    /// The image `rom`: a power of two of at most 16 MiB (anything else
    /// reads as no ROM).
    #[must_use]
    pub fn new(rom: &'a [u8]) -> Image<'a> {
        let ok = rom.len().is_power_of_two() && rom.len() <= ROM_WINDOW as usize;
        Image {
            rom: if ok { rom } else { &[] },
        }
    }

    /// The image.
    #[must_use]
    pub fn rom(&self) -> &'a [u8] {
        self.rom
    }

    /// Whether the CPU reads the ROM at `addr`.
    #[must_use]
    pub fn in_rom(addr: u32) -> bool {
        addr & DECODED >= ROM
    }

    /// Whether `addr` is work RAM or one of its mirrors.
    #[must_use]
    pub fn in_wram(addr: u32) -> bool {
        (addr & DECODED) >> 24 == 5
    }

    /// The image offset the CPU reads at `addr`, when it reads the ROM.
    #[must_use]
    pub fn offset(&self, addr: u32) -> Option<usize> {
        (Self::in_rom(addr) && !self.rom.is_empty()).then(|| addr as usize & (self.rom.len() - 1))
    }

    /// The ROM byte at `addr`.
    #[must_use]
    pub fn byte(&self, addr: u32) -> Option<u8> {
        self.offset(addr).map(|o| self.rom[o])
    }

    /// The four bytes at `addr` (wrapping inside the image), for lifting.
    #[must_use]
    pub fn fetch(&self, addr: u32) -> Option<[u8; 4]> {
        let mut w = [0u8; 4];
        for (i, b) in w.iter_mut().enumerate() {
            *b = self.byte(addr.wrapping_add(i as u32))?;
        }
        Some(w)
    }
}
