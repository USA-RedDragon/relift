//! CPCEMU DSK and Extended DSK floppy images, the disk format of the Amstrad
//! CPC and the ZX Spectrum +3, read into a track and sector model that keeps
//! every byte of the file, so [`Edsk::to_bytes`] writes the input back
//! unchanged.
//!
//! Each track keeps its Track Information Block as stored (track and side
//! numbers that need not match the slot, data rate, recording mode, size
//! code, gap 3 and filler) and its sectors in file order: the C, H, R and N
//! of the ID field as recorded (repeats and IDs of another track included),
//! FDC status registers 1 and 2 as dumped, and the stored data, whose length
//! in an Extended image is independent of N. A stored length that is a
//! multiple of the size N names, more than once, holds that many copies of a
//! weak sector, one per revolution. Extended images may leave a slot
//! unformatted (track size 0); an extended slot with a header and no sectors
//! is a formatted blank track.
//!
//! Layout: Marco Vieth, CPCEMU documentation (v1.6 beta, 2001), section
//! 7.7.1, <https://cpc-emu.org/docu_e.html>; the Extended format's revision 5
//! specification, <https://cpctech.cpcwiki.de/docs/extdsk.html>. Malformed
//! input gives an error, never a panic.

use std::fmt;

/// The bytes of the disk header.
pub const DISK_HEADER_LEN: usize = 256;
/// The bytes of a Track Information Block.
pub const TRACK_HEADER_LEN: usize = 256;
/// The bytes of one sector information entry.
pub const SECTOR_INFO_LEN: usize = 8;
/// The most sector entries a Track Information Block holds.
pub const MAX_SECTORS: usize = (TRACK_HEADER_LEN - 0x18) / SECTOR_INFO_LEN;
/// The signature of a standard image (the first 8 bytes).
pub const DSK_SIGNATURE: &[u8; 8] = b"MV - CPC";
/// The signature of an Extended image (the first 21 bytes).
pub const EDSK_SIGNATURE: &[u8; 21] = b"EXTENDED CPC DSK File";
/// The signature of a Track Information Block (the first 10 bytes).
pub const TRACK_SIGNATURE: &[u8; 10] = b"Track-Info";

/// ST1 bit 5: data error (CRC) in the ID or data field.
pub const ST1_DE: u8 = 0x20;
/// ST1 bit 0: missing address mark.
pub const ST1_MA: u8 = 0x01;
/// ST2 bit 6: control mark (a deleted data address mark).
pub const ST2_CM: u8 = 0x40;
/// ST2 bit 5: data error in the data field.
pub const ST2_DD: u8 = 0x20;
/// ST2 bit 0: missing data address mark.
pub const ST2_MD: u8 = 0x01;

/// Why bytes are not a DSK or Extended DSK image.
#[derive(Debug, Clone, PartialEq, Eq)]
#[non_exhaustive]
pub enum EdskError {
    /// Shorter than the disk header.
    TooSmall,
    /// Neither signature.
    BadSignature,
    /// No tracks, or a side count other than 1 or 2.
    BadGeometry {
        /// Tracks per side.
        tracks: u8,
        /// Sides.
        sides: u8,
    },
    /// The track size table of an Extended image overruns the disk header.
    TableOverrun,
    /// A track block runs past the end of the file.
    TrackTruncated {
        /// The slot (track * sides + side).
        slot: usize,
    },
    /// A track block is shorter than its Track Information Block.
    TrackTooShort {
        /// The slot.
        slot: usize,
    },
    /// A Track Information Block lacks its signature.
    BadTrackSignature {
        /// The slot.
        slot: usize,
    },
    /// A track lists more sectors than its header holds.
    TooManySectors {
        /// The slot.
        slot: usize,
        /// The count it gives.
        count: u8,
    },
    /// The sectors' data runs past the end of the track block.
    SectorsOverrun {
        /// The slot.
        slot: usize,
    },
}

impl fmt::Display for EdskError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            EdskError::TooSmall => write!(f, "DSK image shorter than its 256-byte header"),
            EdskError::BadSignature => write!(f, "not a CPCEMU DSK or Extended DSK image"),
            EdskError::BadGeometry { tracks, sides } => {
                write!(
                    f,
                    "DSK geometry {tracks} tracks x {sides} sides is not valid"
                )
            }
            EdskError::TableOverrun => write!(f, "EDSK track size table overruns the header"),
            EdskError::TrackTruncated { slot } => {
                write!(f, "DSK track slot {slot} runs past the end of the file")
            }
            EdskError::TrackTooShort { slot } => {
                write!(f, "DSK track slot {slot} is shorter than its header")
            }
            EdskError::BadTrackSignature { slot } => {
                write!(f, "DSK track slot {slot} has no Track-Info signature")
            }
            EdskError::TooManySectors { slot, count } => {
                write!(
                    f,
                    "DSK track slot {slot} lists {count} sectors, more than its header holds"
                )
            }
            EdskError::SectorsOverrun { slot } => {
                write!(f, "DSK track slot {slot}: sector data runs past the block")
            }
        }
    }
}

impl std::error::Error for EdskError {}

/// One sector as the image records it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct EdskSector {
    /// ID field: cylinder.
    pub c: u8,
    /// ID field: head.
    pub h: u8,
    /// ID field: record number.
    pub r: u8,
    /// ID field: size code.
    pub n: u8,
    /// FDC status register 1 as dumped.
    pub st1: u8,
    /// FDC status register 2 as dumped.
    pub st2: u8,
    /// The two stored-length bytes of the entry as recorded (Extended
    /// images give the stored length here; standard images keep whatever
    /// the file holds, usually zero).
    pub length_field: u16,
    /// The stored bytes, every copy.
    pub data: Vec<u8>,
}

impl EdskSector {
    /// The size N names, in bytes (N above 7 counts as 7, as the FDC's
    /// 16 KiB limit for the controllers that read these disks).
    #[must_use]
    pub fn nominal_size(&self) -> usize {
        128usize << self.n.min(7)
    }

    /// The number of stored copies: more than one when the stored length is
    /// a whole multiple, above one, of the nominal size (a weak sector).
    #[must_use]
    pub fn copies(&self) -> usize {
        let size = self.nominal_size();
        if self.data.len() > size && self.data.len().is_multiple_of(size) {
            self.data.len() / size
        } else {
            1
        }
    }

    /// The stored length of one copy.
    #[must_use]
    pub fn copy_len(&self) -> usize {
        self.data.len() / self.copies()
    }

    /// One copy of the data, by index.
    #[must_use]
    pub fn copy(&self, index: usize) -> Option<&[u8]> {
        let len = self.copy_len();
        (index < self.copies()).then(|| &self.data[index * len..(index + 1) * len])
    }

    /// The sector carries a deleted data address mark.
    #[must_use]
    pub fn deleted(&self) -> bool {
        self.st2 & ST2_CM != 0
    }

    /// The ID field fails its CRC (DE without DD).
    #[must_use]
    pub fn id_crc_error(&self) -> bool {
        self.st1 & ST1_DE != 0 && self.st2 & ST2_DD == 0
    }

    /// The data field fails its CRC.
    #[must_use]
    pub fn data_crc_error(&self) -> bool {
        self.st1 & ST1_DE != 0 && self.st2 & ST2_DD != 0
    }

    /// The data address mark is missing.
    #[must_use]
    pub fn no_data_mark(&self) -> bool {
        self.st1 & ST1_MA != 0 && self.st2 & ST2_MD != 0
    }
}

/// One track slot of the file.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct EdskTrack {
    /// The Track Information Block as stored, or `None` for an unformatted
    /// slot (an Extended slot of size 0). Its fields have accessors below;
    /// the sector entries in it are rebuilt from `sectors` on write.
    pub header: Option<Box<[u8; TRACK_HEADER_LEN]>>,
    /// The sectors in file order.
    pub sectors: Vec<EdskSector>,
    /// Bytes of the track block after the last sector's data, kept for the
    /// write-back.
    pub padding: Vec<u8>,
}

impl EdskTrack {
    fn byte(&self, at: usize) -> Option<u8> {
        self.header.as_ref().map(|h| h[at])
    }

    /// The track number the header records.
    #[must_use]
    pub fn track_number(&self) -> Option<u8> {
        self.byte(0x10)
    }

    /// The side number the header records.
    #[must_use]
    pub fn side_number(&self) -> Option<u8> {
        self.byte(0x11)
    }

    /// Data rate: 0 unknown, 1 single or double density, 2 high, 3 extended.
    #[must_use]
    pub fn data_rate(&self) -> Option<u8> {
        self.byte(0x12)
    }

    /// Recording mode: 0 unknown, 1 FM, 2 MFM.
    #[must_use]
    pub fn recording_mode(&self) -> Option<u8> {
        self.byte(0x13)
    }

    /// The track's size code (the one standard images size every sector by).
    #[must_use]
    pub fn size_code(&self) -> Option<u8> {
        self.byte(0x14)
    }

    /// The gap 3 length used to format the track.
    #[must_use]
    pub fn gap3(&self) -> Option<u8> {
        self.byte(0x16)
    }

    /// The filler byte used to format the track.
    #[must_use]
    pub fn filler(&self) -> Option<u8> {
        self.byte(0x17)
    }

    /// The slot is formatted and holds no sector.
    #[must_use]
    pub fn is_blank(&self) -> bool {
        self.header.is_some() && self.sectors.is_empty()
    }
}

/// A DSK or Extended DSK image.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Edsk {
    /// An Extended image.
    pub extended: bool,
    /// The disk header as stored (signature, creator, geometry, track size
    /// table and the rest).
    pub header: Box<[u8; DISK_HEADER_LEN]>,
    /// Tracks per side.
    pub tracks_per_side: u8,
    /// Sides, 1 or 2.
    pub sides: u8,
    /// Slots in file order: track 0 side 0, track 0 side 1, track 1 side 0...
    pub tracks: Vec<EdskTrack>,
    /// Bytes after the last track block.
    pub trailing: Vec<u8>,
}

/// Whether `data` starts with either DSK signature.
#[must_use]
pub fn has_magic(data: &[u8]) -> bool {
    data.starts_with(DSK_SIGNATURE) || data.starts_with(EDSK_SIGNATURE)
}

impl Edsk {
    /// Parses an image.
    ///
    /// # Errors
    ///
    /// [`EdskError`] on a bad signature or geometry, or a track or sector
    /// that runs outside the bytes.
    pub fn from_bytes(data: &[u8]) -> Result<Self, EdskError> {
        let head: &[u8; DISK_HEADER_LEN] = data
            .get(..DISK_HEADER_LEN)
            .and_then(|h| h.try_into().ok())
            .ok_or(EdskError::TooSmall)?;
        let extended = if head.starts_with(EDSK_SIGNATURE) {
            true
        } else if head.starts_with(DSK_SIGNATURE) {
            false
        } else {
            return Err(EdskError::BadSignature);
        };
        let tracks_per_side = head[0x30];
        let sides = head[0x31];
        if tracks_per_side == 0 || !(1..=2).contains(&sides) {
            return Err(EdskError::BadGeometry {
                tracks: tracks_per_side,
                sides,
            });
        }
        let count = usize::from(tracks_per_side) * usize::from(sides);
        if extended && 0x34 + count > DISK_HEADER_LEN {
            return Err(EdskError::TableOverrun);
        }
        let standard_len = usize::from(u16::from_le_bytes([head[0x32], head[0x33]]));
        let mut cursor = DISK_HEADER_LEN;
        let mut tracks = Vec::with_capacity(count);
        for slot in 0..count {
            let len = if extended {
                usize::from(head[0x34 + slot]) * 256
            } else {
                standard_len
            };
            if len == 0 {
                tracks.push(EdskTrack {
                    header: None,
                    sectors: Vec::new(),
                    padding: Vec::new(),
                });
                continue;
            }
            if len < TRACK_HEADER_LEN {
                return Err(EdskError::TrackTooShort { slot });
            }
            let block = data
                .get(cursor..cursor + len)
                .ok_or(EdskError::TrackTruncated { slot })?;
            cursor += len;
            tracks.push(parse_track(block, extended, slot)?);
        }
        Ok(Edsk {
            extended,
            header: Box::new(*head),
            tracks_per_side,
            sides,
            tracks,
            trailing: data[cursor..].to_vec(),
        })
    }

    /// The slot of a physical track and side.
    #[must_use]
    pub fn track(&self, cylinder: u8, side: u8) -> Option<&EdskTrack> {
        if cylinder >= self.tracks_per_side || side >= self.sides {
            return None;
        }
        self.tracks
            .get(usize::from(cylinder) * usize::from(self.sides) + usize::from(side))
    }

    /// The creator field of the disk header (14 bytes at 0x22), trailing
    /// zeros and spaces dropped.
    #[must_use]
    pub fn creator(&self) -> String {
        let raw = &self.header[0x22..0x30];
        String::from_utf8_lossy(raw)
            .trim_end_matches(['\0', ' '])
            .to_string()
    }

    /// Writes the image back. An image read with [`Edsk::from_bytes`] and
    /// not changed gives the bytes it was read from. After changes, an
    /// Extended image's track size table is rebuilt from the blocks; a
    /// standard image keeps its one track size, so a change that makes a
    /// block longer than it cannot be written as a standard image
    /// ([`Edsk::reemit_error`]).
    #[must_use]
    pub fn to_bytes(&self) -> Vec<u8> {
        let blocks: Vec<Option<Vec<u8>>> = self
            .tracks
            .iter()
            .map(|t| track_block(t, self.extended))
            .collect();
        let mut header = *self.header;
        if self.extended {
            for (slot, block) in blocks.iter().enumerate() {
                let len = block.as_ref().map_or(0, Vec::len);
                header[0x34 + slot] = len.div_ceil(256).min(255) as u8;
            }
        }
        let mut out = header.to_vec();
        for block in blocks.into_iter().flatten() {
            out.extend_from_slice(&block);
        }
        out.extend_from_slice(&self.trailing);
        out
    }

    /// Why the image cannot be written back without loss, or `None`.
    #[must_use]
    pub fn reemit_error(&self) -> Option<&'static str> {
        let standard_len = usize::from(u16::from_le_bytes([self.header[0x32], self.header[0x33]]));
        for t in &self.tracks {
            if t.sectors.len() > MAX_SECTORS {
                return Some("a DSK track holds at most 29 sector entries");
            }
            if t.sectors
                .iter()
                .any(|s| s.data.len() > usize::from(u16::MAX))
            {
                return Some("a DSK sector stores at most 65535 bytes");
            }
            let used = TRACK_HEADER_LEN + t.sectors.iter().map(|s| s.data.len()).sum::<usize>();
            if self.extended {
                if t.header.is_none() && !t.sectors.is_empty() {
                    return Some("an unformatted EDSK slot cannot hold sectors");
                }
                if used.div_ceil(256) > 255 {
                    return Some("an EDSK track block holds at most 65280 bytes");
                }
            } else {
                if t.header.is_none() {
                    return Some("a standard DSK image has no unformatted slots");
                }
                if used > standard_len {
                    return Some(
                        "a standard DSK track block is longer than the image's track size",
                    );
                }
                let size = t.size_code().map_or(0, |n| 128usize << n.min(7));
                if t.sectors.iter().any(|s| s.data.len() != size) {
                    return Some(
                        "a standard DSK image sizes every sector by the track's size code",
                    );
                }
            }
        }
        None
    }
}

fn parse_track(block: &[u8], extended: bool, slot: usize) -> Result<EdskTrack, EdskError> {
    let tib: &[u8; TRACK_HEADER_LEN] = block[..TRACK_HEADER_LEN]
        .try_into()
        .map_err(|_| EdskError::TrackTooShort { slot })?;
    if !tib.starts_with(TRACK_SIGNATURE) {
        return Err(EdskError::BadTrackSignature { slot });
    }
    let count = tib[0x15];
    if usize::from(count) > MAX_SECTORS {
        return Err(EdskError::TooManySectors { slot, count });
    }
    let track_size = 128usize << tib[0x14].min(7);
    let mut at = TRACK_HEADER_LEN;
    let mut sectors = Vec::with_capacity(usize::from(count));
    for i in 0..usize::from(count) {
        let e = &tib[0x18 + i * SECTOR_INFO_LEN..0x18 + (i + 1) * SECTOR_INFO_LEN];
        let length_field = u16::from_le_bytes([e[6], e[7]]);
        let len = if extended {
            usize::from(length_field)
        } else {
            track_size
        };
        let data = block
            .get(at..at + len)
            .ok_or(EdskError::SectorsOverrun { slot })?
            .to_vec();
        at += len;
        sectors.push(EdskSector {
            c: e[0],
            h: e[1],
            r: e[2],
            n: e[3],
            st1: e[4],
            st2: e[5],
            length_field,
            data,
        });
    }
    Ok(EdskTrack {
        header: Some(Box::new(*tib)),
        sectors,
        padding: block[at..].to_vec(),
    })
}

fn track_block(t: &EdskTrack, extended: bool) -> Option<Vec<u8>> {
    let mut tib = **t.header.as_ref()?;
    tib[0x15] = t.sectors.len().min(MAX_SECTORS) as u8;
    for (i, s) in t.sectors.iter().take(MAX_SECTORS).enumerate() {
        let e = &mut tib[0x18 + i * SECTOR_INFO_LEN..0x18 + (i + 1) * SECTOR_INFO_LEN];
        let length = if extended {
            s.data.len().min(usize::from(u16::MAX)) as u16
        } else {
            s.length_field
        };
        e[..6].copy_from_slice(&[s.c, s.h, s.r, s.n, s.st1, s.st2]);
        e[6..8].copy_from_slice(&length.to_le_bytes());
    }
    let mut out = tib.to_vec();
    for s in &t.sectors {
        out.extend_from_slice(&s.data);
    }
    out.extend_from_slice(&t.padding);
    if extended && out.len() % 256 != 0 {
        out.resize(out.len().div_ceil(256) * 256, 0);
    }
    Some(out)
}
