//! JV1 disk images: 256-byte sectors with no header, 10 sectors a track,
//! one side, single density, tracks in order. The Model I's DOS puts its
//! directory on track 17, which JV1 marks deleted by convention.

use crate::disk::{Dam, Sector};
use crate::error::{Error, Result};

/// Bytes per sector.
pub const SECTOR_LEN: usize = 256;
/// Sectors per track.
pub const SECTORS: usize = 10;
/// Bytes per track.
pub const TRACK_LEN: usize = SECTOR_LEN * SECTORS;
/// The directory track, read with the deleted data mark.
pub const DIRECTORY_TRACK: u8 = 17;

/// A JV1 image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Jv1 {
    /// Whole tracks.
    pub tracks: usize,
    /// Every sector, track by track.
    pub sectors: Vec<Sector>,
}

impl Jv1 {
    /// Parse a JV1 image.
    ///
    /// # Errors
    ///
    /// The image is empty, not a whole number of tracks, or over 255
    /// tracks.
    pub fn parse(bytes: &[u8]) -> Result<Jv1> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        if !bytes.len().is_multiple_of(TRACK_LEN) {
            return Err(Error::Unsupported(format!(
                "{} bytes is not a whole number of 2560-byte JV1 tracks",
                bytes.len()
            )));
        }
        let tracks = bytes.len() / TRACK_LEN;
        if tracks > 255 {
            return Err(Error::Unsupported(format!("{tracks} tracks")));
        }
        let mut sectors = Vec::with_capacity(tracks * SECTORS);
        for t in 0..tracks {
            for s in 0..SECTORS {
                let offset = t * TRACK_LEN + s * SECTOR_LEN;
                let track = t as u8;
                sectors.push(Sector {
                    track,
                    side: 0,
                    id_track: track,
                    id_side: 0,
                    sector: s as u8,
                    size_code: 1,
                    double_density: false,
                    dam: if track == DIRECTORY_TRACK {
                        Dam::Deleted
                    } else {
                        Dam::Normal
                    },
                    id_crc_ok: true,
                    data_crc_ok: true,
                    offset,
                    data: bytes[offset..offset + SECTOR_LEN].to_vec(),
                });
            }
        }
        Ok(Jv1 { tracks, sectors })
    }

    /// Whether the track count is one a drive of the time had: 35, 40 or 80.
    pub fn standard_tracks(&self) -> bool {
        matches!(self.tracks, 35 | 40 | 80)
    }
}
