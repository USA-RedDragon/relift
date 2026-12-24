//! The 3DSX homebrew executable and its relocating loader.
//!
//! A file holds a header, an optional extended header (SMDH and RomFS
//! locations), one relocation header per segment (code, rodata, data), the
//! three segments, then per segment its absolute and relative relocation
//! tables. The loader lays the segments at [`BASE`], each starting on a
//! 4 KiB boundary, with the BSS inside the data segment's size. A table is a
//! run of `(skip, patch)` halfword pairs counted in words and starts again
//! at its segment's base. An absolute entry becomes `value + BASE`; a
//! relative entry becomes `value - position`, the position counted from the
//! image start.

use crate::bytes::{align_up, array_at, slice, u16_at, u32_at};
use crate::error::{Error, Result};

/// Where the loader places the first segment.
pub const BASE: u32 = 0x0010_0000;
/// The segment alignment.
pub const PAGE: u32 = 0x1000;

const MAGIC: [u8; 4] = *b"3DSX";
const BASE_HEADER: u16 = 32;
const EXT_HEADER: u16 = 44;

/// The segments in file order.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Segment {
    /// Code.
    Code,
    /// Read-only data.
    Rodata,
    /// Data and BSS.
    Data,
}

/// The extended header.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Extended {
    /// Offset of the SMDH in the file.
    pub smdh_offset: u32,
    /// Size of the SMDH.
    pub smdh_size: u32,
    /// Offset of the RomFS in the file, running to the end.
    pub romfs_offset: u32,
}

/// The fixed header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Header {
    /// Size of the header with its extension.
    pub header_size: u16,
    /// Size of one relocation header.
    pub reloc_header_size: u16,
    /// Format version.
    pub version: u32,
    /// Flags.
    pub flags: u32,
    /// Bytes of code.
    pub code_size: u32,
    /// Bytes of read-only data.
    pub rodata_size: u32,
    /// Bytes of data, BSS included.
    pub data_size: u32,
    /// Bytes of BSS.
    pub bss_size: u32,
    /// The extension, when `header_size` exceeds 32.
    pub ext: Option<Extended>,
}

/// How many entries a segment's two tables hold.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct RelocCounts {
    /// Absolute entries.
    pub absolute: u32,
    /// Relative entries.
    pub relative: u32,
}

/// One `(skip, patch)` entry.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct RelocRun {
    /// Words to skip.
    pub skip: u16,
    /// Words to patch after skipping.
    pub patch: u16,
}

/// A loaded image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Image {
    /// Address of the first byte.
    pub base: u32,
    /// The three segments back to back, each padded to [`PAGE`].
    pub bytes: Vec<u8>,
    /// Image offset of the rodata segment.
    pub rodata_offset: u32,
    /// Image offset of the data segment.
    pub data_offset: u32,
    /// Bytes of code.
    pub code_size: u32,
    /// Bytes of read-only data.
    pub rodata_size: u32,
    /// Bytes of data with BSS.
    pub data_size: u32,
    /// Bytes of BSS at the end of the data.
    pub bss_size: u32,
}

impl Image {
    /// Where execution starts.
    pub fn entry(&self) -> u32 {
        self.base
    }

    /// Address of the rodata segment.
    pub fn rodata_address(&self) -> u32 {
        self.base + self.rodata_offset
    }

    /// Address of the data segment.
    pub fn data_address(&self) -> u32 {
        self.base + self.data_offset
    }

    /// First address past the image.
    pub fn end(&self) -> u32 {
        self.base + self.bytes.len() as u32
    }
}

/// A parsed 3DSX file.
#[derive(Clone, Debug)]
pub struct X3dsx<'a> {
    bytes: &'a [u8],
    header: Header,
    counts: [RelocCounts; 3],
    segments_at: u64,
}

impl<'a> X3dsx<'a> {
    /// Parse the headers and check that every segment and table fits.
    ///
    /// # Errors
    ///
    /// A wrong magic, a short file or a table outside the file.
    pub fn parse(bytes: &'a [u8]) -> Result<Self> {
        if slice(bytes, "3DSX magic", 0, 4)? != MAGIC {
            return Err(Error::BadMagic("3DSX"));
        }
        let header_size = u16_at(bytes, "3DSX header", 4)?;
        let reloc_header_size = u16_at(bytes, "3DSX header", 6)?;
        if header_size < BASE_HEADER {
            return Err(Error::Malformed("3DSX header is smaller than 32 bytes"));
        }
        if reloc_header_size < 8 {
            return Err(Error::Malformed(
                "3DSX relocation header is smaller than 8 bytes",
            ));
        }
        let ext = if header_size >= EXT_HEADER {
            Some(Extended {
                smdh_offset: u32_at(bytes, "3DSX extended header", 32)?,
                smdh_size: u32_at(bytes, "3DSX extended header", 36)?,
                romfs_offset: u32_at(bytes, "3DSX extended header", 40)?,
            })
        } else {
            None
        };
        let header = Header {
            header_size,
            reloc_header_size,
            version: u32_at(bytes, "3DSX header", 8)?,
            flags: u32_at(bytes, "3DSX header", 12)?,
            code_size: u32_at(bytes, "3DSX header", 16)?,
            rodata_size: u32_at(bytes, "3DSX header", 20)?,
            data_size: u32_at(bytes, "3DSX header", 24)?,
            bss_size: u32_at(bytes, "3DSX header", 28)?,
            ext,
        };
        if header.bss_size > header.data_size {
            return Err(Error::Malformed("3DSX BSS is larger than the data segment"));
        }
        let mut counts = [RelocCounts::default(); 3];
        for (i, c) in counts.iter_mut().enumerate() {
            let at = u64::from(header_size) + u64::from(reloc_header_size) * i as u64;
            c.absolute = u32_at(bytes, "3DSX relocation header", at)?;
            c.relative = u32_at(bytes, "3DSX relocation header", at + 4)?;
        }
        let segments_at = u64::from(header_size) + u64::from(reloc_header_size) * 3;
        let file_data = u64::from(header.code_size)
            + u64::from(header.rodata_size)
            + u64::from(header.data_size - header.bss_size);
        let table_bytes: u64 = counts
            .iter()
            .map(|c| (u64::from(c.absolute) + u64::from(c.relative)) * 4)
            .sum();
        slice(
            bytes,
            "3DSX segments and relocation tables",
            segments_at,
            file_data + table_bytes,
        )?;
        let image = align_up(u64::from(header.code_size), u64::from(PAGE))
            + align_up(u64::from(header.rodata_size), u64::from(PAGE))
            + align_up(u64::from(header.data_size), u64::from(PAGE));
        if image > 0x0400_0000 {
            return Err(Error::Malformed("3DSX image is larger than 64 MiB"));
        }
        Ok(X3dsx {
            bytes,
            header,
            counts,
            segments_at,
        })
    }

    /// The header.
    pub fn header(&self) -> &Header {
        &self.header
    }

    /// The relocation table sizes of the three segments.
    pub fn reloc_counts(&self) -> [RelocCounts; 3] {
        self.counts
    }

    fn file_sizes(&self) -> [u64; 3] {
        let h = &self.header;
        [
            u64::from(h.code_size),
            u64::from(h.rodata_size),
            u64::from(h.data_size - h.bss_size),
        ]
    }

    /// The file bytes of a segment, BSS excluded.
    pub fn segment_bytes(&self, segment: Segment) -> &'a [u8] {
        let sizes = self.file_sizes();
        let idx = segment as usize;
        let at = self.segments_at + sizes[..idx].iter().sum::<u64>();
        self.bytes
            .get(at as usize..(at + sizes[idx]) as usize)
            .unwrap_or(&[])
    }

    /// The runs of one relocation table.
    ///
    /// # Errors
    ///
    /// The table lies outside the file.
    pub fn runs(&self, segment: Segment, relative: bool) -> Result<Vec<RelocRun>> {
        let sizes = self.file_sizes();
        let mut at = self.segments_at + sizes.iter().sum::<u64>();
        let idx = segment as usize;
        for c in &self.counts[..idx] {
            at += (u64::from(c.absolute) + u64::from(c.relative)) * 4;
        }
        let c = self.counts[idx];
        if relative {
            at += u64::from(c.absolute) * 4;
        }
        let n = if relative { c.relative } else { c.absolute };
        let mut out = Vec::with_capacity(n as usize);
        for i in 0..u64::from(n) {
            out.push(RelocRun {
                skip: u16_at(self.bytes, "3DSX relocation table", at + i * 4)?,
                patch: u16_at(self.bytes, "3DSX relocation table", at + i * 4 + 2)?,
            });
        }
        Ok(out)
    }

    /// The embedded SMDH bytes.
    ///
    /// # Errors
    ///
    /// The recorded range lies outside the file.
    pub fn smdh(&self) -> Result<Option<&'a [u8]>> {
        match self.header.ext {
            Some(e) if e.smdh_size != 0 => Ok(Some(slice(
                self.bytes,
                "3DSX SMDH",
                u64::from(e.smdh_offset),
                u64::from(e.smdh_size),
            )?)),
            _ => Ok(None),
        }
    }

    /// The embedded RomFS bytes, from its offset to the end of the file.
    ///
    /// # Errors
    ///
    /// The recorded offset lies outside the file.
    pub fn romfs(&self) -> Result<Option<&'a [u8]>> {
        match self.header.ext {
            Some(e) if e.romfs_offset != 0 => {
                let len = (self.bytes.len() as u64).saturating_sub(u64::from(e.romfs_offset));
                Ok(Some(slice(
                    self.bytes,
                    "3DSX RomFS",
                    u64::from(e.romfs_offset),
                    len,
                )?))
            }
            _ => Ok(None),
        }
    }

    /// Lay the segments out at [`BASE`] and apply every relocation.
    ///
    /// # Errors
    ///
    /// A relocation run reaches outside the image.
    pub fn load(&self) -> Result<Image> {
        let h = &self.header;
        let code_span = align_up(u64::from(h.code_size), u64::from(PAGE)) as u32;
        let ro_span = align_up(u64::from(h.rodata_size), u64::from(PAGE)) as u32;
        let data_span = align_up(u64::from(h.data_size), u64::from(PAGE)) as u32;
        let total = (code_span + ro_span + data_span) as usize;
        let mut bytes = vec![0u8; total];
        let starts = [0u32, code_span, code_span + ro_span];
        for (i, seg) in [Segment::Code, Segment::Rodata, Segment::Data]
            .into_iter()
            .enumerate()
        {
            let src = self.segment_bytes(seg);
            let at = starts[i] as usize;
            bytes[at..at + src.len()].copy_from_slice(src);
        }
        for (i, seg) in [Segment::Code, Segment::Rodata, Segment::Data]
            .into_iter()
            .enumerate()
        {
            for relative in [false, true] {
                let mut pos = starts[i] as usize;
                for run in self.runs(seg, relative)? {
                    pos += usize::from(run.skip) * 4;
                    for _ in 0..run.patch {
                        let word = slice(&bytes, "3DSX relocation target", pos as u64, 4)?;
                        let v = u32::from_le_bytes([word[0], word[1], word[2], word[3]]);
                        let n = if relative {
                            v.wrapping_sub(pos as u32)
                        } else {
                            v.wrapping_add(BASE)
                        };
                        bytes[pos..pos + 4].copy_from_slice(&n.to_le_bytes());
                        pos += 4;
                    }
                }
            }
        }
        Ok(Image {
            base: BASE,
            bytes,
            rodata_offset: code_span,
            data_offset: code_span + ro_span,
            code_size: h.code_size,
            rodata_size: h.rodata_size,
            data_size: h.data_size,
            bss_size: h.bss_size,
        })
    }
}

/// A 3DSX header read without the rest of the file.
///
/// # Errors
///
/// The bytes are not a 3DSX header.
pub fn peek_magic(bytes: &[u8]) -> Result<bool> {
    Ok(array_at::<4>(bytes, "3DSX magic", 0)? == MAGIC)
}
