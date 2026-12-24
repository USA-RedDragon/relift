//! Original Xbox file formats relift reads. Every input is decrypted
//! (relift reads only decrypted files): an XBE's sections are plain, and
//! its signature, digests and keys are never checked or read.
//!
//! - [`xbe`]: the XBE executable and the memory image it loads as.
//! - [`xdvdfs`]: the XDVDFS file system of a game disc (an XISO image).

pub mod xbe;
pub mod xdvdfs;

pub use xbe::{
    Build, Certificate, Image, LibraryVersion, Region, Section, SectionFlags, Thunks, Tls, Xbe,
};
pub use xdvdfs::{Entry, Volume, Xiso};

/// Whether `bytes` starts like an XBE: the `XBEH` magic and room for the
/// image header.
pub fn is_xbe(bytes: &[u8]) -> bool {
    bytes.len() >= xbe::IMAGE_HEADER_MIN && bytes[..4] == xbe::MAGIC
}

/// Whether `bytes`, the start of a disc image, holds an XDVDFS volume
/// descriptor at one of [`xdvdfs::PARTITION_OFFSETS`].
pub fn is_xiso(bytes: &[u8]) -> bool {
    xdvdfs::PARTITION_OFFSETS
        .iter()
        .any(|&off| xdvdfs::Volume::find_in(bytes, off).is_some())
}
