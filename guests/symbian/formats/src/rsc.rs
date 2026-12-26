//! Compiled resource files (`.rsc`, `.rNN`) as rcomp writes them, read by
//! resource id with readers for the fields of a resource.
//!
//! Three layouts are read: the narrow 8-bit file of the non-Unicode
//! builds, the legacy Unicode file of Symbian OS 5.1 to 6.1 (the N-Gage's),
//! both optionally behind a 16-byte UID header, and the compressed Unicode
//! file of Symbian OS 7.0 and later (UID1 `0x101f4a6b`), whose Unicode text
//! runs are decoded with the Standard Compression Scheme for Unicode. The
//! dictionary-compressed file (UID1 `0x101f5010`) is recognised and refused
//! with a named error.
//!
//! A legacy file opens with the file position of its resource index and the
//! size of that index in bytes, plus one in the Unicode layout; the index
//! holds the position of each resource and then the position one past the
//! last, which is the index's own position. Resources are numbered from 1;
//! a resource id carries the file's 20-bit offset in its high 20 bits and
//! the number in its low 12.

use crate::{rd_u16, rd_u32, uid_checksum};
use std::fmt;

/// UID1 of a compressed Unicode resource file.
pub const UID_COMPRESSED: u32 = 0x101f_4a6b;
/// UID1 of a dictionary-compressed resource file, refused by name.
pub const UID_DICTIONARY: u32 = 0x101f_5010;
/// The byte rcomp inserts before Unicode text that would start at an odd
/// position within its resource.
pub const PAD: u8 = 0xab;

/// The layout of a resource file.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// The non-Unicode layout: index size without the added one, 8-bit text.
    Narrow,
    /// The legacy Unicode layout of Symbian OS 5.1 to 6.1.
    Unicode,
    /// The compressed Unicode layout of Symbian OS 7.0 and later.
    Compressed,
}

/// The width of the text fields of a resource file's build.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Width {
    Narrow,
    Unicode,
}

/// A resource file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Rsc<'a> {
    pub kind: Kind,
    /// The UIDs of the 16-byte header, when the file has one.
    pub uids: Option<[u32; 3]>,
    /// The flags byte of a compressed file: bit 0 says UID3 is the offset.
    pub flags: u8,
    /// The size of the largest resource of a compressed file, uncompressed.
    pub largest: u16,
    /// One bit per resource of a compressed file: set when it holds
    /// compressed Unicode.
    pub unicode: Vec<bool>,
    /// The file position of each resource's data and, last, of its end.
    pub index: Vec<usize>,
    bytes: &'a [u8],
}

/// Why a resource file or one of its resources was refused.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum RscError {
    /// Too short for the header its first bytes announce.
    TooShort {
        len: usize,
    },
    /// A dictionary-compressed file (UID1 `0x101f5010`).
    Dictionary,
    UidChecksum {
        stored: u32,
        computed: u32,
    },
    /// The resource index or its size does not fit the file.
    Index {
        at: usize,
        size: usize,
        len: usize,
    },
    /// An index entry out of order or outside the resource data.
    IndexEntry {
        entry: usize,
        position: usize,
    },
    NoSuchResource {
        index: usize,
        count: usize,
    },
    /// A resource id whose high 20 bits are not the file's offset.
    WrongOffset {
        id: u32,
        offset: Option<u32>,
    },
    /// A run length of a compressed resource that runs past its data, or
    /// an empty run after the first.
    Run {
        index: usize,
        at: usize,
    },
    /// Compressed Unicode that is not valid SCSU.
    Scsu {
        index: usize,
        at: usize,
    },
    /// A decompressed resource larger than the file's largest size.
    TooLarge {
        index: usize,
        size: usize,
        largest: u16,
    },
}

impl fmt::Display for RscError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            RscError::TooShort { len } => {
                write!(f, "{len} bytes is too short for a resource file")
            }
            RscError::Dictionary => write!(f, "a dictionary-compressed resource file, not read"),
            RscError::UidChecksum { stored, computed } => {
                write!(f, "UID checksum {stored:#010x}, computed {computed:#010x}")
            }
            RscError::Index { at, size, len } => write!(
                f,
                "resource index at {at:#x} of {size} bytes does not fit the {len}-byte file"
            ),
            RscError::IndexEntry { entry, position } => write!(
                f,
                "index entry {entry} points to {position:#x}, outside the resource data or out of order"
            ),
            RscError::NoSuchResource { index, count } => {
                write!(f, "no resource {index}: the file has {count}")
            }
            RscError::WrongOffset { id, offset } => match offset {
                Some(o) => write!(f, "resource id {id:#x} is not of offset {o:#x}"),
                None => write!(
                    f,
                    "resource id {id:#x} names an offset the file has none of"
                ),
            },
            RscError::Run { index, at } => {
                write!(f, "resource {index}: bad run length at {at}")
            }
            RscError::Scsu { index, at } => {
                write!(f, "resource {index}: bad compressed Unicode at {at}")
            }
            RscError::TooLarge {
                index,
                size,
                largest,
            } => write!(
                f,
                "resource {index}: {size} bytes, larger than the file's largest {largest}"
            ),
        }
    }
}

impl std::error::Error for RscError {}

/// Splits a resource id into the file offset of its high 20 bits and the
/// resource number of its low 12.
pub fn split_id(id: u32) -> (u32, usize) {
    (id & !0xfff, (id & 0xfff) as usize)
}

fn checked_header(bytes: &[u8]) -> Result<[u32; 3], RscError> {
    let len = bytes.len();
    let rd = |at| rd_u32(bytes, at).ok_or(RscError::TooShort { len });
    let uids = [rd(0)?, rd(4)?, rd(8)?];
    let stored = rd(12)?;
    let computed = uid_checksum(uids[0], uids[1], uids[2]);
    if stored != computed {
        return Err(RscError::UidChecksum { stored, computed });
    }
    Ok(uids)
}

fn has_uid_header(bytes: &[u8]) -> bool {
    match (rd_u32(bytes, 0), rd_u32(bytes, 4), rd_u32(bytes, 8)) {
        (Some(a), Some(b), Some(c)) => {
            rd_u32(bytes, 12) == Some(uid_checksum(a, b, c)) && bytes.len() >= 20
        }
        _ => false,
    }
}

fn read_index(bytes: &[u8], at: usize, count: usize, data: usize) -> Result<Vec<usize>, RscError> {
    let len = bytes.len();
    let size = (count + 1) * 2;
    if at.checked_add(size) != Some(len) {
        return Err(RscError::Index { at, size, len });
    }
    let mut index = Vec::with_capacity(count + 1);
    let mut last = data;
    for entry in 0..=count {
        let position = rd_u16(bytes, at + entry * 2).map_or(usize::MAX, usize::from);
        if position < last || position > at {
            return Err(RscError::IndexEntry { entry, position });
        }
        last = position;
        index.push(position);
    }
    if index[count] != at {
        return Err(RscError::IndexEntry {
            entry: count,
            position: index[count],
        });
    }
    Ok(index)
}

impl<'a> Rsc<'a> {
    /// Reads a resource file's header and index.
    ///
    /// # Errors
    ///
    /// The first malformed field, as a [`RscError`].
    ///
    /// coverage: symbian/rsc header.uids header.checksum kind.narrow kind.unicode kind.compressed kind.dictionary index.entries
    pub fn parse(bytes: &'a [u8]) -> Result<Rsc<'a>, RscError> {
        let len = bytes.len();
        if len < 4 {
            return Err(RscError::TooShort { len });
        }
        let uid1 = rd_u32(bytes, 0);
        if uid1 == Some(UID_DICTIONARY) {
            checked_header(bytes)?;
            return Err(RscError::Dictionary);
        }
        if uid1 == Some(UID_COMPRESSED) {
            return Rsc::parse_compressed(bytes);
        }
        if has_uid_header(bytes) {
            let uids = checked_header(bytes)?;
            let mut rsc = Rsc::parse_legacy(&bytes[16..])?;
            rsc.uids = Some(uids);
            return Ok(rsc);
        }
        Rsc::parse_legacy(bytes)
    }

    fn parse_legacy(bytes: &'a [u8]) -> Result<Rsc<'a>, RscError> {
        let len = bytes.len();
        let (Some(at), Some(size)) = (rd_u16(bytes, 0), rd_u16(bytes, 2)) else {
            return Err(RscError::TooShort { len });
        };
        let (at, size) = (usize::from(at), usize::from(size));
        let (kind, size) = if size % 2 == 1 {
            (Kind::Unicode, size - 1)
        } else {
            (Kind::Narrow, size)
        };
        if size < 2 || at < 4 || at + size != len {
            return Err(RscError::Index { at, size, len });
        }
        let index = read_index(bytes, at, size / 2 - 1, 4)?;
        Ok(Rsc {
            kind,
            uids: None,
            flags: 0,
            largest: 0,
            unicode: Vec::new(),
            index,
            bytes,
        })
    }

    fn parse_compressed(bytes: &'a [u8]) -> Result<Rsc<'a>, RscError> {
        let len = bytes.len();
        let uids = checked_header(bytes)?;
        let (Some(&flags), Some(largest), Some(start)) = (
            bytes.get(16),
            rd_u16(bytes, 17),
            len.checked_sub(2).and_then(|at| rd_u16(bytes, at)),
        ) else {
            return Err(RscError::TooShort { len });
        };
        let start = usize::from(start);
        let size = len.saturating_sub(start);
        if start < 19 || size < 2 || size % 2 != 0 {
            return Err(RscError::Index {
                at: start,
                size,
                len,
            });
        }
        let count = size / 2 - 1;
        let bits = 19 + count.div_ceil(8);
        if bits > start {
            return Err(RscError::Index {
                at: start,
                size,
                len,
            });
        }
        let unicode = (0..count)
            .map(|i| bytes[19 + i / 8] >> (i % 8) & 1 != 0)
            .collect();
        let index = read_index(bytes, start, count, bits)?;
        Ok(Rsc {
            kind: Kind::Compressed,
            uids: Some(uids),
            flags,
            largest,
            unicode,
            index,
            bytes,
        })
    }

    /// The number of resources.
    pub fn count(&self) -> usize {
        self.index.len().saturating_sub(1)
    }

    /// The text width of the file's build.
    pub fn width(&self) -> Width {
        match self.kind {
            Kind::Narrow => Width::Narrow,
            Kind::Unicode | Kind::Compressed => Width::Unicode,
        }
    }

    /// The stored bytes of resource `index` (from 1), still compressed.
    ///
    /// # Errors
    ///
    /// No such resource, as [`RscError::NoSuchResource`].
    pub fn raw(&self, index: usize) -> Result<&'a [u8], RscError> {
        let count = self.count();
        if index == 0 || index > count {
            return Err(RscError::NoSuchResource { index, count });
        }
        Ok(&self.bytes[self.index[index - 1]..self.index[index]])
    }

    /// Whether resource `index` (from 1) holds compressed Unicode runs.
    pub fn is_compressed(&self, index: usize) -> bool {
        index
            .checked_sub(1)
            .and_then(|i| self.unicode.get(i))
            .copied()
            .unwrap_or(false)
    }

    /// The data of resource `index` (from 1), with compressed Unicode runs
    /// expanded to UTF-16 and padded to even positions as rcomp lays out
    /// uncompressed text.
    ///
    /// # Errors
    ///
    /// No such resource, or malformed runs or SCSU.
    ///
    /// coverage: symbian/rsc index.resources runs.lengths runs.scsu
    pub fn resource(&self, index: usize) -> Result<Vec<u8>, RscError> {
        let raw = self.raw(index)?;
        if !self.is_compressed(index) {
            return Ok(raw.to_vec());
        }
        let mut out = Vec::new();
        let mut at = 0;
        let mut text = false;
        let mut first = true;
        while at < raw.len() {
            let start = at;
            let b = usize::from(raw[at]);
            let n = if b & 0x80 != 0 {
                let lo = *raw.get(at + 1).ok_or(RscError::Run { index, at: start })?;
                at += 2;
                ((b & 0x7f) << 8) | usize::from(lo)
            } else {
                at += 1;
                b
            };
            if n == 0 && !first {
                return Err(RscError::Run { index, at: start });
            }
            let run = raw
                .get(at..at + n)
                .ok_or(RscError::Run { index, at: start })?;
            if text {
                if out.len() % 2 == 1 {
                    out.push(PAD);
                }
                scsu(run, &mut out).map_err(|e| RscError::Scsu { index, at: at + e })?;
            } else {
                out.extend_from_slice(run);
            }
            at += n;
            text = !text;
            first = false;
        }
        if out.len() > usize::from(self.largest) {
            return Err(RscError::TooLarge {
                index,
                size: out.len(),
                largest: self.largest,
            });
        }
        Ok(out)
    }

    /// The file's 20-bit offset: UID3 shifted up when the compressed flag
    /// says it is the offset, otherwise the first resource's signature
    /// (`RSS_SIGNATURE`: a long of 4 and a long holding the offset plus 1)
    /// when it has one.
    ///
    /// coverage: symbian/rsc id.offset id.signature
    pub fn offset(&self) -> Option<u32> {
        if self.kind == Kind::Compressed && self.flags & 1 != 0 {
            return self.uids.map(|u| (u[2] & 0xf_ffff) << 12);
        }
        let sig = self.resource(1).ok()?;
        if sig.len() != 8 || rd_u32(&sig, 0) != Some(4) {
            return None;
        }
        let v = rd_u32(&sig, 4)?;
        (v & 0xfff == 1).then_some(v & !0xfff)
    }

    /// The data of the resource a resource id names: an id with no offset
    /// bits names a resource by number alone.
    ///
    /// # Errors
    ///
    /// An offset that is not the file's, or the errors of
    /// [`Rsc::resource`].
    pub fn resource_by_id(&self, id: u32) -> Result<Vec<u8>, RscError> {
        let (offset, index) = split_id(id);
        if offset != 0 && Some(offset) != self.offset() {
            return Err(RscError::WrongOffset {
                id,
                offset: self.offset(),
            });
        }
        self.resource(index)
    }

    /// A field reader over resource `index` (from 1), in the file's width.
    ///
    /// # Errors
    ///
    /// The errors of [`Rsc::resource`].
    pub fn reader(&self, index: usize) -> Result<Reader, RscError> {
        Ok(Reader {
            data: self.resource(index)?,
            at: 0,
            width: self.width(),
        })
    }
}

fn scsu(input: &[u8], out: &mut Vec<u8>) -> Result<(), usize> {
    const STATIC: [u32; 8] = [
        0x0000, 0x0080, 0x0100, 0x0300, 0x2000, 0x2080, 0x2100, 0x3000,
    ];
    let mut dynamic: [u32; 8] = [
        0x0080, 0x00c0, 0x0400, 0x0600, 0x0900, 0x3040, 0x30a0, 0xff00,
    ];
    let mut window = 0usize;
    let mut unicode = false;
    let mut at = 0;
    let push = |c: u32, out: &mut Vec<u8>| {
        if c >= 0x10000 {
            let v = c - 0x10000;
            out.extend_from_slice(&((0xd800 + (v >> 10)) as u16).to_le_bytes());
            out.extend_from_slice(&((0xdc00 + (v & 0x3ff)) as u16).to_le_bytes());
        } else {
            out.extend_from_slice(&(c as u16).to_le_bytes());
        }
    };
    let byte = |i: usize| input.get(i).copied().ok_or(i);
    let offset_of = |x: u8| -> Option<u32> {
        match x {
            0x01..=0x67 => Some(u32::from(x) * 0x80),
            0x68..=0xa7 => Some(u32::from(x) * 0x80 + 0xac00),
            0xf9 => Some(0x00c0),
            0xfa => Some(0x0250),
            0xfb => Some(0x0370),
            0xfc => Some(0x0530),
            0xfd => Some(0x3040),
            0xfe => Some(0x30a0),
            0xff => Some(0xff60),
            _ => None,
        }
    };
    let extended = |hi: u8, lo: u8| -> (usize, u32) {
        let w = usize::from(hi >> 5);
        let v = (u32::from(hi & 0x1f) << 8) | u32::from(lo);
        (w, 0x10000 + v * 0x80)
    };
    while at < input.len() {
        let start = at;
        let b = input[at];
        at += 1;
        if unicode {
            match b {
                0xe0..=0xe7 => {
                    window = usize::from(b - 0xe0);
                    unicode = false;
                }
                0xe8..=0xef => {
                    dynamic[usize::from(b - 0xe8)] = offset_of(byte(at)?).ok_or(at)?;
                    window = usize::from(b - 0xe8);
                    at += 1;
                    unicode = false;
                }
                0xf0 => {
                    out.extend_from_slice(&[byte(at + 1)?, byte(at)?]);
                    at += 2;
                }
                0xf1 => {
                    let (w, o) = extended(byte(at)?, byte(at + 1)?);
                    dynamic[w] = o;
                    window = w;
                    at += 2;
                    unicode = false;
                }
                0xf2 => return Err(start),
                _ => {
                    out.extend_from_slice(&[byte(at)?, b]);
                    at += 1;
                }
            }
            continue;
        }
        match b {
            0x00 | 0x09 | 0x0a | 0x0d | 0x20..=0x7f => push(u32::from(b), out),
            0x80..=0xff => push(dynamic[window] + u32::from(b - 0x80), out),
            0x01..=0x08 => {
                let x = byte(at)?;
                at += 1;
                let w = usize::from(b - 1);
                let c = if x < 0x80 {
                    STATIC[w] + u32::from(x)
                } else {
                    dynamic[w] + u32::from(x - 0x80)
                };
                push(c, out);
            }
            0x0b => {
                let (w, o) = extended(byte(at)?, byte(at + 1)?);
                dynamic[w] = o;
                window = w;
                at += 2;
            }
            0x0c => return Err(start),
            0x0e => {
                out.extend_from_slice(&[byte(at + 1)?, byte(at)?]);
                at += 2;
            }
            0x0f => unicode = true,
            0x10..=0x17 => window = usize::from(b - 0x10),
            0x18..=0x1f => {
                dynamic[usize::from(b - 0x18)] = offset_of(byte(at)?).ok_or(at)?;
                window = usize::from(b - 0x18);
                at += 1;
            }
        }
    }
    Ok(())
}

/// Why a field could not be read from a resource.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ReadError {
    /// The field runs past the end of the resource.
    PastEnd { at: usize, need: usize },
    /// UTF-16 text with an unpaired surrogate.
    Utf16 { at: usize },
}

impl fmt::Display for ReadError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            ReadError::PastEnd { at, need } => {
                write!(f, "a {need}-byte field at {at} runs past the resource")
            }
            ReadError::Utf16 { at } => write!(f, "bad UTF-16 text at {at}"),
        }
    }
}

impl std::error::Error for ReadError {}

/// Reads the fields of one resource in order, as `RResourceReader` does:
/// BYTE, WORD and LONG little-endian, LTEXT a length byte then text, BUF
/// the rest of the resource as text; Unicode text that would start at an
/// odd position follows one pad byte.
///
/// coverage: symbian/rsc field.byte field.word field.long field.ltext field.buf width.narrow width.unicode
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Reader {
    pub data: Vec<u8>,
    pub at: usize,
    pub width: Width,
}

impl Reader {
    /// The bytes not read yet.
    pub fn remaining(&self) -> usize {
        self.data.len().saturating_sub(self.at)
    }

    fn take(&mut self, need: usize) -> Result<&[u8], ReadError> {
        let at = self.at;
        let s = at
            .checked_add(need)
            .and_then(|end| self.data.get(at..end))
            .ok_or(ReadError::PastEnd { at, need })?;
        self.at += need;
        Ok(s)
    }

    /// # Errors
    ///
    /// Past the end of the resource.
    pub fn byte(&mut self) -> Result<u8, ReadError> {
        Ok(self.take(1)?[0])
    }

    /// # Errors
    ///
    /// Past the end of the resource.
    pub fn word(&mut self) -> Result<u16, ReadError> {
        let s = self.take(2)?;
        Ok(u16::from_le_bytes([s[0], s[1]]))
    }

    /// # Errors
    ///
    /// Past the end of the resource.
    pub fn long(&mut self) -> Result<u32, ReadError> {
        let s = self.take(4)?;
        Ok(u32::from_le_bytes([s[0], s[1], s[2], s[3]]))
    }

    fn text(&mut self, chars: usize) -> Result<String, ReadError> {
        match self.width {
            Width::Narrow => Ok(self.take(chars)?.iter().map(|&b| char::from(b)).collect()),
            Width::Unicode => {
                if self.at % 2 == 1 && chars > 0 {
                    self.take(1)?;
                }
                let at = self.at;
                let units: Vec<u16> = self
                    .take(chars * 2)?
                    .as_chunks::<2>()
                    .0
                    .iter()
                    .map(|c| u16::from_le_bytes(*c))
                    .collect();
                String::from_utf16(&units).map_err(|_| ReadError::Utf16 { at })
            }
        }
    }

    /// An LTEXT: a length byte and that many characters.
    ///
    /// # Errors
    ///
    /// Past the end of the resource, or bad UTF-16.
    pub fn ltext(&mut self) -> Result<String, ReadError> {
        let n = usize::from(self.byte()?);
        self.text(n)
    }

    /// An LTEXT8: a length byte and that many bytes, in either width.
    ///
    /// # Errors
    ///
    /// Past the end of the resource.
    pub fn ltext8(&mut self) -> Result<Vec<u8>, ReadError> {
        let n = usize::from(self.byte()?);
        Ok(self.take(n)?.to_vec())
    }

    /// A BUF that ends the resource: the rest of it as text.
    ///
    /// # Errors
    ///
    /// Bad UTF-16, or an odd number of bytes in a Unicode file.
    pub fn buf(&mut self) -> Result<String, ReadError> {
        let n = match self.width {
            Width::Narrow => self.remaining(),
            Width::Unicode => self.remaining().saturating_sub(self.at % 2) / 2,
        };
        self.text(n)
    }

    /// A BUF8 that ends the resource: the rest of it as bytes.
    pub fn buf8(&mut self) -> Vec<u8> {
        let rest = self.data.get(self.at..).unwrap_or_default().to_vec();
        self.at = self.data.len();
        rest
    }
}

/// Writes resource files for tests and fixtures, in any of the three
/// layouts read here.
#[derive(Clone, Debug)]
pub struct RscBuilder {
    kind: Kind,
    uids: Option<(u32, u32)>,
    offset_flag: bool,
    resources: Vec<(Vec<u8>, bool, usize)>,
}

impl RscBuilder {
    pub fn new(kind: Kind) -> RscBuilder {
        RscBuilder {
            kind,
            uids: None,
            offset_flag: false,
            resources: Vec::new(),
        }
    }

    /// Gives the file a UID header with these UID2 and UID3 (UID1 is
    /// `0x101f4a6b` for a compressed file, 0 otherwise); a compressed file
    /// always has one.
    pub fn uids(&mut self, uid2: u32, uid3: u32) {
        self.uids = Some((uid2, uid3));
    }

    /// Sets the compressed file's flag that UID3 is the file's offset.
    pub fn offset_flag(&mut self, on: bool) {
        self.offset_flag = on;
    }

    /// Adds a resource stored as is.
    pub fn push(&mut self, data: &[u8]) {
        self.resources.push((data.to_vec(), false, data.len()));
    }

    /// Adds a compressed resource from runs alternating between plain bytes
    /// and Unicode text in SCSU, starting with plain bytes; only a
    /// compressed file keeps the runs.
    pub fn push_runs(&mut self, runs: &[&[u8]]) {
        let mut stored = Vec::new();
        let mut size = 0;
        for (i, r) in runs.iter().enumerate() {
            if r.len() < 0x80 {
                stored.push(r.len() as u8);
            } else {
                stored.push(0x80 | (r.len() >> 8) as u8);
                stored.push(r.len() as u8);
            }
            stored.extend_from_slice(r);
            if i % 2 == 1 {
                size += size % 2 + r.len() * 4;
            } else {
                size += r.len();
            }
        }
        self.resources.push((stored, true, size));
    }

    /// The file's bytes.
    pub fn build(&self) -> Vec<u8> {
        let compressed = self.kind == Kind::Compressed;
        let mut v = Vec::new();
        if compressed || self.uids.is_some() {
            let uid1 = if compressed { UID_COMPRESSED } else { 0 };
            let (uid2, uid3) = self.uids.unwrap_or((0, 0));
            for x in [uid1, uid2, uid3, uid_checksum(uid1, uid2, uid3)] {
                v.extend_from_slice(&x.to_le_bytes());
            }
        }
        let base = if compressed { 0 } else { v.len() };
        let n = self.resources.len();
        if compressed {
            v.push(u8::from(self.offset_flag));
            let largest = self.resources.iter().map(|r| r.2).max().unwrap_or(0);
            v.extend_from_slice(&(largest.min(0xffff) as u16).to_le_bytes());
            let mut bits = vec![0u8; n.div_ceil(8)];
            for (i, r) in self.resources.iter().enumerate() {
                if r.1 {
                    bits[i / 8] |= 1 << (i % 8);
                }
            }
            v.extend_from_slice(&bits);
        } else {
            v.extend_from_slice(&[0; 4]);
        }
        let mut index = Vec::new();
        for r in &self.resources {
            index.push((v.len() - base) as u16);
            v.extend_from_slice(&r.0);
        }
        let start = (v.len() - base) as u16;
        index.push(start);
        if !compressed {
            let size = (index.len() * 2) as u16 + u16::from(self.kind == Kind::Unicode);
            v[base..base + 2].copy_from_slice(&start.to_le_bytes());
            v[base + 2..base + 4].copy_from_slice(&size.to_le_bytes());
        }
        for o in index {
            v.extend_from_slice(&o.to_le_bytes());
        }
        v
    }
}
