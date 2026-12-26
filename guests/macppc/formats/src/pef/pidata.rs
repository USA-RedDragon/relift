//! Pattern-initialized data: the small program a `patternInitData` section
//! holds, which builds the section's initialized bytes.
//!
//! Each instruction is one byte, an opcode in the top three bits and a
//! five-bit count; a count of zero means the count follows as an argument.
//! An argument is big-endian base 128: seven bits per byte, the high bit set
//! on every byte but the last.

use crate::error::{Error, Result};

/// One pattern instruction. Data is given as a range of the packed bytes.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Op {
    /// 0: `count` zero bytes.
    Zero {
        /// Bytes written.
        count: usize,
    },
    /// 1: copy the next `len` bytes.
    BlockCopy {
        /// Where the bytes start in the packed data.
        at: usize,
        /// How many.
        len: usize,
    },
    /// 2: the next `len` bytes, `repeat` times (stored as `repeat - 1`).
    RepeatedBlock {
        /// Where the block starts in the packed data.
        at: usize,
        /// Block size.
        len: usize,
        /// How many times it is written.
        repeat: usize,
    },
    /// 3: `common` bytes then `custom` bytes, `repeat` times, then `common`
    /// once more; the common bytes come first in the data, then each
    /// custom part.
    InterleaveBlockCopy {
        /// Where the common bytes start.
        at: usize,
        /// Common pattern size.
        common: usize,
        /// Custom part size.
        custom: usize,
        /// Number of custom parts.
        repeat: usize,
    },
    /// 4: as 3 with a common pattern of zeros, which is not in the data.
    InterleaveZero {
        /// Where the first custom part starts.
        at: usize,
        /// Zero run size.
        common: usize,
        /// Custom part size.
        custom: usize,
        /// Number of custom parts.
        repeat: usize,
    },
}

impl Op {
    /// The spec's name.
    pub fn name(&self) -> &'static str {
        match self {
            Op::Zero { .. } => "zero",
            Op::BlockCopy { .. } => "blockCopy",
            Op::RepeatedBlock { .. } => "repeatedBlock",
            Op::InterleaveBlockCopy { .. } => "interleaveRepeatBlockWithBlockCopy",
            Op::InterleaveZero { .. } => "interleaveRepeatBlockWithZero",
        }
    }

    /// The bytes it writes.
    pub fn output_len(&self) -> usize {
        match *self {
            Op::Zero { count } => count,
            Op::BlockCopy { len, .. } => len,
            Op::RepeatedBlock { len, repeat, .. } => len.saturating_mul(repeat),
            Op::InterleaveBlockCopy {
                common,
                custom,
                repeat,
                ..
            }
            | Op::InterleaveZero {
                common,
                custom,
                repeat,
                ..
            } => common
                .saturating_add(custom)
                .saturating_mul(repeat)
                .saturating_add(common),
        }
    }
}

struct Reader<'a> {
    b: &'a [u8],
    at: usize,
}

impl Reader<'_> {
    fn byte(&mut self) -> Result<u8> {
        let v = *self
            .b
            .get(self.at)
            .ok_or(Error::Truncated("pattern data instruction"))?;
        self.at += 1;
        Ok(v)
    }

    fn arg(&mut self) -> Result<usize> {
        let mut v: usize = 0;
        for _ in 0..5 {
            let c = self.byte()?;
            v = (v << 7) | usize::from(c & 0x7F);
            if c & 0x80 == 0 {
                return Ok(v);
            }
        }
        Err(Error::Malformed(
            "pattern data argument longer than five bytes".into(),
        ))
    }

    fn skip(&mut self, len: usize) -> Result<usize> {
        let at = self.at;
        let end = at
            .checked_add(len)
            .filter(|&e| e <= self.b.len())
            .ok_or(Error::Truncated("pattern data bytes"))?;
        self.at = end;
        Ok(at)
    }
}

/// Decode the whole pattern program.
///
/// # Errors
///
/// An opcode is 5, 6 or 7, or the program ends inside an instruction.
pub fn decode(packed: &[u8]) -> Result<Vec<Op>> {
    let mut r = Reader { b: packed, at: 0 };
    let mut ops = Vec::new();
    while r.at < packed.len() {
        let first = r.byte()?;
        let opcode = first >> 5;
        let count = match usize::from(first & 0x1F) {
            0 => r.arg()?,
            n => n,
        };
        let op = match opcode {
            0 => Op::Zero { count },
            1 => Op::BlockCopy {
                at: r.skip(count)?,
                len: count,
            },
            2 => {
                let repeat = r.arg()?.saturating_add(1);
                Op::RepeatedBlock {
                    at: r.skip(count)?,
                    len: count,
                    repeat,
                }
            }
            3 | 4 => {
                let custom = r.arg()?;
                let repeat = r.arg()?;
                let common_bytes = if opcode == 3 { count } else { 0 };
                let data = custom
                    .checked_mul(repeat)
                    .and_then(|c| c.checked_add(common_bytes))
                    .ok_or_else(|| Error::Malformed("pattern data size overflows".into()))?;
                let at = r.skip(data)?;
                if opcode == 3 {
                    Op::InterleaveBlockCopy {
                        at,
                        common: count,
                        custom,
                        repeat,
                    }
                } else {
                    Op::InterleaveZero {
                        at,
                        common: count,
                        custom,
                        repeat,
                    }
                }
            }
            n => {
                return Err(Error::Unsupported(format!(
                    "pattern data opcode {n} at byte {}",
                    r.at - 1
                )));
            }
        };
        ops.push(op);
    }
    Ok(ops)
}

/// Run the pattern program and return the bytes it builds, which must not
/// exceed `limit` (the section's `unpackedSize`).
///
/// # Errors
///
/// The program is malformed or builds more than `limit` bytes.
pub fn unpack(packed: &[u8], limit: usize) -> Result<Vec<u8>> {
    let ops = decode(packed)?;
    let total = ops
        .iter()
        .try_fold(0usize, |t, op| t.checked_add(op.output_len()));
    match total {
        Some(t) if t <= limit => {}
        _ => {
            return Err(Error::Malformed(format!(
                "pattern data builds more than unpackedSize {limit}"
            )));
        }
    }
    let mut out = Vec::with_capacity(limit);
    for op in &ops {
        match *op {
            Op::Zero { count } => out.resize(out.len() + count, 0),
            Op::BlockCopy { at, len } => out.extend_from_slice(&packed[at..at + len]),
            Op::RepeatedBlock { at, len, repeat } => {
                for _ in 0..repeat {
                    out.extend_from_slice(&packed[at..at + len]);
                }
            }
            Op::InterleaveBlockCopy {
                at,
                common,
                custom,
                repeat,
            } => {
                let pattern = &packed[at..at + common];
                let mut part = at + common;
                for _ in 0..repeat {
                    out.extend_from_slice(pattern);
                    out.extend_from_slice(&packed[part..part + custom]);
                    part += custom;
                }
                out.extend_from_slice(pattern);
            }
            Op::InterleaveZero {
                at,
                common,
                custom,
                repeat,
            } => {
                let mut part = at;
                for _ in 0..repeat {
                    out.resize(out.len() + common, 0);
                    out.extend_from_slice(&packed[part..part + custom]);
                    part += custom;
                }
                out.resize(out.len() + common, 0);
            }
        }
    }
    Ok(out)
}
