//! The 64 KiB bus as discovery sees it: the BIOS PSUs at `0x0000`, the
//! cartridge ROM from `0x0800` and nothing fixed anywhere else.

use relift_channelf_formats::Board;
use relift_channelf_formats::board::ROM_BASE;
use relift_ir::{AddrClass, IoMap, IoRange};

/// The BIOS PSUs' size.
pub const BIOS_LEN: usize = 0x800;

/// The 3853 boards' RAM.
pub const RAM3853: (u16, u16) = (0x2800, 0x2FFF);

/// The fixed bytes of the bus.
#[derive(Clone, Debug)]
pub struct Image {
    bytes: Vec<Option<u8>>,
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
        let window = if board == Board::Multi {
            &rom[..rom.len().min(0x2000)]
        } else {
            rom
        };
        for (i, x) in window.iter().enumerate() {
            let a = ROM_BASE + i;
            if a >= rom_end {
                break;
            }
            bytes[a] = Some(*x);
        }
        Image { bytes, board }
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
