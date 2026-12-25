//! The `data 0` resource: the initial values of the globals in the A5 world.
//! It starts with a 32-bit offset (of the code 1 cross-reference section),
//! then three initialiser blocks, each a signed A5 offset and a compressed
//! stream ended by a zero byte, then the cross-reference (relocation)
//! sections, kept as bytes: their layout is not public.
//!
//! The stream is a run-length code. Each run starts with a byte:
//!
//! | byte | expands to |
//! |---|---|
//! | `0x80 + n`, then n+1 bytes | the n+1 bytes |
//! | `0x40 + n` | n+1 zero bytes |
//! | `0x20 + n`, then b | n+2 copies of b |
//! | `0x10 + n` | n+1 bytes 0xFF |
//! | `0x01` b0 b1 | 00 00 00 00 FF FF b0 b1 |
//! | `0x02` b0 b1 b2 | 00 00 00 00 FF b0 b1 b2 |
//! | `0x03` b0 b1 b2 | A9 F0 00 00 b0 b1 00 b2 |
//! | `0x04` b0 b1 b2 b3 | A9 F0 00 b0 b1 b2 00 b3 |
//! | `0x00` | the end of the stream |

use crate::error::{Error, Result};
use crate::header::be32;

/// Number of initialiser blocks.
pub const BLOCKS: usize = 3;

/// One initialiser block.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct InitBlock {
    /// Where the data goes, relative to A5 (globals are below, negative).
    pub a5_offset: i32,
    /// The expanded bytes.
    pub data: Vec<u8>,
    /// The compressed stream as stored, its end byte included.
    pub stream: Vec<u8>,
}

/// The `data 0` resource.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Data0 {
    /// The offset field at the start (of the code 1 cross-references).
    pub code_xref_offset: u32,
    /// The three initialiser blocks.
    pub blocks: Vec<InitBlock>,
    /// The cross-reference sections after the blocks, unparsed.
    pub xrefs: Vec<u8>,
}

fn truncated(field: &'static str) -> Error {
    Error::Truncated {
        resource: "data 0",
        field,
    }
}

/// coverage: palm/formats data0.run.literal data0.run.zero data0.run.repeat data0.run.ff data0.run.1 data0.run.2 data0.run.3 data0.run.4 data0.run.end
///
/// Expand the stream at `b[at..]`; returns the bytes and the offset after
/// the end byte.
///
/// # Errors
///
/// The stream runs past the end or holds a byte that starts no run.
pub fn expand(b: &[u8], mut at: usize) -> Result<(Vec<u8>, usize)> {
    let mut out = Vec::new();
    loop {
        let Some(&c) = b.get(at) else {
            return Err(truncated("compressed stream"));
        };
        let start = at;
        at += 1;
        let mut take = |n: usize| -> Result<&[u8]> {
            let v = b.get(at..at + n).ok_or(truncated("compressed stream"))?;
            at += n;
            Ok(v)
        };
        match c {
            0x00 => return Ok((out, at)),
            0x80..=0xFF => out.extend_from_slice(take(usize::from(c & 0x7F) + 1)?),
            0x40..=0x7F => out.resize(out.len() + usize::from(c & 0x3F) + 1, 0),
            0x20..=0x3F => {
                let v = take(1)?[0];
                out.resize(out.len() + usize::from(c & 0x1F) + 2, v);
            }
            0x10..=0x1F => out.resize(out.len() + usize::from(c & 0x0F) + 1, 0xFF),
            0x01 => {
                let v = take(2)?;
                out.extend_from_slice(&[0, 0, 0, 0, 0xFF, 0xFF, v[0], v[1]]);
            }
            0x02 => {
                let v = take(3)?;
                out.extend_from_slice(&[0, 0, 0, 0, 0xFF, v[0], v[1], v[2]]);
            }
            0x03 => {
                let v = take(3)?;
                out.extend_from_slice(&[0xA9, 0xF0, 0, 0, v[0], v[1], 0, v[2]]);
            }
            0x04 => {
                let v = take(4)?;
                out.extend_from_slice(&[0xA9, 0xF0, 0, v[0], v[1], v[2], 0, v[3]]);
            }
            _ => {
                return Err(Error::BadRun {
                    offset: start,
                    byte: c,
                });
            }
        }
    }
}

/// Compress `data` with literal and zero runs, ending with the end byte.
#[must_use]
pub fn compress(data: &[u8]) -> Vec<u8> {
    let mut out = Vec::new();
    let mut i = 0;
    while i < data.len() {
        let zeros = data[i..].iter().take(64).take_while(|&&b| b == 0).count();
        if zeros >= 2 {
            out.push(0x40 + (zeros - 1) as u8);
            i += zeros;
            continue;
        }
        let mut n = 1;
        while i + n < data.len()
            && n < 128
            && !(data[i + n] == 0 && data.get(i + n + 1) == Some(&0))
        {
            n += 1;
        }
        out.push(0x80 + (n - 1) as u8);
        out.extend_from_slice(&data[i..i + n]);
        i += n;
    }
    out.push(0);
    out
}

impl Data0 {
    /// Read a `data 0` resource.
    ///
    /// coverage: palm/formats data0.blocks data0.xrefs
    ///
    /// # Errors
    ///
    /// It ends inside the offset field, a block's A5 offset or a stream, or
    /// a stream holds a byte that starts no run.
    pub fn parse(b: &[u8]) -> Result<Data0> {
        if b.len() < 4 {
            return Err(truncated("code xref offset"));
        }
        let mut at = 4;
        let mut blocks = Vec::with_capacity(BLOCKS);
        for _ in 0..BLOCKS {
            if at + 4 > b.len() {
                return Err(truncated("A5 offset"));
            }
            let a5_offset = be32(b, at) as i32;
            let (data, end) = expand(b, at + 4)?;
            blocks.push(InitBlock {
                a5_offset,
                data,
                stream: b[at + 4..end].to_vec(),
            });
            at = end;
        }
        Ok(Data0 {
            code_xref_offset: be32(b, 0),
            blocks,
            xrefs: b[at..].to_vec(),
        })
    }

    /// The bytes of the resource.
    #[must_use]
    pub fn to_bytes(&self) -> Vec<u8> {
        let mut o = self.code_xref_offset.to_be_bytes().to_vec();
        for blk in &self.blocks {
            o.extend_from_slice(&blk.a5_offset.to_be_bytes());
            o.extend_from_slice(&blk.stream);
        }
        o.extend_from_slice(&self.xrefs);
        o
    }

    /// A resource whose blocks hold `blocks` (A5 offset, bytes), compressed
    /// with [`compress`], followed by `xrefs`. Fewer than three blocks are
    /// padded with empty blocks at offset 0.
    #[must_use]
    pub fn build(blocks: &[(i32, &[u8])], xrefs: &[u8]) -> Data0 {
        let mut v: Vec<InitBlock> = blocks
            .iter()
            .take(BLOCKS)
            .map(|&(a5_offset, data)| InitBlock {
                a5_offset,
                data: data.to_vec(),
                stream: compress(data),
            })
            .collect();
        while v.len() < BLOCKS {
            v.push(InitBlock {
                a5_offset: 0,
                data: Vec::new(),
                stream: vec![0],
            });
        }
        let len: usize = 4 + v.iter().map(|b| 4 + b.stream.len()).sum::<usize>();
        Data0 {
            code_xref_offset: len as u32,
            blocks: v,
            xrefs: xrefs.to_vec(),
        }
    }

    /// The A5 world image: `below_a5` bytes of globals then `above_a5` bytes
    /// above A5, zero except where a block writes.
    ///
    /// # Errors
    ///
    /// A block falls outside the world.
    pub fn image(&self, below_a5: u32, above_a5: u32) -> Result<Vec<u8>> {
        let len = below_a5 as usize + above_a5 as usize;
        let mut img = vec![0u8; len];
        for blk in &self.blocks {
            if blk.data.is_empty() {
                continue;
            }
            let start = i64::from(below_a5) + i64::from(blk.a5_offset);
            let end = start + blk.data.len() as i64;
            if start < 0 || end > len as i64 {
                return Err(Error::OutsideA5 {
                    a5_offset: blk.a5_offset,
                    len: blk.data.len(),
                });
            }
            img[start as usize..end as usize].copy_from_slice(&blk.data);
        }
        Ok(img)
    }
}
