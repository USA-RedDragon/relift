//! The disc: a track table over one or more files and a sector reader by
//! LBA.
//!
//! LBA 0 is the first stored sector of the first file (or the first sector
//! of a `PREGAP` that precedes it); the first data track starts at `INDEX 01`
//! there. The time address of a sector (MSF) is its LBA plus
//! [`crate::msf::LEAD_IN`] frames. Only BINARY files and CloneCD images are
//! read.

use std::path::{Path, PathBuf};
use std::sync::Arc;

use crate::ccd::{CcdSheet, MAX_CCD};
use crate::cue::{CueFile, CueSheet, CueTrack, MAX_SHEET, Mode};
use crate::error::{Error, Result};
use crate::msf::Msf;
pub use crate::msf::{FRAMES, LEAD_IN as FAD_OFFSET};
use crate::sector::{RawHeader, SYNC, SectorMode};
use crate::storage::{FileStorage, Memory, Storage};
use crate::subq::{SUB_SIZE, SubQ};

/// User-data bytes of a data sector.
pub const USER: usize = 2048;
/// Bytes of a raw sector.
pub const RAW: usize = 2352;
/// Stereo sample frames in one audio sector.
pub const SAMPLES_PER_SECTOR: usize = RAW / 4;

/// What a track holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TrackKind {
    /// Mode 1 data.
    Mode1,
    /// Mode 2 data, read as form 1.
    Mode2,
    /// CD-DA samples.
    Audio,
}

impl TrackKind {
    /// Whether the track carries data sectors.
    pub fn is_data(self) -> bool {
        self != TrackKind::Audio
    }

    /// A short name.
    pub fn name(self) -> &'static str {
        match self {
            TrackKind::Mode1 => "mode1",
            TrackKind::Mode2 => "mode2",
            TrackKind::Audio => "audio",
        }
    }
}

/// The container the disc was read from.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ImageFormat {
    /// A plain 2048-byte-sector ISO.
    Iso,
    /// A single raw 2352-byte-sector BIN with no sheet.
    RawBin,
    /// A CUE sheet with one or more BIN files.
    CueBin,
    /// A CloneCD control file with its raw image and optional sub-channel.
    CloneCd,
}

impl ImageFormat {
    /// A short name.
    pub fn name(self) -> &'static str {
        match self {
            ImageFormat::Iso => "iso",
            ImageFormat::RawBin => "bin",
            ImageFormat::CueBin => "cue/bin",
            ImageFormat::CloneCd => "ccd/img",
        }
    }
}

/// One entry of the track table.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Track {
    /// The track number.
    pub number: u8,
    /// What the track holds.
    pub kind: TrackKind,
    /// The first sector of the track including its pregap (`INDEX 00`, or a
    /// `PREGAP`).
    pub pregap_lba: u32,
    /// The first sector of the program (`INDEX 01`).
    pub start_lba: u32,
    /// One past the last sector.
    pub end_lba: u32,
    /// The bytes one sector takes in the file.
    pub stored_size: usize,
    /// The index of the file in the disc's file list.
    pub file: usize,
}

impl Track {
    /// The sectors from `INDEX 01` to the end.
    pub fn sectors(&self) -> u32 {
        self.end_lba - self.start_lba
    }

    /// The time address of `INDEX 01`.
    pub fn start_msf(&self) -> Msf {
        Msf::from_lba(self.start_lba)
    }

    /// The time address one past the last sector.
    pub fn end_msf(&self) -> Msf {
        Msf::from_lba(self.end_lba)
    }
}

/// The table of contents the CD block hands the game.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Toc {
    /// The first track number.
    pub first_track: u8,
    /// The last track number.
    pub last_track: u8,
    /// `(track number, kind, FAD of INDEX 01)`.
    pub entries: Vec<(u8, TrackKind, u32)>,
    /// The FAD of the lead-out.
    pub lead_out: u32,
}

/// Reads sectors by LBA.
pub trait SectorReader {
    /// The track table.
    fn tracks(&self) -> &[Track];

    /// The sectors on the disc.
    fn sector_count(&self) -> u32;

    /// The 2048 user-data bytes of a data sector.
    ///
    /// # Errors
    ///
    /// The sector is outside the disc, in an audio track, a Mode 2 form 2
    /// sector, or unreadable.
    fn read_user(&self, lba: u32, out: &mut [u8; USER]) -> Result<()>;

    /// The 2352 raw bytes of a sector (audio samples, or a raw data sector).
    ///
    /// # Errors
    ///
    /// The sector is outside the disc, stored cooked, or unreadable.
    fn read_raw(&self, lba: u32, out: &mut [u8; RAW]) -> Result<()>;
}

#[derive(Clone)]
struct Segment {
    lba: u32,
    virtual_sectors: u32,
    len: u32,
    mode: Mode,
    file: usize,
    base: u64,
    track: usize,
}

/// A disc image: its files, track table and sector map.
#[derive(Clone)]
pub struct Disc {
    format: ImageFormat,
    files: Vec<Arc<dyn Storage>>,
    sub: Option<Arc<dyn Storage>>,
    segments: Vec<Segment>,
    tracks: Vec<Track>,
    sectors: u32,
}

impl std::fmt::Debug for Disc {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("Disc")
            .field("format", &self.format)
            .field("tracks", &self.tracks)
            .field("sectors", &self.sectors)
            .finish()
    }
}

fn sibling(path: &Path, ext: &str) -> Option<PathBuf> {
    let dir = path.parent().filter(|p| !p.as_os_str().is_empty());
    let dir = dir.unwrap_or(Path::new("."));
    let stem = path.file_stem()?.to_str()?.to_ascii_lowercase();
    let want = format!("{stem}.{ext}");
    std::fs::read_dir(dir)
        .ok()?
        .filter_map(std::result::Result::ok)
        .find(|e| e.file_name().to_string_lossy().to_ascii_lowercase() == want)
        .map(|e| e.path())
}

impl Disc {
    /// Open an image by extension and content: `.cue` as a sheet, `.ccd` as
    /// a CloneCD set, `.img` as the image of the `.ccd` beside it when there
    /// is one, `.chd` refused, anything else as an ISO (2048-byte sectors)
    /// or a raw single-track BIN (sync pattern at the start).
    ///
    /// # Errors
    ///
    /// The file cannot be read or is not a supported image.
    pub fn open(path: &Path) -> Result<Disc> {
        let ext = path
            .extension()
            .and_then(|e| e.to_str())
            .map(str::to_ascii_lowercase);
        match ext.as_deref() {
            Some("cue") => Disc::from_cue_file(path),
            Some("ccd") => Disc::from_ccd_file(path),
            Some("img") => match sibling(path, "ccd") {
                Some(sheet) => Disc::from_ccd_file(&sheet),
                None => Disc::from_single(Arc::new(FileStorage::open(path)?)),
            },
            Some("chd") => Err(Error::Unsupported(
                "CHD images are not read; convert to BIN/CUE".to_owned(),
            )),
            _ => Disc::from_single(Arc::new(FileStorage::open(path)?)),
        }
    }

    /// Read a CUE sheet from `path` and open the files it names, relative
    /// to the sheet.
    ///
    /// # Errors
    ///
    /// The sheet or a file is unreadable or malformed.
    pub fn from_cue_file(path: &Path) -> Result<Disc> {
        let meta = path.metadata()?;
        if meta.len() > MAX_SHEET {
            return Err(Error::Unsupported("the CUE sheet is too large".to_owned()));
        }
        let text = String::from_utf8_lossy(&std::fs::read(path)?).into_owned();
        let sheet = CueSheet::parse(&text)?;
        let dir = path.parent().unwrap_or(Path::new("."));
        let mut files: Vec<Arc<dyn Storage>> = Vec::new();
        for f in &sheet.files {
            let name = Path::new(&f.name);
            if name.is_absolute() || name.components().any(|c| c.as_os_str() == "..") {
                return Err(Error::Unsupported(format!(
                    "the CUE file name `{}` leaves the sheet's folder",
                    f.name
                )));
            }
            let s = FileStorage::open(&dir.join(name))
                .map_err(|e| Error::Iso(format!("{}: {e}", f.name)))?;
            files.push(Arc::new(s));
        }
        Disc::from_sheet(&sheet, files)
    }

    /// Read a CloneCD control file and open the `.img` (required) and the
    /// `.sub` (optional) with the same name beside it.
    ///
    /// # Errors
    ///
    /// The control file is malformed or too large, or the image is missing
    /// or unreadable.
    pub fn from_ccd_file(path: &Path) -> Result<Disc> {
        let meta = path.metadata()?;
        if meta.len() > MAX_CCD {
            return Err(Error::Unsupported("the CCD file is too large".to_owned()));
        }
        let text = String::from_utf8_lossy(&std::fs::read(path)?).into_owned();
        let sheet = CcdSheet::parse(&text)?;
        let img = sibling(path, "img")
            .ok_or_else(|| Error::NotFound("the .img beside the .ccd".to_owned()))?;
        let sub = match sibling(path, "sub") {
            Some(p) => Some(Arc::new(FileStorage::open(&p)?) as Arc<dyn Storage>),
            None => None,
        };
        Disc::from_ccd(&sheet, Arc::new(FileStorage::open(&img)?), sub)
    }

    /// Build a disc from a CloneCD control file, its image and the optional
    /// sub-channel data.
    ///
    /// # Errors
    ///
    /// The sheet is malformed, its A2 lead-out differs from the image length, or the SUB file is not
    /// 96 bytes per image sector.
    pub fn from_ccd(
        sheet: &CcdSheet,
        img: Arc<dyn Storage>,
        sub: Option<Arc<dyn Storage>>,
    ) -> Result<Disc> {
        let cue = sheet.to_cue()?;
        let mut ends = sheet.entries.iter().filter(|e| e.point == 0xA2);
        let end = ends.next().and_then(|e| u32::try_from(e.plba).ok());
        if ends.next().is_some() || end.is_none_or(|lba| u64::from(lba) * RAW as u64 != img.len()) {
            return Err(Error::BadField {
                field: "CCD lead-out",
                reason: "expected one A2 point at the end of the IMG file".into(),
            });
        }
        let mut disc = Disc::from_sheet(&cue, vec![img.clone()])?;
        if Some(disc.sectors) != end {
            return Err(Error::BadField {
                field: "CCD track extent",
                reason: "the tracks must cover the image from LBA zero to lead-out".into(),
            });
        }
        disc.format = ImageFormat::CloneCd;
        if let Some(s) = &sub {
            let want = img.len() / RAW as u64 * SUB_SIZE as u64;
            if s.len() != want {
                return Err(Error::BadField {
                    field: "sub-channel size",
                    reason: format!("{} bytes, expected {want}", s.len()),
                });
            }
        }
        disc.sub = sub;
        Ok(disc)
    }

    /// Build a disc from a sheet and the file contents, in sheet order.
    ///
    /// # Errors
    ///
    /// A file is the wrong size for its tracks, or the count differs.
    pub fn from_sheet(sheet: &CueSheet, files: Vec<Arc<dyn Storage>>) -> Result<Disc> {
        if files.len() != sheet.files.len() {
            return Err(Error::Unsupported(format!(
                "{} files given for {} FILE lines",
                files.len(),
                sheet.files.len()
            )));
        }
        let mut segments = Vec::new();
        let mut tracks = Vec::new();
        let mut cursor: u32 = 0;
        for (fi, (cf, store)) in sheet.files.iter().zip(&files).enumerate() {
            let len = store.len();
            for t in &cf.tracks {
                if !t.indexes.iter().any(|&(index, _)| index == 1)
                    || t.indexes.windows(2).any(|w| w[0].1 > w[1].1)
                {
                    return Err(Error::BadField {
                        field: "track indexes",
                        reason: format!("track {} needs ordered indexes including 01", t.number),
                    });
                }
            }
            for (ti, t) in cf.tracks.iter().enumerate() {
                let size = t.mode.stored_size() as u64;
                if len % size != 0 {
                    return Err(Error::BadField {
                        field: "file size",
                        reason: format!("`{}` is {len} bytes, not a multiple of {size}", cf.name),
                    });
                }
                let total = u32::try_from(len / size).map_err(|_| Error::OutOfRange(-1))?;
                let first = t.indexes[0].1;
                let index1 = t
                    .indexes
                    .iter()
                    .find(|&&(i, _)| i == 1)
                    .map_or(first, |&(_, at)| at);
                let next = cf.tracks.get(ti + 1).map_or(total, |n| n.indexes[0].1);
                if first > next || next > total || index1 >= next {
                    return Err(Error::BadField {
                        field: "track extent",
                        reason: format!(
                            "track {} lies outside `{}` ({total} sectors)",
                            t.number, cf.name
                        ),
                    });
                }
                let stored = next - first;
                let lba = cursor;
                let overflow = || Error::OutOfRange(i64::from(cursor));
                let start_lba = lba
                    .checked_add(t.pregap)
                    .and_then(|v| v.checked_add(index1 - first))
                    .ok_or_else(overflow)?;
                let end = lba
                    .checked_add(t.pregap)
                    .and_then(|v| v.checked_add(stored))
                    .ok_or_else(overflow)?;
                end.checked_add(FAD_OFFSET).ok_or_else(overflow)?;
                segments.push(Segment {
                    lba,
                    virtual_sectors: t.pregap,
                    len: end - lba,
                    mode: t.mode,
                    file: fi,
                    base: u64::from(first) * size,
                    track: tracks.len(),
                });
                tracks.push(Track {
                    number: t.number,
                    kind: t.mode.kind(),
                    pregap_lba: lba,
                    start_lba,
                    end_lba: end,
                    stored_size: t.mode.stored_size(),
                    file: fi,
                });
                cursor = end;
            }
        }
        Ok(Disc {
            format: ImageFormat::CueBin,
            files,
            sub: None,
            segments,
            tracks,
            sectors: cursor,
        })
    }

    /// A single-track image: ISO when the content has no sync pattern,
    /// otherwise a raw Mode 1 or Mode 2 BIN.
    ///
    /// # Errors
    ///
    /// The size does not fit the sector size, or the raw mode byte is
    /// neither 1 nor 2.
    pub fn from_single(store: Arc<dyn Storage>) -> Result<Disc> {
        let mut head = [0u8; 16];
        let raw = store.len() >= 16 && {
            store.read_at(0, &mut head)?;
            head[..12] == SYNC
        };
        let mode = if raw {
            match head[15] {
                1 => Mode::Mode1Raw,
                2 => Mode::Mode2Raw,
                m => {
                    return Err(Error::BadField {
                        field: "raw sector mode",
                        reason: format!("mode byte {m}, expected 1 or 2"),
                    });
                }
            }
        } else {
            Mode::Mode1Cooked
        };
        let sheet = CueSheet {
            files: vec![CueFile {
                name: String::new(),
                tracks: vec![CueTrack {
                    number: 1,
                    mode,
                    pregap: 0,
                    indexes: vec![(1, 0)],
                }],
            }],
        };
        let mut disc = Disc::from_sheet(&sheet, vec![store])?;
        disc.format = if raw {
            ImageFormat::RawBin
        } else {
            ImageFormat::Iso
        };
        Ok(disc)
    }

    /// A cooked ISO from memory.
    ///
    /// # Errors
    ///
    /// The length is not a multiple of 2048.
    pub fn from_iso_bytes(bytes: Vec<u8>) -> Result<Disc> {
        Disc::from_single(Arc::new(Memory(bytes)))
    }

    /// The container the image was read from.
    pub fn format(&self) -> ImageFormat {
        self.format
    }

    /// Whether the image carries sub-channel data.
    pub fn has_subchannel(&self) -> bool {
        self.sub.is_some()
    }

    /// The first data track.
    pub fn data_track(&self) -> Option<&Track> {
        self.tracks.iter().find(|t| t.kind.is_data())
    }

    /// The track with this number.
    pub fn track(&self, number: u8) -> Option<&Track> {
        self.tracks.iter().find(|t| t.number == number)
    }

    /// The time address of the lead-out.
    pub fn lead_out(&self) -> Msf {
        Msf::from_lba(self.sectors)
    }

    /// The table of contents for the CD block.
    pub fn toc(&self) -> Toc {
        Toc {
            first_track: self.tracks.first().map_or(0, |t| t.number),
            last_track: self.tracks.last().map_or(0, |t| t.number),
            entries: self
                .tracks
                .iter()
                .map(|t| (t.number, t.kind, t.start_lba + FAD_OFFSET))
                .collect(),
            lead_out: self.sectors + FAD_OFFSET,
        }
    }

    /// The track that holds `lba`.
    pub fn track_at(&self, lba: u32) -> Option<&Track> {
        self.segment(lba).map(|s| &self.tracks[s.track])
    }

    fn segment(&self, lba: u32) -> Option<&Segment> {
        let i = self.segments.partition_point(|s| s.lba <= lba);
        let s = self.segments.get(i.checked_sub(1)?)?;
        (lba - s.lba < s.len).then_some(s)
    }

    fn read_stored(&self, s: &Segment, lba: u32, skip: usize, out: &mut [u8]) -> Result<()> {
        let size = s.mode.stored_size() as u64;
        let n = u64::from(lba - s.lba - s.virtual_sectors);
        self.files[s.file].read_at(s.base + n * size + skip as u64, out)
    }

    /// The mode the header of a raw sector states, `None` when the sector
    /// is audio, stored cooked, or has no valid header.
    ///
    /// # Errors
    ///
    /// The sector is outside the disc or unreadable.
    pub fn sector_mode(&self, lba: u32) -> Result<Option<SectorMode>> {
        let s = self.segment(lba).ok_or(Error::OutOfRange(i64::from(lba)))?;
        if matches!(s.mode, Mode::Audio | Mode::Mode1Cooked) || lba - s.lba < s.virtual_sectors {
            return Ok(None);
        }
        let mut head = [0u8; 24];
        self.read_stored(s, lba, 0, &mut head)?;
        Ok(RawHeader::parse(&head).map(|h| h.mode))
    }

    /// The Q channel of a sector, when the image has sub-channel data.
    ///
    /// # Errors
    ///
    /// The sector is outside the disc or unreadable.
    pub fn sub_q(&self, lba: u32) -> Result<Option<SubQ>> {
        let Some(sub) = &self.sub else {
            return Ok(None);
        };
        if lba >= self.sectors {
            return Err(Error::OutOfRange(i64::from(lba)));
        }
        let mut b = [0u8; SUB_SIZE];
        sub.read_at(u64::from(lba) * SUB_SIZE as u64, &mut b)?;
        Ok(Some(SubQ::parse(&b)))
    }

    /// Read CD-DA samples of an audio track, `out.len()` stereo frames from
    /// frame `from` (588 per sector) after `INDEX 01`. Reading stops at the
    /// end of the track.
    ///
    /// # Errors
    ///
    /// The track is not on the disc or not audio, or a sector is unreadable.
    pub fn read_audio(&self, track: u8, from: u64, out: &mut [[i16; 2]]) -> Result<usize> {
        let t = self.track(track).ok_or(Error::NoTrack(track))?;
        if t.kind != TrackKind::Audio {
            return Err(Error::NotAudio(track));
        }
        let total = u64::from(t.sectors()) * SAMPLES_PER_SECTOR as u64;
        let mut done = 0usize;
        let mut raw = [0u8; RAW];
        let mut cached = None;
        while done < out.len() {
            let at = from + done as u64;
            if at >= total {
                break;
            }
            let sector = (at / SAMPLES_PER_SECTOR as u64) as u32;
            if cached != Some(sector) {
                self.read_raw(t.start_lba + sector, &mut raw)?;
                cached = Some(sector);
            }
            let i = (at % SAMPLES_PER_SECTOR as u64) as usize * 4;
            out[done] = [
                i16::from_le_bytes([raw[i], raw[i + 1]]),
                i16::from_le_bytes([raw[i + 2], raw[i + 3]]),
            ];
            done += 1;
        }
        Ok(done)
    }
}

impl SectorReader for Disc {
    fn tracks(&self) -> &[Track] {
        &self.tracks
    }

    fn sector_count(&self) -> u32 {
        self.sectors
    }

    fn read_user(&self, lba: u32, out: &mut [u8; USER]) -> Result<()> {
        let s = self.segment(lba).ok_or(Error::OutOfRange(i64::from(lba)))?;
        let skip = match s.mode {
            Mode::Audio => return Err(Error::NotData(lba)),
            Mode::Mode1Cooked => 0,
            Mode::Mode1Raw => 16,
            Mode::Mode2Raw => 24,
        };
        if lba - s.lba < s.virtual_sectors {
            out.fill(0);
            return Ok(());
        }
        if s.mode == Mode::Mode2Raw {
            let mut sub = [0u8; 8];
            self.read_stored(s, lba, 16, &mut sub)?;
            if sub[2] & 0x20 != 0 {
                return Err(Error::Unsupported(format!(
                    "sector {lba} is Mode 2 form 2, which has no 2048-byte user data"
                )));
            }
        }
        self.read_stored(s, lba, skip, out)
    }

    fn read_raw(&self, lba: u32, out: &mut [u8; RAW]) -> Result<()> {
        let s = self.segment(lba).ok_or(Error::OutOfRange(i64::from(lba)))?;
        if s.mode == Mode::Mode1Cooked {
            return Err(Error::NoRaw(lba));
        }
        if lba - s.lba < s.virtual_sectors {
            out.fill(0);
            return Ok(());
        }
        self.read_stored(s, lba, 0, out)
    }
}
