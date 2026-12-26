//! Human68k executables: `.X` (HU header, relocation stream) and `.R`
//! (a raw image). `.Z` files are not supported.
//!
//! The 64-byte big-endian HU header stores the link base and linked entry
//! address, as written by HLKX. Its relocation stream stores distances from
//! the previous fixup (or from the start of text for the first). A word of 1
//! introduces a 32-bit distance. As documented in HLKX's `kaiseki.txt`, an
//! odd distance tags a word fixup at the even distance; otherwise the fixup
//! is a long. Both use the load address minus the link base.

use crate::error::{Error, Result};

/// Bytes of the HU header.
pub const HEADER_LEN: usize = 64;

/// The parsed header of a `.X` file.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Header {
    /// The link-time base address (usually 0).
    pub base: u32,
    /// The link-time entry address, including the link base.
    pub entry: u32,
    /// Bytes of text.
    pub text: u32,
    /// Bytes of data.
    pub data: u32,
    /// Bytes of bss.
    pub bss: u32,
    /// Bytes of relocation stream.
    pub reloc: u32,
    /// Bytes of symbol table.
    pub symbols: u32,
}

/// A `.X` file: header and sections borrowed from the bytes.
#[derive(Clone, Debug)]
pub struct XFile<'a> {
    /// The header.
    pub header: Header,
    /// Text followed by data.
    pub image: &'a [u8],
    /// The relocation stream.
    pub reloc: &'a [u8],
    /// Bytes after the declared sections.
    pub trailing: usize,
}

/// A relocated image ready to place in memory.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Loaded {
    /// Text and data with every fixup applied.
    pub image: Vec<u8>,
    /// The absolute entry address.
    pub entry: u32,
    /// The absolute address range of the zeroed bss, start inclusive.
    pub bss: (u32, u32),
}

fn be32(b: &[u8], at: usize) -> u32 {
    u32::from_be_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

fn entry_offset(h: Header, size: usize) -> Result<u32> {
    h.entry
        .checked_sub(h.base)
        .filter(|&off| h.entry.is_multiple_of(2) && (off as usize) < size)
        .ok_or_else(|| {
            Error::Malformed(format!(
                "linked entry {:#x} is odd or outside text and data at {:#x}",
                h.entry, h.base
            ))
        })
}

impl<'a> XFile<'a> {
    /// Parse a `.X` file.
    ///
    /// # Errors
    ///
    /// Not an HU file, or the declared sections do not fit the file, or the
    /// entry is odd or outside text and data.
    pub fn parse(bytes: &'a [u8]) -> Result<XFile<'a>> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        if bytes.len() < HEADER_LEN {
            return Err(Error::Truncated("HU header"));
        }
        if &bytes[..2] != b"HU" {
            return Err(Error::Malformed("no HU signature".into()));
        }
        let h = Header {
            base: be32(bytes, 4),
            entry: be32(bytes, 8),
            text: be32(bytes, 12),
            data: be32(bytes, 16),
            bss: be32(bytes, 20),
            reloc: be32(bytes, 24),
            symbols: be32(bytes, 28),
        };
        let mut left = (bytes.len() - HEADER_LEN) as u64;
        for (n, what) in [
            (h.text, "text"),
            (h.data, "data"),
            (h.reloc, "relocation"),
            (h.symbols, "symbol"),
        ] {
            if u64::from(n) > left {
                return Err(Error::Truncated(match what {
                    "text" => "text section",
                    "data" => "data section",
                    "relocation" => "relocation stream",
                    _ => "symbol table",
                }));
            }
            left -= u64::from(n);
        }
        let size = h.text as usize + h.data as usize;
        entry_offset(h, size)?;
        let reloc_at = HEADER_LEN + size;
        Ok(XFile {
            header: h,
            image: &bytes[HEADER_LEN..reloc_at],
            reloc: &bytes[reloc_at..reloc_at + h.reloc as usize],
            trailing: left as usize,
        })
    }

    /// The offsets of every fixup, in order.
    ///
    /// # Errors
    ///
    /// A truncated stream, a repeated offset, or a fixup that does not fit
    /// text and data.
    pub fn fixups(&self) -> Result<Vec<u32>> {
        let mut offsets = Vec::new();
        self.visit_fixups(|offset, _| {
            offsets.push(offset);
            Ok(())
        })?;
        Ok(offsets)
    }

    fn visit_fixups(&self, mut visit: impl FnMut(u32, bool) -> Result<()>) -> Result<()> {
        let size = self.image.len() as u64;
        let r = self.reloc;
        let mut at = 0;
        let mut pos = 0u64;
        while at < r.len() {
            let first = at == 0;
            let word = r
                .get(at..at + 2)
                .ok_or_else(|| Error::BadRelocation("stream ends inside a word".into()))?;
            let mut delta = u64::from(u16::from_be_bytes([word[0], word[1]]));
            at += 2;
            if delta == 1 {
                let long = r
                    .get(at..at + 4)
                    .ok_or_else(|| Error::BadRelocation("stream ends inside a long".into()))?;
                delta = u64::from(u32::from_be_bytes([long[0], long[1], long[2], long[3]]));
                at += 4;
            }
            let word_fixup = delta & 1 != 0;
            let distance = delta & !1;
            if distance == 0 && !(first && delta == 0 && at == 2) {
                return Err(Error::BadRelocation(format!(
                    "zero distance after offset {pos:#x}"
                )));
            }
            pos += distance;
            let width = if word_fixup { 2 } else { 4 };
            if pos + width > size {
                return Err(Error::BadRelocation(format!(
                    "offset {pos:#x} is outside text and data"
                )));
            }
            let offset = u32::try_from(pos).map_err(|_| {
                Error::BadRelocation(format!("offset {pos:#x} does not fit 32 bits"))
            })?;
            visit(offset, word_fixup)?;
        }
        Ok(())
    }

    /// Apply the relocation for a load at `base`.
    ///
    /// # Errors
    ///
    /// The relocation stream is invalid, a relocated word does not fit 16
    /// bits, or the image does not fit the address space at `base`.
    pub fn load(&self, base: u32) -> Result<Loaded> {
        let end = u64::from(base) + self.image.len() as u64 + u64::from(self.header.bss);
        if end > u64::from(u32::MAX) {
            return Err(Error::Malformed(
                "the image does not fit the address space".into(),
            ));
        }
        let entry = base + entry_offset(self.header, self.image.len())?;
        let mut image = self.image.to_vec();
        let delta = i64::from(base) - i64::from(self.header.base);
        self.visit_fixups(|offset, word_fixup| {
            let at = offset as usize;
            if word_fixup {
                let linked = u16::from_be_bytes([image[at], image[at + 1]]);
                let relocated = u16::try_from(i64::from(linked) + delta).map_err(|_| {
                    Error::BadRelocation(format!("relocated word at {offset:#x} does not fit"))
                })?;
                image[at..at + 2].copy_from_slice(&relocated.to_be_bytes());
            } else {
                let relocated = be32(&image, at).wrapping_add(base.wrapping_sub(self.header.base));
                image[at..at + 4].copy_from_slice(&relocated.to_be_bytes());
            }
            Ok(())
        })?;
        let size = image.len() as u32;
        Ok(Loaded {
            image,
            entry,
            bss: (base + size, base + size + self.header.bss),
        })
    }
}

/// A `.R` file: the bytes are the image, loaded at the address the caller
/// picks, with no header and no relocation.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct RFile<'a> {
    /// The image bytes.
    pub image: &'a [u8],
}

impl<'a> RFile<'a> {
    /// Take the bytes of a `.R` file.
    ///
    /// # Errors
    ///
    /// The file is empty.
    pub fn parse(bytes: &'a [u8]) -> Result<RFile<'a>> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        Ok(RFile { image: bytes })
    }
}

/// Refuse a `.Z` file: it is a different format this crate does not read.
///
/// # Errors
///
/// Always.
pub fn parse_z(_bytes: &[u8]) -> Result<()> {
    Err(Error::Unsupported(".Z executables are not read".into()))
}
