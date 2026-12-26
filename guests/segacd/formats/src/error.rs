use std::fmt;

/// Everything that can go wrong reading a disc image.
#[derive(Debug)]
pub enum Error {
    Io(std::io::Error),
    Cue(String),
    Chd(String),
    Iso(String),
    UnsupportedTrack(String),
    MixedSectorSizes,
    MissingIndex(u8),
    NoTracks,
    OutOfRange(u32),
    NotData(u32),
    NotAudio(u32),
    NotSegaDisc,
    Truncated,
    UnknownFormat,
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Io(e) => write!(f, "i/o error: {e}"),
            Error::Cue(s) => write!(f, "bad cue sheet: {s}"),
            Error::Chd(s) => write!(f, "bad chd: {s}"),
            Error::Iso(s) => write!(f, "bad iso 9660: {s}"),
            Error::UnsupportedTrack(s) => write!(f, "unsupported track type {s}"),
            Error::MixedSectorSizes => write!(f, "tracks of one file differ in sector size"),
            Error::MissingIndex(n) => write!(f, "track {n} has no index 01"),
            Error::NoTracks => write!(f, "no tracks"),
            Error::OutOfRange(l) => write!(f, "sector {l} is outside the disc"),
            Error::NotData(l) => write!(f, "sector {l} is not on a data track"),
            Error::NotAudio(l) => write!(f, "sector {l} is not on an audio track"),
            Error::NotSegaDisc => write!(f, "sector 0 has no Sega disc signature"),
            Error::Truncated => write!(f, "data ends early"),
            Error::UnknownFormat => write!(f, "unknown image format"),
        }
    }
}

impl std::error::Error for Error {}

impl From<std::io::Error> for Error {
    fn from(e: std::io::Error) -> Self {
        Error::Io(e)
    }
}
