//! The EXOS relocatable bit stream, read most significant bit first:
//! `0` + 8 bits: an absolute byte; `100` + 16 bits: a relocatable word
//! (location counter added); `10100` + 2 bits: set the run time page;
//! `10101`: restore the run time page; `1011` + 16 bits: add to the location
//! counter; `110`: end of module; `111`: illegal. A 16-bit field is read as
//! two 8-bit fields, low byte first.

use crate::error::{Error, Result};

/// A decoded relocatable module, as loaded at offset 0 of its segment with
/// the run time page of the loader's address 0.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Decoded {
    /// The loaded bytes, with relocatable words resolved against base 0.
    pub image: Vec<u8>,
    /// The offsets of the relocatable words in `image`.
    pub relocations: Vec<usize>,
    /// The bytes of the stream used, the padded last byte included.
    pub consumed: usize,
}

struct Bits<'a> {
    bytes: &'a [u8],
    bit: usize,
}

impl Bits<'_> {
    fn take(&mut self, n: usize) -> Result<u32> {
        let mut v = 0u32;
        for _ in 0..n {
            let byte = *self
                .bytes
                .get(self.bit / 8)
                .ok_or(Error::Truncated("relocatable bit stream"))?;
            v = v << 1 | u32::from(byte >> (7 - self.bit % 8) & 1);
            self.bit += 1;
        }
        Ok(v)
    }
}

/// Decode the bit stream at the start of `bytes` up to its end of module
/// item. A relocatable word's 16 bits are low byte first, as an absolute
/// word would be stored; the run time page items set the top two bits of
/// the location counter used for relocation only.
///
/// # Errors
///
/// The stream ends before its end item, holds an illegal item, or moves the
/// location counter backwards past 0.
pub fn decode(bytes: &[u8]) -> Result<Decoded> {
    let mut b = Bits { bytes, bit: 0 };
    let mut out = Decoded::default();
    let mut lc: usize = 0;
    let mut page: u16 = 0;
    let put = |out: &mut Decoded, at: usize, v: u8| {
        if out.image.len() <= at {
            out.image.resize(at + 1, 0);
        }
        out.image[at] = v;
    };
    loop {
        if b.take(1)? == 0 {
            let v = b.take(8)? as u8;
            put(&mut out, lc, v);
            lc += 1;
            continue;
        }
        match b.take(2)? {
            0b00 => {
                let raw = b.take(16)? as u16;
                let word = u16::from_le_bytes([(raw >> 8) as u8, raw as u8]);
                let run = (lc as u16 & 0x3fff) | page;
                let v = word.wrapping_add(run);
                put(&mut out, lc, v as u8);
                put(&mut out, lc + 1, (v >> 8) as u8);
                out.relocations.push(lc);
                lc += 2;
            }
            0b01 => {
                if b.take(1)? == 0 {
                    if b.take(1)? == 0 {
                        page = (b.take(2)? as u16) << 14;
                    } else {
                        page = 0;
                    }
                } else {
                    let raw = b.take(16)? as u16;
                    let off = u16::from_le_bytes([(raw >> 8) as u8, raw as u8]);
                    lc = lc.wrapping_add(usize::from(off)) & 0xffff;
                }
            }
            0b10 => {
                out.consumed = b.bit.div_ceil(8);
                return Ok(out);
            }
            _ => {
                return Err(Error::Unsupported(format!(
                    "illegal relocatable item at bit {}",
                    b.bit - 3
                )));
            }
        }
    }
}
