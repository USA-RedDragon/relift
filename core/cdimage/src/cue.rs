//! CUE sheet parsing: files, tracks, pregaps and indexes, read by the `rcue`
//! crate and mapped to frame-exact sector numbers. The sheet is
//! parsed to a value without touching any file; [`crate::Disc::from_cue_file`]
//! resolves the files.

use std::time::Duration;

use crate::disc::TrackKind;
use crate::error::{Error, Result};

/// The largest sheet read from disk.
pub const MAX_SHEET: u64 = 128 * 1024;

/// One `TRACK` line's data mode.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Mode {
    /// `MODE1/2048`: cooked user data only.
    Mode1Cooked,
    /// `MODE1/2352`: raw sectors.
    Mode1Raw,
    /// `MODE2/2352`: raw sectors, form 1 data read as user data.
    Mode2Raw,
    /// `AUDIO`: raw 2352-byte samples.
    Audio,
}

impl Mode {
    /// The bytes one sector takes in the file.
    pub fn stored_size(self) -> usize {
        match self {
            Mode::Mode1Cooked => 2048,
            _ => 2352,
        }
    }

    /// The kind of track.
    pub fn kind(self) -> TrackKind {
        match self {
            Mode::Mode1Cooked | Mode::Mode1Raw => TrackKind::Mode1,
            Mode::Mode2Raw => TrackKind::Mode2,
            Mode::Audio => TrackKind::Audio,
        }
    }
}

/// A track as the sheet states it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CueTrack {
    /// The track number.
    pub number: u8,
    /// The data mode.
    pub mode: Mode,
    /// Sectors from a `PREGAP` line, which the file does not store.
    pub pregap: u32,
    /// `(index number, sector within the file)`, in sheet order.
    pub indexes: Vec<(u8, u32)>,
}

/// A `FILE` and the tracks that follow it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CueFile {
    /// The name as written, unquoted.
    pub name: String,
    /// The tracks stored in it.
    pub tracks: Vec<CueTrack>,
}

/// A parsed sheet.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CueSheet {
    /// The files, in sheet order.
    pub files: Vec<CueFile>,
}

fn err(line: usize, reason: impl Into<String>) -> Error {
    Error::Cue {
        line,
        reason: reason.into(),
    }
}

/// The sector a `mm:ss:ff` time names, from the `Duration` that `rcue` holds.
/// `rcue` splits the frames into whole seconds and a truncated fraction of
/// nanoseconds, so rounding the fraction back to 1/75 s recovers every frame.
pub fn frames(d: Duration) -> u32 {
    let sub = (u64::from(d.subsec_nanos()) * 75 + 500_000_000) / 1_000_000_000;
    u32::try_from(d.as_secs() * 75 + sub).unwrap_or(u32::MAX)
}

fn parse_rcue(text: &str) -> std::result::Result<rcue::cue::Cue, rcue::errors::CueError> {
    rcue::parser::parse(&mut text.as_bytes(), true)
}

fn failing_line(lines: &[(usize, &str)]) -> usize {
    let text = |n: usize| {
        lines[..n]
            .iter()
            .map(|l| l.1)
            .collect::<Vec<_>>()
            .join("\n")
    };
    (1..=lines.len())
        .find(|&n| parse_rcue(&text(n)).is_err())
        .map_or(1, |n| lines[n - 1].0)
}

fn number(what: &str, s: &str, min: u8, max: u8) -> Result<u8> {
    s.parse::<u8>()
        .ok()
        .filter(|v| (min..=max).contains(v))
        .ok_or_else(|| err(0, format!("bad {what} number `{s}`")))
}

impl CueSheet {
    /// Parse a sheet.
    ///
    /// # Errors
    ///
    /// A line is malformed, a track has no `INDEX 01`, indexes do not
    /// ascend, or a file type or track mode is not supported.
    pub fn parse(text: &str) -> Result<CueSheet> {
        let lines: Vec<(usize, &str)> = text
            .lines()
            .enumerate()
            .map(|(i, l)| (i + 1, l.trim_start_matches('\u{feff}').trim()))
            .filter(|(_, l)| {
                let head = l.split_whitespace().next().unwrap_or("");
                !head.is_empty() && !head.eq_ignore_ascii_case("REM")
            })
            .collect();
        let body = lines.iter().map(|l| l.1).collect::<Vec<_>>().join("\n");
        let cue = parse_rcue(&body).map_err(|e| {
            let n = failing_line(&lines);
            err(n, e.to_string())
        })?;
        if cue.files.is_empty() {
            return Err(err(1, "no FILE line"));
        }
        let mut files = Vec::new();
        let mut last = 0u8;
        for f in &cue.files {
            if f.file.is_empty() || f.file.contains('\0') {
                return Err(err(1, "empty or invalid file name"));
            }
            if !f.format.eq_ignore_ascii_case("BINARY") {
                return Err(Error::Unsupported(format!(
                    "CUE file type `{}` (only BINARY)",
                    f.format
                )));
            }
            if f.tracks.is_empty() {
                return Err(err(1, format!("file `{}` has no tracks", f.file)));
            }
            let mut tracks = Vec::new();
            for t in &f.tracks {
                let number_ = number("track", &t.no, 1, 99)?;
                let mode = match t.format.to_ascii_uppercase().as_str() {
                    "MODE1/2048" => Mode::Mode1Cooked,
                    "MODE1/2352" => Mode::Mode1Raw,
                    "MODE2/2352" => Mode::Mode2Raw,
                    "AUDIO" => Mode::Audio,
                    other => {
                        return Err(Error::Unsupported(format!(
                            "CUE track {number_}: track mode `{other}`"
                        )));
                    }
                };
                if number_ <= last {
                    return Err(err(1, format!("track {number_} is out of order")));
                }
                last = number_;
                let mut indexes: Vec<(u8, u32)> = Vec::new();
                for (i, d) in &t.indices {
                    let idx = number("index", i, 0, 99)?;
                    let at = frames(*d);
                    if let Some(&(pi, pat)) = indexes.last()
                        && (idx <= pi || at < pat)
                    {
                        return Err(err(0, format!("track {number_}: indexes must ascend")));
                    }
                    indexes.push((idx, at));
                }
                if !indexes.iter().any(|&(i, _)| i == 1) {
                    return Err(err(1, format!("track {number_} has no INDEX 01")));
                }
                tracks.push(CueTrack {
                    number: number_,
                    mode,
                    pregap: t.pregap.map_or(0, frames),
                    indexes,
                });
            }
            files.push(CueFile {
                name: f.file.clone(),
                tracks,
            });
        }
        Ok(CueSheet { files })
    }
}
