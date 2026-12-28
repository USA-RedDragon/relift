//! DSP1 uploads (3dbrew, DSP Binary). Segment digests check integrity, not
//! authenticity. The signed header is part of the upload identity.

use crate::{
    Error, Result,
    bytes::{slice, u32_at},
};
use sha2::{Digest, Sha256};
use std::ops::Range;

/// A contiguous initial load into program or data RAM.
#[derive(Debug)]
pub struct Segment<'a> {
    source: Range<u32>,
    destination: Range<u32>,
    bytes: &'a [u8],
}

impl<'a> Segment<'a> {
    /// ARM byte address.
    #[must_use]
    pub fn address(&self) -> u32 {
        self.destination.start
    }

    /// Little-endian words in file order.
    #[must_use]
    pub fn bytes(&self) -> &'a [u8] {
        self.bytes
    }

    /// Byte offset in the upload.
    #[must_use]
    pub fn offset(&self) -> u32 {
        self.source.start
    }
}

/// One complete, unmodified LoadComponent payload.
#[derive(Debug)]
pub struct Component<'a> {
    bytes: &'a [u8],
    segments: Vec<Segment<'a>>,
}

fn overlaps(a: &Range<u32>, b: &Range<u32>) -> bool {
    a.start < b.end && b.start < a.end
}

impl<'a> Component<'a> {
    /// Validate a single component, with no surrounding bytes.
    ///
    /// # Errors
    /// Returns a format error on malformed, overlapping or unsupported segments.
    pub fn parse(bytes: &'a [u8]) -> Result<Self> {
        let header = slice(bytes, "DSP1 header", 0, 0x300)?;
        if &header[0x100..0x104] != b"DSP1" {
            return Err(Error::BadMagic("DSP1"));
        }
        let n = u32_at(header, "DSP1", 0x104)?;
        let count = header[0x10e];
        if n as usize != bytes.len()
            || n > 0x80300
            || !(1..=10).contains(&count)
            || header[0x118..0x120] != [0; 8]
        {
            return Err(Error::Malformed("DSP1 size, count or reserved fields"));
        }
        if !matches!(header[0x10f], 0 | 1 | 3)
            || (header[0x10f] == 3
                && (header[0x10d] != 2
                    || u32_at(header, "DSP1", 0x110)? > 0x10000 - 0x10a
                    || u32_at(header, "DSP1", 0x114)? != 0x214))
        {
            return Err(Error::Unsupported("DSP1 special segment or unknown flags"));
        }
        let mut segments: Vec<Segment<'_>> = Vec::new();
        for r in header[0x120..]
            .as_chunks::<48>()
            .0
            .iter()
            .take(count.into())
        {
            let off = u32_at(r, "DSP1", 0)?;
            let start = u32_at(r, "DSP1", 4)?;
            let len = u32_at(r, "DSP1", 8)?;
            let kind = r[15];
            let limit = if kind == 0 { 0x20000 } else { 0x10000 };
            if kind > 2
                || off < 0x300
                || len == 0
                || len & 1 != 0
                || start >= limit
                || len / 2 > limit - start
            {
                return Err(Error::Malformed("DSP1 segment type or bounds"));
            }
            let payload = slice(bytes, "DSP1 segment", off.into(), len.into())?;
            let mask = header[0x108 + usize::from(kind == 2)];
            for page in (start >> 14)..=((start + len / 2 - 1) >> 14) {
                if mask & (1 << page) == 0 {
                    return Err(Error::Malformed("DSP1 segment outside RAM mask"));
                }
            }
            let addr = if kind == 2 { 0x1ff4_0000 } else { 0x1ff0_0000 } + start * 2;
            let source = off..off + len;
            let destination = addr..addr + len;
            if segments
                .iter()
                .any(|s| overlaps(&source, &s.source) || overlaps(&destination, &s.destination))
            {
                return Err(Error::Malformed("DSP1 overlapping segments"));
            }
            if Sha256::digest(payload)[..] != r[16..] {
                return Err(Error::Malformed("DSP1 segment digest"));
            }
            segments.push(Segment {
                source,
                destination,
                bytes: payload,
            });
        }
        let c = Self { bytes, segments };
        if c.word(0).is_none() {
            return Err(Error::Malformed("DSP1 missing reset vector"));
        }
        Ok(c)
    }

    /// Complete uploaded bytes, including the header.
    #[must_use]
    pub fn bytes(&self) -> &'a [u8] {
        self.bytes
    }

    /// Loads in descriptor order.
    #[must_use]
    pub fn segments(&self) -> &[Segment<'a>] {
        &self.segments
    }

    /// A mapped program word, never a data word or an uninitialized gap.
    #[must_use]
    pub fn word(&self, pc: u32) -> Option<u16> {
        if pc >= 0x20000 {
            return None;
        }
        let address = 0x1ff0_0000 + pc * 2;
        let s = self
            .segments
            .iter()
            .find(|s| s.destination.contains(&address))?;
        let pos = (address - s.address()) as usize;
        Some(u16::from_le_bytes([s.bytes[pos], s.bytes[pos + 1]]))
    }

    /// Reset and only those supplied interrupt vectors backed by code.
    #[must_use]
    pub fn roots(&self, vectors: &[u32]) -> Vec<u32> {
        let mut roots = vec![0];
        roots.extend(vectors.iter().copied().filter(|&v| self.word(v).is_some()));
        roots.sort_unstable();
        roots.dedup();
        roots
    }
}

/// Scan one file, skipping unrelated magic and truncated candidates.
pub fn discover(file: &[u8]) -> impl Iterator<Item = Component<'_>> {
    candidates(file).filter_map(|(_, parsed)| parsed.ok())
}

/// Whole, size-bounded uploads, including rejected layouts for load diagnostics.
pub fn candidates(file: &[u8]) -> impl Iterator<Item = (&[u8], Result<Component<'_>>)> {
    file.windows(4).enumerate().filter_map(move |(i, magic)| {
        if magic != b"DSP1" {
            return None;
        }
        let bytes = &file[i.checked_sub(0x100)?..];
        let len = u32_at(bytes, "DSP1", 0x104).ok()? as usize;
        if !(0x300..=0x80300).contains(&len) {
            return None;
        }
        let bytes = bytes.get(..len)?;
        Some((bytes, Component::parse(bytes)))
    })
}
