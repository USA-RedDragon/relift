//! CHD disc images, read with the `chd` crate: the track table comes from
//! the CD and GD-ROM track metadata and the frames are unpacked into one
//! buffer of raw 2352 byte sectors.

use crate::disc::{Disc, Track, TrackKind};
use crate::error::{Error, Result};
use crate::sector::{HIGH_DENSITY_LBA, SECTOR_RAW};
use chd::Chd;
use chd::metadata::KnownMetadata;
use std::io::Cursor;

const FRAME_BYTES: usize = 2448;
const TRACK_PADDING: u32 = 4;
const FIRST_HIGH_DENSITY_TRACK: u32 = 3;

/// A CHD disc: the raw sectors of every track and the track table.
#[derive(Clone, Debug)]
pub struct ChdImage {
    sectors: Vec<u8>,
    tracks: Vec<Track>,
}

fn chd_error(e: impl std::fmt::Display) -> Error {
    Error::Chd(e.to_string())
}

fn field<'a>(text: &'a str, key: &str) -> Option<&'a str> {
    text.split_whitespace()
        .find_map(|w| w.strip_prefix(key)?.strip_prefix(':'))
}

fn number(text: &str, key: &str) -> Result<Option<u32>> {
    field(text, key)
        .map(|v| {
            v.parse::<u32>()
                .map_err(|_| Error::Chd(format!("bad {key} value {v}")))
        })
        .transpose()
}

struct Entry {
    number: u32,
    kind: TrackKind,
    frames: u32,
    pregap: u32,
}

fn entry(text: &str) -> Result<Entry> {
    let text = text.trim_end_matches('\0');
    let number = number(text, "TRACK")?.ok_or_else(|| Error::Chd("track without number".into()))?;
    let frames = self::number(text, "FRAMES")?
        .ok_or_else(|| Error::Chd("track without frame count".into()))?;
    let pregap = self::number(text, "PREGAP")?.unwrap_or(0);
    let kind_name = field(text, "TYPE").ok_or_else(|| Error::Chd("track without type".into()))?;
    let kind = match kind_name {
        "AUDIO" => TrackKind::Audio,
        n if n.starts_with("MODE1") || n.starts_with("MODE2") => TrackKind::Data,
        _ => return Err(Error::Chd(format!("unknown track type {kind_name}"))),
    };
    if field(text, "PGTYPE").is_some_and(|t| t.starts_with('V')) && pregap != 0 {
        return Err(Error::Chd("pregap stored in the file".into()));
    }
    Ok(Entry {
        number,
        kind,
        frames,
        pregap,
    })
}

impl ChdImage {
    /// Reads a CHD file's bytes: its CD or GD-ROM track metadata and every
    /// frame. Tracks from number 3 on start at the high-density area when
    /// the metadata is the GD-ROM kind.
    pub fn parse(bytes: &[u8]) -> Result<ChdImage> {
        let mut chd = Chd::open(Cursor::new(bytes), None).map_err(chd_error)?;
        let refs = chd
            .metadata_refs()
            .collect::<std::result::Result<Vec<_>, _>>()
            .map_err(chd_error)?;
        let mut entries = Vec::new();
        let mut gd = false;
        for r in &refs {
            let tag = chd::metadata::MetadataTag::metatag(r);
            let is_gd =
                tag == KnownMetadata::GdRomTrack as u32 || tag == KnownMetadata::GdRomOld as u32;
            let is_cd = tag == KnownMetadata::CdRomTrack as u32
                || tag == KnownMetadata::CdRomTrack2 as u32
                || tag == KnownMetadata::CdRomOld as u32;
            if !is_gd && !is_cd {
                continue;
            }
            gd |= is_gd;
            let m = r.read(chd.inner()).map_err(chd_error)?;
            let text = std::str::from_utf8(&m.value).map_err(chd_error)?;
            entries.push(entry(text)?);
        }
        if entries.is_empty() {
            return Err(Error::Chd("no track metadata".into()));
        }
        entries.sort_by_key(|e| e.number);

        let header = chd.header();
        let hunk_bytes = header.hunk_size() as usize;
        if header.unit_bytes() as usize != FRAME_BYTES || !hunk_bytes.is_multiple_of(FRAME_BYTES) {
            return Err(Error::Chd("not a CD frame layout".into()));
        }
        let hunks = header.hunk_count();
        let mut sectors = Vec::new();
        let mut hunk_buf = chd.get_hunksized_buffer();
        let mut compressed = Vec::new();
        for n in 0..hunks {
            chd.hunk(n)
                .map_err(chd_error)?
                .read_hunk_in(&mut compressed, &mut hunk_buf)
                .map_err(chd_error)?;
            let (frames, _) = hunk_buf.as_chunks::<FRAME_BYTES>();
            for frame in frames {
                sectors.extend_from_slice(&frame[..SECTOR_RAW]);
            }
        }

        let mut tracks = Vec::new();
        let mut lba = 0u32;
        let mut frame_at = 0usize;
        for e in &entries {
            if gd && e.number >= FIRST_HIGH_DENSITY_TRACK && lba < HIGH_DENSITY_LBA {
                lba = HIGH_DENSITY_LBA;
            }
            lba += e.pregap;
            let offset = frame_at * SECTOR_RAW;
            if offset + e.frames as usize * SECTOR_RAW > sectors.len() {
                return Err(Error::Chd(format!(
                    "track {} runs past the image",
                    e.number
                )));
            }
            tracks.push(Track {
                number: e.number,
                lba,
                kind: e.kind,
                sector_size: SECTOR_RAW as u32,
                file: 0,
                offset,
                sectors: e.frames,
            });
            lba += e.frames;
            let padded = e.frames.div_ceil(TRACK_PADDING) * TRACK_PADDING;
            frame_at += padded as usize;
        }
        Ok(ChdImage { sectors, tracks })
    }

    /// The tracks in order.
    pub fn tracks(&self) -> &[Track] {
        &self.tracks
    }

    /// The image as a [`Disc`] over the unpacked sectors.
    pub fn disc(&self) -> Result<Disc<'_>> {
        Disc::new(self.tracks.clone(), vec![&self.sectors])
    }
}
