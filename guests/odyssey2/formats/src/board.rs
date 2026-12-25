//! The cartridge boards.

use crate::error::{Error, Result};

/// A cartridge board: how the image is paged into the two 1 KiB windows.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Board {
    /// Up to 8 KiB in 2 KiB pages; P1 bits 0 and 1 pick the page, smaller
    /// images mirror.
    Standard,
    /// 12 KiB in 3 KiB pages picked by P1 (a homebrew board).
    Page3k,
    /// 16 KiB behind a latch written through the external data bus, with
    /// P1 bit 0 forcing the last page (the Videopac+ latch board).
    Latch16k,
    /// 4 KiB with a fixed program and a data page picked by P2, read with
    /// `MOVX` (a board of two music and puzzle cartridges).
    P2Data,
}

impl Board {
    /// Every board, in the order the tool lists them.
    pub const ALL: [Board; 4] = [
        Board::Standard,
        Board::Page3k,
        Board::Latch16k,
        Board::P2Data,
    ];

    /// The short name used by overrides and the tool.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Board::Standard => "standard",
            Board::Page3k => "page3k",
            Board::Latch16k => "latch16k",
            Board::P2Data => "p2data",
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

    /// The bytes of one page.
    #[must_use]
    pub fn page_size(self) -> usize {
        match self {
            Board::Standard | Board::Latch16k => 0x800,
            Board::Page3k => 0xC00,
            Board::P2Data => 0x1000,
        }
    }

    /// Whether the board takes an image of `len` bytes.
    #[must_use]
    pub fn takes(self, len: usize) -> bool {
        match self {
            Board::Standard => len.is_power_of_two() && (0x400..=0x2000).contains(&len),
            Board::Page3k => len == 0x3000,
            Board::Latch16k => len == 0x4000,
            Board::P2Data => len == 0x1000,
        }
    }
}
