//! The CloneCD control file (`.ccd`): a small INI file of the disc's table
//! of contents. The `.img` next to it holds raw 2352-byte sectors from LBA 0
//! and the optional `.sub` holds 96 bytes of sub-channel per sector. The
//! file is parsed to a value without touching the image.

use crate::cue::{CueFile, CueSheet, CueTrack, Mode};
use crate::error::{Error, Result};

/// The largest control file read from disk.
pub const MAX_CCD: u64 = 1024 * 1024;
const MAX_ENTRIES: usize = 1024;
const MAX_TRACKS: usize = 99;

/// One `[Entry n]` section: a table-of-contents point.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct CcdEntry {
    /// The session.
    pub session: u32,
    /// The point: a track number, or 0xA0, 0xA1 and 0xA2 for the first track,
    /// last track and lead-out.
    pub point: u32,
    /// The ADR nibble of the Q channel.
    pub adr: u32,
    /// The control nibble: bit 2 marks a data track.
    pub control: u32,
    /// The track number field.
    pub track_no: u32,
    /// The absolute address of the point as stated.
    pub alba: i64,
    /// The address the point names.
    pub plba: i64,
    /// The address the point names as minutes, seconds and frames.
    pub pmsf: (u32, u32, u32),
}

impl CcdEntry {
    /// Whether the control nibble marks a data track.
    pub fn is_data(&self) -> bool {
        self.control & 4 != 0
    }
}

/// One `[TRACK n]` section.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct CcdTrack {
    /// The track number.
    pub number: u8,
    /// The `MODE` field: 0 for audio, 1 for Mode 1, 2 for Mode 2.
    pub mode: u32,
    /// `(index number, sector)` from the `INDEX n` lines.
    pub indexes: Vec<(u8, i64)>,
    /// The `ISRC` field when present.
    pub isrc: Option<String>,
}

/// A parsed control file.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct CcdSheet {
    /// The `[CloneCD]` `Version`.
    pub version: u32,
    /// The `[Disc]` `TocEntries`.
    pub toc_entries: u32,
    /// The `[Disc]` `Sessions`.
    pub sessions: u32,
    /// The `[Disc]` `DataTracksScrambled`.
    pub data_tracks_scrambled: bool,
    /// The `[Disc]` `CDTextLength`.
    pub cd_text_length: u32,
    /// The `[Entry n]` sections in file order.
    pub entries: Vec<CcdEntry>,
    /// The `[TRACK n]` sections in file order.
    pub tracks: Vec<CcdTrack>,
}

fn err(line: usize, reason: impl Into<String>) -> Error {
    Error::Ccd {
        line,
        reason: reason.into(),
    }
}

fn int(line: usize, key: &str, v: &str) -> Result<i64> {
    let v = v.trim();
    let (neg, body) = v.strip_prefix('-').map_or((false, v), |r| (true, r));
    let n = match body.strip_prefix("0x").or_else(|| body.strip_prefix("0X")) {
        Some(h) => i64::from_str_radix(h, 16),
        None => body.parse::<i64>(),
    }
    .map_err(|_| err(line, format!("`{key}` is not a number: `{v}`")))?;
    Ok(if neg { -n } else { n })
}

fn unsigned(line: usize, key: &str, v: &str) -> Result<u32> {
    u32::try_from(int(line, key, v)?).map_err(|_| err(line, format!("`{key}` is out of range")))
}

enum Section {
    None,
    Header,
    Disc,
    Session,
    Entry(usize),
    Track(usize),
    Other,
}

impl CcdSheet {
    /// Parse a control file.
    ///
    /// # Errors
    ///
    /// A line is neither a section, a `key=value` pair, blank nor a comment,
    /// a number is malformed, or a table has too many entries.
    pub fn parse(text: &str) -> Result<CcdSheet> {
        let mut sheet = CcdSheet::default();
        let mut section = Section::None;
        let mut seen_header = false;
        for (i, raw) in text.lines().enumerate() {
            let n = i + 1;
            let l = raw.trim_start_matches('\u{feff}').trim();
            if l.is_empty() || l.starts_with(';') || l.starts_with('#') {
                continue;
            }
            if let Some(rest) = l.strip_prefix('[') {
                let name = rest
                    .strip_suffix(']')
                    .ok_or_else(|| err(n, "a section header has no closing bracket"))?
                    .trim();
                section = sheet.open(n, name, &mut seen_header)?;
                continue;
            }
            let (key, value) = l
                .split_once('=')
                .ok_or_else(|| err(n, "expected a section header or key=value"))?;
            sheet.set(&section, n, key.trim(), value.trim())?;
        }
        if !seen_header {
            return Err(err(1, "no [CloneCD] section"));
        }
        Ok(sheet)
    }

    fn open(&mut self, line: usize, name: &str, header: &mut bool) -> Result<Section> {
        let lower = name.to_ascii_lowercase();
        let (word, num) = match lower.split_once(char::is_whitespace) {
            Some((w, n)) => (w, Some(n.trim())),
            None => (lower.as_str(), None),
        };
        let number = |what: &str| -> Result<u32> {
            let n = num.ok_or_else(|| err(line, format!("`[{name}]` has no {what} number")))?;
            unsigned(line, what, n)
        };
        match word {
            "clonecd" => {
                *header = true;
                Ok(Section::Header)
            }
            "disc" => Ok(Section::Disc),
            "session" => {
                if number("session")? > 1 {
                    return Err(Error::Unsupported("CCD with multiple sessions".into()));
                }
                Ok(Section::Session)
            }
            "entry" => {
                number("entry")?;
                if self.entries.len() >= MAX_ENTRIES {
                    return Err(err(line, "too many [Entry] sections"));
                }
                self.entries.push(CcdEntry::default());
                Ok(Section::Entry(self.entries.len() - 1))
            }
            "track" => {
                let t = number("track")?;
                let t = u8::try_from(t)
                    .ok()
                    .filter(|t| (1..=99).contains(t))
                    .ok_or_else(|| err(line, format!("track number {t} is not 1 to 99")))?;
                if self.tracks.len() >= MAX_TRACKS {
                    return Err(err(line, "too many [TRACK] sections"));
                }
                if self.tracks.iter().any(|x| x.number == t) {
                    return Err(err(line, format!("[TRACK {t}] appears twice")));
                }
                self.tracks.push(CcdTrack {
                    number: t,
                    ..CcdTrack::default()
                });
                Ok(Section::Track(self.tracks.len() - 1))
            }
            _ => Ok(Section::Other),
        }
    }

    fn set(&mut self, section: &Section, line: usize, key: &str, value: &str) -> Result<()> {
        let k = key.to_ascii_lowercase();
        match section {
            Section::Header if k == "version" => self.version = unsigned(line, key, value)?,
            Section::Disc => match k.as_str() {
                "tocentries" => self.toc_entries = unsigned(line, key, value)?,
                "sessions" => self.sessions = unsigned(line, key, value)?,
                "datatracksscrambled" => {
                    self.data_tracks_scrambled = unsigned(line, key, value)? != 0;
                }
                "cdtextlength" => self.cd_text_length = unsigned(line, key, value)?,
                _ => {}
            },
            Section::Entry(i) => {
                let e = &mut self.entries[*i];
                match k.as_str() {
                    "session" => e.session = unsigned(line, key, value)?,
                    "point" => e.point = unsigned(line, key, value)?,
                    "adr" => e.adr = unsigned(line, key, value)?,
                    "control" => e.control = unsigned(line, key, value)?,
                    "trackno" => e.track_no = unsigned(line, key, value)?,
                    "alba" => e.alba = int(line, key, value)?,
                    "plba" => e.plba = int(line, key, value)?,
                    "pmin" => e.pmsf.0 = unsigned(line, key, value)?,
                    "psec" => e.pmsf.1 = unsigned(line, key, value)?,
                    "pframe" => e.pmsf.2 = unsigned(line, key, value)?,
                    _ => {}
                }
            }
            Section::Track(i) => {
                let t = &mut self.tracks[*i];
                if k == "mode" {
                    t.mode = unsigned(line, key, value)?;
                } else if k == "isrc" {
                    t.isrc = Some(value.to_owned());
                } else if let Some(idx) = k.strip_prefix("index") {
                    let idx = idx
                        .trim()
                        .parse::<u8>()
                        .ok()
                        .filter(|v| *v <= 99)
                        .ok_or_else(|| err(line, format!("bad index key `{key}`")))?;
                    t.indexes.push((idx, int(line, key, value)?));
                }
            }
            _ => {}
        }
        Ok(())
    }

    /// The entry of a track number, from the first session that has it.
    pub fn entry(&self, track: u8) -> Option<&CcdEntry> {
        self.entries
            .iter()
            .find(|e| e.point == u32::from(track) && (1..=99).contains(&e.point))
    }

    /// The sheet as one image file of raw sectors: a CUE sheet whose single
    /// file holds every track back to back, as the `.img` does.
    ///
    /// # Errors
    ///
    /// The disc has multiple sessions, scrambled data, a missing track, a data track whose
    /// `MODE` is not 1 or 2, or addresses that are negative or out of order.
    pub fn to_cue(&self) -> Result<CueSheet> {
        if self.sessions > 1 || self.entries.iter().any(|e| e.session > 1) {
            return Err(Error::Unsupported("CCD with multiple sessions".into()));
        }
        if self.data_tracks_scrambled {
            return Err(Error::Unsupported(
                "CCD images with scrambled data tracks".to_owned(),
            ));
        }
        let mut numbers: Vec<u8> = self
            .entries
            .iter()
            .filter(|e| (1..=99).contains(&e.point))
            .map(|e| e.point as u8)
            .collect();
        numbers.sort_unstable();
        numbers.dedup();
        if numbers.is_empty() {
            return Err(err(1, "no track entry (Point 1 to 99)"));
        }
        let mut tracks = Vec::new();
        for n in numbers {
            let entry = self.entry(n).ok_or(Error::NoTrack(n))?;
            let section =
                self.tracks
                    .iter()
                    .find(|t| t.number == n)
                    .ok_or_else(|| Error::BadField {
                        field: "CCD track section",
                        reason: format!("no [TRACK {n}] for TOC point {n}"),
                    })?;
            let mode = if entry.is_data() {
                match section.mode {
                    1 => Mode::Mode1Raw,
                    2 => Mode::Mode2Raw,
                    other => {
                        return Err(Error::BadField {
                            field: "track MODE",
                            reason: format!("data track {n} has MODE {other:?}, expected 1 or 2"),
                        });
                    }
                }
            } else {
                Mode::Audio
            };
            let mut idx = section.indexes.clone();
            if !idx.iter().any(|&(i, _)| i == 1) {
                idx.push((1, entry.plba));
            }
            idx.sort_by_key(|&(i, _)| i);
            let mut indexes: Vec<(u8, u32)> = Vec::new();
            for (i, at) in idx {
                let at = u32::try_from(at).map_err(|_| Error::BadField {
                    field: "track index",
                    reason: format!("track {n} index {i} is at sector {at}"),
                })?;
                if let Some(&(pi, pat)) = indexes.last()
                    && (i <= pi || at < pat)
                {
                    return Err(Error::BadField {
                        field: "track index",
                        reason: format!("track {n}: indexes must ascend"),
                    });
                }
                indexes.push((i, at));
            }
            tracks.push(CueTrack {
                number: n,
                mode,
                pregap: 0,
                indexes,
            });
        }
        Ok(CueSheet {
            files: vec![CueFile {
                name: "IMG".to_owned(),
                tracks,
            }],
        })
    }
}
