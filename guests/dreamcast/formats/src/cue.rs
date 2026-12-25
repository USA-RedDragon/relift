//! Cue sheets of tracks extracted from a CHD, including the multi-file
//! GD-ROM form with its single-density and high-density area markers.

use crate::disc::TrackKind;
use crate::error::{Error, Result};
use std::time::Duration;

/// The GD-ROM area a file belongs to.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Area {
    /// The low-density area, from LBA 0.
    Single,
    /// The high-density area, from LBA 45000.
    High,
}

/// One track of a cue sheet.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CueTrack {
    /// The track number.
    pub number: u32,
    /// Audio or data.
    pub kind: TrackKind,
    /// The bytes per sector: 2352 or 2048.
    pub sector_size: u32,
    /// `INDEX 00` in sectors from the start of the file, if present.
    pub index0: Option<u32>,
    /// `INDEX 01` in sectors from the start of the file.
    pub index1: u32,
}

/// One `FILE` entry with its tracks.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CueFile {
    /// The file name, quotes removed.
    pub name: String,
    /// The area marker in force at the `FILE` line.
    pub area: Area,
    /// The tracks stored in this file.
    pub tracks: Vec<CueTrack>,
}

/// A parsed cue sheet.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Cue {
    /// The files in sheet order.
    pub files: Vec<CueFile>,
}

fn frames(at: Duration) -> u32 {
    let whole = at.as_secs() * 75;
    let part = (u64::from(at.subsec_nanos()) * 75 + 500_000_000) / 1_000_000_000;
    u32::try_from(whole + part).unwrap_or(u32::MAX)
}

fn density(comments: &[(String, String)], mut area: Area) -> Area {
    for (key, _) in comments {
        match key.to_ascii_uppercase().as_str() {
            "SINGLE-DENSITY" => area = Area::Single,
            "HIGH-DENSITY" => area = Area::High,
            _ => {}
        }
    }
    area
}

fn sheet_error(e: rcue::errors::CueError) -> Error {
    Error::Sheet(0, e.to_string())
}

impl Cue {
    /// Parses the text of a cue sheet with the `rcue` crate in strict mode.
    ///
    /// `rcue` keeps `REM` lines as comments of the nearest preceding file or
    /// track, so a density marker found among a file's own comments applies
    /// to that file and one found among its tracks' comments applies to the
    /// files after it. Times are rounded to whole frames and `rcue` does not
    /// bound the seconds or frames fields.
    pub fn parse(text: &str) -> Result<Cue> {
        let sheet = rcue::parser::parse(&mut text.as_bytes(), true).map_err(sheet_error)?;
        if sheet.files.is_empty() || sheet.files.iter().any(|f| f.tracks.is_empty()) {
            return Err(Error::SheetTruncated);
        }
        let mut area = density(&sheet.comments, Area::Single);
        let mut files = Vec::new();
        for f in &sheet.files {
            area = density(&f.comments, area);
            let mut tracks = Vec::new();
            for t in &f.tracks {
                let number =
                    t.no.parse()
                        .map_err(|_| Error::Sheet(0, "bad track number".into()))?;
                let (kind, sector_size) = match t.format.to_ascii_uppercase().as_str() {
                    "AUDIO" => (TrackKind::Audio, 2352),
                    "MODE1/2352" | "MODE2/2352" => (TrackKind::Data, 2352),
                    "MODE1/2048" => (TrackKind::Data, 2048),
                    other => {
                        let size = other.rsplit('/').next().and_then(|s| s.parse().ok());
                        return Err(Error::BadSectorSize(size.unwrap_or(0)));
                    }
                };
                let at = |n: u32| {
                    t.indices
                        .iter()
                        .find(|(i, _)| i.parse::<u32>().ok() == Some(n))
                        .map(|(_, d)| frames(*d))
                };
                let index1 = at(1).ok_or(Error::SheetTruncated)?;
                tracks.push(CueTrack {
                    number,
                    kind,
                    sector_size,
                    index0: at(0),
                    index1,
                });
            }
            files.push(CueFile {
                name: f.file.clone(),
                area,
                tracks,
            });
            for t in &f.tracks {
                area = density(&t.comments, area);
            }
        }
        Ok(Cue { files })
    }
}
