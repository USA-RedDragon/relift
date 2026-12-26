//! The 4 KiB program space as discovery sees it: the user's BIOS at
//! `0x000-0x3FF` and the cartridge from `0x400`, paged by P1 or the latch as
//! the board does (the runtime's `cart.c`).

use relift_cpu_mcs48::regs;
use relift_ir::{AddrClass, IoMap, IoRange};
use relift_odyssey2_formats::Board;

/// The 8048's internal ROM size.
pub const BIOS_LEN: usize = 0x400;

/// The first cartridge address of program space.
pub const CART_BASE: u16 = 0x400;

/// The program space size.
pub const SPACE: u16 = 0x1000;

/// Where an instruction's bytes come from: a cartridge page, or
/// [`BIOS_SOURCE`], as the runtime's `o2_code_source` names it.
pub type Source = u16;

/// The source of the BIOS (`0x000-0x3FF`).
pub const BIOS_SOURCE: Source = 0xFFFF;

/// The BIOS and the cartridge image.
#[derive(Clone, Debug)]
pub struct Image {
    bios: Option<Vec<u8>>,
    rom: Vec<u8>,
    /// The board.
    pub board: Board,
}

impl Image {
    /// The space with `bios` (when given) and the cartridge `rom` of `board`.
    #[must_use]
    pub fn new(bios: Option<&[u8]>, rom: &[u8], board: Board) -> Image {
        Image {
            bios: bios.map(|b| b.iter().take(BIOS_LEN).copied().collect()),
            rom: rom.to_vec(),
            board,
        }
    }

    /// The number of pages the board can select.
    #[must_use]
    pub fn pages(&self) -> usize {
        match self.board {
            Board::P2Data => 1,
            _ => self.rom.len().div_ceil(self.board.page_size()).max(1),
        }
    }

    /// The page P1 (and the latch, on the latch board) selects, or `None`
    /// when what selects it is not known.
    #[must_use]
    pub fn page(&self, p1: Option<u8>, latch: Option<u8>) -> Option<usize> {
        let n = self.pages();
        if n == 1 {
            return Some(0);
        }
        let p1 = p1?;
        Some(match self.board {
            Board::Standard => usize::from(p1 & 3) & (n - 1),
            Board::Page3k => usize::from(p1 & 3),
            Board::Latch16k if p1 & 1 != 0 => n - 1,
            Board::Latch16k => usize::from(latch?) & (n - 1),
            Board::P2Data => 0,
        })
    }

    /// The source of program address `addr` with cartridge page `page`;
    /// `None` where [`Image::byte`] has no byte.
    #[must_use]
    pub fn source(&self, addr: u16, page: Option<usize>) -> Option<Source> {
        self.byte(addr, page)?;
        if addr < CART_BASE {
            return Some(BIOS_SOURCE);
        }
        Some(page.map_or(0, |p| p as Source))
    }

    fn rom_at(&self, off: usize) -> Option<u8> {
        if self.rom.is_empty() {
            return None;
        }
        Some(self.rom[off % self.rom.len()])
    }

    /// The byte at program address `addr` with cartridge page `page`; `None`
    /// for a missing BIOS, an address outside program space or a cartridge
    /// address whose page is not known.
    #[must_use]
    pub fn byte(&self, addr: u16, page: Option<usize>) -> Option<u8> {
        if addr < CART_BASE {
            return self.bios.as_ref()?.get(usize::from(addr)).copied();
        }
        if addr >= SPACE {
            return None;
        }
        if self.board == Board::P2Data {
            return self.rom_at(usize::from(addr));
        }
        let off = if addr < 0xC00 {
            usize::from(addr - CART_BASE)
        } else {
            let o = usize::from(addr - 0xC00);
            o + if self.board == Board::Page3k {
                0x800
            } else {
                0x400
            }
        };
        let page = page?;
        self.rom_at(off + page * self.board.page_size())
    }

    /// Up to two bytes from `addr` in `page`, stopping at the first that is
    /// not known; the second comes from the same 2 KiB bank, as the 8048
    /// fetches it.
    #[must_use]
    pub fn window(&self, addr: u16, page: Option<usize>) -> Vec<u8> {
        let next = (addr & 0x800) | (addr.wrapping_add(1) & 0x7FF);
        [addr, next]
            .into_iter()
            .map_while(|a| self.byte(a, page))
            .collect()
    }
}

/// The address map the lifter classifies accesses with: program memory
/// and internal RAM are memory; external data memory, the ports, PROG and
/// the pins reach the machine.
#[must_use]
pub fn io_map() -> IoMap {
    let r = |first: u64, last: u64, class: AddrClass| IoRange {
        first,
        last,
        read: class,
        write: class,
    };
    IoMap {
        ranges: vec![
            r(0, u64::from(SPACE) - 1, AddrClass::Memory),
            r(regs::RAM, regs::XRAM - 1, AddrClass::Memory),
            r(regs::XRAM, regs::T0CLK, AddrClass::Device),
        ],
        default: AddrClass::Memory,
    }
}
