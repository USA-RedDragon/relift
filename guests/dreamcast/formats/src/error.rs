//! The one error type of the disc and boot readers.

use std::fmt;

/// A failure to read a disc, a sheet or a boot file.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// A GDI or cue sheet line is malformed; the line number (from 1) and a
    /// reason are attached.
    Sheet(usize, String),
    /// The sheet ends before all its tracks are listed.
    SheetTruncated,
    /// A track sector size is not 2352 or 2048, or 2048 for an audio track.
    BadSectorSize(u32),
    /// A track type is neither 0 (audio) nor 4 (data).
    BadTrackType(u32),
    /// A track names a file the caller did not supply.
    MissingFile(String),
    /// The tracks overlap or are out of order; the track number is attached.
    TrackOrder(u32),
    /// No track holds this LBA.
    NoSuchSector(u32),
    /// A read goes past the end of a track file.
    OutOfRange,
    /// A raw sector has no sync pattern; the LBA is attached.
    BadSync(u32),
    /// A raw sector has a mode this reader does not know; the LBA and the
    /// mode byte are attached.
    BadMode(u32, u8),
    /// The disc has no data track.
    NoDataTrack,
    /// The volume has no ISO9660 primary descriptor.
    NotIso9660,
    /// The ISO9660 structure is damaged; a reason is attached.
    Iso(&'static str),
    /// A path names nothing.
    NotFound(String),
    /// A path component is not a directory.
    NotDirectory(String),
    /// The area is too short or lacks the hardware identifier.
    NotIpBin,
    /// The boot file is empty.
    EmptyBoot,
    /// A CHD file or its track metadata cannot be read; a reason is attached.
    Chd(String),
    /// The file is not an SH-4 ELF executable; a reason is attached.
    Elf(&'static str),
}

/// The result type of the disc and boot readers.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Sheet(n, why) => write!(f, "malformed: sheet line {n}: {why}"),
            Error::SheetTruncated => write!(f, "malformed: the sheet ends before its last track"),
            Error::BadSectorSize(n) => write!(f, "unsupported: sector size {n}"),
            Error::BadTrackType(n) => write!(f, "unsupported: track type {n}"),
            Error::MissingFile(name) => write!(f, "missing: track file {name}"),
            Error::TrackOrder(n) => write!(
                f,
                "malformed: track {n} overlaps or precedes its predecessor"
            ),
            Error::NoSuchSector(lba) => write!(f, "malformed: no track holds LBA {lba}"),
            Error::OutOfRange => write!(f, "malformed: read past the end of a track file"),
            Error::BadSync(lba) => write!(f, "malformed: no sync pattern at LBA {lba}"),
            Error::BadMode(lba, mode) => write!(f, "unsupported: sector mode {mode} at LBA {lba}"),
            Error::NoDataTrack => write!(f, "malformed: the disc has no data track"),
            Error::NotIso9660 => write!(f, "malformed: no ISO9660 primary volume descriptor"),
            Error::Iso(why) => write!(f, "malformed: ISO9660 {why}"),
            Error::NotFound(path) => write!(f, "missing: {path}"),
            Error::NotDirectory(path) => write!(f, "malformed: {path} is not a directory"),
            Error::NotIpBin => write!(f, "malformed: not an IP.BIN area"),
            Error::EmptyBoot => write!(f, "malformed: the boot file is empty"),
            Error::Chd(why) => write!(f, "malformed: CHD {why}"),
            Error::Elf(why) => write!(f, "unsupported: ELF {why}"),
        }
    }
}

impl std::error::Error for Error {}
