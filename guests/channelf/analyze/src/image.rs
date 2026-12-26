//! The 64 KiB bus as discovery sees it: the BIOS PSUs at `0x0000`, the
//! cartridge ROM from `0x0800` (on the multicart, the 8 KiB window of the
//! bank its register selects) and nothing fixed anywhere else.

use relift_channelf_formats::Board;
use relift_channelf_formats::board::ROM_BASE;
use relift_ir::{AddrClass, IoMap, IoRange};

/// The BIOS PSUs' size.
pub const BIOS_LEN: usize = 0x800;

/// The 3853 boards' RAM.
pub const RAM3853: (u16, u16) = (0x2800, 0x2FFF);

/// The multicart's bank register.
pub const BANK_REGISTER: u16 = 0x3000;

/// The multicart's window from `0x0800`.
pub const MULTI_WINDOW: (u16, u16) = (0x0800, 0x27FF);

/// The bank register values the multicart decodes (bits 0-5).
pub const MULTI_BANKS: usize = 64;

/// Where an instruction's bytes come from: a multicart bank, or
/// [`FIXED_SOURCE`] for every byte no bank changes, as the runtime's
/// `channelf_code_source` names it.
pub type Source = u16;

/// The source of the bytes no bank changes.
pub const FIXED_SOURCE: Source = 0xFFFF;

/// The fixed bytes of the bus.
#[derive(Clone, Debug)]
pub struct Image {
    bytes: Vec<Option<u8>>,
    multi: Vec<u8>,
    /// The board.
    pub board: Board,
}

impl Image {
    /// The bus with `bios` (when given) and the cartridge `rom` of `board`.
    /// Bytes past the ROM's end or in the boards' RAM are not fixed.
    #[must_use]
    pub fn new(bios: Option<&[u8]>, rom: &[u8], board: Board) -> Image {
        let mut bytes = vec![None; 0x1_0000];
        if let Some(b) = bios {
            for (i, x) in b.iter().take(BIOS_LEN).enumerate() {
                bytes[i] = Some(*x);
            }
        }
        let rom_end = match board {
            Board::Ram3853 | Board::Multi => usize::from(RAM3853.0),
            _ => 0x1_0000,
        };
        let window: &[u8] = if board == Board::Multi { &[] } else { rom };
        for (i, x) in window.iter().enumerate() {
            let a = ROM_BASE + i;
            if a >= rom_end {
                break;
            }
            bytes[a] = Some(*x);
        }
        let multi = if board == Board::Multi {
            rom.to_vec()
        } else {
            Vec::new()
        };
        Image {
            bytes,
            multi,
            board,
        }
    }

    /// Whether `addr` is in the multicart's banked window.
    #[must_use]
    pub fn banked(&self, addr: u16) -> bool {
        self.board == Board::Multi && (MULTI_WINDOW.0..=MULTI_WINDOW.1).contains(&addr)
    }

    /// The number of bank sources: [`MULTI_BANKS`] on the multicart, else 0.
    #[must_use]
    pub fn banks(&self) -> usize {
        if self.board == Board::Multi {
            MULTI_BANKS
        } else {
            0
        }
    }

    /// The byte at `addr` with the bank register `bank`; `None` where no
    /// byte is fixed, or in the multicart's window while the bank is not
    /// known or past the image's end (the runtime's
    /// `channelf_multi_offset`).
    #[must_use]
    pub fn byte(&self, addr: u16, bank: Option<u8>) -> Option<u8> {
        if !self.banked(addr) {
            return self.fixed(addr);
        }
        let b = usize::from(bank? & 0x3F);
        let off = usize::from(addr - MULTI_WINDOW.0) + (b & 0x1F) * 0x2000 + (b >> 5) * 0x1000;
        self.multi.get(off).copied()
    }

    /// The source of `addr` with the bank register `bank`; `None` where
    /// [`Image::byte`] has no byte.
    #[must_use]
    pub fn source(&self, addr: u16, bank: Option<u8>) -> Option<Source> {
        self.byte(addr, bank)?;
        Some(if self.banked(addr) {
            Source::from(bank.unwrap_or(0) & 0x3F)
        } else {
            FIXED_SOURCE
        })
    }

    /// Up to three bytes from `addr` with the bank register `bank`, stopping
    /// at the first that is not known.
    #[must_use]
    pub fn window_in(&self, addr: u16, bank: Option<u8>) -> Vec<u8> {
        (0..3u16)
            .map_while(|i| addr.checked_add(i).and_then(|a| self.byte(a, bank)))
            .collect()
    }

    /// The byte at `addr`, when no write can change it.
    #[must_use]
    pub fn fixed(&self, addr: u16) -> Option<u8> {
        self.bytes[usize::from(addr)]
    }

    /// Up to three fixed bytes from `addr`, stopping at the first that is not.
    #[must_use]
    pub fn window(&self, addr: u16) -> Vec<u8> {
        (0..3u16)
            .map_while(|i| addr.checked_add(i).and_then(|a| self.fixed(a)))
            .collect()
    }
}

/// The address map the lifter classifies accesses with: memory reads are
/// plain, memory writes reach the machine (ROM stays intact, the multicart
/// bank register) except the 3853 boards' RAM, the scratchpad is memory and
/// the ports and the vector are devices.
#[must_use]
pub fn io_map(board: Board) -> IoMap {
    let r = |first: u64, last: u64, read: AddrClass, write: AddrClass| IoRange {
        first,
        last,
        read,
        write,
    };
    let mut ranges = Vec::new();
    if matches!(board, Board::Ram3853 | Board::Multi) {
        ranges.push(r(
            u64::from(RAM3853.0),
            u64::from(RAM3853.1),
            AddrClass::Memory,
            AddrClass::Memory,
        ));
    }
    ranges.push(r(0, 0xFFFF, AddrClass::Memory, AddrClass::Device));
    ranges.push(r(
        relift_cpu_f8::regs::SCRATCH,
        relift_cpu_f8::regs::PORT - 1,
        AddrClass::Memory,
        AddrClass::Memory,
    ));
    ranges.push(r(
        relift_cpu_f8::regs::PORT,
        relift_cpu_f8::regs::VECTOR + 1,
        AddrClass::Device,
        AddrClass::Device,
    ));
    IoMap {
        ranges,
        default: AddrClass::Memory,
    }
}
