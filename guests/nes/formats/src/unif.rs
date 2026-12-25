//! The UNIF container: a 32-byte header and a list of chunks.

use crate::error::{Error, Result};
use crate::ines::{Mirroring, Timing};
use crate::slice::Slice;

/// The length of the header.
pub const HEADER_LEN: usize = 32;
/// The magic at offset 0.
pub const MAGIC: &[u8; 4] = b"UNIF";

/// One chunk of the file: its id and where its data sits.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Chunk {
    /// The four-byte id as text.
    pub id: String,
    /// The data, without the 8-byte chunk header.
    pub data: Slice,
}

/// How the board wires the nametables, as the `MIRR` chunk says.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum UnifMirroring {
    /// Fixed wiring.
    Fixed(Mirroring),
    /// One screen, the lower bank.
    OneScreenLow,
    /// One screen, the upper bank.
    OneScreenHigh,
    /// The mapper chooses.
    Mapper,
}

impl UnifMirroring {
    /// A short name for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            UnifMirroring::Fixed(m) => m.name(),
            UnifMirroring::OneScreenLow => "one-screen-low",
            UnifMirroring::OneScreenHigh => "one-screen-high",
            UnifMirroring::Mapper => "mapper",
        }
    }
}

/// A parsed UNIF file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Unif {
    /// The format revision.
    pub revision: u32,
    /// The board name from `MAPR`, as the file spells it.
    pub board: String,
    /// The dump name from `NAME`.
    pub name: Option<String>,
    /// The nametable wiring from `MIRR`.
    pub mirroring: Option<UnifMirroring>,
    /// The `BATR` chunk is present with a nonzero byte.
    pub battery: bool,
    /// The timing from `TVCI`.
    pub timing: Option<Timing>,
    /// The `PRG0` to `PRGF` chunks, by index.
    pub prg: [Option<Slice>; 16],
    /// The `CHR0` to `CHRF` chunks, by index.
    pub chr: [Option<Slice>; 16],
    /// Every chunk in file order, known or not.
    pub chunks: Vec<Chunk>,
}

fn text(bytes: &[u8]) -> String {
    let end = bytes.iter().position(|&b| b == 0).unwrap_or(bytes.len());
    String::from_utf8_lossy(&bytes[..end]).into_owned()
}

fn indexed(id: &[u8], prefix: &[u8; 3]) -> Option<usize> {
    if id.len() == 4 && &id[..3] == prefix {
        (id[3] as char).to_digit(16).map(|d| d as usize)
    } else {
        None
    }
}

impl Unif {
    /// Whether `image` starts with the UNIF magic.
    #[must_use]
    pub fn present(image: &[u8]) -> bool {
        image.len() >= MAGIC.len() && &image[..MAGIC.len()] == MAGIC
    }

    /// Parse a UNIF file.
    ///
    /// # Errors
    ///
    /// The header is short or has no magic, a chunk runs past the end of the
    /// file, a PRG or CHR chunk appears twice, or the board name is missing.
    pub fn parse(image: &[u8]) -> Result<Unif> {
        if image.is_empty() {
            return Err(Error::Empty);
        }
        if image.len() < HEADER_LEN {
            return Err(Error::TooShort {
                what: "a UNIF header",
                len: image.len(),
            });
        }
        if !Unif::present(image) {
            return Err(Error::BadMagic("a UNIF file"));
        }
        let revision = u32::from_le_bytes([image[4], image[5], image[6], image[7]]);
        let mut unif = Unif {
            revision,
            board: String::new(),
            name: None,
            mirroring: None,
            battery: false,
            timing: None,
            prg: [None; 16],
            chr: [None; 16],
            chunks: Vec::new(),
        };
        let mut have_board = false;
        let mut at = HEADER_LEN;
        while at < image.len() {
            let rest = &image[at..];
            if rest.len() < 8 {
                if rest.iter().all(|&b| b == 0) {
                    break;
                }
                return Err(Error::Malformed {
                    offset: at,
                    reason: "a chunk header is cut short".into(),
                });
            }
            let id = &rest[..4];
            let len = u32::from_le_bytes([rest[4], rest[5], rest[6], rest[7]]) as usize;
            if rest.len() - 8 < len {
                return Err(Error::Truncated {
                    declared: len as u64,
                    present: (rest.len() - 8) as u64,
                });
            }
            let data = Slice {
                offset: at + 8,
                len,
            };
            let bytes = data.of(image);
            let id_text = String::from_utf8_lossy(id).into_owned();
            if let Some(i) = indexed(id, b"PRG") {
                set_once(&mut unif.prg[i], data, at, &id_text)?;
            } else if let Some(i) = indexed(id, b"CHR") {
                set_once(&mut unif.chr[i], data, at, &id_text)?;
            } else {
                match id {
                    b"MAPR" => {
                        unif.board = text(bytes);
                        have_board = true;
                    }
                    b"NAME" => unif.name = Some(text(bytes)),
                    b"MIRR" => {
                        unif.mirroring = bytes.first().map(|&m| match m {
                            0 => UnifMirroring::Fixed(Mirroring::Horizontal),
                            1 => UnifMirroring::Fixed(Mirroring::Vertical),
                            2 => UnifMirroring::OneScreenLow,
                            3 => UnifMirroring::OneScreenHigh,
                            4 => UnifMirroring::Fixed(Mirroring::FourScreen),
                            _ => UnifMirroring::Mapper,
                        });
                    }
                    b"BATR" => unif.battery = bytes.first().is_some_and(|&b| b != 0),
                    b"TVCI" => {
                        unif.timing = bytes.first().and_then(|&t| match t {
                            0 => Some(Timing::Ntsc),
                            1 => Some(Timing::Pal),
                            2 => Some(Timing::Multiple),
                            _ => None,
                        });
                    }
                    _ => {}
                }
            }
            unif.chunks.push(Chunk { id: id_text, data });
            at += 8 + len;
        }
        if !have_board {
            return Err(Error::MissingChunk("MAPR"));
        }
        Ok(unif)
    }

    /// The total bytes of the PRG chunks.
    #[must_use]
    pub fn prg_len(&self) -> usize {
        self.prg.iter().flatten().map(|s| s.len).sum()
    }

    /// The total bytes of the CHR chunks.
    #[must_use]
    pub fn chr_len(&self) -> usize {
        self.chr.iter().flatten().map(|s| s.len).sum()
    }
}

fn set_once(slot: &mut Option<Slice>, data: Slice, at: usize, id: &str) -> Result<()> {
    if slot.is_some() {
        return Err(Error::Malformed {
            offset: at,
            reason: format!("the {id} chunk appears twice"),
        });
    }
    *slot = Some(data);
    Ok(())
}
