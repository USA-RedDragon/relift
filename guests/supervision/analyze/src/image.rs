//! The cartridge as the 65SC02 sees it: the switchable 16 KiB window at
//! `0x8000-0xBFFF` showing the bank bits 5-7 of `0x2026` select (reduced
//! modulo the bank count, as the runtime's `machine.c` does) and the image's
//! last bank fixed at `0xC000-0xFFFF`.

use relift_ir::{AddrClass, IoMap, IoRange};

/// The bank size.
pub const BANK: usize = 0x4000;

/// The first address of the switchable window.
pub const WINDOW: u16 = 0x8000;

/// The first address of the fixed bank.
pub const FIXED: u16 = 0xC000;

/// The system control register, whose bits 5-7 select the window's bank.
pub const SYS: u16 = 0x2026;

/// The most banks the three bank bits reach.
pub const MAX_BANKS: usize = 8;

/// Where an instruction's bytes come from, as the runtime's
/// `sv_code_source` names it: the bank for `0x8000-0xFFFF` and
/// [`RAM_SOURCE`] below.
pub type Source = u32;

/// The source of an address below `0x8000`.
pub const RAM_SOURCE: Source = 0xFF;

/// The source of `0xC000-0xFFFF`: the last bank as the fixed region shows
/// it, apart from the same bank in the window (`SV_SRC_FIXED`).
pub const FIXED_SOURCE: Source = 0xFE;

/// The cartridge image.
#[derive(Clone, Debug)]
pub struct Image {
    rom: Vec<u8>,
    banks: usize,
}

impl Image {
    /// The image `rom`.
    #[must_use]
    pub fn new(rom: &[u8]) -> Image {
        Image {
            rom: rom.to_vec(),
            banks: rom.len().div_ceil(BANK).max(1),
        }
    }

    /// The number of banks.
    #[must_use]
    pub fn banks(&self) -> usize {
        self.banks
    }

    /// The bank index a write of `v` to [`SYS`] selects.
    #[must_use]
    pub fn bank_of(&self, v: u8) -> u8 {
        ((usize::from(v >> 5) & 7) % self.banks) as u8
    }

    /// The source of `addr` with `bank` in the window, or `None` for a
    /// window address whose bank is not known.
    #[must_use]
    pub fn source(&self, addr: u16, bank: Option<u8>) -> Option<Source> {
        if addr >= FIXED {
            return Some(FIXED_SOURCE);
        }
        if addr >= WINDOW {
            return bank.map(Source::from);
        }
        Some(RAM_SOURCE)
    }

    /// The ROM byte at `addr` (`0x8000-0xFFFF`) with `bank` in the window;
    /// `None` below `0x8000` or for a window address whose bank is not known.
    #[must_use]
    pub fn byte(&self, addr: u16, bank: Option<u8>) -> Option<u8> {
        if self.rom.is_empty() || addr < WINDOW {
            return None;
        }
        let b = if addr >= FIXED {
            self.banks - 1
        } else {
            usize::from(bank?)
        };
        Some(self.rom[(b * BANK + (usize::from(addr) & (BANK - 1))) % self.rom.len()])
    }

    /// Up to eight bytes from `addr` with `bank`, stopping at the first that
    /// is not ROM.
    #[must_use]
    pub fn window(&self, addr: u16, bank: Option<u8>) -> Vec<u8> {
        (0..8u16)
            .map(|k| addr.wrapping_add(k))
            .map_while(|a| self.byte(a, bank))
            .collect()
    }
}

/// The address map the lifter classifies accesses with: work RAM and VRAM
/// are memory; reads of the ROM are memory (the runtime keeps the bank
/// shown in its copy); the registers, the open bus at `0x6000-0x7FFF` and
/// writes to the ROM reach the machine.
#[must_use]
pub fn io_map() -> IoMap {
    let r = |first: u64, last: u64, read: AddrClass, write: AddrClass| IoRange {
        first,
        last,
        read,
        write,
    };
    let (m, d) = (AddrClass::Memory, AddrClass::Device);
    IoMap {
        ranges: vec![
            r(0x0000, 0x1FFF, m, m),
            r(0x2000, 0x3FFF, d, d),
            r(0x4000, 0x5FFF, m, m),
            r(0x6000, 0x7FFF, d, d),
            r(0x8000, 0xFFFF, m, d),
        ],
        default: AddrClass::Device,
    }
}
