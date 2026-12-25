//! The GDI track list of a GD-ROM dump.

use crate::disc::TrackKind;
use crate::error::{Error, Result};

/// One track line of a GDI file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct GdiTrack {
    /// The track number.
    pub number: u32,
    /// The absolute LBA of the track's first sector.
    pub lba: u32,
    /// Audio (type 0) or data (type 4).
    pub kind: TrackKind,
    /// The bytes per sector: 2352 or 2048.
    pub sector_size: u32,
    /// The track file name, quotes removed.
    pub file: String,
    /// The byte offset of the track inside its file.
    pub offset: u32,
}

/// A parsed GDI file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Gdi {
    /// The tracks in file order.
    pub tracks: Vec<GdiTrack>,
}

fn tokens(line: &str) -> Option<Vec<String>> {
    let mut out = Vec::new();
    let mut rest = line.trim();
    while !rest.is_empty() {
        if let Some(quoted) = rest.strip_prefix('"') {
            let end = quoted.find('"')?;
            out.push(quoted[..end].to_string());
            rest = quoted[end + 1..].trim_start();
        } else {
            let end = rest.find(char::is_whitespace).unwrap_or(rest.len());
            out.push(rest[..end].to_string());
            rest = rest[end..].trim_start();
        }
    }
    Some(out)
}

fn number(token: &str, line: usize, what: &str) -> Result<u32> {
    token
        .parse()
        .map_err(|_| Error::Sheet(line, format!("{what} is not a number")))
}

impl Gdi {
    /// Parses the text of a GDI file.
    pub fn parse(text: &str) -> Result<Gdi> {
        let mut lines = text
            .lines()
            .enumerate()
            .map(|(i, l)| (i + 1, l.trim()))
            .filter(|(_, l)| !l.is_empty());
        let (first_no, first) = lines.next().ok_or(Error::SheetTruncated)?;
        let count = number(first, first_no, "the track count")? as usize;
        let mut tracks = Vec::with_capacity(count.min(99));
        for _ in 0..count {
            let (no, line) = lines.next().ok_or(Error::SheetTruncated)?;
            let t = tokens(line).ok_or_else(|| Error::Sheet(no, "unbalanced quote".into()))?;
            if t.len() != 6 {
                return Err(Error::Sheet(no, format!("{} fields, expected 6", t.len())));
            }
            let kind = match number(&t[2], no, "the track type")? {
                0 => TrackKind::Audio,
                4 => TrackKind::Data,
                other => return Err(Error::BadTrackType(other)),
            };
            let sector_size = number(&t[3], no, "the sector size")?;
            if !(sector_size == 2352 || sector_size == 2048 && kind == TrackKind::Data) {
                return Err(Error::BadSectorSize(sector_size));
            }
            tracks.push(GdiTrack {
                number: number(&t[0], no, "the track number")?,
                lba: number(&t[1], no, "the start LBA")?,
                kind,
                sector_size,
                file: t[4].clone(),
                offset: number(&t[5], no, "the offset")?,
            });
        }
        if let Some((no, _)) = lines.next() {
            return Err(Error::Sheet(no, "text after the last track".into()));
        }
        Ok(Gdi { tracks })
    }
}
