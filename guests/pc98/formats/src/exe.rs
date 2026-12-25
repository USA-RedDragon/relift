//! DOS program headers for discovery entry points: the MZ EXE header with its
//! relocation table and initial registers, and the COM file.

use crate::error::{Error, Result};

/// The COM load offset and entry within its segment.
pub const COM_ENTRY: u16 = 0x0100;

/// Bytes of the fixed MZ header.
pub const MZ_HEADER_BYTES: usize = 28;

/// The largest COM file: a 64 KiB segment from offset 0x100.
pub const COM_MAX: usize = 0xFF00;

fn le16(b: &[u8], at: usize) -> u16 {
    u16::from_le_bytes([b[at], b[at + 1]])
}

/// The fixed 28-byte header of an MZ executable.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MzHeader {
    /// Whether the signature is `ZM` instead of `MZ`.
    pub zm: bool,
    /// Bytes used in the last 512-byte page, 0 for a full page.
    pub last_page_bytes: u16,
    /// Pages of 512 bytes, the last one included.
    pub pages: u16,
    /// Entries of the relocation table.
    pub relocation_count: u16,
    /// Header size in paragraphs of 16 bytes.
    pub header_paragraphs: u16,
    /// Paragraphs needed above the image.
    pub min_alloc: u16,
    /// Paragraphs wanted above the image.
    pub max_alloc: u16,
    /// Initial SS, relative to the load segment.
    pub ss: u16,
    /// Initial SP.
    pub sp: u16,
    /// The checksum field.
    pub checksum: u16,
    /// Initial IP.
    pub ip: u16,
    /// Initial CS, relative to the load segment.
    pub cs: u16,
    /// File offset of the relocation table.
    pub relocation_offset: u16,
    /// Overlay number.
    pub overlay: u16,
    /// Bytes the header declares for the file: the pages less the unused part of the last.
    pub declared_size: u32,
    /// Bytes of the load module, the declared size less the header.
    pub image_size: u32,
}

impl MzHeader {
    /// Reads and checks the header.
    ///
    /// # Errors
    ///
    /// [`Error::NotMz`] without the signature, [`Error::Truncated`] for a short
    /// file or relocation table, [`Error::BadHeader`] when sizes disagree with
    /// the file or the entry is outside the load module.
    pub fn parse(file: &[u8]) -> Result<Self> {
        if file.len() < 2 || (&file[..2] != b"MZ" && &file[..2] != b"ZM") {
            return Err(Error::NotMz);
        }
        if file.len() < MZ_HEADER_BYTES {
            return Err(Error::Truncated { what: "MZ header" });
        }
        let last_page_bytes = le16(file, 2);
        let pages = le16(file, 4);
        let header_paragraphs = le16(file, 8);
        if last_page_bytes > 511 {
            return Err(Error::BadHeader("last page holds more than 511 bytes"));
        }
        if pages == 0 {
            return Err(Error::BadHeader("no pages"));
        }
        let declared_size = if last_page_bytes == 0 {
            u32::from(pages) * 512
        } else {
            (u32::from(pages) - 1) * 512 + u32::from(last_page_bytes)
        };
        let header_bytes = u32::from(header_paragraphs) * 16;
        if header_bytes < MZ_HEADER_BYTES as u32 {
            return Err(Error::BadHeader("header is smaller than 28 bytes"));
        }
        if header_bytes > declared_size {
            return Err(Error::BadHeader(
                "header is larger than the file size it declares",
            ));
        }
        if declared_size as usize > file.len() {
            return Err(Error::Truncated {
                what: "load module",
            });
        }
        let h = Self {
            zm: &file[..2] == b"ZM",
            last_page_bytes,
            pages,
            relocation_count: le16(file, 6),
            header_paragraphs,
            min_alloc: le16(file, 10),
            max_alloc: le16(file, 12),
            ss: le16(file, 14),
            sp: le16(file, 16),
            checksum: le16(file, 18),
            ip: le16(file, 20),
            cs: le16(file, 22),
            relocation_offset: le16(file, 24),
            overlay: le16(file, 26),
            declared_size,
            image_size: declared_size - header_bytes,
        };
        let table_end = usize::from(h.relocation_offset) + usize::from(h.relocation_count) * 4;
        if h.relocation_count > 0 {
            if usize::from(h.relocation_offset) < MZ_HEADER_BYTES {
                return Err(Error::BadHeader("relocation table overlaps the header"));
            }
            if table_end > header_bytes as usize {
                return Err(Error::BadHeader("relocation table leaves the header"));
            }
        }
        if h.entry_offset().is_none_or(|e| e >= h.image_size) && h.image_size > 0 {
            return Err(Error::BadHeader("entry point is outside the load module"));
        }
        Ok(h)
    }

    /// Offset of the entry point in the load module, `None` when it exceeds 32 bits.
    #[must_use]
    pub fn entry_offset(&self) -> Option<u32> {
        (u32::from(self.cs) * 16).checked_add(u32::from(self.ip))
    }

    /// Offset of the load module in the file.
    #[must_use]
    pub fn image_offset(&self) -> usize {
        usize::from(self.header_paragraphs) * 16
    }

    /// The relocation entries as segment and offset pairs, relative to the load
    /// segment.
    ///
    /// # Errors
    ///
    /// [`Error::Truncated`] when the table is not in `file`.
    pub fn relocations(&self, file: &[u8]) -> Result<Vec<(u16, u16)>> {
        let start = usize::from(self.relocation_offset);
        let end = start + usize::from(self.relocation_count) * 4;
        let t = file.get(start..end).ok_or(Error::Truncated {
            what: "relocation table",
        })?;
        Ok(t.as_chunks::<4>()
            .0
            .iter()
            .map(|e| (le16(e, 2), le16(e, 0)))
            .collect())
    }

    /// The load module bytes.
    ///
    /// # Errors
    ///
    /// [`Error::Truncated`] when `file` is shorter than the header declares.
    pub fn image<'a>(&self, file: &'a [u8]) -> Result<&'a [u8]> {
        file.get(self.image_offset()..self.declared_size as usize)
            .ok_or(Error::Truncated {
                what: "load module",
            })
    }

    /// The stack top as a linear offset from the load segment.
    #[must_use]
    pub fn stack_offset(&self) -> u32 {
        u32::from(self.ss) * 16 + u32::from(self.sp)
    }
}

/// A COM file.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Com {
    /// File size in bytes.
    pub size: usize,
}

impl Com {
    /// Checks the size of a COM file.
    ///
    /// # Errors
    ///
    /// [`Error::BadCom`] when empty or over 65280 bytes.
    pub fn parse(file: &[u8]) -> Result<Self> {
        if file.is_empty() || file.len() > COM_MAX {
            return Err(Error::BadCom);
        }
        Ok(Self { size: file.len() })
    }

    /// The entry offset inside the segment.
    #[must_use]
    pub fn entry(&self) -> u16 {
        COM_ENTRY
    }
}

/// A DOS program of either kind.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Program {
    /// An MZ executable.
    Mz(MzHeader),
    /// A COM file.
    Com(Com),
}

impl Program {
    /// Tells a program by its signature: MZ or ZM is an EXE, anything else is
    /// taken as a COM file.
    ///
    /// # Errors
    ///
    /// The error of the parser that took the file.
    pub fn parse(file: &[u8]) -> Result<Self> {
        if file.len() >= 2 && (&file[..2] == b"MZ" || &file[..2] == b"ZM") {
            MzHeader::parse(file).map(Program::Mz)
        } else {
            Com::parse(file).map(Program::Com)
        }
    }
}
