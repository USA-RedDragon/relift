//! SSD and DSD disc images: sector dumps of one side, or of both sides with
//! the tracks interleaved (side 0 track 0, side 1 track 0, side 0 track 1, and
//! so on). A track is 10 sectors of 256 bytes. Images may stop early: a short
//! track reads as zero bytes, as the emulators that write them assume.

use crate::catalogue::Catalogue;
use crate::error::{Error, Result};

/// Bytes in a sector.
pub const SECTOR: usize = 256;
/// Sectors in a track.
pub const TRACK_SECTORS: usize = 10;
/// Bytes in a track.
pub const TRACK: usize = SECTOR * TRACK_SECTORS;
/// Tracks on the largest disc a DFS image holds.
pub const MAX_TRACKS: usize = 80;

/// How many sides the image holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Sides {
    /// An SSD image: one side.
    Single,
    /// A DSD image: two sides, track-interleaved.
    Double,
}

impl Sides {
    /// The usual file extension.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Sides::Single => "ssd",
            Sides::Double => "dsd",
        }
    }

    /// The kind a file extension names, if it names one.
    #[must_use]
    pub fn from_extension(ext: &str) -> Option<Sides> {
        match ext.to_ascii_lowercase().as_str() {
            "ssd" => Some(Sides::Single),
            "dsd" => Some(Sides::Double),
            _ => None,
        }
    }
}

/// A disc image split into its sides, each with its catalogue.
#[derive(Clone, Debug)]
pub struct Disc {
    /// The image kind.
    pub sides: Sides,
    /// Whether the kind came from the size alone and the other kind also reads.
    pub ambiguous: bool,
    /// The image length.
    pub len: usize,
    /// Tracks per side the image covers (rounded up).
    pub tracks: usize,
    side: Vec<Vec<u8>>,
    /// The catalogue of each side; `Err` when a side has none that reads.
    pub catalogues: Vec<std::result::Result<Catalogue, Error>>,
}

impl Disc {
    /// Read an image. `kind` is the caller's choice (the file extension);
    /// without one, an image longer than one 80-track side is a DSD and any
    /// other is an SSD, marked `ambiguous` when its DSD reading also has a
    /// catalogue on both sides.
    ///
    /// # Errors
    ///
    /// The image is empty, too long for its kind or too short for a
    /// catalogue.
    /// coverage: bbc/formats ssd dsd
    pub fn parse(bytes: &[u8], kind: Option<Sides>) -> Result<Disc> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        let max = MAX_TRACKS * TRACK * 2;
        if bytes.len() > max {
            return Err(Error::TooLong {
                len: bytes.len(),
                max,
            });
        }
        let sides = kind.unwrap_or(if bytes.len() > MAX_TRACKS * TRACK {
            Sides::Double
        } else {
            Sides::Single
        });
        let one = Disc::split(bytes, sides)?;
        let ambiguous = kind.is_none()
            && sides == Sides::Single
            && one.catalogues[0].is_ok()
            && Disc::split(bytes, Sides::Double)
                .map(|d| d.catalogues.iter().all(std::result::Result::is_ok))
                .unwrap_or(false);
        Ok(Disc { ambiguous, ..one })
    }

    fn split(bytes: &[u8], sides: Sides) -> Result<Disc> {
        let n = match sides {
            Sides::Single => 1,
            Sides::Double => 2,
        };
        if sides == Sides::Single && bytes.len() > MAX_TRACKS * TRACK {
            return Err(Error::TooLong {
                len: bytes.len(),
                max: MAX_TRACKS * TRACK,
            });
        }
        if bytes.len() < 2 * SECTOR {
            return Err(Error::BadSize(bytes.len()));
        }
        let tracks = bytes.len().div_ceil(TRACK * n);
        let mut side = vec![vec![0u8; tracks * TRACK]; n];
        for (i, chunk) in bytes.chunks(TRACK).enumerate() {
            let (s, t) = (i % n, i / n);
            side[s][t * TRACK..t * TRACK + chunk.len()].copy_from_slice(chunk);
        }
        let catalogues = side.iter().map(|b| Catalogue::parse(b)).collect();
        Ok(Disc {
            sides,
            ambiguous: false,
            len: bytes.len(),
            tracks,
            side,
            catalogues,
        })
    }

    /// The bytes of side `s` (0 or 1), padded to whole tracks.
    ///
    /// # Errors
    ///
    /// The image has no such side.
    pub fn side(&self, s: u8) -> Result<&[u8]> {
        self.side
            .get(usize::from(s))
            .map(Vec::as_slice)
            .ok_or(Error::NoSide(s))
    }

    /// The number of sides.
    #[must_use]
    pub fn side_count(&self) -> u8 {
        self.side.len() as u8
    }
}
