//! LUIGI images (LUIGI V1.0, Left Turn Only, 6-Jul-2019): a header with
//! the magic `LTO`, the version, the feature flags (64 bits in version 0,
//! 128 in version 1, which adds a source UID) and a DOWCRC; then blocks,
//! each a type, a 16-bit payload length, a DOWCRC over those three bytes,
//! a CRC32/4 over the payload and the payload. Block 0x01 holds the
//! mapping, permission and page flipping tables, 0x02 a packed data hunk,
//! 0x03 metadata; 0xFF ends the file. Block 0x00 starts encryption: relift
//! refuses the file.

use crate::crc::{crc32_4, dowcrc};
use crate::error::{Error, Result};
use crate::map::{Compat, Features, Layout};

/// The magic bytes.
pub const MAGIC: &[u8; 3] = b"LTO";

/// One metadata record.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Meta {
    /// The tag (0x00 name, 0x01 short name, 0x02 author ...).
    pub tag: u8,
    /// The value.
    pub value: Vec<u8>,
}

/// A parsed LUIGI image.
#[derive(Debug, Clone)]
pub struct Luigi {
    /// 0 or 1.
    pub version: u8,
    /// The feature flags, 128 bits.
    pub flags: u128,
    /// The source UID (version 1).
    pub uid: Option<u64>,
    /// The memory and its tables.
    pub layout: Layout,
    /// The data hunks: first cartridge address and word count.
    pub hunks: Vec<(u32, usize)>,
    /// The metadata records.
    pub meta: Vec<Meta>,
    /// What the flags ask for.
    pub features: Features,
    /// Notes on what was read.
    pub notes: Vec<String>,
}

/// Whether `bytes` starts like a LUIGI image.
#[must_use]
pub fn sniff(bytes: &[u8]) -> bool {
    bytes.len() >= 4 && &bytes[..3] == MAGIC
}

/// Parse a LUIGI image.
///
/// coverage: intv/formats luigi.header luigi.flags luigi.tables luigi.hunk luigi.meta luigi.end luigi.encrypted
///
/// # Errors
///
/// A bad magic or version, a checksum that does not match, a truncated
/// block, a reserved hunk encoding, a tables block of the wrong size or
/// count, or an encrypted file.
pub fn parse(bytes: &[u8]) -> Result<Luigi> {
    if bytes.is_empty() {
        return Err(Error::Empty);
    }
    if !sniff(bytes) {
        return Err(Error::BadHeader("no LTO magic"));
    }
    let version = bytes[3];
    let hlen = match version {
        0 => 16,
        1 => 32,
        v => return Err(Error::UnknownVersion(v)),
    };
    if bytes.len() < hlen {
        return Err(Error::Truncated("LUIGI header"));
    }
    let computed = dowcrc(&bytes[..hlen - 1]);
    if computed != bytes[hlen - 1] {
        return Err(Error::Checksum {
            what: "LUIGI header".to_string(),
            stored: u32::from(bytes[hlen - 1]),
            computed: u32::from(computed),
        });
    }
    let mut fl = [0u8; 16];
    let n = if version == 0 { 8 } else { 16 };
    fl[..n].copy_from_slice(&bytes[4..4 + n]);
    let flags = u128::from_le_bytes(fl);
    let uid = (version == 1).then(|| {
        let mut u = [0u8; 8];
        u.copy_from_slice(&bytes[20..28]);
        u64::from_le_bytes(u)
    });
    let mut layout = Layout::default();
    let mut hunks = Vec::new();
    let mut meta = Vec::new();
    let mut notes = Vec::new();
    let mut tables = 0;
    let mut at = hlen;
    let mut ended = false;
    while at < bytes.len() {
        let kind = bytes[at];
        if kind == 0xFF {
            ended = true;
            break;
        }
        if at + 8 > bytes.len() {
            return Err(Error::Truncated("LUIGI block header"));
        }
        let len = usize::from(u16::from_le_bytes([bytes[at + 1], bytes[at + 2]]));
        let hc = dowcrc(&bytes[at..at + 3]);
        if hc != bytes[at + 3] {
            return Err(Error::Checksum {
                what: format!("LUIGI block {kind:#04x} header"),
                stored: u32::from(bytes[at + 3]),
                computed: u32::from(hc),
            });
        }
        let stored =
            u32::from_le_bytes([bytes[at + 4], bytes[at + 5], bytes[at + 6], bytes[at + 7]]);
        let start = at + 8;
        if start + len > bytes.len() {
            return Err(Error::Truncated("LUIGI block payload"));
        }
        let payload = &bytes[start..start + len];
        let pc = crc32_4(payload);
        if pc != stored {
            return Err(Error::Checksum {
                what: format!("LUIGI block {kind:#04x} payload"),
                stored,
                computed: pc,
            });
        }
        match kind {
            0x00 => return Err(Error::Encrypted),
            0x01 => {
                if len != 1280 {
                    return Err(Error::BadTables(format!("{len} bytes, not 1280")));
                }
                tables += 1;
                if tables > 1 {
                    return Err(Error::BadTables("more than one tables block".to_string()));
                }
                for i in 0..256 {
                    layout.mmap[i] = u16::from_le_bytes([payload[2 * i], payload[2 * i + 1]]);
                    layout.perm[i] = payload[512 + i] & 0x0F;
                    layout.flip[i] =
                        u16::from_le_bytes([payload[768 + 2 * i], payload[768 + 2 * i + 1]]);
                }
            }
            0x02 => {
                let (addr, words) = hunk(payload)?;
                layout.load(addr, &words);
                hunks.push((addr, words.len()));
            }
            0x03 => {
                let mut i = 0;
                while i + 2 <= payload.len() {
                    let (tag, n) = (payload[i], usize::from(payload[i + 1]));
                    if i + 2 + n > payload.len() {
                        notes.push("metadata record runs past its block".to_string());
                        break;
                    }
                    meta.push(Meta {
                        tag,
                        value: payload[i + 2..i + 2 + n].to_vec(),
                    });
                    i += 2 + n;
                }
            }
            k => notes.push(format!("skipped reserved block type {k:#04x}")),
        }
        at = start + len;
    }
    if tables == 0 {
        return Err(Error::BadTables("no tables block".to_string()));
    }
    if !ended {
        notes.push("no end-of-data marker; read to the end of the file".to_string());
    }
    let f = |shift: u32| Compat::from_code((flags >> shift) as u8 & 3);
    let features = Features {
        voice: f(0),
        ecs: f(2),
        intv2: f(4),
        kc: f(6),
        tv: if (flags >> 8) & 3 >= 1 {
            f(10)
        } else {
            Compat::Tolerates
        },
        jlp_accel: ((flags >> 16) & 3) as u8,
        jlp_flash: ((flags >> 22) & 0x3FF) as u16,
        lto_mapper: (flags >> 32) & 1 != 0,
    };
    Ok(Luigi {
        version,
        flags,
        uid,
        layout,
        hunks,
        meta,
        features,
        notes,
    })
}

/// Decode a data hunk: a 24-bit little-endian word address and packed
/// 8-bit, 10-bit and 16-bit blocks.
///
/// # Errors
///
/// The payload ends inside a block or uses a reserved start byte.
pub fn hunk(p: &[u8]) -> Result<(u32, Vec<u16>)> {
    if p.len() < 3 {
        return Err(Error::Truncated("LUIGI data hunk address"));
    }
    let addr = u32::from(p[0]) | u32::from(p[1]) << 8 | u32::from(p[2]) << 16;
    let mut out = Vec::new();
    let mut i = 3;
    let get = |i: usize| p.get(i).copied().ok_or(Error::Truncated("LUIGI data hunk"));
    let word = |i: usize| -> Result<u16> { Ok(u16::from(get(i)?) | u16::from(get(i + 1)?) << 8) };
    while i < p.len() {
        let s = p[i];
        i += 1;
        match s {
            0x01..=0x3F => {
                let n = usize::from(s);
                for _ in 0..n - 1 {
                    out.push(u16::from(get(i)?));
                    i += 1;
                }
                out.push(word(i)?);
                i += 2;
            }
            0x40..=0xBF => {
                let n = usize::from(s) - 0x3F;
                let mut left = n - 1;
                while left > 0 {
                    let msbs = get(i)?;
                    i += 1;
                    for k in 0..left.min(4) {
                        let hi = u16::from((msbs >> (6 - 2 * k)) & 3);
                        out.push(hi << 8 | u16::from(get(i)?));
                        i += 1;
                    }
                    left -= left.min(4);
                }
                out.push(word(i)?);
                i += 2;
            }
            0xC0..=0xFD => {
                let n = usize::from(s) - 0xBF;
                for _ in 0..n {
                    out.push(word(i)?);
                    i += 2;
                }
            }
            b => return Err(Error::ReservedHunk(b)),
        }
    }
    Ok((addr, out))
}
