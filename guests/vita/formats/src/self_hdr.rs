//! The SCE header of a SELF whose ELF is already decrypted.
//!
//! Layout (public Vita format documentation): `SCE\0`, a version word, the
//! SDK type and header type (`u16` each), the metadata offset (`u32`), then
//! `u64` fields at 0x10: header length, ELF size, SELF size, an unknown word,
//! the SELF offset, the app info, ELF, program header, section header,
//! segment info, version and control info offsets, the control info size and
//! padding (0x80 bytes in all). The segment info table holds one 0x20-byte
//! record per ELF program header: offset, length, compression (1 stored, 2
//! compressed) and encryption (1 encrypted, 2 plain), each a `u64`.
//!
//! This reader takes the ELF at the ELF offset as a complete image with its
//! own file offsets. A SELF whose segment records mark encryption, or whose
//! ELF offset does not hold an ELF header, is refused with
//! [`Error::Encrypted`]; compressed segments are [`Error::Unsupported`].

use crate::bytes::{slice, u16_at, u32_at, u64_at};
use crate::error::{Error, Result};

/// The magic of the SCE header.
pub const SCE_MAGIC: [u8; 4] = *b"SCE\0";
/// The size of the SCE header.
pub const SCE_HEADER_SIZE: usize = 0x80;
/// The size of one segment info record.
pub const SEGMENT_INFO_SIZE: usize = 0x20;

/// One segment info record.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct SegmentInfo {
    /// File offset of the segment data.
    pub offset: u64,
    /// Length of the segment data.
    pub length: u64,
    /// Compression: 1 stored, 2 compressed.
    pub compression: u64,
    /// Encryption: 1 encrypted, 2 plain.
    pub encryption: u64,
}

/// A parsed SCE header over its bytes.
#[derive(Clone, Debug)]
pub struct SelfFile<'a> {
    /// The SELF version word.
    pub version: u32,
    /// The SDK type.
    pub sdk_type: u16,
    /// The header type (1 for a SELF).
    pub header_type: u16,
    /// Length of the SCE headers before the ELF.
    pub header_len: u64,
    /// Size of the ELF.
    pub elf_size: u64,
    /// Size of the whole SELF.
    pub self_size: u64,
    /// File offset of the ELF.
    pub elf_offset: u64,
    /// One record per ELF program header.
    pub segments: Vec<SegmentInfo>,
    elf: &'a [u8],
}

impl<'a> SelfFile<'a> {
    /// Whether the bytes start with the SCE magic.
    pub fn is_self(b: &[u8]) -> bool {
        b.get(..4) == Some(&SCE_MAGIC)
    }

    /// Parses the SCE header and locates the ELF.
    ///
    /// # Errors
    ///
    /// [`Error::Encrypted`] when the segments are marked encrypted or the ELF
    /// region is not an ELF header; otherwise the bytes are not a SELF.
    pub fn parse(b: &'a [u8]) -> Result<Self> {
        if !Self::is_self(b) {
            return Err(Error::BadMagic("SCE header"));
        }
        if b.len() < SCE_HEADER_SIZE {
            return Err(Error::TooShort("SCE header"));
        }
        let elf_offset = u64_at(b, 0x40, "SCE header")?;
        let elf_size = u64_at(b, 0x18, "SCE header")?;
        let elf_at = usize::try_from(elf_offset).map_err(|_| Error::Invalid("ELF offset"))?;
        let elf_len = usize::try_from(elf_size).map_err(|_| Error::Invalid("ELF size"))?;
        let elf = slice(b, elf_at, elf_len, "SELF ELF region")?;
        if elf.get(..4) != Some(b"\x7fELF") {
            return Err(Error::Encrypted);
        }
        let phnum = usize::from(u16_at(elf, 0x2c, "ELF header")?);
        let info_at = usize::try_from(u64_at(b, 0x58, "SCE header")?)
            .map_err(|_| Error::Invalid("segment info offset"))?;
        let table = slice(b, info_at, phnum * SEGMENT_INFO_SIZE, "segment info")?;
        let mut segments = Vec::with_capacity(phnum);
        for i in 0..phnum {
            let at = i * SEGMENT_INFO_SIZE;
            let seg = SegmentInfo {
                offset: u64_at(table, at, "segment info")?,
                length: u64_at(table, at + 8, "segment info")?,
                compression: u64_at(table, at + 16, "segment info")?,
                encryption: u64_at(table, at + 24, "segment info")?,
            };
            if seg.encryption == 1 {
                return Err(Error::Encrypted);
            }
            if seg.compression == 2 {
                return Err(Error::Unsupported("compressed SELF segment"));
            }
            segments.push(seg);
        }
        Ok(Self {
            version: u32_at(b, 4, "SCE header")?,
            sdk_type: u16_at(b, 8, "SCE header")?,
            header_type: u16_at(b, 10, "SCE header")?,
            header_len: u64_at(b, 0x10, "SCE header")?,
            elf_size,
            self_size: u64_at(b, 0x20, "SCE header")?,
            elf_offset,
            segments,
            elf,
        })
    }

    /// The ELF bytes.
    pub fn elf(&self) -> &'a [u8] {
        self.elf
    }
}
