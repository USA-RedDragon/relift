//! The runtime's floppy disk file, RLFLOPPY (`runtime/chips/floppy/floppy_file.md`):
//! a disk as tracks of flux cells or of sectors with every recorded detail
//! (IDs as recorded, CRC and mark flags, FM sectors on MFM tracks, weak
//! copies, fuzzy masks, positions, read times, EDSK status registers and raw
//! Read Track bytes), written at import from any image this crate reads and
//! read back after the runtime saved it.
//!
//! [`Tracks::from_floppy`] and [`Tracks::from_edsk`] build the model,
//! [`Tracks::to_bytes`] writes the file and [`Tracks::from_bytes`] reads it,
//! checking every offset and length; malformed input gives an error, never a
//! panic. [`Tracks::to_d88`] turns sector tracks back into the sector model
//! for write-back to the original format; a track the runtime rewrote as
//! cells is reported there, and [`decode_cells`] reads its sectors back from
//! the flux. [`SectorTrack::standard`] lays out a track with the usual gaps.

use std::fmt;

use crate::d88::{
    D88_DELETED_MARK, D88_SINGLE_DENSITY_FLAG, D88_STATUS_DATA_CRC_ERROR, D88_STATUS_DELETED,
    D88_STATUS_ID_CRC_ERROR, D88_STATUS_NO_DATA_ADDRESS_MARK, D88_STATUS_NO_ID_ADDRESS_MARK,
    D88_STATUS_NORMAL, D88Disk, D88MediaType, D88Sector, SectorDefect, SectorExtra, TrackExtra,
};
use crate::edsk::{Edsk, ST1_MA, ST2_MD};
use crate::floppy::FloppyImage;

/// The file's signature.
pub const MAGIC: &[u8; 8] = b"RLFLOPPY";
/// The file version this module writes and reads.
pub const VERSION: u32 = 1;
/// The bytes of the file header.
pub const HEADER_LEN: usize = 32;
/// The bytes of one track table entry.
pub const TRACK_ENTRY_LEN: usize = 32;
/// The bytes of one sector table entry.
pub const SECTOR_ENTRY_LEN: usize = 28;
/// Rotation units in one revolution.
pub const ROTATION: u32 = 200_000_000;
/// The most cylinders a file holds.
pub const MAX_CYLINDERS: u16 = 86;

/// Sector flag: the ID field fails its CRC.
pub const FLAG_ID_CRC: u8 = 0x01;
/// Sector flag: the data field fails its CRC.
pub const FLAG_DATA_CRC: u8 = 0x02;
/// Sector flag: a deleted data address mark.
pub const FLAG_DELETED: u8 = 0x04;
/// Sector flag: no data address mark.
pub const FLAG_NO_DAM: u8 = 0x08;
/// Sector flag: no ID address mark.
pub const FLAG_NO_IDAM: u8 = 0x10;
/// Sector flag: an FM sector on an MFM track.
pub const FLAG_FM: u8 = 0x20;

/// Cell length of FM at double density, 300 rpm.
pub const CELL_FM_DD: u32 = 4000;
/// Cell length of MFM at double density, 300 rpm.
pub const CELL_MFM_DD: u32 = 2000;
/// Cell length of MFM at high density, 300 rpm.
pub const CELL_MFM_HD: u32 = 1000;
/// Cell length of MFM high density at 360 rpm (the 1.2 MB 2HD disk).
pub const CELL_MFM_HD_360: u32 = 1200;

/// The physical size of the disk.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Form {
    /// 3.5 inch.
    Inch35 = 0,
    /// 5.25 inch.
    Inch525 = 1,
    /// 8 inch.
    Inch8 = 2,
    /// 3 inch.
    Inch3 = 3,
}

impl Form {
    fn from_byte(b: u8) -> Option<Self> {
        match b {
            0 => Some(Form::Inch35),
            1 => Some(Form::Inch525),
            2 => Some(Form::Inch8),
            3 => Some(Form::Inch3),
            _ => None,
        }
    }
}

/// One sector of a sector track.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Sector {
    /// The ID field C, H, R and N as recorded.
    pub id: [u8; 4],
    /// The `FLAG_*` bits.
    pub flags: u8,
    /// Every stored copy of the data, at least one, all of one length.
    pub copies: Vec<Vec<u8>>,
    /// A mask as long as a copy whose set bits read random each revolution.
    pub fuzzy: Option<Vec<u8>>,
    /// Position of the ID mark from the index in data bits.
    pub position: Option<u32>,
    /// Read time in 1/16384 of the nominal byte time, 0 for nominal.
    pub read_time: u16,
    /// EDSK status register 1 as recorded.
    pub st1: u8,
    /// EDSK status register 2 as recorded.
    pub st2: u8,
}

/// A track laid out as sectors.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SectorTrack {
    /// MFM, or FM.
    pub mfm: bool,
    /// Cell length in rotation units.
    pub cell: u32,
    /// Gap 4a, gap 1, gap 2 and gap 3 in bytes.
    pub gaps: [u8; 4],
    /// The gap filler byte.
    pub filler: u8,
    /// The sectors in order around the track; none is a formatted blank
    /// track.
    pub sectors: Vec<Sector>,
    /// The raw bytes a Read Track returns, with the offset of their first
    /// sync after the index.
    pub raw: Option<(Vec<u8>, u32)>,
}

/// One track of one side.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Track {
    /// No flux.
    Unformatted,
    /// Flux cells (position in bits 0 to 27, kind in bits 28 to 31) and the
    /// write splice.
    Cells {
        /// The cells, sorted by position.
        cells: Vec<u32>,
        /// The write splice position.
        splice: u32,
    },
    /// Sectors.
    Sectors(SectorTrack),
}

/// A disk as the runtime's floppy drive reads it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Tracks {
    /// Cylinders, at most [`MAX_CYLINDERS`].
    pub cylinders: u16,
    /// Heads, 1 or 2.
    pub heads: u8,
    /// Physical size.
    pub form: Form,
    /// Write protected.
    pub write_protected: bool,
    /// The rpm the media was written at, 300 or 360.
    pub rpm: u16,
    /// `cylinders * heads` tracks, head fastest.
    pub tracks: Vec<Track>,
}

/// Why bytes are not an RLFLOPPY file, or a disk cannot become one.
#[derive(Debug, Clone, PartialEq, Eq)]
#[non_exhaustive]
pub enum TracksError {
    /// Shorter than the header.
    TooSmall,
    /// Not the signature.
    BadMagic,
    /// A version other than [`VERSION`].
    BadVersion(u32),
    /// Zero or too many cylinders, or a head count other than 1 or 2.
    BadGeometry {
        /// Cylinders.
        cylinders: u16,
        /// Heads.
        heads: u8,
    },
    /// An unknown form, track kind or encoding byte.
    BadField {
        /// What the byte is.
        what: &'static str,
        /// Its value.
        value: u8,
    },
    /// A table or block runs outside the file.
    OutOfRange {
        /// What runs outside.
        what: &'static str,
    },
    /// Cells not sorted by position, or a position past one revolution.
    BadCells {
        /// The track's index in the table.
        track: usize,
    },
    /// A sector with no copy, copies of different lengths, a fuzzy mask of
    /// another length or more than 255 copies.
    BadSector {
        /// The track's index.
        track: usize,
        /// The sector's index on the track.
        sector: usize,
    },
    /// A track that cannot be turned back into sectors.
    NotSectors {
        /// The track's index.
        track: usize,
    },
}

impl fmt::Display for TracksError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            TracksError::TooSmall => write!(f, "RLFLOPPY file shorter than its header"),
            TracksError::BadMagic => write!(f, "not an RLFLOPPY file"),
            TracksError::BadVersion(v) => write!(f, "RLFLOPPY version {v} is not supported"),
            TracksError::BadGeometry { cylinders, heads } => {
                write!(f, "RLFLOPPY geometry {cylinders} cylinders x {heads} heads")
            }
            TracksError::BadField { what, value } => {
                write!(f, "RLFLOPPY {what} {value:#04x} is not valid")
            }
            TracksError::OutOfRange { what } => {
                write!(f, "RLFLOPPY {what} runs outside the file")
            }
            TracksError::BadCells { track } => {
                write!(
                    f,
                    "RLFLOPPY track {track}: cells unsorted or past a revolution"
                )
            }
            TracksError::BadSector { track, sector } => {
                write!(
                    f,
                    "RLFLOPPY track {track} sector {sector}: inconsistent data"
                )
            }
            TracksError::NotSectors { track } => {
                write!(f, "track {track} holds flux cells, not sectors")
            }
        }
    }
}

impl std::error::Error for TracksError {}

fn default_gaps(mfm: bool, n: u8) -> ([u8; 4], u8) {
    if mfm {
        let gap3 = match n {
            0 => 0x10,
            1 => 0x20,
            2 => 0x54,
            _ => 0x74,
        };
        ([80, 50, 22, gap3], 0x4E)
    } else {
        let gap3 = match n {
            0 => 0x1B,
            1 => 0x2A,
            _ => 0x3A,
        };
        ([40, 26, 11, gap3], 0xFF)
    }
}

fn d88_flags(s: &D88Sector, track_mfm: bool) -> u8 {
    let mut flags = match s.defect() {
        SectorDefect::None => 0,
        SectorDefect::IdCrcError => FLAG_ID_CRC,
        SectorDefect::DataCrcError => FLAG_DATA_CRC,
        SectorDefect::NoIdAddressMark => FLAG_NO_IDAM,
        SectorDefect::NoDataAddressMark => FLAG_NO_DAM,
    };
    if s.has_deleted_mark() {
        flags |= FLAG_DELETED;
    }
    if track_mfm && !s.recorded_in_mfm() {
        flags |= FLAG_FM;
    }
    flags
}

fn edsk_flags(st1: u8, st2: u8, id_crc: bool, data_crc: bool, deleted: bool) -> u8 {
    let mut flags = 0;
    if id_crc {
        flags |= FLAG_ID_CRC;
    }
    if data_crc {
        flags |= FLAG_DATA_CRC;
    }
    if deleted {
        flags |= FLAG_DELETED;
    }
    if st1 & ST1_MA != 0 {
        flags |= if st2 & ST2_MD != 0 {
            FLAG_NO_DAM
        } else {
            FLAG_NO_IDAM
        };
    }
    flags
}

fn sector_from_d88(s: &D88Sector, track_mfm: bool) -> Sector {
    let extra = s.extra.as_deref();
    let mut copies = vec![s.data.clone()];
    if let Some(e) = extra {
        copies.extend(e.weak_copies.iter().cloned());
    }
    Sector {
        id: [s.cylinder, s.head, s.record, s.size_code],
        flags: d88_flags(s, track_mfm),
        copies,
        fuzzy: extra.and_then(|e| e.fuzzy.clone()),
        position: extra.and_then(|e| e.position),
        read_time: extra.map_or(0, |e| e.read_time),
        st1: extra.and_then(|e| e.st1).unwrap_or(0),
        st2: extra.and_then(|e| e.st2).unwrap_or(0),
    }
}

impl SectorTrack {
    /// A sector track with the IBM gaps and filler: 80, 50, 22 and 84 bytes
    /// of 0x4E on MFM, 40, 26, 11 and 27 bytes of 0xFF on FM, and no raw
    /// Read Track bytes.
    #[must_use]
    pub fn standard(mfm: bool, cell: u32, sectors: Vec<Sector>) -> SectorTrack {
        let (gaps, filler) = if mfm {
            ([80, 50, 22, 84], 0x4E)
        } else {
            ([40, 26, 11, 27], 0xFF)
        };
        SectorTrack {
            mfm,
            cell,
            gaps,
            filler,
            sectors,
            raw: None,
        }
    }
}

impl Tracks {
    /// The track at a cylinder and head.
    #[must_use]
    pub fn track(&self, cylinder: u16, head: u8) -> Option<&Track> {
        if cylinder >= self.cylinders || head >= self.heads {
            return None;
        }
        self.tracks
            .get(usize::from(cylinder) * usize::from(self.heads) + usize::from(head))
    }

    /// Builds the tracks of a parsed floppy image. A DSK or Extended DSK
    /// image keeps its own container's details ([`Tracks::from_edsk`]); every
    /// other format goes through its sector model, with the rpm and cell
    /// length of its media type: a 2HD disk with fewer than 18 sectors on a
    /// track is the 1.2 MB disk at 360 rpm, any other 2HD disk turns at 300.
    ///
    /// # Errors
    ///
    /// [`TracksError::BadGeometry`] when the image has more cylinders than a
    /// file holds; [`TracksError::BadSector`] for a weak copy or fuzzy mask
    /// whose length differs from the sector's.
    pub fn from_floppy(image: &FloppyImage) -> Result<Self, TracksError> {
        if let Some(edsk) = image.edsk() {
            return Self::from_edsk(edsk);
        }
        Self::from_d88(image.disk())
    }

    /// Builds the tracks of a sector model, as [`Tracks::from_floppy`] does.
    ///
    /// # Errors
    ///
    /// As [`Tracks::from_floppy`].
    pub fn from_d88(disk: &D88Disk) -> Result<Self, TracksError> {
        let slots = disk.track_slot_count();
        let heads: u8 = if (0..slots).any(|i| i % 2 == 1 && disk.sector_count(i) > 0) {
            2
        } else {
            1
        };
        let cylinders = u16::try_from(slots.div_ceil(2).max(1)).unwrap_or(u16::MAX);
        if cylinders > MAX_CYLINDERS {
            return Err(TracksError::BadGeometry { cylinders, heads });
        }
        let most = (0..slots).map(|i| disk.sector_count(i)).max().unwrap_or(0);
        let (rpm, hd_cell, form) = match disk.media_type {
            D88MediaType::Disk2HD if most < 18 => (360, CELL_MFM_HD_360, Form::Inch525),
            D88MediaType::Disk2HD | D88MediaType::Disk144 => (300, CELL_MFM_HD, Form::Inch35),
            D88MediaType::Disk2DD => (300, 0, Form::Inch35),
            D88MediaType::Disk2D => (300, 0, Form::Inch525),
        };
        let mut tracks = Vec::with_capacity(usize::from(cylinders) * usize::from(heads));
        for c in 0..usize::from(cylinders) {
            for h in 0..usize::from(heads) {
                let index = c * 2 + h;
                tracks.push(Self::d88_track(disk, index, hd_cell, tracks.len())?);
            }
        }
        Ok(Tracks {
            cylinders,
            heads,
            form,
            write_protected: disk.write_protected,
            rpm,
            tracks,
        })
    }

    fn d88_track(
        disk: &D88Disk,
        index: usize,
        hd_cell: u32,
        position: usize,
    ) -> Result<Track, TracksError> {
        let sectors = disk.track_sectors(index);
        let extra = disk.track_extra(index);
        if sectors.is_empty() && extra.is_none() {
            return Ok(Track::Unformatted);
        }
        let mfm = sectors.is_empty() || sectors.iter().any(D88Sector::recorded_in_mfm);
        let cell = match (mfm, hd_cell) {
            (true, 0) => CELL_MFM_DD,
            (true, hd) => hd,
            (false, 0) => CELL_FM_DD,
            (false, hd) => hd * 2,
        };
        let n = sectors.first().map_or(2, |s| s.size_code);
        let (mut gaps, mut filler) = default_gaps(mfm, n);
        if let Some(e) = extra {
            if let Some(g) = e.gap3 {
                gaps[3] = g;
            }
            if let Some(f) = e.filler {
                filler = f;
            }
        }
        let out: Vec<Sector> = sectors.iter().map(|s| sector_from_d88(s, mfm)).collect();
        check_sectors(&out, position)?;
        Ok(Track::Sectors(SectorTrack {
            mfm,
            cell,
            gaps,
            filler,
            sectors: out,
            raw: extra.and_then(|e| e.raw.clone().map(|r| (r, e.raw_sync))),
        }))
    }

    /// Builds the tracks of a DSK or Extended DSK image: 300 rpm, a 3 inch
    /// disk, each slot's recording mode and data rate, gap 3 and filler, and
    /// every sector's ID, status registers and weak copies.
    ///
    /// # Errors
    ///
    /// [`TracksError::BadGeometry`] when the image has more tracks than a file
    /// holds.
    pub fn from_edsk(edsk: &Edsk) -> Result<Self, TracksError> {
        let cylinders = u16::from(edsk.tracks_per_side);
        let heads = edsk.sides;
        if cylinders > MAX_CYLINDERS || !(1..=2).contains(&heads) {
            return Err(TracksError::BadGeometry { cylinders, heads });
        }
        let mut tracks = Vec::with_capacity(edsk.tracks.len());
        for slot in &edsk.tracks {
            if slot.header.is_none() {
                tracks.push(Track::Unformatted);
                continue;
            }
            let mfm = slot.recording_mode() != Some(1);
            let hd = matches!(slot.data_rate(), Some(2 | 3));
            let cell = match (mfm, hd) {
                (true, true) => CELL_MFM_HD,
                (true, false) => CELL_MFM_DD,
                (false, true) => CELL_MFM_DD,
                (false, false) => CELL_FM_DD,
            };
            let (mut gaps, mut filler) = default_gaps(mfm, slot.size_code().unwrap_or(2));
            if let Some(g) = slot.gap3() {
                gaps[3] = g;
            }
            if let Some(f) = slot.filler() {
                filler = f;
            }
            let sectors = slot
                .sectors
                .iter()
                .map(|s| Sector {
                    id: [s.c, s.h, s.r, s.n],
                    flags: edsk_flags(
                        s.st1,
                        s.st2,
                        s.id_crc_error(),
                        s.data_crc_error(),
                        s.deleted(),
                    ),
                    copies: (0..s.copies())
                        .filter_map(|i| s.copy(i).map(<[u8]>::to_vec))
                        .collect(),
                    fuzzy: None,
                    position: None,
                    read_time: 0,
                    st1: s.st1,
                    st2: s.st2,
                })
                .collect();
            tracks.push(Track::Sectors(SectorTrack {
                mfm,
                cell,
                gaps,
                filler,
                sectors,
                raw: None,
            }));
        }
        Ok(Tracks {
            cylinders,
            heads,
            form: Form::Inch3,
            write_protected: false,
            rpm: 300,
            tracks,
        })
    }

    /// Writes the RLFLOPPY file.
    ///
    /// # Errors
    ///
    /// [`TracksError::BadGeometry`] for a geometry outside the format,
    /// [`TracksError::BadSector`] for an inconsistent sector,
    /// [`TracksError::OutOfRange`] when the file would pass 4 GiB.
    pub fn to_bytes(&self) -> Result<Vec<u8>, TracksError> {
        self.check()?;
        let mut out = vec![0u8; HEADER_LEN + self.tracks.len() * TRACK_ENTRY_LEN];
        out[..8].copy_from_slice(MAGIC);
        out[8..12].copy_from_slice(&VERSION.to_le_bytes());
        out[12..14].copy_from_slice(&self.cylinders.to_le_bytes());
        out[14] = self.heads;
        out[15] = self.form as u8;
        out[16..20].copy_from_slice(&u32::from(self.write_protected).to_le_bytes());
        out[20..24].copy_from_slice(&(HEADER_LEN as u32).to_le_bytes());
        out[24..26].copy_from_slice(&self.rpm.to_le_bytes());
        for (i, track) in self.tracks.iter().enumerate() {
            let mut e = [0u8; TRACK_ENTRY_LEN];
            match track {
                Track::Unformatted => {}
                Track::Cells { cells, splice } => {
                    e[0] = 1;
                    let at = append(&mut out, &cells_bytes(cells))?;
                    put32(&mut e, 8, at);
                    put32(&mut e, 12, len32(cells.len())?);
                    put32(&mut e, 16, *splice);
                }
                Track::Sectors(t) => {
                    e[0] = 2;
                    e[1] = u8::from(t.mfm);
                    e[2..4].copy_from_slice(
                        &u16::try_from(t.sectors.len())
                            .map_err(|_| TracksError::BadSector {
                                track: i,
                                sector: usize::from(u16::MAX),
                            })?
                            .to_le_bytes(),
                    );
                    put32(&mut e, 4, t.cell);
                    let table = vec![0u8; t.sectors.len() * SECTOR_ENTRY_LEN];
                    let table_at = append(&mut out, &table)?;
                    put32(&mut e, 8, table_at);
                    if let Some((raw, sync)) = &t.raw {
                        let at = append(&mut out, raw)?;
                        put32(&mut e, 12, at);
                        put32(&mut e, 16, len32(raw.len())?);
                        put32(&mut e, 20, *sync);
                    }
                    e[24..28].copy_from_slice(&t.gaps);
                    e[28] = t.filler;
                    for (j, s) in t.sectors.iter().enumerate() {
                        let len = s.copies[0].len();
                        let data: Vec<u8> = s.copies.concat();
                        let data_at = append(&mut out, &data)?;
                        let fuzzy_at = match &s.fuzzy {
                            Some(mask) => append(&mut out, mask)?,
                            None => 0,
                        };
                        let mut se = [0u8; SECTOR_ENTRY_LEN];
                        se[..4].copy_from_slice(&s.id);
                        se[4] = s.flags;
                        se[5] = s.copies.len() as u8;
                        se[6..8].copy_from_slice(&s.read_time.to_le_bytes());
                        let pos = s.position.map_or(-1i32, |p| p as i32);
                        se[8..12].copy_from_slice(&pos.to_le_bytes());
                        put32(&mut se, 12, len32(len)?);
                        put32(&mut se, 16, data_at);
                        put32(&mut se, 20, fuzzy_at);
                        se[24] = s.st1;
                        se[25] = s.st2;
                        let at = table_at as usize + j * SECTOR_ENTRY_LEN;
                        out[at..at + SECTOR_ENTRY_LEN].copy_from_slice(&se);
                    }
                }
            }
            let at = HEADER_LEN + i * TRACK_ENTRY_LEN;
            out[at..at + TRACK_ENTRY_LEN].copy_from_slice(&e);
        }
        Ok(out)
    }

    fn check(&self) -> Result<(), TracksError> {
        let geometry = TracksError::BadGeometry {
            cylinders: self.cylinders,
            heads: self.heads,
        };
        if self.cylinders == 0 || self.cylinders > MAX_CYLINDERS || !(1..=2).contains(&self.heads) {
            return Err(geometry);
        }
        if self.tracks.len() != usize::from(self.cylinders) * usize::from(self.heads) {
            return Err(geometry);
        }
        for (i, track) in self.tracks.iter().enumerate() {
            match track {
                Track::Unformatted => {}
                Track::Cells { cells, .. } => check_cells(cells, i)?,
                Track::Sectors(t) => check_sectors(&t.sectors, i)?,
            }
        }
        Ok(())
    }

    /// Reads an RLFLOPPY file.
    ///
    /// # Errors
    ///
    /// [`TracksError`] on a bad signature, version, geometry or field, a
    /// table or block outside the bytes, unsorted cells or an inconsistent
    /// sector.
    pub fn from_bytes(data: &[u8]) -> Result<Self, TracksError> {
        if data.len() < HEADER_LEN {
            return Err(TracksError::TooSmall);
        }
        if &data[..8] != MAGIC {
            return Err(TracksError::BadMagic);
        }
        let version = get32(data, 8);
        if version != VERSION {
            return Err(TracksError::BadVersion(version));
        }
        let cylinders = u16::from_le_bytes([data[12], data[13]]);
        let heads = data[14];
        if cylinders == 0 || cylinders > MAX_CYLINDERS || !(1..=2).contains(&heads) {
            return Err(TracksError::BadGeometry { cylinders, heads });
        }
        let form = Form::from_byte(data[15]).ok_or(TracksError::BadField {
            what: "form",
            value: data[15],
        })?;
        let write_protected = get32(data, 16) & 1 != 0;
        let table = get32(data, 20) as usize;
        let rpm = u16::from_le_bytes([data[24], data[25]]);
        let count = usize::from(cylinders) * usize::from(heads);
        let entries = slice(data, table, count * TRACK_ENTRY_LEN, "track table")?;
        let mut tracks = Vec::with_capacity(count);
        for i in 0..count {
            let e = &entries[i * TRACK_ENTRY_LEN..(i + 1) * TRACK_ENTRY_LEN];
            tracks.push(match e[0] {
                0 => Track::Unformatted,
                1 => {
                    let n = get32(e, 12) as usize;
                    let bytes = slice(data, get32(e, 8) as usize, n.saturating_mul(4), "cells")?;
                    let cells: Vec<u32> = bytes
                        .as_chunks::<4>()
                        .0
                        .iter()
                        .map(|c| u32::from_le_bytes(*c))
                        .collect();
                    check_cells(&cells, i)?;
                    Track::Cells {
                        cells,
                        splice: get32(e, 16),
                    }
                }
                2 => Track::Sectors(read_sector_track(data, e, i)?),
                value => {
                    return Err(TracksError::BadField {
                        what: "track kind",
                        value,
                    });
                }
            });
        }
        Ok(Tracks {
            cylinders,
            heads,
            form,
            write_protected,
            rpm,
            tracks,
        })
    }

    /// Turns the tracks back into the sector model: D88 IDs, density,
    /// deleted mark and status from the flags, and the rest of each sector
    /// and track in [`SectorExtra`] and [`TrackExtra`]. The media type comes
    /// from the rpm and the first sector track's cell length.
    ///
    /// # Errors
    ///
    /// [`TracksError::NotSectors`] for a track of flux cells (the runtime
    /// rewrote it; decoding cells is not done here).
    pub fn to_d88(&self, name: &str) -> Result<D88Disk, TracksError> {
        let mut slots: Vec<Option<Vec<D88Sector>>> = vec![None; usize::from(self.cylinders) * 2];
        let mut extras: Vec<(usize, TrackExtra)> = Vec::new();
        let mut first_cell = None;
        for (i, track) in self.tracks.iter().enumerate() {
            let index = (i / usize::from(self.heads)) * 2 + i % usize::from(self.heads);
            match track {
                Track::Unformatted => {}
                Track::Cells { .. } => return Err(TracksError::NotSectors { track: i }),
                Track::Sectors(t) => {
                    first_cell.get_or_insert(if t.mfm { t.cell } else { t.cell / 2 });
                    let count = t.sectors.len() as u16;
                    slots[index] = Some(
                        t.sectors
                            .iter()
                            .map(|s| sector_to_d88(s, t.mfm, count))
                            .collect(),
                    );
                    let (gaps, filler) =
                        default_gaps(t.mfm, t.sectors.first().map_or(2, |s| s.id[3]));
                    let extra = TrackExtra {
                        gap3: (t.gaps[3] != gaps[3]).then_some(t.gaps[3]),
                        filler: (t.filler != filler).then_some(t.filler),
                        raw: t.raw.as_ref().map(|(r, _)| r.clone()),
                        raw_sync: t.raw.as_ref().map_or(0, |(_, s)| *s),
                    };
                    if extra != TrackExtra::default() || t.sectors.is_empty() {
                        extras.push((index, extra));
                    }
                }
            }
        }
        let media = match (self.rpm, first_cell) {
            (360, _) => D88MediaType::Disk2HD,
            (_, Some(c)) if c <= CELL_MFM_HD => D88MediaType::Disk144,
            _ if self.cylinders > 45 => D88MediaType::Disk2DD,
            _ => D88MediaType::Disk2D,
        };
        let mut disk = D88Disk::from_tracks(name.to_string(), self.write_protected, media, slots);
        for (index, extra) in extras {
            disk.set_track_extra(index, Some(extra));
        }
        Ok(disk)
    }
}

fn sector_to_d88(s: &Sector, track_mfm: bool, count: u16) -> D88Sector {
    let status = if s.flags & FLAG_NO_IDAM != 0 {
        D88_STATUS_NO_ID_ADDRESS_MARK
    } else if s.flags & FLAG_ID_CRC != 0 {
        D88_STATUS_ID_CRC_ERROR
    } else if s.flags & FLAG_NO_DAM != 0 {
        D88_STATUS_NO_DATA_ADDRESS_MARK
    } else if s.flags & FLAG_DATA_CRC != 0 {
        D88_STATUS_DATA_CRC_ERROR
    } else if s.flags & FLAG_DELETED != 0 {
        D88_STATUS_DELETED
    } else {
        D88_STATUS_NORMAL
    };
    let fm = !track_mfm || s.flags & FLAG_FM != 0;
    let extra = SectorExtra {
        st1: (s.st1 != 0).then_some(s.st1),
        st2: (s.st2 != 0).then_some(s.st2),
        weak_copies: s.copies[1..].to_vec(),
        fuzzy: s.fuzzy.clone(),
        position: s.position,
        read_time: s.read_time,
    };
    D88Sector {
        cylinder: s.id[0],
        head: s.id[1],
        record: s.id[2],
        size_code: s.id[3],
        sector_count: count,
        mfm_flag: if fm { D88_SINGLE_DENSITY_FLAG } else { 0 },
        deleted: if s.flags & FLAG_DELETED != 0 {
            D88_DELETED_MARK
        } else {
            0
        },
        status,
        reserved: [0; 5],
        data: s.copies[0].clone(),
        source_offset: None,
        extra: (extra != SectorExtra::default()).then(|| Box::new(extra)),
    }
}

fn check_cells(cells: &[u32], track: usize) -> Result<(), TracksError> {
    let mut last = 0u32;
    for &c in cells {
        let pos = c & 0x0FFF_FFFF;
        if pos >= ROTATION || pos < last || (c >> 28) > 3 {
            return Err(TracksError::BadCells { track });
        }
        last = pos;
    }
    Ok(())
}

fn check_sectors(sectors: &[Sector], track: usize) -> Result<(), TracksError> {
    for (sector, s) in sectors.iter().enumerate() {
        let bad = TracksError::BadSector { track, sector };
        let Some(first) = s.copies.first() else {
            return Err(bad);
        };
        if s.copies.len() > 255
            || s.copies.iter().any(|c| c.len() != first.len())
            || s.fuzzy.as_ref().is_some_and(|m| m.len() != first.len())
            || s.position.is_some_and(|p| p > i32::MAX as u32)
        {
            return Err(bad);
        }
    }
    Ok(())
}

fn read_sector_track(data: &[u8], e: &[u8], track: usize) -> Result<SectorTrack, TracksError> {
    let mfm = match e[1] {
        0 => false,
        1 => true,
        value => {
            return Err(TracksError::BadField {
                what: "encoding",
                value,
            });
        }
    };
    let count = usize::from(u16::from_le_bytes([e[2], e[3]]));
    let table = slice(
        data,
        get32(e, 8) as usize,
        count * SECTOR_ENTRY_LEN,
        "sector table",
    )?;
    let raw_at = get32(e, 12) as usize;
    let raw = if raw_at == 0 {
        None
    } else {
        let bytes = slice(data, raw_at, get32(e, 16) as usize, "raw track")?;
        Some((bytes.to_vec(), get32(e, 20)))
    };
    let mut sectors = Vec::with_capacity(count);
    for j in 0..count {
        let se = &table[j * SECTOR_ENTRY_LEN..(j + 1) * SECTOR_ENTRY_LEN];
        let copies = usize::from(se[5]);
        let len = get32(se, 12) as usize;
        if copies == 0 {
            return Err(TracksError::BadSector { track, sector: j });
        }
        let bytes = slice(
            data,
            get32(se, 16) as usize,
            len.saturating_mul(copies),
            "data",
        )?;
        let fuzzy_at = get32(se, 20) as usize;
        let fuzzy = if fuzzy_at == 0 {
            None
        } else {
            Some(slice(data, fuzzy_at, len, "fuzzy mask")?.to_vec())
        };
        let position = i32::from_le_bytes([se[8], se[9], se[10], se[11]]);
        sectors.push(Sector {
            id: [se[0], se[1], se[2], se[3]],
            flags: se[4],
            copies: if len == 0 {
                vec![Vec::new(); copies]
            } else {
                bytes.chunks_exact(len).map(<[u8]>::to_vec).collect()
            },
            fuzzy,
            position: u32::try_from(position).ok(),
            read_time: u16::from_le_bytes([se[6], se[7]]),
            st1: se[24],
            st2: se[25],
        });
    }
    Ok(SectorTrack {
        mfm,
        cell: get32(e, 4),
        gaps: [e[24], e[25], e[26], e[27]],
        filler: e[28],
        sectors,
        raw,
    })
}

fn get32(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

fn put32(b: &mut [u8], at: usize, v: u32) {
    b[at..at + 4].copy_from_slice(&v.to_le_bytes());
}

fn len32(n: usize) -> Result<u32, TracksError> {
    u32::try_from(n).map_err(|_| TracksError::OutOfRange { what: "a block" })
}

fn append(out: &mut Vec<u8>, bytes: &[u8]) -> Result<u32, TracksError> {
    let at = len32(out.len())?;
    out.extend_from_slice(bytes);
    len32(out.len())?;
    Ok(at)
}

fn cells_bytes(cells: &[u32]) -> Vec<u8> {
    cells.iter().flat_map(|c| c.to_le_bytes()).collect()
}

fn slice<'a>(
    data: &'a [u8],
    at: usize,
    len: usize,
    what: &'static str,
) -> Result<&'a [u8], TracksError> {
    at.checked_add(len)
        .and_then(|end| data.get(at..end))
        .ok_or(TracksError::OutOfRange { what })
}

/// A sector read back from a track of flux cells.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct DecodedSector {
    /// The ID field C, H, R and N as read.
    pub id: [u8; 4],
    /// [`FLAG_ID_CRC`], [`FLAG_DATA_CRC`], [`FLAG_DELETED`] or
    /// [`FLAG_NO_DAM`].
    pub flags: u8,
    /// `128 << (N & 7)` bytes, empty with [`FLAG_NO_DAM`].
    pub data: Vec<u8>,
}

fn bits_from_cells(cells: &[u32], cell: u32, max: usize) -> Vec<u8> {
    let mut bits = Vec::with_capacity(max);
    let mut prev = 0u32;
    for &c in cells {
        if bits.len() >= max {
            break;
        }
        if c >> 28 != 0 {
            continue;
        }
        let pos = c & 0x0FFF_FFFF;
        let n = (pos.wrapping_sub(prev).wrapping_add(cell / 2) / cell).max(1);
        for _ in 1..n {
            if bits.len() >= max {
                break;
            }
            bits.push(0);
        }
        if bits.len() < max {
            bits.push(1);
        }
        prev = pos;
    }
    bits
}

fn bit_at(bits: &[u8], at: usize) -> u16 {
    u16::from(bits.get(at).copied().unwrap_or(0))
}

fn window16(bits: &[u8], at: usize) -> u16 {
    (0..16).fold(0, |v, i| (v << 1) | bit_at(bits, at + i))
}

fn data_byte(bits: &[u8], at: usize) -> u8 {
    (0..8).fold(0, |v, i| (v << 1) | bit_at(bits, at + 2 * i + 1) as u8)
}

fn crc_step(mut crc: u16, b: u8) -> u16 {
    crc ^= u16::from(b) << 8;
    for _ in 0..8 {
        crc = if crc & 0x8000 != 0 {
            (crc << 1) ^ 0x1021
        } else {
            crc << 1
        };
    }
    crc
}

fn crc_start(fm: bool, mark: u8) -> u16 {
    let mut crc = 0xFFFF;
    if !fm {
        for _ in 0..3 {
            crc = crc_step(crc, 0xA1);
        }
    }
    crc_step(crc, mark)
}

fn find_mark(bits: &[u8], fm: bool, at: &mut usize, limit: usize) -> Option<u8> {
    let mut i = *at;
    while i + 16 <= bits.len() && i < limit {
        if fm {
            let w = window16(bits, i);
            let mut clock = 0u8;
            let mut data = 0u8;
            for k in 0..8 {
                clock = (clock << 1) | ((w >> (15 - 2 * k)) & 1) as u8;
                data = (data << 1) | ((w >> (14 - 2 * k)) & 1) as u8;
            }
            if clock == 0xC7 && matches!(data, 0xFE | 0xFB | 0xF8 | 0xF9 | 0xFA) {
                *at = i + 16;
                return Some(data);
            }
        } else if window16(bits, i) == 0x4489
            && window16(bits, i + 16) == 0x4489
            && window16(bits, i + 32) == 0x4489
        {
            *at = i + 64;
            return Some(data_byte(bits, i + 48));
        }
        i += 1;
    }
    None
}

/// Reads the sectors of a track of flux cells back for write-back, as the
/// runtime's `rl_floppy_track_sectors` does: transitions become bits at
/// `cell` rotation units each, FM marks are found by their C7 clock and MFM
/// marks after three 4489 syncs, every ID mark gives a sector, and a data
/// mark within 30 (FM) or 43 (MFM) bytes gives its data; CRCs are CCITT
/// preset FFFF, over A1 A1 A1 first on MFM. Empty when `cells` is empty or
/// `cell` is 0.
#[must_use]
pub fn decode_cells(cells: &[u32], mfm: bool, cell: u32) -> Vec<DecodedSector> {
    let mut out = Vec::new();
    if cells.is_empty() || cell == 0 {
        return out;
    }
    let bits = bits_from_cells(cells, cell, (ROTATION / cell + 64) as usize);
    let fm = !mfm;
    let mut at = 0usize;
    while let Some(mark) = find_mark(&bits, fm, &mut at, bits.len()) {
        if mark != 0xFE {
            continue;
        }
        let mut crc = crc_start(fm, 0xFE);
        let mut id = [0u8; 4];
        for (k, v) in id.iter_mut().enumerate() {
            *v = data_byte(&bits, at + 16 * k);
            crc = crc_step(crc, *v);
        }
        let got = u16::from(data_byte(&bits, at + 64)) << 8 | u16::from(data_byte(&bits, at + 80));
        let mut s = DecodedSector {
            id,
            flags: if got == crc { 0 } else { FLAG_ID_CRC },
            data: Vec::new(),
        };
        at += 96;
        let look = at + if fm { 30 } else { 43 } * 16;
        let mut dat = at;
        let dmark = match find_mark(&bits, fm, &mut dat, look) {
            Some(m) if m != 0xFE => m,
            _ => {
                s.flags |= FLAG_NO_DAM;
                out.push(s);
                continue;
            }
        };
        let size = 128usize << (id[3] & 7);
        if dmark == 0xF8 || dmark == 0xF9 {
            s.flags |= FLAG_DELETED;
        }
        let mut crc = crc_start(fm, dmark);
        s.data = (0..size)
            .map(|k| {
                let v = data_byte(&bits, dat + 16 * k);
                crc = crc_step(crc, v);
                v
            })
            .collect();
        let got = u16::from(data_byte(&bits, dat + 16 * size)) << 8
            | u16::from(data_byte(&bits, dat + 16 * size + 16));
        if got != crc {
            s.flags |= FLAG_DATA_CRC;
        }
        at = dat + 16 * (size + 2);
        out.push(s);
    }
    out
}
