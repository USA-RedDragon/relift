//! `.nib` images: 35 tracks of 6656 disk bytes.

use crate::error::{Error, Result};
use crate::track::{Disk, Track};

/// Disk bytes per track.
pub const TRACK_LEN: usize = 6656;
/// Bytes of a 35-track image.
pub const LEN: usize = 35 * TRACK_LEN;

/// The disk of a `.nib` image: each track is its bytes as eight-bit cells.
///
/// # Errors
///
/// The image is not 232,960 bytes.
pub fn parse(bytes: &[u8]) -> Result<Disk> {
    if bytes.len() != LEN {
        return Err(Error::UnknownFormat(bytes.len()));
    }
    Ok(Disk::from_whole_tracks(
        bytes.chunks(TRACK_LEN).map(Track::from_nibbles).collect(),
    ))
}
