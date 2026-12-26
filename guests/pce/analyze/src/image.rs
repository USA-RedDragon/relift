//! The 21-bit physical address space as discovery sees it: HuCard ROM in
//! banks `$00-$7F` (mirrored as the runtime's `pce_rom_bank` does, with the
//! Street Fighter II window at `$40-$7F`), work RAM at `$F8` (`$F8-$FB` on
//! the SuperGrafx, mirrored over the four banks otherwise) and the I/O page
//! at `$FF`.

use relift_pce_formats::{Mapper, System};

/// The size of one bank.
pub const BANK: u32 = 0x2000;
/// The physical address of work RAM.
pub const RAM: u32 = 0x1F_0000;
/// The first SF2 window register (bank 0, physical).
pub const SF2_REG: u32 = 0x1FF0;
/// The physical address mask.
pub const PHYS: u32 = 0x1F_FFFF;

/// What a physical byte is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Byte {
    /// The ROM byte at this offset of the image.
    Rom(u32),
    /// A ROM bank the image does not have: reads `$FF`.
    Open,
    /// Work RAM at this physical address (mirrors folded to [`RAM`]).
    Ram(u32),
    /// A device (the I/O page) or an unused bank.
    Device,
    /// A bank of the SF2 window while the window is unknown.
    Window,
}

/// A HuCard image on a console.
#[derive(Clone, Copy, Debug)]
pub struct Image<'a> {
    rom: &'a [u8],
    mapper: Mapper,
    system: System,
}

impl<'a> Image<'a> {
    /// `rom` (normalized: no copier header, normal bit order) on `system`.
    #[must_use]
    pub fn new(rom: &'a [u8], mapper: Mapper, system: System) -> Image<'a> {
        Image {
            rom,
            mapper,
            system,
        }
    }

    /// The ROM.
    #[must_use]
    pub fn rom(&self) -> &'a [u8] {
        self.rom
    }

    /// The mapper.
    #[must_use]
    pub fn mapper(&self) -> Mapper {
        self.mapper
    }

    /// The console.
    #[must_use]
    pub fn system(&self) -> System {
        self.system
    }

    fn banks(&self) -> usize {
        self.rom.len() / BANK as usize
    }

    /// The image bank CPU bank `bank` (`$00-$7F`) shows with the SF2
    /// window `window`, `None` for a window bank while it is unknown.
    #[must_use]
    pub fn rom_bank(&self, bank: u8, window: Option<u8>) -> Option<usize> {
        let bank = usize::from(bank & 0x7F);
        if self.mapper == Mapper::StreetFighter2 {
            if bank < 0x40 {
                return Some(bank);
            }
            return window.map(|w| 0x40 + usize::from(w & 3) * 0x40 + (bank - 0x40));
        }
        let n = self.banks();
        if n == 0 {
            return Some(0);
        }
        let size = n.next_power_of_two();
        let b = bank % size;
        Some(if b >= n { b - (size - n) } else { b })
    }

    /// The RAM size.
    #[must_use]
    pub fn ram_size(&self) -> u32 {
        match self.system {
            System::Pce => 0x2000,
            System::SuperGrafx => 0x8000,
        }
    }

    /// Whether `a` is a folded work RAM address.
    #[must_use]
    pub fn in_ram(&self, a: u32) -> bool {
        (RAM..RAM + self.ram_size()).contains(&a)
    }

    /// What the physical byte `a` is with SF2 window `window`.
    #[must_use]
    pub fn locate(&self, a: u32, window: Option<u8>) -> Byte {
        let a = a & PHYS;
        let bank = (a >> 13) as u8;
        let off = a & (BANK - 1);
        match bank {
            0x00..=0x7F => match self.rom_bank(bank, window) {
                None => Byte::Window,
                Some(b) if b < self.banks() => Byte::Rom(b as u32 * BANK + off),
                Some(_) => Byte::Open,
            },
            0xF8..=0xFB => {
                Byte::Ram(RAM + ((u32::from(bank - 0xF8) << 13 | off) & (self.ram_size() - 1)))
            }
            _ => Byte::Device,
        }
    }

    /// The constant value of the physical byte `a`, when it is ROM.
    #[must_use]
    pub fn fixed(&self, a: u32, window: Option<u8>) -> Option<u8> {
        match self.locate(a, window) {
            Byte::Rom(off) => Some(self.rom[off as usize]),
            Byte::Open => Some(0xFF),
            Byte::Ram(_) | Byte::Device | Byte::Window => None,
        }
    }

    /// Whether a store to physical `a` sets the SF2 window, and to what.
    #[must_use]
    pub fn window_store(&self, a: u32) -> Option<u8> {
        let a = a & PHYS;
        (self.mapper == Mapper::StreetFighter2 && (SF2_REG..SF2_REG + 4).contains(&a))
            .then_some((a & 3) as u8)
    }
}
