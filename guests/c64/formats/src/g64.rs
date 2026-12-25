//! G64 disk images: the raw GCR stream of every half-track (`GCR-1541`
//! signature, version, half-track count, the largest track size, then a
//! table of track offsets and a table of speed entries). A speed entry
//! below 4 is the zone of the whole track; a larger value is the offset of
//! a per-byte speed map, which is kept as is.

use crate::d64::{D64, speed_zone};
use crate::error::{Error, Result};
use crate::gcr;

/// The G64 signature.
pub const MAGIC: &[u8; 8] = b"GCR-1541";

/// The stock half-track count (42 tracks with their half-tracks).
pub const HALF_TRACKS: u8 = 84;

/// The stock largest track size.
pub const MAX_TRACK: u16 = 7928;

/// The speed of one half-track.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Speed {
    /// One zone (0 to 3) for the whole track.
    Zone(u8),
    /// The offset of a per-byte speed map.
    Map(u32),
}

/// One stored half-track.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Track {
    /// The half-track number from 2 (track 1.0) to 2 x the track count.
    pub half: u8,
    /// The GCR stream.
    pub data: Vec<u8>,
    /// The speed.
    pub speed: Speed,
}

/// A G64 image.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct G64 {
    /// The format version (0).
    pub version: u8,
    /// The half-track count of the tables.
    pub half_tracks: u8,
    /// The largest track size the header states.
    pub max_track: u16,
    /// The stored half-tracks, in order.
    pub tracks: Vec<Track>,
}

impl G64 {
    /// Read a G64.
    ///
    /// # Errors
    ///
    /// The header is short or unsigned, or an offset points outside the file.
    pub fn parse(bytes: &[u8]) -> Result<G64> {
        Error::need("G64", 12, bytes.len())?;
        if &bytes[..8] != MAGIC {
            return Err(Error::Signature("G64"));
        }
        let half_tracks = bytes[9];
        let n = usize::from(half_tracks);
        Error::need("G64", 12 + 8 * n, bytes.len())?;
        let le32 = |at: usize| {
            u32::from_le_bytes([bytes[at], bytes[at + 1], bytes[at + 2], bytes[at + 3]])
        };
        let mut tracks = Vec::new();
        for i in 0..n {
            let off = le32(12 + 4 * i) as usize;
            if off == 0 {
                continue;
            }
            if off + 2 > bytes.len() {
                return Err(Error::malformed(
                    "G64",
                    format!("half-track {} at {off}, past the end", i + 2),
                ));
            }
            let len = usize::from(u16::from_le_bytes([bytes[off], bytes[off + 1]]));
            if off + 2 + len > bytes.len() {
                return Err(Error::malformed(
                    "G64",
                    format!("half-track {} runs past the end", i + 2),
                ));
            }
            let s = le32(12 + 4 * n + 4 * i);
            let speed = if s < 4 {
                Speed::Zone(s as u8)
            } else {
                Speed::Map(s)
            };
            tracks.push(Track {
                half: i as u8 + 2,
                data: bytes[off + 2..off + 2 + len].to_vec(),
                speed,
            });
        }
        Ok(G64 {
            version: bytes[8],
            half_tracks,
            max_track: u16::from_le_bytes([bytes[10], bytes[11]]),
            tracks,
        })
    }

    /// The GCR stream of a whole track (1-based), when stored.
    #[must_use]
    pub fn track(&self, track: u8) -> Option<&Track> {
        self.tracks
            .iter()
            .find(|t| u16::from(t.half) == u16::from(track) * 2)
    }

    /// The image of `disk` as the drive would have written it: every whole
    /// track in GCR at its stock speed, half-tracks empty.
    #[must_use]
    pub fn from_d64(disk: &D64) -> G64 {
        let tracks = (1..=disk.geometry.tracks)
            .map(|t| Track {
                half: t * 2,
                data: gcr::encode_track(disk, t),
                speed: Speed::Zone(speed_zone(t)),
            })
            .collect();
        G64 {
            version: 0,
            half_tracks: HALF_TRACKS,
            max_track: MAX_TRACK,
            tracks,
        }
    }

    /// The file bytes; each track sits in a block of the largest size,
    /// padded with `$FF`. Speed maps are written as zone 0.
    #[must_use]
    pub fn to_bytes(&self) -> Vec<u8> {
        let n = usize::from(self.half_tracks);
        let block = usize::from(self.max_track) + 2;
        let mut out = Vec::new();
        out.extend_from_slice(MAGIC);
        out.push(self.version);
        out.push(self.half_tracks);
        out.extend_from_slice(&self.max_track.to_le_bytes());
        let table = out.len();
        out.resize(table + 8 * n, 0);
        for t in &self.tracks {
            let i = usize::from(t.half) - 2;
            if i >= n {
                continue;
            }
            let at = out.len() as u32;
            out[table + 4 * i..table + 4 * i + 4].copy_from_slice(&at.to_le_bytes());
            let zone = match t.speed {
                Speed::Zone(z) => u32::from(z),
                Speed::Map(_) => 0,
            };
            out[table + 4 * n + 4 * i..table + 4 * n + 4 * i + 4]
                .copy_from_slice(&zone.to_le_bytes());
            let len = t.data.len().min(usize::from(self.max_track));
            out.extend_from_slice(&(len as u16).to_le_bytes());
            out.extend_from_slice(&t.data[..len]);
            out.resize(out.len() + block - 2 - len, 0xFF);
        }
        out
    }
}
