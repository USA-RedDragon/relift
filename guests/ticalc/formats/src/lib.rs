//! TI graphing calculator files and ROM dumps: Z80-family variable files
//! (`**TI83**`, `**TI83F*`), groups and backups, 68k variable files
//! (`**TI89**`, `**TI92P*`, `**TI92**`, `**V200**`), TIFL flash files with
//! Intel-hex pages, the program kinds of the Z80 and eZ80 models, and ROM
//! model detection by size and evidence with an override.
//!
//! Sources: the TI Link Protocol Guide (Liévin and Singer) and WikiTI; facts
//! only. Signatures in flash files are bytes this crate reports and never
//! checks or makes. Every test builds its input with [`synth`]; no TI file is
//! involved.

pub mod check;
pub mod error;
pub mod flash;
pub mod mfile;
pub mod model;
pub mod program;
pub mod rom;
pub mod synth;
pub mod zfile;

pub use check::sum16;
pub use error::{Error, Result};
pub use model::{Family, Model};
pub use program::{Program, ProgramKind};
pub use rom::Rom;

/// A parsed TI file of any kind.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum File {
    /// A Z80-family variable file, group or backup.
    Z80(zfile::ZFile),
    /// A 68k variable file or group.
    M68k(mfile::MFile),
    /// A flash file.
    Flash(flash::FlashFile),
}

/// Whether `bytes` begins with a TI file signature of any family.
#[must_use]
pub fn has_signature(bytes: &[u8]) -> bool {
    bytes.starts_with(b"**")
}

/// Parse a TI file by its signature.
///
/// # Errors
///
/// The signature is unknown or unsupported, or the file is malformed.
pub fn parse_file(bytes: &[u8]) -> Result<File> {
    if flash::is_flash(bytes) {
        return flash::parse(bytes).map(File::Flash);
    }
    if mfile::signature(bytes).is_ok() {
        return mfile::parse(bytes).map(File::M68k);
    }
    zfile::parse(bytes).map(File::Z80)
}
