//! Neo Geo CD: the cue sheet, the ISO 9660 data track and `IPL.TXT`.

use crate::error::{Error, Result};

fn bad<T>(m: impl Into<String>) -> Result<T> {
    Err(Error::Malformed(m.into()))
}

/// What a track holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TrackKind {
    /// Audio, 2352 bytes a sector.
    Audio,
    /// Data of the given mode string, such as `MODE1/2352`.
    Data {
        /// Bytes a sector in the file.
        sector: usize,
        /// Bytes before the 2048 user bytes.
        skip: usize,
    },
}

/// A track of a cue sheet.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Track {
    /// The track number.
    pub number: u8,
    /// The file it is in.
    pub file: String,
    /// The mode text.
    pub mode: String,
    /// What it holds.
    pub kind: TrackKind,
    /// The frame offset of `INDEX 01` in the file.
    pub start: u32,
}

/// A parsed cue sheet.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Cue {
    /// The tracks in order.
    pub tracks: Vec<Track>,
}

fn kind(mode: &str) -> Option<TrackKind> {
    match mode {
        "AUDIO" => Some(TrackKind::Audio),
        "MODE1/2048" => Some(TrackKind::Data {
            sector: 2048,
            skip: 0,
        }),
        "MODE1/2352" => Some(TrackKind::Data {
            sector: 2352,
            skip: 16,
        }),
        "MODE2/2352" => Some(TrackKind::Data {
            sector: 2352,
            skip: 24,
        }),
        "MODE2/2336" => Some(TrackKind::Data {
            sector: 2336,
            skip: 8,
        }),
        _ => None,
    }
}

fn msf(t: &str) -> Option<u32> {
    let mut it = t.split(':').map(|x| x.parse::<u32>().ok());
    let (m, s, f) = (it.next()??, it.next()??, it.next()??);
    if it.next().is_some() || s >= 60 || f >= 75 {
        return None;
    }
    Some((m * 60 + s) * 75 + f)
}

fn unquote(rest: &str) -> (String, &str) {
    let rest = rest.trim();
    if let Some(r) = rest.strip_prefix('"')
        && let Some((name, tail)) = r.split_once('"')
    {
        return (name.to_string(), tail.trim());
    }
    match rest.split_once(char::is_whitespace) {
        Some((a, b)) => (a.to_string(), b.trim()),
        None => (rest.to_string(), ""),
    }
}

impl Cue {
    /// Parse a cue sheet.
    ///
    /// # Errors
    ///
    /// A line is malformed, a mode is unknown, or there is no track.
    pub fn parse(text: &str) -> Result<Cue> {
        let mut tracks: Vec<Track> = Vec::new();
        let mut file: Option<String> = None;
        for line in text.lines() {
            let line = line.trim().trim_start_matches('\u{feff}');
            let (cmd, rest) = line.split_once(char::is_whitespace).unwrap_or((line, ""));
            match cmd.to_ascii_uppercase().as_str() {
                "FILE" => file = Some(unquote(rest).0),
                "TRACK" => {
                    let (n, mode) = rest.split_once(char::is_whitespace).unwrap_or((rest, ""));
                    let mode = mode.trim().to_ascii_uppercase();
                    let number = n
                        .parse()
                        .or_else(|_| bad(format!("bad track number {n:?}")))?;
                    let Some(k) = kind(&mode) else {
                        return bad(format!("unknown track mode {mode:?}"));
                    };
                    let Some(f) = file.clone() else {
                        return bad("TRACK before FILE");
                    };
                    tracks.push(Track {
                        number,
                        file: f,
                        mode,
                        kind: k,
                        start: 0,
                    });
                }
                "INDEX" => {
                    let (n, t) = rest.split_once(char::is_whitespace).unwrap_or((rest, ""));
                    if n == "01" {
                        let Some(last) = tracks.last_mut() else {
                            return bad("INDEX before TRACK");
                        };
                        let Some(f) = msf(t.trim()) else {
                            return bad(format!("bad INDEX time {t:?}"));
                        };
                        last.start = f;
                    }
                }
                _ => {}
            }
        }
        if tracks.is_empty() {
            return bad("the cue sheet has no track");
        }
        Ok(Cue { tracks })
    }
}

const SECTOR_USER: usize = 2048;
const PVD_LBA: u32 = 16;

impl Track {
    /// The 2048 user bytes of sector `lba` of a data track in `file`, the
    /// contents of the track's file; `None` for an audio track or past the
    /// end.
    #[must_use]
    pub fn sector<'a>(&self, file: &'a [u8], lba: u32) -> Option<&'a [u8]> {
        let TrackKind::Data { sector, skip } = self.kind else {
            return None;
        };
        let at = (self.start as usize)
            .checked_add(lba as usize)?
            .checked_mul(sector)?;
        file.get(at + skip..at + skip + SECTOR_USER)
    }

    /// The contents of the file at the root of the track's ISO 9660 volume
    /// whose name is `name`, case-insensitive, without its version suffix.
    ///
    /// # Errors
    ///
    /// The track is not an ISO 9660 data track, a directory record is
    /// malformed, or the file is not there.
    pub fn root_file(&self, file: &[u8], name: &str) -> Result<Vec<u8>> {
        let Some(pvd) = self.sector(file, PVD_LBA) else {
            return bad("no sector 16 in the data track");
        };
        if pvd[0] != 1 || &pvd[1..6] != b"CD001" {
            return bad("no ISO 9660 primary volume descriptor");
        }
        let root = &pvd[156..190];
        let (mut lba, size) = (le32(root, 2), le32(root, 10) as usize);
        let mut dir = Vec::new();
        while dir.len() < size {
            let Some(s) = self.sector(file, lba) else {
                return bad("the root directory runs past the data track");
            };
            dir.extend_from_slice(s);
            lba += 1;
        }
        dir.truncate(size);
        let mut at = 0;
        while at < dir.len() {
            let len = dir[at] as usize;
            if len == 0 {
                at = (at / SECTOR_USER + 1) * SECTOR_USER;
                continue;
            }
            let Some(rec) = dir.get(at..at + len) else {
                return bad("a directory record runs past the directory");
            };
            at += len;
            if len < 34 || rec[25] & 2 != 0 {
                continue;
            }
            let nlen = rec[32] as usize;
            let Some(raw) = rec.get(33..33 + nlen) else {
                return bad("a directory record name runs past its record");
            };
            let raw = String::from_utf8_lossy(raw);
            let base = raw.split(';').next().unwrap_or("").trim_end_matches('.');
            if base.eq_ignore_ascii_case(name) {
                return self.extent(file, le32(rec, 2), le32(rec, 10) as usize);
            }
        }
        bad(format!("{name} is not in the root directory"))
    }

    fn extent(&self, file: &[u8], lba: u32, size: usize) -> Result<Vec<u8>> {
        let mut out = Vec::with_capacity(size);
        let mut n = lba;
        while out.len() < size {
            let Some(s) = self.sector(file, n) else {
                return bad("a file runs past the data track");
            };
            out.extend_from_slice(s);
            n += 1;
        }
        out.truncate(size);
        Ok(out)
    }
}

fn le32(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]])
}

/// The most files an IPL file may name.
pub const IPL_MAX_FILES: usize = 32;

/// A line of `IPL.TXT`: a file the system loads, and where.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct IplEntry {
    /// The file name, upper-cased, 8.3.
    pub file: String,
    /// The bank, a single digit.
    pub bank: u8,
    /// The load offset.
    pub offset: u32,
}

/// A parsed `IPL.TXT`.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Ipl {
    /// The entries in order.
    pub entries: Vec<IplEntry>,
}

fn valid_83(name: &str) -> bool {
    let (stem, ext) = name.split_once('.').unwrap_or((name, ""));
    let ok = |s: &str, max: usize| {
        s.len() <= max && s.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_')
    };
    !stem.is_empty() && ok(stem, 8) && ok(ext, 3) && !ext.contains('.')
}

impl Ipl {
    /// Parse the bytes of `IPL.TXT`: `name,bank,offset` lines ending in CR
    /// LF, the whole ending in `0x1A`.
    ///
    /// # Errors
    ///
    /// A line is malformed, a name is not 8.3, the bank is not one digit,
    /// the offset is not 1 to 8 hex digits, or there are more than 32
    /// files.
    pub fn parse(bytes: &[u8]) -> Result<Ipl> {
        let end = bytes.iter().position(|&b| b == 0x1A).unwrap_or(bytes.len());
        let text = String::from_utf8_lossy(&bytes[..end]);
        let mut entries = Vec::new();
        for (i, line) in text.lines().enumerate() {
            let line = line.trim();
            if line.is_empty() {
                continue;
            }
            let f: Vec<&str> = line.split(',').map(str::trim).collect();
            let [name, bank, offset] = f[..] else {
                return bad(format!("IPL line {}: expected name,bank,offset", i + 1));
            };
            let file = name.to_ascii_uppercase();
            if !valid_83(&file) {
                return bad(format!("IPL line {}: {name:?} is not an 8.3 name", i + 1));
            }
            let bank = match bank.as_bytes() {
                [d @ b'0'..=b'9'] => d - b'0',
                _ => {
                    return bad(format!(
                        "IPL line {}: bank {bank:?} is not one digit",
                        i + 1
                    ));
                }
            };
            if offset.is_empty()
                || offset.len() > 8
                || !offset.bytes().all(|b| b.is_ascii_hexdigit())
            {
                return bad(format!(
                    "IPL line {}: offset {offset:?} is not 1-8 hex digits",
                    i + 1
                ));
            }
            let offset = u32::from_str_radix(offset, 16)
                .or_else(|_| bad(format!("IPL line {}: bad offset", i + 1)))?;
            entries.push(IplEntry { file, bank, offset });
        }
        if entries.len() > IPL_MAX_FILES {
            return bad(format!(
                "IPL names {} files, the limit is {IPL_MAX_FILES}",
                entries.len()
            ));
        }
        Ok(Ipl { entries })
    }

    /// Read `IPL.TXT` from the root of a data track and parse it.
    ///
    /// # Errors
    ///
    /// The volume cannot be read, has no `IPL.TXT`, or the file is
    /// malformed.
    pub fn from_track(track: &Track, file: &[u8]) -> Result<Ipl> {
        Ipl::parse(&track.root_file(file, "IPL.TXT")?)
    }
}

impl Cue {
    /// The first data track.
    #[must_use]
    pub fn data_track(&self) -> Option<&Track> {
        self.tracks
            .iter()
            .find(|t| matches!(t.kind, TrackKind::Data { .. }))
    }
}
