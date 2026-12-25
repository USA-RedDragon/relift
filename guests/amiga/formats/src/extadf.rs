//! The extended ADF of UAE: `UAE-1ADF`, then a table of tracks, each an
//! AmigaDOS track (its sector data) or a raw MFM track (its bits), then
//! the track data in table order. The older `UAE--ADF` variant has a
//! fixed 160-track table of a sync word and a length per track; a track
//! with sync 0 is an AmigaDOS track of 5632 bytes.

use crate::adf::{Adf, Density, HEADS, SECTOR};
use crate::be::{put_u16, put_u32, u16_at, u32_at};
use crate::error::{Error, Result};
use crate::mfm;

/// The magic of the current variant.
pub const MAGIC: &[u8; 8] = b"UAE-1ADF";
/// The magic of the old variant.
pub const MAGIC_OLD: &[u8; 8] = b"UAE--ADF";

/// What a track holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum TrackKind {
    /// AmigaDOS sector data, 512 bytes per sector.
    Dos,
    /// Raw MFM bits as the drive reads them; the revolutions recorded are
    /// attached (1 for one revolution).
    Raw {
        /// Revolutions in the track data.
        revolutions: u8,
    },
    /// Raw MFM after a non-standard sync word (old variant only).
    Sync(u16),
}

/// One track of an extended ADF.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Track {
    /// What the data is.
    pub kind: TrackKind,
    /// The track bits (raw tracks); for AmigaDOS tracks, eight per byte.
    pub bits: usize,
    /// The bytes.
    pub data: Vec<u8>,
}

impl Track {
    /// The AmigaDOS sector data of the track: as stored for an AmigaDOS
    /// track, decoded from the MFM for a raw track whose sectors all
    /// decode with good checksums.
    pub fn dos_data(&self, sectors: usize) -> Result<Vec<u8>> {
        match self.kind {
            TrackKind::Dos => Ok(self.data.clone()),
            TrackKind::Raw { .. } => mfm::decode_dos_track(&self.data, self.bits, sectors),
            TrackKind::Sync(s) => Err(Error::Unsupported(format!(
                "a custom track with sync {s:#06x} has no AmigaDOS sectors"
            ))),
        }
    }

    /// The MFM bytes of one revolution of the track, encoding an AmigaDOS
    /// track as trackdisk writes it; `track` is its number.
    #[must_use]
    pub fn mfm(&self, track: u8) -> (Vec<u8>, usize) {
        match self.kind {
            TrackKind::Dos => {
                let m = mfm::encode_track(track, &self.data);
                let bits = m.len() * 8;
                (m, bits)
            }
            TrackKind::Raw { .. } | TrackKind::Sync(_) => (self.data.clone(), self.bits),
        }
    }
}

/// An extended ADF.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ExtAdf {
    /// Whether it is the old `UAE--ADF` variant.
    pub old: bool,
    /// The tracks, cylinder times 2 plus head.
    pub tracks: Vec<Track>,
}

impl ExtAdf {
    /// Whether `b` starts with either magic.
    #[must_use]
    pub fn sniff(b: &[u8]) -> bool {
        b.starts_with(MAGIC) || b.starts_with(MAGIC_OLD)
    }

    /// Read an extended ADF.
    pub fn parse(b: &[u8]) -> Result<ExtAdf> {
        if b.is_empty() {
            return Err(Error::Empty);
        }
        if b.starts_with(MAGIC) {
            Self::parse_new(b)
        } else if b.starts_with(MAGIC_OLD) {
            Self::parse_old(b)
        } else {
            Err(Error::NotThisFormat("no UAE-1ADF or UAE--ADF magic"))
        }
    }

    fn parse_new(b: &[u8]) -> Result<ExtAdf> {
        let short = || Error::Malformed("the extended ADF ends inside its track table".into());
        if b.len() < 12 {
            return Err(short());
        }
        let n = usize::from(u16_at(b, 10));
        let table_end = 12 + n * 12;
        if b.len() < table_end {
            return Err(short());
        }
        let mut at = table_end;
        let mut tracks = Vec::with_capacity(n);
        for t in 0..n {
            let e = 12 + t * 12;
            let ty = u16_at(b, e + 2);
            let len = u32_at(b, e + 4) as usize;
            let bits = u32_at(b, e + 8) as usize;
            let data = b
                .get(at..at + len)
                .ok_or_else(|| {
                    Error::Malformed(format!("track {t} runs past the end of the file"))
                })?
                .to_vec();
            at += len;
            let kind = match ty & 0xFF {
                0 => TrackKind::Dos,
                1 => TrackKind::Raw {
                    revolutions: (ty >> 8) as u8 + 1,
                },
                k => return Err(Error::Unsupported(format!("track {t} has type {k}"))),
            };
            if kind != TrackKind::Dos && bits > len * 8 {
                return Err(Error::Malformed(format!(
                    "track {t} says {bits} bits in {len} bytes"
                )));
            }
            let bits = if kind == TrackKind::Dos {
                len * 8
            } else {
                bits
            };
            tracks.push(Track { kind, bits, data });
        }
        Ok(ExtAdf { old: false, tracks })
    }

    fn parse_old(b: &[u8]) -> Result<ExtAdf> {
        let n = 160;
        let table_end = 8 + n * 4;
        if b.len() < table_end {
            return Err(Error::Malformed(
                "the old extended ADF ends inside its track table".into(),
            ));
        }
        let mut at = table_end;
        let mut tracks = Vec::with_capacity(n);
        for t in 0..n {
            let sync = u16_at(b, 8 + t * 4);
            let len = usize::from(u16_at(b, 8 + t * 4 + 2));
            let data = b
                .get(at..at + len)
                .ok_or_else(|| {
                    Error::Malformed(format!("track {t} runs past the end of the file"))
                })?
                .to_vec();
            at += len;
            let kind = if sync == 0 {
                TrackKind::Dos
            } else {
                TrackKind::Sync(sync)
            };
            tracks.push(Track {
                kind,
                bits: len * 8,
                data,
            });
        }
        Ok(ExtAdf { old: true, tracks })
    }

    /// The image as `UAE-1ADF` bytes.
    #[must_use]
    pub fn to_bytes(&self) -> Vec<u8> {
        let mut out = vec![0u8; 12 + self.tracks.len() * 12];
        out[..8].copy_from_slice(MAGIC);
        put_u16(&mut out, 10, self.tracks.len() as u16);
        for (t, tr) in self.tracks.iter().enumerate() {
            let e = 12 + t * 12;
            let ty = match tr.kind {
                TrackKind::Dos | TrackKind::Sync(_) => 0,
                TrackKind::Raw { revolutions } => 1 | (u16::from(revolutions.max(1) - 1) << 8),
            };
            put_u16(&mut out, e + 2, ty);
            put_u32(&mut out, e + 4, tr.data.len() as u32);
            let bits = if tr.kind == TrackKind::Dos {
                0
            } else {
                tr.bits
            };
            put_u32(&mut out, e + 8, bits as u32);
        }
        for tr in &self.tracks {
            out.extend_from_slice(&tr.data);
        }
        out
    }

    /// Wrap a plain ADF, every track an AmigaDOS track.
    #[must_use]
    pub fn from_adf(adf: &Adf) -> ExtAdf {
        let tracks = (0..adf.tracks())
            .map(|t| {
                let data = adf.track(t).expect("track in range").to_vec();
                Track {
                    kind: TrackKind::Dos,
                    bits: data.len() * 8,
                    data,
                }
            })
            .collect();
        ExtAdf { old: false, tracks }
    }

    /// The density, from the AmigaDOS tracks' size or the longest raw
    /// track.
    #[must_use]
    pub fn density(&self) -> Density {
        let hd = self.tracks.iter().any(|t| match t.kind {
            TrackKind::Dos => t.data.len() > Density::Double.track_bytes(),
            _ => t.bits > mfm::TRACK_DD * 8 * 3 / 2,
        });
        if hd { Density::High } else { Density::Double }
    }

    /// The disk as a plain ADF when every track holds AmigaDOS sectors
    /// (stored, or raw with good checksums); the first track that does not
    /// is the error.
    pub fn to_adf(&self) -> Result<Adf> {
        let density = self.density();
        let sectors = density.sectors();
        let mut data = Vec::with_capacity(self.tracks.len() * sectors * SECTOR);
        for (t, tr) in self.tracks.iter().enumerate() {
            let d = tr
                .dos_data(sectors)
                .map_err(|e| Error::Unsupported(format!("track {t}: {e}")))?;
            if d.len() != sectors * SECTOR {
                return Err(Error::Malformed(format!(
                    "track {t} holds {} bytes, not {}",
                    d.len(),
                    sectors * SECTOR
                )));
            }
            data.extend(d);
        }
        if !self.tracks.len().is_multiple_of(HEADS) {
            data.resize(data.len() + sectors * SECTOR, 0);
        }
        Adf::parse(data)
    }
}
