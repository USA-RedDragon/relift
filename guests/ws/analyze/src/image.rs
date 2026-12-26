//! The address space as discovery sees it: the 1 MiB of the V30MZ bus with
//! internal RAM at the bottom, the cartridge SRAM window, the two 64 KiB
//! ROM bank windows and the linear ROM window, each ROM window mapped
//! through its bank register (ports 0xC0, 0xC2 and 0xC3).

use relift_ws_formats::Footer;

/// The end of internal RAM on a WonderSwan (16 KiB).
pub const IRAM_MONO: u32 = 0x4000;
/// The end of internal RAM on a WonderSwan Color (64 KiB).
pub const IRAM_COLOR: u32 = 0x1_0000;
/// The end of the interrupt vector table (256 vectors of offset and segment).
pub const IVT_END: u32 = 0x400;
/// The cartridge SRAM window.
pub const SRAM: u32 = 0x1_0000;
/// The ROM bank 0 window (bank register port 0xC2).
pub const ROM0: u32 = 0x2_0000;
/// The ROM bank 1 window (bank register port 0xC3).
pub const ROM1: u32 = 0x3_0000;
/// The linear ROM window, 0x40000 to 0xFFFFF (bank register port 0xC0).
pub const LINEAR: u32 = 0x4_0000;
/// The bank register of the linear window.
pub const PORT_LINEAR: u8 = 0xC0;
/// The SRAM bank register.
pub const PORT_SRAM: u8 = 0xC1;
/// The bank register of the ROM bank 0 window.
pub const PORT_ROM0: u8 = 0xC2;
/// The bank register of the ROM bank 1 window.
pub const PORT_ROM1: u8 = 0xC3;
/// The hardware interrupt base register: vector `base + n` takes source `n`.
pub const PORT_INT_BASE: u8 = 0xB0;
/// The bank registers discovery tracks, ports 0xC0 to 0xC3 in order.
pub const BANK_PORTS: [u8; 4] = [PORT_LINEAR, PORT_SRAM, PORT_ROM0, PORT_ROM1];
/// The value of each bank register at power on.
pub const BANK_RESET: u8 = 0xFF;
/// The reset entry FFFF:0000 as a block address (`CS << 16 | IP`).
pub const RESET: u32 = 0xFFFF_0000;

/// The 20-bit address of the block address `pc` (`CS << 16 | IP`, any
/// synthetic bits above ignored).
#[must_use]
pub fn linear(pc: u64) -> u32 {
    let cs = ((pc >> 16) & 0xFFFF) as u32;
    let ip = (pc & 0xFFFF) as u32;
    ((cs << 4) + ip) & 0xF_FFFF
}

/// The window an address lies in.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Window {
    /// Internal RAM (and its unpopulated part on a WonderSwan).
    Iram,
    /// Cartridge SRAM.
    Sram,
    /// A ROM window, by the index of its bank register in [`BANK_PORTS`].
    Rom(usize),
}

/// The window of the 20-bit address `a`.
#[must_use]
pub fn window(a: u32) -> Window {
    match a & 0xF_FFFF {
        x if x < SRAM => Window::Iram,
        x if x < ROM0 => Window::Sram,
        x if x < ROM1 => Window::Rom(2),
        x if x < LINEAR => Window::Rom(3),
        _ => Window::Rom(0),
    }
}

/// What a byte of the address space is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Byte {
    /// A cartridge byte at this offset of the image.
    Rom(u32),
    /// A ROM window whose bank register is not known.
    RomUnknown,
    /// A ROM window mapped to padding below an image that is not a power of
    /// two in size.
    Open,
    /// Internal RAM.
    Iram,
    /// Cartridge SRAM or unpopulated internal RAM: any value.
    Device,
}

/// The cartridge image and its footer.
#[derive(Clone, Debug)]
pub struct Image<'a> {
    rom: &'a [u8],
    footer: Footer,
}

impl<'a> Image<'a> {
    /// The address space of the cartridge `rom`.
    ///
    /// # Errors
    ///
    /// The image has no valid footer ([`Footer::parse`]).
    pub fn new(rom: &'a [u8]) -> relift_ws_formats::Result<Image<'a>> {
        Ok(Image {
            rom,
            footer: Footer::parse(rom)?,
        })
    }

    /// The cartridge image.
    #[must_use]
    pub fn rom(&self) -> &'a [u8] {
        self.rom
    }

    /// The footer.
    #[must_use]
    pub fn footer(&self) -> &Footer {
        &self.footer
    }

    /// The end of internal RAM.
    #[must_use]
    pub fn iram_end(&self) -> u32 {
        if self.footer.color {
            IRAM_COLOR
        } else {
            IRAM_MONO
        }
    }

    /// Whether `a` is internal RAM code can sit in.
    #[must_use]
    pub fn in_iram(&self, a: u32) -> bool {
        a & 0xF_FFFF < self.iram_end()
    }

    /// The 64 KiB cartridge bank the ROM address `a` reads when its
    /// window's bank register holds `reg`.
    #[must_use]
    pub fn bank(a: u32, reg: u8) -> u8 {
        match window(a) {
            Window::Rom(0) => ((u32::from(reg) << 4) | ((a >> 16) & 0xF)) as u8,
            _ => reg,
        }
    }

    /// The image offset of the ROM address `a` with its window's bank
    /// register at `reg`, when it holds a byte of the image.
    #[must_use]
    pub fn rom_offset(&self, a: u32, reg: u8) -> Option<u32> {
        let base = self.footer.bank_offset(Image::bank(a, reg))?;
        Some(base as u32 + (a & 0xFFFF))
    }

    /// What the byte at `a` is with the bank registers `banks` (ports 0xC0
    /// to 0xC3, each when known).
    #[must_use]
    pub fn locate(&self, a: u32, banks: &[Option<u8>; 4]) -> Byte {
        let a = a & 0xF_FFFF;
        match window(a) {
            Window::Iram if self.in_iram(a) => Byte::Iram,
            Window::Iram | Window::Sram => Byte::Device,
            Window::Rom(i) => match banks[i] {
                None => Byte::RomUnknown,
                Some(reg) => self.rom_offset(a, reg).map_or(Byte::Open, Byte::Rom),
            },
        }
    }

    /// The fixed byte at `a` (a cartridge byte), if it is one.
    #[must_use]
    pub fn fixed(&self, a: u32, banks: &[Option<u8>; 4]) -> Option<u8> {
        match self.locate(a, banks) {
            Byte::Rom(off) => self.rom.get(off as usize).copied(),
            _ => None,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use relift_ws_formats::synth;

    #[test]
    fn rom_windows_map_through_their_bank_registers() {
        let rom = synth::rom(&synth::Spec {
            len: 0x4_0000,
            rom_size: 0x01,
            ..Default::default()
        });
        let img = Image::new(&rom).expect("footer");
        let boot = [Some(BANK_RESET); 4];
        assert_eq!(linear(u64::from(RESET)), 0xF_FFF0);
        assert_eq!(img.locate(0xF_FFF0, &boot), Byte::Rom(0x3_FFF0));
        assert_eq!(img.locate(0x4_0010, &boot), Byte::Rom(0x10));
        assert_eq!(img.locate(0x2_0010, &boot), Byte::Rom(0x3_0010));
        let mut banks = boot;
        banks[2] = Some(1);
        assert_eq!(img.locate(0x2_0010, &banks), Byte::Rom(0x1_0010));
        banks[3] = None;
        assert_eq!(img.locate(0x3_0000, &banks), Byte::RomUnknown);
        assert_eq!(img.locate(0x0_8000, &banks), Byte::Iram);
        assert_eq!(img.locate(0x1_8000, &banks), Byte::Device);
        assert_eq!(window(0x3_FFFF), Window::Rom(3));
    }
}
