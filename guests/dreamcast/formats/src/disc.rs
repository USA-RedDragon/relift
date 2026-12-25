//! A disc as tracks over caller-supplied files, and the LBA to file offset
//! map.

use crate::cue::{Area, Cue};
use crate::error::{Error, Result};
use crate::gdi::Gdi;
use crate::sector::{self, HIGH_DENSITY_LBA, SECTOR_COOKED, SECTOR_RAW};

/// What a track holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TrackKind {
    /// CD audio.
    Audio,
    /// Mode 1 or mode 2 form 1 data.
    Data,
}

/// A track file the caller read: its name and bytes.
#[derive(Clone, Copy, Debug)]
pub struct Source<'a> {
    /// The file name as the sheet spells it (matched without case).
    pub name: &'a str,
    /// The file bytes.
    pub data: &'a [u8],
}

/// A track placed on the disc.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Track {
    /// The track number.
    pub number: u32,
    /// The absolute LBA of the first sector held in the file at `offset`.
    pub lba: u32,
    /// Audio or data.
    pub kind: TrackKind,
    /// The bytes per sector: 2352 or 2048.
    pub sector_size: u32,
    /// The index into the disc's files.
    pub file: usize,
    /// The byte offset of the first sector in the file.
    pub offset: usize,
    /// The sector count.
    pub sectors: u32,
}

/// The tracks of a disc over its files.
#[derive(Clone, Debug)]
pub struct Disc<'a> {
    tracks: Vec<Track>,
    files: Vec<&'a [u8]>,
}

fn find<'a>(sources: &[Source<'a>], name: &str) -> Result<usize> {
    sources
        .iter()
        .position(|s| s.name.eq_ignore_ascii_case(name))
        .ok_or_else(|| Error::MissingFile(name.to_string()))
}

impl<'a> Disc<'a> {
    /// Builds a disc from tracks and the files they index, checking sector
    /// sizes, bounds and that tracks do not overlap.
    pub fn new(tracks: Vec<Track>, files: Vec<&'a [u8]>) -> Result<Disc<'a>> {
        for t in &tracks {
            if t.sector_size != 2352 && !(t.sector_size == 2048 && t.kind == TrackKind::Data) {
                return Err(Error::BadSectorSize(t.sector_size));
            }
            let data = files.get(t.file).ok_or(Error::OutOfRange)?;
            let end = t.offset + t.sectors as usize * t.sector_size as usize;
            if end > data.len() {
                return Err(Error::OutOfRange);
            }
        }
        for pair in tracks.windows(2) {
            if pair[1].lba < pair[0].lba + pair[0].sectors {
                return Err(Error::TrackOrder(pair[1].number));
            }
        }
        Ok(Disc { tracks, files })
    }

    /// Builds a disc from a GDI file and the track files it names.
    pub fn from_gdi(gdi: &Gdi, sources: &[Source<'a>]) -> Result<Disc<'a>> {
        let mut files = Vec::new();
        let mut tracks = Vec::new();
        for g in &gdi.tracks {
            let idx = find(sources, &g.file)?;
            let data = sources[idx].data;
            let offset = g.offset as usize;
            let size = g.sector_size as usize;
            let sectors = data.len().saturating_sub(offset) / size;
            files.push(data);
            tracks.push(Track {
                number: g.number,
                lba: g.lba,
                kind: g.kind,
                sector_size: g.sector_size,
                file: files.len() - 1,
                offset,
                sectors: u32::try_from(sectors).map_err(|_| Error::OutOfRange)?,
            });
        }
        Disc::new(tracks, files)
    }

    /// Builds a disc from a cue sheet and its files. Each area starts at its
    /// base LBA and its files follow one another; a track starts at its
    /// `INDEX 01`.
    pub fn from_cue(cue: &Cue, sources: &[Source<'a>]) -> Result<Disc<'a>> {
        let mut files = Vec::new();
        let mut tracks = Vec::new();
        let mut cursor = [0u32, HIGH_DENSITY_LBA];
        for f in &cue.files {
            let data = sources[find(sources, &f.name)?].data;
            let slot = usize::from(f.area == Area::High);
            let start = cursor[slot];
            files.push(data);
            let mut offset = 0usize;
            let mut prev: Option<(u32, usize)> = None;
            for t in &f.tracks {
                let size = t.sector_size as usize;
                if let Some((idx, psize)) = prev {
                    offset += t.index1.saturating_sub(idx) as usize * psize;
                } else {
                    offset = t.index1 as usize * size;
                }
                prev = Some((t.index1, size));
                tracks.push(Track {
                    number: t.number,
                    lba: start + t.index1,
                    kind: t.kind,
                    sector_size: t.sector_size,
                    file: files.len() - 1,
                    offset,
                    sectors: 0,
                });
            }
            let first = tracks.len() - f.tracks.len();
            for i in first..tracks.len() {
                let end = if i + 1 < tracks.len() && i + 1 > first {
                    tracks[i + 1].offset
                } else {
                    data.len()
                };
                let size = tracks[i].sector_size as usize;
                let n = end.saturating_sub(tracks[i].offset) / size;
                tracks[i].sectors = u32::try_from(n).map_err(|_| Error::OutOfRange)?;
            }
            let last = &tracks[tracks.len() - 1];
            cursor[slot] = last.lba + last.sectors;
        }
        Disc::new(tracks, files)
    }

    /// The tracks in LBA order.
    pub fn tracks(&self) -> &[Track] {
        &self.tracks
    }

    /// The track holding `lba`.
    pub fn track_for(&self, lba: u32) -> Result<&Track> {
        self.tracks
            .iter()
            .find(|t| lba >= t.lba && lba - t.lba < t.sectors)
            .ok_or(Error::NoSuchSector(lba))
    }

    /// The last data track: the high-density data track of a GD-ROM, which
    /// holds IP.BIN and the file system.
    pub fn boot_track(&self) -> Result<&Track> {
        self.tracks
            .iter()
            .rev()
            .find(|t| t.kind == TrackKind::Data)
            .ok_or(Error::NoDataTrack)
    }

    /// The whole stored sector at `lba` (2352 or 2048 bytes).
    pub fn raw(&self, lba: u32) -> Result<&'a [u8]> {
        let t = self.track_for(lba)?;
        let size = t.sector_size as usize;
        let at = t.offset + (lba - t.lba) as usize * size;
        self.files[t.file]
            .get(at..at + size)
            .ok_or(Error::OutOfRange)
    }

    /// The user data of the data sector at `lba`.
    pub fn user(&self, lba: u32) -> Result<&'a [u8]> {
        let t = self.track_for(lba)?;
        if t.kind != TrackKind::Data {
            return Err(Error::BadMode(lba, 0));
        }
        let raw = self.raw(lba)?;
        match raw.len() {
            SECTOR_COOKED => Ok(raw),
            SECTOR_RAW => sector::user_data(raw, lba),
            n => Err(Error::BadSectorSize(n as u32)),
        }
    }

    /// `len` bytes of user data starting at the first byte of `lba`.
    pub fn read(&self, lba: u32, len: usize) -> Result<Vec<u8>> {
        let mut out = Vec::with_capacity(len);
        let mut at = lba;
        while out.len() < len {
            let u = self.user(at)?;
            let n = u.len().min(len - out.len());
            out.extend_from_slice(&u[..n]);
            at += 1;
        }
        Ok(out)
    }
}
