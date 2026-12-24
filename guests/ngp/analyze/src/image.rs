//! The address space as discovery sees it: the cartridge's two flash
//! chips, the work RAM, the devices and the tables the BIOS in C leaves in
//! the BIOS area (`runtime/guests/ngp/run/bios.c`).

/// The first chip's base.
pub const CART0: u32 = 0x20_0000;
/// The second chip's base.
pub const CART1: u32 = 0x80_0000;
/// The size of one chip window.
pub const CHIP: u32 = 0x20_0000;
/// The first work RAM address.
pub const RAM: u32 = 0x4000;
/// The end of the RAM code can sit in (the Z80's shared RAM included).
pub const RAM_END: u32 = 0x8000;
/// The BIOS area.
pub const BIOS: u32 = 0xFF_0000;
/// The system call table.
pub const SYSCALL_TABLE: u32 = 0xFF_FE00;
/// The system calls the table holds.
pub const SYSCALLS: u32 = 0x1B;
/// The BIOS interrupt vector table.
pub const VECTOR_TABLE: u32 = 0xFF_FF00;
/// The first user interrupt vector.
pub const USER_VECTORS: u32 = 0x6FB8;
/// The end of the user interrupt vectors.
pub const USER_VECTORS_END: u32 = 0x7000;
/// The stack pointer the BIOS leaves at the cartridge entry.
pub const BOOT_SP: u32 = 0x6C00;

/// The address of system call `n`'s C function.
#[must_use]
pub fn syscall(n: u32) -> u32 {
    0xFF_1000 + 0x10 * n
}

/// The address of the BIOS's handler of interrupt vector `k`.
#[must_use]
pub fn vector(k: u32) -> u32 {
    0xFF_2000 + 0x10 * k
}

const KEPT: [u32; 20] = [
    0x01, 0x03, 0x04, 0x05, 0x06, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x10, 0x11, 0x12, 0x13, 0x18, 0x19,
    0x1D, 0x1E, 0x1F, 0x20,
];

/// What a byte of the address space is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Byte {
    /// A cartridge byte at this offset of the image.
    Rom(u32),
    /// A byte of the BIOS area with a fixed value.
    Bios(u8),
    /// Work RAM.
    Ram,
    /// A device register or unmapped: any value.
    Device,
}

/// The cartridge image and the BIOS tables.
#[derive(Clone, Debug)]
pub struct Image<'a> {
    rom: &'a [u8],
    bios: Vec<u8>,
}

impl<'a> Image<'a> {
    /// The address space of the cartridge `rom` (the flash image).
    #[must_use]
    pub fn new(rom: &'a [u8]) -> Image<'a> {
        let mut bios = vec![0xFFu8; 0x1_0000];
        let mut put = |at: u32, v: u32| {
            let o = (at - BIOS) as usize;
            bios[o..o + 4].copy_from_slice(&v.to_le_bytes());
        };
        for n in 0..SYSCALLS {
            put(SYSCALL_TABLE + 4 * n, syscall(n));
        }
        for k in 0..0x40 {
            let v = if KEPT.contains(&k) {
                vector(k)
            } else {
                vector(0x3E)
            };
            put(VECTOR_TABLE + 4 * k, v);
        }
        Image { rom, bios }
    }

    /// The cartridge image.
    #[must_use]
    pub fn rom(&self) -> &'a [u8] {
        self.rom
    }

    /// The image offset of the cartridge address `a`, when it holds a byte
    /// of the image.
    #[must_use]
    pub fn rom_offset(&self, a: u32) -> Option<u32> {
        let off = if (CART0..CART0 + CHIP).contains(&a) {
            a - CART0
        } else if (CART1..CART1 + CHIP).contains(&a) {
            a - CART1 + CHIP
        } else {
            return None;
        };
        ((off as usize) < self.rom.len()).then_some(off)
    }

    /// The cartridge address of image offset `off`.
    #[must_use]
    pub fn rom_addr(off: u32) -> u32 {
        if off < CHIP {
            CART0 + off
        } else {
            CART1 + off - CHIP
        }
    }

    /// What the byte at `a` is.
    #[must_use]
    pub fn locate(&self, a: u32) -> Byte {
        let a = a & 0xFF_FFFF;
        if let Some(off) = self.rom_offset(a) {
            return Byte::Rom(off);
        }
        if (CART0..CART0 + CHIP).contains(&a) || (CART1..CART1 + CHIP).contains(&a) {
            return Byte::Bios(0xFF);
        }
        if a >= BIOS {
            return Byte::Bios(self.bios[(a - BIOS) as usize]);
        }
        if (RAM..RAM_END).contains(&a) {
            return Byte::Ram;
        }
        Byte::Device
    }

    /// The fixed byte at `a` (cartridge or BIOS area), if it is one.
    #[must_use]
    pub fn fixed(&self, a: u32) -> Option<u8> {
        match self.locate(a) {
            Byte::Rom(off) => Some(self.rom[off as usize]),
            Byte::Bios(v) => Some(v),
            _ => None,
        }
    }

    /// Whether `a` is in the BIOS area, whose code is the runtime's C.
    #[must_use]
    pub fn in_bios(a: u32) -> bool {
        a & 0xFF_FFFF >= BIOS
    }

    /// Whether `a` is work RAM code can sit in.
    #[must_use]
    pub fn in_ram(a: u32) -> bool {
        (RAM..RAM_END).contains(&a)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_bios_tables_hold_the_addresses_of_the_c_functions() {
        let rom = vec![0u8; 0x30_0000];
        let img = Image::new(&rom);
        let word =
            |a: u32| u32::from_le_bytes(std::array::from_fn(|i| img.fixed(a + i as u32).unwrap()));
        assert_eq!(word(SYSCALL_TABLE + 8), 0xFF_1020);
        assert_eq!(word(VECTOR_TABLE + 4 * 0x0B), 0xFF_20B0);
        assert_eq!(word(VECTOR_TABLE + 4 * 0x02), 0xFF_23E0);
        assert_eq!(img.locate(0x20_0010), Byte::Rom(0x10));
        assert_eq!(img.locate(0x80_0010), Byte::Rom(0x20_0010));
        assert_eq!(Image::rom_addr(0x20_0010), 0x80_0010);
        assert_eq!(img.locate(0x6000), Byte::Ram);
        assert_eq!(img.locate(0x8000), Byte::Device);
    }
}
