//! The cartridge boards.

use crate::error::{Error, Result};

/// Where a cartridge's ROM starts in the CPU's address space.
pub const ROM_BASE: usize = 0x0800;

/// The largest plain ROM: from `0x0800` to the top of the 64 KiB space.
pub const MAX_PLAIN: usize = 0x1_0000 - ROM_BASE;

/// The multicart image size.
pub const MULTI_LEN: usize = 0x4_0000;

/// A cartridge board.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Board {
    /// ROM only, from `0x0800`.
    Rom,
    /// ROM up to 8 KiB with 2 KiB of RAM at `0x2800-0x2FFF` behind a 3853
    /// (also what homebrew written for that board expects).
    Ram3853,
    /// ROM with a 1024-bit 2102 RAM on I/O ports `0x20` and `0x21`.
    Ram2102Ports20,
    /// ROM with a 1024-bit 2102 RAM on I/O ports `0x24` and `0x25`.
    Ram2102Ports24,
    /// 256 KiB in 8 KiB banks picked by a bank register, with 3853 RAM.
    Multi,
}

impl Board {
    /// Every board, in the order the tool lists them.
    pub const ALL: [Board; 5] = [
        Board::Ram3853,
        Board::Rom,
        Board::Ram2102Ports20,
        Board::Ram2102Ports24,
        Board::Multi,
    ];

    /// The short name used by overrides and the tool.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Board::Rom => "rom",
            Board::Ram3853 => "ram3853",
            Board::Ram2102Ports20 => "ram2102-20",
            Board::Ram2102Ports24 => "ram2102-24",
            Board::Multi => "multi",
        }
    }

    /// The board named `s`.
    ///
    /// # Errors
    ///
    /// No board has that name.
    pub fn parse(s: &str) -> Result<Board> {
        Board::ALL
            .into_iter()
            .find(|b| b.name() == s)
            .ok_or_else(|| Error::UnknownBoard(s.to_owned()))
    }

    /// The cartridge RAM: bytes for the 3853 boards, bits / 8 for the 2102.
    #[must_use]
    pub fn ram_bytes(self) -> usize {
        match self {
            Board::Rom => 0,
            Board::Ram3853 | Board::Multi => 0x800,
            Board::Ram2102Ports20 | Board::Ram2102Ports24 => 128,
        }
    }

    /// Whether the board takes an image of `len` bytes.
    #[must_use]
    pub fn takes(self, len: usize) -> bool {
        match self {
            Board::Rom => len <= MAX_PLAIN,
            Board::Ram3853 => len <= 0x2000,
            Board::Ram2102Ports20 | Board::Ram2102Ports24 => len <= 0x2000,
            Board::Multi => len == MULTI_LEN,
        }
    }
}
