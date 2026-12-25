//! A parsed cartridge image.

use crate::board::Board;
use crate::error::{Error, Result};

/// Where the board came from.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Source {
    /// Chosen by the user.
    Override,
    /// Chosen from the size.
    Detected,
}

impl Source {
    /// A short name for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Source::Override => "override",
            Source::Detected => "detected",
        }
    }
}

/// The board decision.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Decision {
    /// The board.
    pub board: Board,
    /// The cartridge RAM in bytes.
    pub ram_bytes: usize,
    /// Where the decision came from.
    pub source: Source,
    /// Whether another board takes the image and its code could use it.
    pub ambiguous: bool,
    /// The other boards that take the image.
    pub alternatives: Vec<Board>,
    /// Why.
    pub reasons: Vec<String>,
}

/// An image with its board decision.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Cartridge {
    /// The image length in bytes.
    pub len: usize,
    /// The board decision.
    pub decision: Decision,
}

impl Cartridge {
    /// Parse an image. `override_board` is a board name that replaces
    /// detection.
    ///
    /// # Errors
    ///
    /// The image is empty, of a size no board takes, or the override does
    /// not take the size or is not a board.
    pub fn parse(image: &[u8], override_board: Option<&str>) -> Result<Cartridge> {
        let len = image.len();
        if len == 0 {
            return Err(Error::Empty);
        }
        let fits: Vec<Board> = Board::ALL.into_iter().filter(|b| b.takes(len)).collect();
        let (board, source, mut reasons) = match override_board {
            Some(name) => {
                let board = Board::parse(name)?;
                if !board.takes(len) {
                    return Err(Error::SizeMismatch { board, len });
                }
                (
                    board,
                    Source::Override,
                    vec![format!("board {} chosen by the user", board.name())],
                )
            }
            None => {
                let board = *fits.first().ok_or(Error::UnknownSize(len))?;
                let mut r = vec![format!("{len} bytes: board {} by size", board.name())];
                if board == Board::Ram3853 {
                    r.push(
                        "RAM at 0x2800 is harmless to a ROM-only image, so the RAM board is the default"
                            .to_owned(),
                    );
                }
                (board, Source::Detected, r)
            }
        };
        let alternatives: Vec<Board> = fits.into_iter().filter(|b| *b != board).collect();
        let ambiguous = source == Source::Detected
            && alternatives
                .iter()
                .any(|b| matches!(b, Board::Ram2102Ports20 | Board::Ram2102Ports24));
        if ambiguous {
            reasons.push(
                "a 2102 RAM board is not told apart by size; --board ram2102-20 or ram2102-24 picks it"
                    .to_owned(),
            );
        }
        Ok(Cartridge {
            len,
            decision: Decision {
                board,
                ram_bytes: board.ram_bytes(),
                source,
                ambiguous,
                alternatives,
                reasons,
            },
        })
    }
}
