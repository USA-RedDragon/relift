//! The address space as discovery sees it: the BIOS area (the runtime's
//! HLE, no image), RAM, the I/O registers and the cartridge with its
//! mirrors (`relift_pokemini_formats::map`).

use relift_cpu_s1c88::physical;

/// The end of the BIOS area.
pub const BIOS_END: u32 = 0x1000;
/// The first RAM address.
pub const RAM: u32 = 0x1000;
/// The end of RAM.
pub const RAM_END: u32 = 0x2000;
/// The end of the I/O registers.
pub const IO_END: u32 = 0x2100;
/// The end of the cartridge window.
const CART_END: u32 = 0x20_0000;
/// The stack pointer discovery assumes at the reset slot: the top of RAM.
pub const BOOT_SP: u32 = 0x2000;
/// The number of vector slots.
pub const SLOTS: usize = 27;
/// The end of the BIOS's vector table, whose words name BIOS code.
const VECTOR_TABLE_END: u32 = 0x0102;

/// The bus address of vector slot `n`.
#[must_use]
pub fn slot(n: usize) -> u32 {
    0x2102 + 6 * n as u32
}

/// What a byte of the bus is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Byte {
    /// A cartridge byte (0xFF past the end of an image that is not a power
    /// of two).
    Cart(u8),
    /// The BIOS area: no image.
    Bios,
    /// RAM.
    Ram,
    /// An I/O register or open bus: any value.
    Device,
}

/// The cartridge image on the bus.
#[derive(Clone, Debug)]
pub struct Image<'a> {
    rom: &'a [u8],
    span: u32,
}

impl<'a> Image<'a> {
    /// The bus with the cartridge `rom` (a `.min` image).
    #[must_use]
    pub fn new(rom: &'a [u8]) -> Image<'a> {
        let span = rom.len().max(1).next_power_of_two().min(CART_END as usize) as u32;
        Image { rom, span }
    }

    /// The cartridge image.
    #[must_use]
    pub fn rom(&self) -> &'a [u8] {
        self.rom
    }

    /// The image offset the cartridge address `a` reads, when it is a byte
    /// of the image.
    #[must_use]
    pub fn rom_offset(&self, a: u32) -> Option<u32> {
        let a = a & 0xFF_FFFF;
        if !(IO_END..CART_END).contains(&a) {
            return None;
        }
        let off = a & (self.span - 1);
        ((off as usize) < self.rom.len()).then_some(off)
    }

    /// What the byte at bus address `a` is.
    #[must_use]
    pub fn locate(&self, a: u32) -> Byte {
        let a = a & 0xFF_FFFF;
        if a < BIOS_END {
            Byte::Bios
        } else if a < RAM_END {
            Byte::Ram
        } else if !(IO_END..CART_END).contains(&a) {
            Byte::Device
        } else {
            Byte::Cart(self.rom_offset(a).map_or(0xFF, |o| self.rom[o as usize]))
        }
    }

    /// The fixed byte at bus address `a` (the cartridge), if it is one.
    #[must_use]
    pub fn fixed(&self, a: u32) -> Option<u8> {
        match self.locate(a) {
            Byte::Cart(v) => Some(v),
            _ => None,
        }
    }

    /// The known bits of a BIOS byte: the high byte of each word of the
    /// vector table names BIOS code, so its high four bits are 0; nothing
    /// else is known. Returns (mask, bits).
    #[must_use]
    pub fn bios_bits(a: u32) -> (u64, u64) {
        if a < VECTOR_TABLE_END && a & 1 == 1 {
            (0xF0, 0)
        } else {
            (0, 0)
        }
    }

    /// Whether the code at block address `addr` is the BIOS's.
    #[must_use]
    pub fn in_bios(addr: u64) -> bool {
        physical(addr) < BIOS_END
    }

    /// Whether `a` is RAM.
    #[must_use]
    pub fn in_ram(a: u32) -> bool {
        (RAM..RAM_END).contains(&(a & 0xFF_FFFF))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_bus_mirrors_the_image_and_keeps_the_low_areas() {
        let rom: Vec<u8> = (0..0x1_0000u32).map(|i| (i >> 8) as u8).collect();
        let img = Image::new(&rom);
        assert_eq!(img.locate(0x0800), Byte::Bios);
        assert_eq!(img.locate(0x1800), Byte::Ram);
        assert_eq!(img.locate(0x2050), Byte::Device);
        assert_eq!(img.locate(0x2300), Byte::Cart(0x23));
        assert_eq!(img.locate(0x1_2300), Byte::Cart(0x23));
        assert_eq!(img.locate(0x20_0000), Byte::Device);
        assert_eq!(slot(26), 0x219E);
        assert!(Image::in_bios(0x80_0400));
        assert!(!Image::in_bios(0x8400));
    }
}
