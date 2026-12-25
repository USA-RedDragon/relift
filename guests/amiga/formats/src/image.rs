//! Telling an input file's kind from its bytes and extension.

use crate::adf::Adf;
use crate::error::{Error, Result};
use crate::extadf::ExtAdf;
use crate::hunk::HunkFile;
use crate::kickstart::{ENCRYPTED, Kickstart};
use crate::rdb::HardDisk;

/// What an input file is.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Kind {
    /// A plain ADF floppy.
    Adf,
    /// An extended ADF floppy.
    ExtAdf,
    /// A hard disk image (RDB or a bare partition).
    HardDisk,
    /// A hunk executable.
    Hunk,
    /// A Kickstart or extended ROM dump.
    Rom,
    /// A DMS-packed floppy, which is read once DMS support lands.
    Dms,
    /// A CD image (ISO, BIN/CUE): CD32 or CDTV discs go through the shared
    /// disc reader.
    Disc,
}

impl Kind {
    /// The name used in reports.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Kind::Adf => "adf",
            Kind::ExtAdf => "extended-adf",
            Kind::HardDisk => "hard-disk",
            Kind::Hunk => "hunk",
            Kind::Rom => "rom",
            Kind::Dms => "dms",
            Kind::Disc => "disc",
        }
    }
}

/// A recognised input.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Image {
    /// A floppy, plain or extended.
    Floppy(Box<ExtAdf>),
    /// A hard disk image.
    HardDisk(HardDisk),
    /// A hunk executable.
    Hunk(HunkFile),
    /// A ROM dump.
    Rom(Kickstart),
}

/// The kind of `b`, using `ext` (lower or upper case, no dot) only where
/// the bytes are ambiguous.
pub fn sniff(b: &[u8], ext: Option<&str>) -> Result<Kind> {
    if b.is_empty() {
        return Err(Error::Empty);
    }
    let ext = ext.map(str::to_ascii_lowercase);
    if ExtAdf::sniff(b) {
        return Ok(Kind::ExtAdf);
    }
    if b.starts_with(b"DMS!") {
        return Ok(Kind::Dms);
    }
    if b.starts_with(ENCRYPTED) {
        return Ok(Kind::Rom);
    }
    if HunkFile::sniff(b) {
        return Ok(Kind::Hunk);
    }
    if matches!(ext.as_deref(), Some("iso" | "cue" | "bin" | "chd")) {
        return Ok(Kind::Disc);
    }
    if b.len() >= 0x9000 && &b[0x8001..0x8006] == b"CD001" {
        return Ok(Kind::Disc);
    }
    if matches!(ext.as_deref(), Some("rom")) || Kickstart::identify(b).is_ok() {
        return Ok(Kind::Rom);
    }
    if matches!(ext.as_deref(), Some("hdf" | "hdz" | "hd")) {
        return Ok(Kind::HardDisk);
    }
    if is_adf_size(b.len()) {
        return Ok(Kind::Adf);
    }
    if HardDisk::parse(b).is_ok() {
        return Ok(Kind::HardDisk);
    }
    Err(Error::NotThisFormat(
        "not an ADF, extended ADF, DMS, hard disk image, hunk executable, ROM or disc",
    ))
}

fn is_adf_size(n: usize) -> bool {
    (80..84).any(|c| n == c * 2 * 11 * 512) || n == 80 * 2 * 22 * 512
}

/// Read `b` as the kind [`sniff`] finds. A disc or DMS file is reported
/// as unsupported here: discs are read by the shared disc reader.
pub fn open(b: &[u8], ext: Option<&str>) -> Result<Image> {
    match sniff(b, ext)? {
        Kind::Adf => Ok(Image::Floppy(Box::new(ExtAdf::from_adf(&Adf::parse(
            b.to_vec(),
        )?)))),
        Kind::ExtAdf => Ok(Image::Floppy(Box::new(ExtAdf::parse(b)?))),
        Kind::HardDisk => Ok(Image::HardDisk(HardDisk::parse(b)?)),
        Kind::Hunk => Ok(Image::Hunk(HunkFile::parse(b)?)),
        Kind::Rom => Ok(Image::Rom(Kickstart::identify(b)?)),
        Kind::Dms => Err(Error::Unsupported("DMS-packed disks".into())),
        Kind::Disc => Err(Error::Unsupported(
            "CD images here; open them with the disc reader".into(),
        )),
    }
}
