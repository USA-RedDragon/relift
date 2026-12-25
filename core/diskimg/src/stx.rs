//! Atari ST `.stx` floppy images (Pasti): what the WD1772 returned for each
//! track, kept so [`Stx::to_bytes`] writes the input back unchanged.
//!
//! A 16-byte file header (`RSY\0`, version 3, the imaging tool, the track
//! record count, a revision), then one record per track: a 16-byte track
//! header (record size, fuzzy mask size, sector count, flags, track length
//! in bytes, the cylinder in bits 0-6 and the head in bit 7), then for a
//! track with sector descriptors one 16-byte descriptor per sector (data
//! offset, ID position in bits from the index, read time in 1/16384 of the
//! nominal time, the six ID bytes C H R N and the CRC, the WD1772 status),
//! the fuzzy masks of the sectors that have them, and the track data area
//! (an optional raw Read Track image with an optional sync offset, then the
//! sector data and any timing records). A track without descriptors holds
//! plain 512-byte sectors. All words are little-endian.
//!
//! Each record keeps its header, descriptors, fuzzy area and data area as
//! stored; the sector view ([`StxTrack::sectors`]) is derived from them.
//!
//! Layout: the public Pasti format notes, cross-checked against MAME's
//! `formats/pasti_dsk.cpp` (BSD-3-Clause); own code. Malformed input gives an
//! error, never a panic.

use std::fmt;
use std::ops::Range;

use crate::d88::{
    D88_DELETED_MARK, D88_STATUS_DATA_CRC_ERROR, D88_STATUS_DELETED, D88_STATUS_ID_CRC_ERROR,
    D88_STATUS_NO_DATA_ADDRESS_MARK, D88_STATUS_NORMAL, D88Disk, D88MediaType, D88Sector,
    SectorExtra, TrackExtra,
};

/// The signature of an `.stx` file.
pub const SIGNATURE: &[u8; 4] = b"RSY\0";
/// The bytes of the file header.
pub const FILE_HEADER_LEN: usize = 16;
/// The bytes of a track header.
pub const TRACK_HEADER_LEN: usize = 16;
/// The bytes of a sector descriptor.
pub const DESCRIPTOR_LEN: usize = 16;

/// Track flag: the record has sector descriptors.
pub const TRK_SECTORS: u16 = 0x0001;
/// Track flag: the data area starts with a raw Read Track image.
pub const TRK_IMAGE: u16 = 0x0040;
/// Track flag: the raw image starts with a sync offset word.
pub const TRK_SYNC: u16 = 0x0080;

/// WD1772 status bit kept by Pasti: the sector has variable bit widths.
pub const FDC_TIMING: u8 = 0x01;
/// WD1772 status: CRC error.
pub const FDC_CRC: u8 = 0x08;
/// WD1772 status: record not found (no data field).
pub const FDC_RNF: u8 = 0x10;
/// WD1772 status: deleted data mark.
pub const FDC_DELETED: u8 = 0x20;
/// Pasti status bit: the sector has a fuzzy mask.
pub const FDC_FUZZY: u8 = 0x80;

/// Why bytes are not an `.stx` image.
#[derive(Debug, Clone, PartialEq, Eq)]
#[non_exhaustive]
pub enum StxError {
    /// Shorter than a structure it declares.
    Truncated {
        /// What was being read.
        what: &'static str,
        /// The byte offset in the file.
        at: usize,
    },
    /// The first four bytes are not `RSY\0`.
    BadSignature,
    /// A version other than 3.
    BadVersion(u16),
    /// A track record smaller than its header.
    BadRecord {
        /// The byte offset of the record.
        at: usize,
        /// Its declared size.
        size: u32,
    },
}

impl std::error::Error for StxError {}

impl fmt::Display for StxError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            StxError::Truncated { what, at } => {
                write!(f, "STX image ends inside the {what} at byte {at}")
            }
            StxError::BadSignature => write!(f, "STX image does not start with RSY\\0"),
            StxError::BadVersion(v) => write!(f, "STX version {v} is not 3"),
            StxError::BadRecord { at, size } => {
                write!(f, "STX track record at byte {at} declares {size} bytes")
            }
        }
    }
}

fn le16(b: &[u8], at: usize) -> u16 {
    u16::from_le_bytes([b[at], b[at + 1]])
}

fn le32(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

/// Where one sector's data and fuzzy mask sit in a track record.
pub type SectorSpan = (Range<usize>, Option<Range<usize>>);

/// Whether `data` starts with the `.stx` signature.
#[must_use]
pub fn has_magic(data: &[u8]) -> bool {
    data.starts_with(SIGNATURE)
}

/// One sector as the controller finds it, derived from a descriptor.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct StxSector<'a> {
    /// The C field of the ID.
    pub c: u8,
    /// The H field of the ID.
    pub h: u8,
    /// The R field of the ID.
    pub r: u8,
    /// The N field of the ID: the data has `128 << (n & 3)` bytes.
    pub n: u8,
    /// The ID CRC as stored.
    pub id_crc: u16,
    /// The WD1772 status as stored.
    pub status: u8,
    /// The ID position in data bits from the index pulse (MAME's
    /// `pasti_dsk.cpp` takes it as bits and divides by 8 for bytes).
    pub position: u16,
    /// The read time as stored; 16384 is nominal and 0 means nominal (MAME
    /// reads it as a ratio to 16384).
    pub read_time: u16,
    /// The data; empty for a record-not-found sector.
    pub data: &'a [u8],
    /// The fuzzy mask (one byte per data byte), for a fuzzy sector.
    pub fuzzy: Option<&'a [u8]>,
}

impl StxSector<'_> {
    /// The data length the ID declares.
    #[must_use]
    pub fn declared_len(&self) -> usize {
        128 << (self.n & 3)
    }
}

/// One track record, kept as stored.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct StxTrack {
    /// The 16-byte track header.
    pub header: [u8; TRACK_HEADER_LEN],
    /// The sector descriptors, 16 bytes each (empty for a plain track).
    pub descriptors: Vec<u8>,
    /// The fuzzy mask area.
    pub fuzzy: Vec<u8>,
    /// The track data area (for a plain track, the sectors).
    pub data: Vec<u8>,
}

impl StxTrack {
    /// The cylinder.
    #[must_use]
    pub fn cylinder(&self) -> u8 {
        self.header[14] & 0x7F
    }

    /// The head.
    #[must_use]
    pub fn head(&self) -> u8 {
        self.header[14] >> 7
    }

    /// The track flags.
    #[must_use]
    pub fn flags(&self) -> u16 {
        le16(&self.header, 10)
    }

    /// The sector count.
    #[must_use]
    pub fn sector_count(&self) -> usize {
        usize::from(le16(&self.header, 8))
    }

    /// The track length in bytes as recorded.
    #[must_use]
    pub fn length(&self) -> u16 {
        le16(&self.header, 12)
    }

    /// The raw Read Track image and its sync offset, when the record has one.
    #[must_use]
    pub fn raw_track(&self) -> Option<(&[u8], Option<u16>)> {
        let flags = self.flags();
        if flags & TRK_SECTORS == 0 || flags & TRK_IMAGE == 0 {
            return None;
        }
        let mut at = 0;
        let sync = if flags & TRK_SYNC != 0 {
            at = 2;
            Some(le16(self.data.get(0..2)?, 0))
        } else {
            None
        };
        let size = usize::from(le16(self.data.get(at..at + 2)?, 0));
        Some((self.data.get(at + 2..at + 2 + size)?, sync))
    }

    /// Where each sector's data and fuzzy mask sit in [`StxTrack::data`] and
    /// [`StxTrack::fuzzy`], in rotation order, or `None` when a descriptor
    /// points outside the record.
    #[must_use]
    pub fn spans(&self) -> Option<Vec<SectorSpan>> {
        let count = self.sector_count();
        if self.flags() & TRK_SECTORS == 0 {
            return (0..count)
                .map(|i| {
                    let r = i * 512..(i + 1) * 512;
                    (r.end <= self.data.len()).then_some((r, None))
                })
                .collect();
        }
        if self.descriptors.len() < count * DESCRIPTOR_LEN {
            return None;
        }
        let mut fuzzy_at = 0;
        let mut out = Vec::with_capacity(count);
        for d in self
            .descriptors
            .as_chunks::<DESCRIPTOR_LEN>()
            .0
            .iter()
            .take(count)
        {
            let status = d[14];
            let len = 128usize << (d[11] & 3);
            let data = if status & FDC_RNF != 0 {
                0..0
            } else {
                let off = le32(d, 0) as usize;
                let end = off.checked_add(len)?;
                if end > self.data.len() {
                    return None;
                }
                off..end
            };
            let fuzzy = if status & FDC_FUZZY != 0 {
                let r = fuzzy_at..fuzzy_at + len;
                if r.end > self.fuzzy.len() {
                    return None;
                }
                fuzzy_at = r.end;
                Some(r)
            } else {
                None
            };
            out.push((data, fuzzy));
        }
        Some(out)
    }

    /// The sectors in rotation order, or `None` when a descriptor points
    /// outside the record.
    #[must_use]
    pub fn sectors(&self) -> Option<Vec<StxSector<'_>>> {
        let spans = self.spans()?;
        if self.flags() & TRK_SECTORS == 0 {
            return Some(
                spans
                    .into_iter()
                    .enumerate()
                    .map(|(i, (data, _))| StxSector {
                        c: self.cylinder(),
                        h: self.head(),
                        r: i as u8 + 1,
                        n: 2,
                        id_crc: 0,
                        status: 0,
                        position: 0,
                        read_time: 0,
                        data: &self.data[data],
                        fuzzy: None,
                    })
                    .collect(),
            );
        }
        Some(
            self.descriptors
                .as_chunks::<DESCRIPTOR_LEN>()
                .0
                .iter()
                .zip(spans)
                .map(|(d, (data, fuzzy))| StxSector {
                    c: d[8],
                    h: d[9],
                    r: d[10],
                    n: d[11],
                    id_crc: u16::from_be_bytes([d[12], d[13]]),
                    status: d[14],
                    position: le16(d, 4),
                    read_time: le16(d, 6),
                    data: &self.data[data],
                    fuzzy: fuzzy.map(|f| &self.fuzzy[f]),
                })
                .collect(),
        )
    }
}

/// An `.stx` image, kept as stored.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Stx {
    /// The 16-byte file header.
    pub header: [u8; FILE_HEADER_LEN],
    /// The track records in file order.
    pub tracks: Vec<StxTrack>,
    /// Bytes after the last track record.
    pub trailing: Vec<u8>,
}

impl Stx {
    /// Parses an `.stx` image.
    ///
    /// # Errors
    ///
    /// A bad signature or version, or a track record that runs past the file
    /// or past its own declared size.
    pub fn from_bytes(data: &[u8]) -> Result<Self, StxError> {
        if data.len() < FILE_HEADER_LEN {
            return Err(StxError::Truncated {
                what: "file header",
                at: 0,
            });
        }
        if !has_magic(data) {
            return Err(StxError::BadSignature);
        }
        let version = le16(data, 4);
        if version != 3 {
            return Err(StxError::BadVersion(version));
        }
        let mut header = [0u8; FILE_HEADER_LEN];
        header.copy_from_slice(&data[..FILE_HEADER_LEN]);
        let records = usize::from(data[10]);
        let mut at = FILE_HEADER_LEN;
        let mut tracks = Vec::with_capacity(records);
        for _ in 0..records {
            if at + TRACK_HEADER_LEN > data.len() {
                return Err(StxError::Truncated {
                    what: "track header",
                    at,
                });
            }
            let size = le32(data, at);
            let end = at
                .checked_add(size as usize)
                .filter(|&e| e <= data.len())
                .ok_or(StxError::Truncated {
                    what: "track record",
                    at,
                })?;
            if (size as usize) < TRACK_HEADER_LEN {
                return Err(StxError::BadRecord { at, size });
            }
            let rec = &data[at..end];
            let mut th = [0u8; TRACK_HEADER_LEN];
            th.copy_from_slice(&rec[..TRACK_HEADER_LEN]);
            let fuzzy_len = le32(&th, 4) as usize;
            let count = usize::from(le16(&th, 8));
            let flags = le16(&th, 10);
            let body = &rec[TRACK_HEADER_LEN..];
            let desc_len = if flags & TRK_SECTORS != 0 {
                count * DESCRIPTOR_LEN
            } else {
                0
            };
            let fuzzy_len = if flags & TRK_SECTORS != 0 {
                fuzzy_len
            } else {
                0
            };
            if desc_len + fuzzy_len > body.len() {
                return Err(StxError::Truncated {
                    what: "sector descriptors",
                    at,
                });
            }
            let track = StxTrack {
                header: th,
                descriptors: body[..desc_len].to_vec(),
                fuzzy: body[desc_len..desc_len + fuzzy_len].to_vec(),
                data: body[desc_len + fuzzy_len..].to_vec(),
            };
            if track.sectors().is_none() {
                return Err(StxError::Truncated {
                    what: "sector data",
                    at,
                });
            }
            tracks.push(track);
            at = end;
        }
        Ok(Stx {
            header,
            tracks,
            trailing: data[at..].to_vec(),
        })
    }

    /// The imaging tool's id.
    #[must_use]
    pub fn tool(&self) -> u16 {
        le16(&self.header, 6)
    }

    /// The revision: 2 adds per-sector timing records.
    #[must_use]
    pub fn revision(&self) -> u8 {
        self.header[11]
    }

    /// The track record of `cylinder`, `head`.
    #[must_use]
    pub fn track(&self, cylinder: u8, head: u8) -> Option<&StxTrack> {
        self.tracks
            .iter()
            .find(|t| t.cylinder() == cylinder && t.head() == head)
    }

    /// The image as stored.
    #[must_use]
    pub fn to_bytes(&self) -> Vec<u8> {
        let mut out = self.header.to_vec();
        for t in &self.tracks {
            out.extend_from_slice(&t.header);
            out.extend_from_slice(&t.descriptors);
            out.extend_from_slice(&t.fuzzy);
            out.extend_from_slice(&t.data);
        }
        out.extend_from_slice(&self.trailing);
        out
    }
}

fn d88_status(status: u8) -> (u8, u8) {
    let crc = status & FDC_CRC != 0;
    let rnf = status & FDC_RNF != 0;
    let deleted = status & FDC_DELETED != 0;
    let code = match (crc, rnf) {
        (true, true) => D88_STATUS_ID_CRC_ERROR,
        (true, false) => D88_STATUS_DATA_CRC_ERROR,
        (false, true) => D88_STATUS_NO_DATA_ADDRESS_MARK,
        (false, false) if deleted => D88_STATUS_DELETED,
        (false, false) => D88_STATUS_NORMAL,
    };
    (code, if deleted { D88_DELETED_MARK } else { 0 })
}

impl Stx {
    /// The disk in the shared sector model: every sector's ID as recorded,
    /// its WD1772 status as a D88 status and deleted flag, its fuzzy mask,
    /// ID position and read time as [`SectorExtra`], and each track's raw
    /// Read Track bytes and sync offset as [`TrackExtra`]. A plain track gives
    /// 512-byte sectors 1 to n with nothing extra. Per-block timing records
    /// stay in the container.
    #[must_use]
    pub fn to_disk(&self) -> D88Disk {
        let slots = self
            .tracks
            .iter()
            .map(|t| usize::from(t.cylinder()) * 2 + usize::from(t.head()) + 1)
            .max()
            .unwrap_or(0);
        let mut tracks: Vec<Option<Vec<D88Sector>>> = vec![None; slots];
        let mut extras = Vec::new();
        for t in &self.tracks {
            let index = usize::from(t.cylinder()) * 2 + usize::from(t.head());
            let Some(sectors) = t.sectors() else {
                continue;
            };
            let count = u16::try_from(sectors.len()).unwrap_or(u16::MAX);
            let plain = t.flags() & TRK_SECTORS == 0;
            tracks[index] = Some(
                sectors
                    .iter()
                    .map(|s| {
                        let (status, deleted) = d88_status(s.status);
                        let extra = (!plain).then(|| {
                            Box::new(SectorExtra {
                                fuzzy: s.fuzzy.map(<[u8]>::to_vec),
                                position: Some(u32::from(s.position)),
                                read_time: s.read_time,
                                ..SectorExtra::default()
                            })
                        });
                        D88Sector {
                            cylinder: s.c,
                            head: s.h,
                            record: s.r,
                            size_code: s.n,
                            sector_count: count,
                            mfm_flag: 0,
                            deleted,
                            status,
                            reserved: [0; 5],
                            data: s.data.to_vec(),
                            source_offset: None,
                            extra,
                        }
                    })
                    .collect(),
            );
            if let Some((raw, sync)) = t.raw_track() {
                extras.push((
                    index,
                    TrackExtra {
                        raw: Some(raw.to_vec()),
                        raw_sync: u32::from(sync.unwrap_or(0)),
                        ..TrackExtra::default()
                    },
                ));
            }
        }
        let mut disk = D88Disk::from_tracks(String::new(), false, D88MediaType::Disk2DD, tracks);
        for (index, extra) in extras {
            disk.set_track_extra(index, Some(extra));
        }
        disk
    }

    /// The container with the sector data and fuzzy masks of `disk` written
    /// back, or why it cannot hold them: every track record keeps its
    /// sectors, IDs, status and data lengths.
    ///
    /// # Errors
    ///
    /// A message naming what the container cannot hold.
    pub fn with_disk(&self, disk: &D88Disk) -> Result<Stx, &'static str> {
        let mut out = self.clone();
        let recorded: usize = out.tracks.iter().map(StxTrack::sector_count).sum();
        let present: usize = (0..disk.track_slot_count())
            .map(|i| disk.sector_count(i))
            .sum();
        if present != recorded {
            return Err("an STX image cannot add or remove sectors");
        }
        for t in &mut out.tracks {
            let index = usize::from(t.cylinder()) * 2 + usize::from(t.head());
            let ours = t.sectors().ok_or("an STX track record is damaged")?;
            let theirs = disk.track_sectors(index);
            if theirs.len() != ours.len() {
                return Err("an STX image cannot add or remove sectors");
            }
            for (a, b) in ours.iter().zip(theirs) {
                let (status, deleted) = d88_status(a.status);
                if [a.c, a.h, a.r, a.n] != [b.cylinder, b.head, b.record, b.size_code]
                    || (status, deleted) != (b.status, b.deleted)
                {
                    return Err("an STX image cannot change a sector ID or status");
                }
                if a.data.len() != b.data.len() {
                    return Err("an STX image cannot change a sector's data length");
                }
                let fuzzy = b.extra.as_deref().and_then(|e| e.fuzzy.as_deref());
                if a.fuzzy.map(<[u8]>::len) != fuzzy.map(<[u8]>::len) {
                    return Err("an STX image cannot add, drop or resize a fuzzy mask");
                }
            }
            let spans = t.spans().ok_or("an STX track record is damaged")?;
            for ((data, fuzzy), b) in spans.into_iter().zip(theirs) {
                t.data[data].copy_from_slice(&b.data);
                if let (Some(f), Some(m)) =
                    (fuzzy, b.extra.as_deref().and_then(|e| e.fuzzy.as_deref()))
                {
                    t.fuzzy[f].copy_from_slice(m);
                }
            }
        }
        Ok(out)
    }
}
