//! Synthetic images for tests and tools, written from the format
//! specifications; never game data.

use crate::crc::{crc32_4, dowcrc, icart16};

/// `n` words of a recognisable pattern starting from `seed` (10-bit
/// decles, like code).
#[must_use]
pub fn decles(n: usize, seed: u16) -> Vec<u16> {
    (0..n)
        .map(|i| (seed.wrapping_add((i as u16).wrapping_mul(37))) & 0x3FF)
        .collect()
}

/// A BIN image of `words`, big-endian.
#[must_use]
pub fn bin(words: &[u16]) -> Vec<u8> {
    words.iter().flat_map(|w| w.to_be_bytes()).collect()
}

/// An Intellicart `.ROM` image: `segments` as (first page, words), the
/// access and fine tables, then `tags` as (type, body), each with a good
/// CRC-16. `magic` is 0xA8 or 0x41.
#[must_use]
pub fn rom(
    magic: u8,
    segments: &[(u8, &[u16])],
    access: &[u8; 16],
    fine: &[u8; 32],
    tags: &[(u8, &[u8])],
) -> Vec<u8> {
    let mut out = vec![magic, segments.len() as u8, !(segments.len() as u8)];
    for &(lo, words) in segments {
        let start = out.len();
        let pages = words.len().div_ceil(256);
        out.push(lo);
        out.push(lo + pages as u8 - 1);
        for i in 0..pages * 256 {
            out.extend_from_slice(&words.get(i).copied().unwrap_or(0).to_be_bytes());
        }
        let crc = icart16(&out[start..]);
        out.extend_from_slice(&crc.to_be_bytes());
    }
    let start = out.len();
    out.extend_from_slice(access);
    out.extend_from_slice(fine);
    let crc = icart16(&out[start..]);
    out.extend_from_slice(&crc.to_be_bytes());
    for &(kind, body) in tags {
        let start = out.len();
        let len = body.len();
        if len < 0x40 {
            out.push(len as u8);
        } else {
            out.push(0x40 | (len & 0x3F) as u8);
            out.push((len >> 6) as u8);
        }
        out.push(kind);
        out.extend_from_slice(body);
        let crc = icart16(&out[start..]);
        out.extend_from_slice(&crc.to_be_bytes());
    }
    if !tags.is_empty() {
        out.push(0);
    }
    out
}

/// The default fine table: every half-page open.
#[must_use]
pub fn fine_open() -> [u8; 32] {
    [0x07; 32]
}

/// A LUIGI block with good checksums.
#[must_use]
pub fn luigi_block(kind: u8, payload: &[u8]) -> Vec<u8> {
    let len = payload.len() as u16;
    let mut out = vec![kind];
    out.extend_from_slice(&len.to_le_bytes());
    out.push(dowcrc(&out));
    out.extend_from_slice(&crc32_4(payload).to_le_bytes());
    out.extend_from_slice(payload);
    out
}

/// A version 1 LUIGI header with `flags` and `uid`.
#[must_use]
pub fn luigi_header(flags: u128, uid: u64) -> Vec<u8> {
    let mut h = b"LTO\x01".to_vec();
    h.extend_from_slice(&flags.to_le_bytes());
    h.extend_from_slice(&uid.to_le_bytes());
    h.extend_from_slice(&[0, 0, 0]);
    h.push(dowcrc(&h));
    h
}

/// A LUIGI tables payload: mapping, permissions and page flipping tables.
#[must_use]
pub fn luigi_tables(mmap: &[u16; 256], perm: &[u8; 256], flip: &[u16; 256]) -> Vec<u8> {
    let mut p = Vec::with_capacity(1280);
    for m in mmap {
        p.extend_from_slice(&m.to_le_bytes());
    }
    p.extend_from_slice(perm);
    for f in flip {
        p.extend_from_slice(&f.to_le_bytes());
    }
    p
}

/// A data hunk at `addr` holding `words` as 16-bit blocks.
#[must_use]
pub fn luigi_hunk16(addr: u32, words: &[u16]) -> Vec<u8> {
    let mut p = vec![addr as u8, (addr >> 8) as u8, (addr >> 16) as u8];
    for chunk in words.chunks(62) {
        p.push(0xBF + chunk.len() as u8);
        for w in chunk {
            p.extend_from_slice(&w.to_le_bytes());
        }
    }
    p
}
