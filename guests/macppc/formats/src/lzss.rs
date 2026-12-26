//! The LZSS compression of New World ROM parcels (Okumura's 1989 scheme):
//! a 4096-byte ring buffer filled with spaces, writing from 4078; each flag
//! byte governs eight items, least significant bit first, a set bit a
//! literal byte and a clear bit a two-byte reference of a 12-bit position
//! and a 4-bit length plus 3. A reference cut off by the end of the data
//! ends it.

use crate::error::{Error, Result};

const N: usize = 0x1000;
const F: usize = 18;

struct Ring {
    buf: [u8; N],
    at: usize,
    out: Vec<u8>,
    limit: usize,
}

impl Ring {
    fn push(&mut self, c: u8) -> Result<()> {
        if self.out.len() >= self.limit {
            return Err(Error::Malformed(format!(
                "LZSS data unpacks past {} bytes",
                self.limit
            )));
        }
        self.buf[self.at] = c;
        self.at = (self.at + 1) % N;
        self.out.push(c);
        Ok(())
    }
}

/// Decompress `packed`, failing once the output passes `limit` bytes.
///
/// # Errors
///
/// The output would be longer than `limit`.
pub fn decompress(packed: &[u8], limit: usize) -> Result<Vec<u8>> {
    let mut ring = Ring {
        buf: [b' '; N],
        at: N - F,
        out: Vec::new(),
        limit,
    };
    let mut i = 0;
    while i < packed.len() {
        let flags = packed[i];
        i += 1;
        for bit in 0..8 {
            if i >= packed.len() {
                break;
            }
            if (flags >> bit) & 1 == 1 {
                ring.push(packed[i])?;
                i += 1;
            } else {
                if i + 1 >= packed.len() {
                    return Ok(ring.out);
                }
                let (b1, b2) = (usize::from(packed[i]), usize::from(packed[i + 1]));
                i += 2;
                let at = ((b2 << 4) & 0xF00) | b1;
                for k in 0..(b2 & 0x0F) + 3 {
                    let c = ring.buf[(at + k) % N];
                    ring.push(c)?;
                }
            }
        }
    }
    Ok(ring.out)
}
