//! The disc: a track table over one or more files and a sector reader by
//! LBA.
//!
//! LBA 0 is the first stored sector of the first file (or the first sector
//! of a `PREGAP` that precedes it); a Saturn data track starts at `INDEX 01`
//! there. Sector addresses the CD block uses (FAD) are the LBA plus
//! [`FAD_OFFSET`]. Only BINARY files are read; CHD is not.

use std::path::Path;
use std::sync::Arc;

use crate::cue::{CueSheet, MAX_SHEET, Mode};
use crate::error::{Error, Result};
use crate::storage::{FileStorage, Memory, Storage};

/// User-data bytes of a data sector.
pub const USER: usize = 2048;
/// Bytes of a raw sector.
pub const RAW: usize = 2352;
/// Sectors between the CD block's addresses (FAD) and the LBA.
pub const FAD_OFFSET: u32 = 150;
/// Sectors per second on a CD.
pub const FRAMES: u32 = 75;

const SYNC: [u8; 12] = [0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0];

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
    /// The sector is outside the disc, in an audio track, or unreadable.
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
    files: Vec<Arc<dyn Storage>>,
    segments: Vec<Segment>,
    tracks: Vec<Track>,
    sectors: u32,
}

impl std::fmt::Debug for Disc {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("Disc")
            .field("tracks", &self.tracks)
            .field("sectors", &self.sectors)
            .finish()
    }
}

impl Disc {
    /// Open an image by extension and content: `.cue` as a sheet, `.chd`
    /// refused, anything else as an ISO (2048-byte sectors) or a raw
    /// single-track BIN (sync pattern at the start).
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
                let pregap_lba = lba;
                let start_lba = lba + t.pregap + (index1 - first);
                let end = lba + t.pregap + stored;
                segments.push(Segment {
                    lba,
                    virtual_sectors: t.pregap,
                    len: t.pregap + stored,
                    mode: t.mode,
                    file: fi,
                    base: u64::from(first) * size,
                    track: tracks.len(),
                });
                tracks.push(Track {
                    number: t.number,
                    kind: t.mode.kind(),
                    pregap_lba,
                    start_lba,
                    end_lba: end,
                    stored_size: t.mode.stored_size(),
                    file: fi,
                });
                cursor = end;
            }
        }
        Ok(Disc {
            files,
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
            files: vec![crate::cue::CueFile {
                name: String::new(),
                tracks: vec![crate::cue::CueTrack {
                    number: 1,
                    mode,
                    pregap: 0,
                    indexes: vec![(1, 0)],
                }],
            }],
        };
        Disc::from_sheet(&sheet, vec![store])
    }

    /// A cooked ISO from memory.
    ///
    /// # Errors
    ///
    /// The length is not a multiple of 2048.
    pub fn from_iso_bytes(bytes: Vec<u8>) -> Result<Disc> {
        Disc::from_single(Arc::new(Memory(bytes)))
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
