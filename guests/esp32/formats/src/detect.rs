//! Telling the input kinds apart from their bytes.

use crate::flash::BOOTLOADER_OFFSET;
use crate::image::{self, Image};
use crate::partition;

/// The ELF machine number of Xtensa.
pub const EM_XTENSA: u16 = 94;

/// What a file is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// An app image file (it has flash-mapped segments).
    App,
    /// A bootloader image file (internal RAM segments only).
    Bootloader,
    /// A raw flash dump.
    Flash,
    /// A partition table binary.
    PartitionTable,
    /// An ELF file, with its `e_machine`; only identified, not parsed.
    Elf(u16),
    /// None of these.
    Unknown,
}

impl Kind {
    /// A short name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Kind::App => "app image",
            Kind::Bootloader => "bootloader image",
            Kind::Flash => "flash dump",
            Kind::PartitionTable => "partition table",
            Kind::Elf(EM_XTENSA) => "Xtensa ELF",
            Kind::Elf(_) => "ELF (not Xtensa)",
            Kind::Unknown => "unknown",
        }
    }
}

fn looks_like_flash(d: &[u8]) -> bool {
    if d.len() < partition::OFFSET + 0x1000 {
        return false;
    }
    d.get(BOOTLOADER_OFFSET) == Some(&image::MAGIC)
        || d[partition::OFFSET..partition::OFFSET + 2] == partition::MAGIC.to_le_bytes()
        || (d.len().is_multiple_of(1 << 20) && d.len() <= 1 << 27)
}

/// The kind of `d`. A file starting with `0xE9` is an image (a flash dump
/// starts erased; its bootloader sits at `0x1000`). A flash-sized input
/// with neither a bootloader nor a partition table reads as a flash dump,
/// so that parsing it says why it is not a plain image.
#[must_use]
pub fn detect(d: &[u8]) -> Kind {
    if d.len() >= 20 && d[..4] == *b"\x7fELF" {
        let m = if d[5] == 2 {
            u16::from_be_bytes([d[18], d[19]])
        } else {
            u16::from_le_bytes([d[18], d[19]])
        };
        return Kind::Elf(m);
    }
    if d.len() >= 2 && d[..2] == partition::MAGIC.to_le_bytes() {
        return Kind::PartitionTable;
    }
    if d.first() == Some(&image::MAGIC) {
        return match Image::parse(d, 0) {
            Ok(i) if !i.is_app() => Kind::Bootloader,
            _ => Kind::App,
        };
    }
    if looks_like_flash(d) {
        return Kind::Flash;
    }
    Kind::Unknown
}
