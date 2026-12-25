//! Atari ST `.msa` floppy images (Magic Shadow Archiver): a 10-byte
//! big-endian header (`$0E0F`, sectors per track, heads minus one, first and
//! last cylinder), then for each cylinder and head a length word and the
//! track's bytes, stored as they are when the length is the whole track and
//! run-length packed otherwise (`$E5`, the byte, a big-endian count).
//!
//! Packers differ in where they break runs, so the stored body of every
//! track is kept: [`to_bytes`] writes a track that still unpacks to the
//! disk's data as it was stored, and packs only the tracks that changed.
//! Cylinders before the first stored one are empty track slots.
//!
//! Layout: the public MSA format notes; own code. Malformed input gives an
//! error, never a panic.

use std::fmt;

use crate::d88::{D88Disk, D88MediaType, D88Sector};

/// The magic word at the start of an `.msa` file.
pub const MAGIC: u16 = 0x0E0F;
/// The bytes of the header.
pub const HEADER_LEN: usize = 10;
/// The bytes of one sector.
pub const SECTOR_SIZE: usize = 512;
const RUN: u8 = 0xE5;

/// The `.msa` header.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct MsaHeader {
    /// Sectors per track.
    pub sectors: u16,
    /// Heads, 1 or 2.
    pub heads: u16,
    /// The first cylinder stored.
    pub first: u16,
    /// The last cylinder stored.
    pub last: u16,
}

/// What [`to_bytes`] needs to write an image back unchanged: the header and
/// the stored body of every track in file order.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MsaExtra {
    /// The header.
    pub header: MsaHeader,
    /// The stored body of each track, cylinder then head.
    pub bodies: Vec<Vec<u8>>,
}

/// Why bytes are not an `.msa` image.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum MsaError {
    /// Shorter than a structure it declares.
    Truncated {
        /// What was being read.
        what: &'static str,
    },
    /// The first word is not `$0E0F`.
    BadMagic(u16),
    /// A header field out of range.
    BadHeader(&'static str),
    /// A packed track that does not unpack to a whole track.
    BadTrack {
        /// Cylinder.
        cylinder: u16,
        /// Head.
        head: u16,
    },
}

impl std::error::Error for MsaError {}

impl fmt::Display for MsaError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            MsaError::Truncated { what } => write!(f, "MSA image ends inside the {what}"),
            MsaError::BadMagic(m) => write!(f, "MSA image starts with {m:#06x}, not 0x0e0f"),
            MsaError::BadHeader(what) => write!(f, "MSA header has an invalid {what}"),
            MsaError::BadTrack { cylinder, head } => {
                write!(
                    f,
                    "MSA track {cylinder}.{head} does not unpack to a whole track"
                )
            }
        }
    }
}

fn be16(b: &[u8], at: usize) -> u16 {
    u16::from_be_bytes([b[at], b[at + 1]])
}

/// Whether `data` starts with the `.msa` magic word.
#[must_use]
pub fn has_magic(data: &[u8]) -> bool {
    data.len() >= 2 && be16(data, 0) == MAGIC
}

/// Reads the header.
///
/// # Errors
///
/// Too short, a wrong magic word, or a field out of range.
pub fn header(data: &[u8]) -> Result<MsaHeader, MsaError> {
    if data.len() < HEADER_LEN {
        return Err(MsaError::Truncated { what: "header" });
    }
    let magic = be16(data, 0);
    if magic != MAGIC {
        return Err(MsaError::BadMagic(magic));
    }
    let h = MsaHeader {
        sectors: be16(data, 2),
        heads: be16(data, 4) + 1,
        first: be16(data, 6),
        last: be16(data, 8),
    };
    if !(1..=21).contains(&h.sectors) {
        return Err(MsaError::BadHeader("sector count"));
    }
    if h.heads > 2 {
        return Err(MsaError::BadHeader("head count"));
    }
    if h.first > h.last || h.last > 89 {
        return Err(MsaError::BadHeader("cylinder range"));
    }
    Ok(h)
}

fn unpack(body: &[u8], want: usize) -> Option<Vec<u8>> {
    let mut out = Vec::with_capacity(want);
    let mut i = 0;
    while i < body.len() {
        if body[i] == RUN {
            if i + 4 > body.len() {
                return None;
            }
            let count = usize::from(be16(body, i + 2));
            if out.len() + count > want {
                return None;
            }
            out.resize(out.len() + count, body[i + 1]);
            i += 4;
        } else {
            if out.len() == want {
                return None;
            }
            out.push(body[i]);
            i += 1;
        }
    }
    (out.len() == want).then_some(out)
}

fn track_bytes(body: &[u8], want: usize) -> Option<Vec<u8>> {
    if body.len() == want {
        Some(body.to_vec())
    } else {
        unpack(body, want)
    }
}

/// Packs a track's bytes the way most MSA writers do: runs of four or more
/// equal bytes, and every `$E5`, become a run; the packed form is kept only
/// when it is shorter.
#[must_use]
pub fn pack(raw: &[u8]) -> Vec<u8> {
    let mut out = Vec::new();
    let mut i = 0;
    while i < raw.len() {
        let byte = raw[i];
        let mut j = i + 1;
        while j < raw.len() && raw[j] == byte && j - i < 0xFFFF {
            j += 1;
        }
        let n = j - i;
        if n >= 4 || byte == RUN {
            out.push(RUN);
            out.push(byte);
            out.extend_from_slice(&(n as u16).to_be_bytes());
        } else {
            out.extend(std::iter::repeat_n(byte, n));
        }
        i = j;
    }
    if out.len() < raw.len() {
        out
    } else {
        raw.to_vec()
    }
}

/// Parses an `.msa` image.
///
/// # Errors
///
/// A bad header, a truncated track or a track that does not unpack to a
/// whole track.
pub fn from_bytes(data: &[u8]) -> Result<(D88Disk, MsaExtra), MsaError> {
    let h = header(data)?;
    let track_len = usize::from(h.sectors) * SECTOR_SIZE;
    let mut at = HEADER_LEN;
    let mut tracks: Vec<Option<Vec<D88Sector>>> = vec![None; usize::from(h.first) * 2];
    let mut bodies = Vec::new();
    for cylinder in h.first..=h.last {
        for head in 0..2u16 {
            if head >= h.heads {
                tracks.push(None);
                continue;
            }
            if at + 2 > data.len() {
                return Err(MsaError::Truncated {
                    what: "track length",
                });
            }
            let len = usize::from(be16(data, at));
            at += 2;
            if at + len > data.len() {
                return Err(MsaError::Truncated { what: "track" });
            }
            let body = &data[at..at + len];
            let raw = track_bytes(body, track_len).ok_or(MsaError::BadTrack { cylinder, head })?;
            let sectors = raw
                .as_chunks::<SECTOR_SIZE>()
                .0
                .iter()
                .enumerate()
                .map(|(i, d)| D88Sector {
                    cylinder: cylinder as u8,
                    head: head as u8,
                    record: i as u8 + 1,
                    size_code: 2,
                    sector_count: h.sectors,
                    mfm_flag: 0,
                    deleted: 0,
                    status: 0,
                    reserved: [0; 5],
                    data: d.to_vec(),
                    source_offset: (len == track_len).then_some((at + i * SECTOR_SIZE) as u64),
                    extra: None,
                })
                .collect();
            tracks.push(Some(sectors));
            bodies.push(body.to_vec());
            at += len;
        }
    }
    let media = if h.sectors >= 15 {
        D88MediaType::Disk2HD
    } else {
        D88MediaType::Disk2DD
    };
    Ok((
        D88Disk::from_tracks(String::new(), false, media, tracks),
        MsaExtra { header: h, bodies },
    ))
}

fn track_data(disk: &D88Disk, cylinder: u8, head: u8, sectors: u16) -> Option<Vec<u8>> {
    let mut out = Vec::with_capacity(usize::from(sectors) * SECTOR_SIZE);
    for record in 1..=sectors as u8 {
        let s = disk.find_sector(cylinder, head, record, 2)?;
        if s.data.len() != SECTOR_SIZE {
            return None;
        }
        out.extend_from_slice(&s.data);
    }
    Some(out)
}

/// The header that describes `disk` as an `.msa` image: the extra's header
/// when the disk still has its layout, otherwise one from track 0.
fn header_for(disk: &D88Disk, extra: Option<&MsaExtra>) -> MsaHeader {
    if let Some(e) = extra {
        return e.header;
    }
    let slots = disk.track_slot_count();
    let heads = if (1..slots).step_by(2).any(|t| disk.sector_count(t) > 0) {
        2
    } else {
        1
    };
    let first = (0..slots)
        .find(|&t| disk.sector_count(t) > 0)
        .map_or(0, |t| (t / 2) as u16);
    MsaHeader {
        sectors: u16::try_from(disk.sector_count(first as usize * 2)).unwrap_or(9),
        heads,
        first,
        last: u16::try_from(slots.div_ceil(2))
            .unwrap_or(1)
            .saturating_sub(1),
    }
}

/// Writes `disk` as an `.msa` image: a track whose data still equals what its
/// stored body unpacks to is written as stored, any other is packed.
#[must_use]
pub fn to_bytes(disk: &D88Disk, extra: Option<&MsaExtra>) -> Vec<u8> {
    let h = header_for(disk, extra);
    let mut out = Vec::new();
    for w in [MAGIC, h.sectors, h.heads - 1, h.first, h.last] {
        out.extend_from_slice(&w.to_be_bytes());
    }
    let track_len = usize::from(h.sectors) * SECTOR_SIZE;
    let mut stored = extra.map(|e| e.bodies.iter());
    for cylinder in h.first..=h.last {
        for head in 0..h.heads {
            let data = track_data(disk, cylinder as u8, head as u8, h.sectors)
                .unwrap_or_else(|| vec![0; track_len]);
            let old = stored.as_mut().and_then(Iterator::next);
            let body = match old {
                Some(b) if track_bytes(b, track_len).as_deref() == Some(&data[..]) => b.clone(),
                _ => pack(&data),
            };
            out.extend_from_slice(&(body.len() as u16).to_be_bytes());
            out.extend_from_slice(&body);
        }
    }
    out
}

/// Whether `disk` can be written as `.msa` without loss: every track from the
/// first stored cylinder holds the same 512-byte sectors 1..n, clean.
pub(crate) fn is_representable(disk: &D88Disk, extra: Option<&MsaExtra>) -> bool {
    let h = header_for(disk, extra);
    let slots = disk.track_slot_count();
    if slots > usize::from(h.last + 1) * 2 {
        return false;
    }
    (0..slots).all(|t| {
        let cylinder = (t / 2) as u16;
        let head = (t % 2) as u16;
        let stored = cylinder >= h.first && head < h.heads;
        if !stored {
            return disk.sector_count(t) == 0;
        }
        disk.sector_count(t) == usize::from(h.sectors)
            && (1..=h.sectors as u8).all(|r| {
                disk.find_sector(cylinder as u8, head as u8, r, 2)
                    .is_some_and(|s| s.data.len() == SECTOR_SIZE && s.status == 0 && s.deleted == 0)
            })
    })
}
