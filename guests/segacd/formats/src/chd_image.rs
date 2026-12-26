use std::fs::File;
use std::io::BufReader;
use std::sync::Arc;

use chd::Chd;
use chd::metadata::{KnownMetadata, MetadataTag};
use chd::read::ChdReader;

use crate::disc::{Disc, FileSpec, FileTrack, Src, TrackKind};
use crate::error::Error;
use crate::source::StreamSource;

const FRAME: u32 = 2448;
const PADDING: u64 = 4;

fn field<'a>(text: &'a str, key: &str) -> Option<&'a str> {
    text.split_whitespace()
        .find_map(|w| w.strip_prefix(key)?.strip_prefix(':'))
}

fn chd_err(e: chd::Error) -> Error {
    Error::Chd(e.to_string())
}

/// Reads a CHD of a CD: the track list from its metadata, sectors from the
/// decompressed hunks. Audio is stored big-endian and is swapped on read.
/// coverage: segacd/formats image.chd
pub fn open(file: File) -> Result<Disc, Error> {
    let mut chd = Chd::open(BufReader::new(file), None).map_err(chd_err)?;
    let logical = chd.header().logical_bytes();
    let mut texts = Vec::new();
    let refs: Vec<_> = chd
        .metadata_refs()
        .collect::<Result<_, _>>()
        .map_err(chd_err)?;
    for r in refs {
        let tag = r.metatag();
        if tag == KnownMetadata::CdRomTrack2 as u32 || tag == KnownMetadata::CdRomTrack as u32 {
            let m = r.read(chd.inner()).map_err(chd_err)?;
            texts.push(
                String::from_utf8_lossy(&m.value)
                    .trim_end_matches('\0')
                    .to_string(),
            );
        }
    }
    if texts.is_empty() {
        return Err(Error::NoTracks);
    }
    let source = Arc::new(StreamSource::new(ChdReader::new(chd), logical));
    let mut files = Vec::new();
    let mut at = 0u64;
    for text in &texts {
        let number = field(text, "TRACK")
            .and_then(|v| v.parse::<u8>().ok())
            .ok_or_else(|| Error::Chd(format!("bad track line {text}")))?;
        let ty = field(text, "TYPE").unwrap_or("");
        let (kind, cooked) = match ty {
            "AUDIO" => (TrackKind::Audio, false),
            "MODE1" => (TrackKind::Mode1, true),
            "MODE1_RAW" => (TrackKind::Mode1, false),
            "MODE2_FORM1" => (TrackKind::Mode2, true),
            "MODE2_RAW" | "MODE2_FORM_MIX" => (TrackKind::Mode2, false),
            other => return Err(Error::UnsupportedTrack(other.to_string())),
        };
        let count = field(text, "FRAMES")
            .and_then(|v| v.parse::<u64>().ok())
            .ok_or_else(|| Error::Chd(format!("bad track line {text}")))?;
        let pregap = field(text, "PREGAP")
            .and_then(|v| v.parse::<u32>().ok())
            .unwrap_or(0);
        let postgap = field(text, "POSTGAP")
            .and_then(|v| v.parse::<u32>().ok())
            .unwrap_or(0);
        let stored = pregap > 0 && !field(text, "PGTYPE").is_some_and(|p| p.starts_with('V'));
        let track = if stored {
            FileTrack {
                number,
                kind,
                index0: Some(0),
                index1: u64::from(pregap),
                pregap: 0,
                postgap,
            }
        } else {
            FileTrack {
                number,
                kind,
                index0: None,
                index1: 0,
                pregap,
                postgap,
            }
        };
        files.push(FileSpec {
            src: Src {
                source: source.clone(),
                frame0: at,
                stride: FRAME,
                cooked,
                swap: kind == TrackKind::Audio,
            },
            frames: count,
            tracks: vec![track],
        });
        at += count.div_ceil(PADDING) * PADDING;
    }
    Disc::assemble(files)
}
