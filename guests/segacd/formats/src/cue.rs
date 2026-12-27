use std::io::BufReader;
use std::path::Path;
use std::sync::Arc;
use std::time::Duration;

use crate::disc::{Disc, FileSpec, FileTrack, Src, TrackKind};
use crate::error::Error;
use crate::source::{ByteSource, FileSource};
use crate::{RAW_SIZE, USER_SIZE};

fn frames(d: Duration) -> u64 {
    d.as_secs() * 75 + (u64::from(d.subsec_nanos()) * 75 + 500_000_000) / 1_000_000_000
}

fn kind_of(format: &str) -> Result<(TrackKind, usize, bool), Error> {
    match format.to_ascii_uppercase().as_str() {
        "AUDIO" => Ok((TrackKind::Audio, RAW_SIZE, false)),
        "MODE1/2048" => Ok((TrackKind::Mode1, USER_SIZE, true)),
        "MODE1/2352" => Ok((TrackKind::Mode1, RAW_SIZE, false)),
        "MODE2/2352" => Ok((TrackKind::Mode2, RAW_SIZE, false)),
        other => Err(Error::UnsupportedTrack(other.to_string())),
    }
}

/// Loads the bytes of a file a CUE sheet names.
pub type Opener<'a> = dyn FnMut(&str) -> Result<Arc<dyn ByteSource>, Error> + 'a;

/// Reads a CUE sheet from text. `open` loads each named file as bytes.
/// coverage: segacd/formats cue.file cue.mode1_2048 cue.mode1_2352 cue.mode2_2352 cue.audio cue.index cue.gaps
pub fn parse(text: &str, open: &mut Opener<'_>) -> Result<Disc, Error> {
    let mut reader = BufReader::new(text.as_bytes());
    let sheet = rcue::parser::parse(&mut reader, false).map_err(|e| Error::Cue(e.to_string()))?;
    let mut files = Vec::new();
    for file in &sheet.files {
        let swap = file.format.eq_ignore_ascii_case("MOTOROLA");
        if !(file.format.eq_ignore_ascii_case("BINARY") || swap) {
            return Err(Error::UnsupportedTrack(file.format.clone()));
        }
        let source = open(&file.file)?;
        let mut stride = None;
        let mut cooked = false;
        let mut tracks = Vec::new();
        for t in &file.tracks {
            let (kind, size, is_cooked) = kind_of(&t.format)?;
            if *stride.get_or_insert(size) != size {
                return Err(Error::MixedSectorSizes);
            }
            cooked = is_cooked;
            let number =
                t.no.trim()
                    .parse::<u8>()
                    .map_err(|_| Error::Cue(format!("bad track number {}", t.no)))?;
            let mut index0 = None;
            let mut index1 = None;
            for (name, at) in &t.indices {
                match name.trim().parse::<u8>() {
                    Ok(0) => index0 = Some(frames(*at)),
                    Ok(1) => index1 = Some(frames(*at)),
                    _ => {}
                }
            }
            tracks.push(FileTrack {
                number,
                kind,
                index0,
                index1: index1.ok_or(Error::MissingIndex(number))?,
                pregap: t.pregap.map_or(0, |d| frames(d) as u32),
                postgap: t.postgap.map_or(0, |d| frames(d) as u32),
            });
        }
        let Some(stride) = stride else { continue };
        files.push(FileSpec {
            frames: source.len() / stride as u64,
            src: Src {
                source,
                frame0: 0,
                stride: stride as u32,
                cooked,
                swap,
            },
            tracks,
        });
    }
    Disc::assemble(files)
}

/// Reads a CUE sheet file; the files it names are looked up beside it.
/// An adjacent SUB file uses the same base name and LBA indexing as Main_MiSTer
/// `support/megacd/megacdd.cpp` at `0d894524ef78f4253a69269f9c1c3711840bd929`.
pub fn open(path: &Path) -> Result<Disc, Error> {
    let text = String::from_utf8_lossy(&std::fs::read(path)?).into_owned();
    let dir = path.parent().unwrap_or(Path::new("."));
    let mut disc = parse(&text, &mut |name| {
        let s = FileSource::open(&dir.join(name))?;
        Ok(Arc::new(s))
    })?;
    for extension in ["sub", "SUB"] {
        match FileSource::open(&path.with_extension(extension)) {
            Ok(source) => {
                disc.attach_subcode(source)?;
                break;
            }
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
            Err(e) => return Err(e.into()),
        }
    }
    Ok(disc)
}
