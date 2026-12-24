//! The backward LZ the SDK applies to ExeFS `.code`.
//!
//! The blob ends with an 8-byte footer: a word with the footer length in its
//! top byte and the length of the compressed part (footer included) below
//! it, then a signed count of bytes the output grows past the blob. Decoding
//! reads backward from the footer: a flag byte (bit 7 first), then per flag
//! a literal byte or two bytes `hi`, `lo` giving length `(hi >> 4) + 3` and
//! distance `((hi & 15) << 8 | lo) + 3`, and writes backward from the end of
//! the output. Bytes before the compressed part are a raw prefix.

use crate::error::{Error, Result};

const MAX_OUTPUT: u64 = 0x1000_0000;
const FOOTER: usize = 8;
const MIN_MATCH: usize = 3;
const MAX_MATCH: usize = 18;
const MAX_DISTANCE: usize = 0x1002;

/// Decode a whole blob: raw prefix, compressed stream and footer.
///
/// # Errors
///
/// The footer is inconsistent or the stream does not decode.
pub fn decompress(blob: &[u8]) -> Result<Vec<u8>> {
    let n = blob.len();
    if n < FOOTER {
        return Err(Error::Lz("shorter than its footer"));
    }
    let top = u32::from_le_bytes([blob[n - 8], blob[n - 7], blob[n - 6], blob[n - 5]]);
    let extra = i32::from_le_bytes([blob[n - 4], blob[n - 3], blob[n - 2], blob[n - 1]]);
    let header = (top >> 24) as usize;
    let comp = (top & 0x00FF_FFFF) as usize;
    if header < FOOTER || header > comp || comp > n {
        return Err(Error::Lz("footer lengths do not fit the blob"));
    }
    let total = n as i64 + i64::from(extra);
    if total < (n - comp) as i64 || total as u64 > MAX_OUTPUT {
        return Err(Error::Lz("footer output size is impossible"));
    }
    let total = total as usize;
    let lower = n - comp;
    let mut out = vec![0u8; total];
    out[..lower].copy_from_slice(&blob[..lower]);
    let mut index = n - header;
    let mut at = total;
    while index > lower {
        index -= 1;
        let flags = blob[index];
        for bit in 0..8 {
            if index <= lower {
                break;
            }
            if flags & (0x80 >> bit) == 0 {
                index -= 1;
                if at <= lower {
                    return Err(Error::Lz("output overruns the raw prefix"));
                }
                at -= 1;
                out[at] = blob[index];
            } else {
                if index < lower + 2 {
                    return Err(Error::Lz("match cut short"));
                }
                let hi = usize::from(blob[index - 1]);
                let lo = usize::from(blob[index - 2]);
                index -= 2;
                let len = (hi >> 4) + MIN_MATCH;
                let dist = (((hi & 15) << 8) | lo) + MIN_MATCH;
                if at < lower + len || at + dist > total {
                    return Err(Error::Lz("match reaches outside the output"));
                }
                for _ in 0..len {
                    at -= 1;
                    out[at] = out[at + dist];
                }
            }
        }
    }
    if at != lower {
        return Err(Error::Lz("output size disagrees with the stream"));
    }
    Ok(out)
}

/// Encode `data` as one compressed part with a footer and no raw prefix.
///
/// # Errors
///
/// The result would not be smaller than the input, or does not fit the
/// 24-bit footer length.
pub fn compress(data: &[u8]) -> Result<Vec<u8>> {
    let n = data.len();
    let mut head = vec![u32::MAX; 1 << 16];
    let mut prev = vec![u32::MAX; n + 1];
    let key = |p: usize| -> usize {
        ((usize::from(data[p - 3]) * 0x9E5)
            ^ (usize::from(data[p - 2]) * 0x3B1)
            ^ usize::from(data[p - 1]))
            & 0xFFFF
    };
    let insert = |p: usize, head: &mut [u32], prev: &mut [u32]| {
        if p >= MIN_MATCH {
            let k = key(p);
            prev[p] = head[k];
            head[k] = p as u32;
        }
    };
    let mut stream = Vec::new();
    let mut group = Vec::new();
    let mut flags = 0u8;
    let mut count = 0;
    let mut pos = n;
    while pos > 0 {
        let mut best = (0usize, 0usize);
        if pos >= MIN_MATCH {
            let mut cand = head[key(pos)];
            let mut depth = 0;
            while cand != u32::MAX && depth < 64 {
                let c = cand as usize;
                let dist = c - pos;
                if dist > MAX_DISTANCE {
                    break;
                }
                if dist >= MIN_MATCH {
                    let mut len = 0;
                    while len < MAX_MATCH
                        && len < pos
                        && data[pos - 1 - len] == data[pos - 1 - len + dist]
                    {
                        len += 1;
                    }
                    if len > best.0 {
                        best = (len, dist);
                    }
                }
                cand = prev[c];
                depth += 1;
            }
        }
        if best.0 >= MIN_MATCH {
            flags |= 0x80 >> count;
            let (len, dist) = best;
            group.push((((len - MIN_MATCH) << 4) | ((dist - MIN_MATCH) >> 8)) as u8);
            group.push(((dist - MIN_MATCH) & 0xFF) as u8);
            for _ in 0..len {
                insert(pos, &mut head, &mut prev);
                pos -= 1;
            }
        } else {
            group.push(data[pos - 1]);
            insert(pos, &mut head, &mut prev);
            pos -= 1;
        }
        count += 1;
        if count == 8 {
            stream.push(flags);
            stream.append(&mut group);
            flags = 0;
            count = 0;
        }
    }
    if count > 0 {
        stream.push(flags);
        stream.append(&mut group);
    }
    stream.reverse();
    let comp = stream.len() + FOOTER;
    if comp >= n || comp >= 1 << 24 {
        return Err(Error::Lz("data does not compress"));
    }
    let extra = n as i64 - comp as i64;
    stream.extend_from_slice(&((8u32 << 24) | comp as u32).to_le_bytes());
    stream.extend_from_slice(&(extra as i32).to_le_bytes());
    Ok(stream)
}
