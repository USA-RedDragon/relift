//! The TerraOnion `.neo` container.
//!
//! A 4096-byte header (`NEO\x01`, the sizes of P, S, M1, V1, V2 and C,
//! year, genre, screenshot, NGH, name, manufacturer) followed by the data
//! in that order. The C data is stored already interleaved.

use crate::error::{Error, Result};
use crate::set::{Declared, Set, Source};

/// Where the data starts.
pub const DATA_AT: usize = 4096;
/// The magic.
pub const MAGIC: [u8; 4] = *b"NEO\x01";

/// The decoded header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct NeoHeader {
    /// Size of the P ROM.
    pub p: u32,
    /// Size of the S ROM.
    pub s: u32,
    /// Size of the M1 ROM.
    pub m1: u32,
    /// Size of the V1 ROM.
    pub v1: u32,
    /// Size of the V2 ROM (0 when V1 holds all the voice data).
    pub v2: u32,
    /// Size of the interleaved C ROM.
    pub c: u32,
    /// Release year.
    pub year: u16,
    /// Genre code.
    pub genre: u32,
    /// Screenshot number.
    pub screenshot: u32,
    /// NGH number.
    pub ngh: u32,
    /// The game name.
    pub name: String,
    /// The manufacturer.
    pub manufacturer: String,
}

fn text(b: &[u8]) -> String {
    let end = b.iter().position(|&x| x == 0).unwrap_or(b.len());
    String::from_utf8_lossy(&b[..end]).trim().to_string()
}

impl NeoHeader {
    /// Decode the header of `image`.
    ///
    /// # Errors
    ///
    /// The magic is wrong or the data is shorter than the header and the
    /// sizes it names.
    pub fn parse(image: &[u8]) -> Result<NeoHeader> {
        if image.len() < 4 || image[..4] != MAGIC {
            return Err(Error::BadMagic);
        }
        if image.len() < DATA_AT {
            return Err(Error::Truncated("header"));
        }
        let u32_at =
            |o: usize| u32::from_le_bytes([image[o], image[o + 1], image[o + 2], image[o + 3]]);
        let h = NeoHeader {
            p: u32_at(4),
            s: u32_at(8),
            m1: u32_at(12),
            v1: u32_at(16),
            v2: u32_at(20),
            c: u32_at(24),
            year: u16::from_le_bytes([image[28], image[29]]),
            genre: u32_at(30),
            screenshot: u32_at(34),
            ngh: u32_at(38),
            name: text(&image[42..75]),
            manufacturer: text(&image[75..92]),
        };
        let total: u64 = [h.p, h.s, h.m1, h.v1, h.v2, h.c]
            .iter()
            .map(|&n| u64::from(n))
            .sum();
        if (image.len() as u64) < DATA_AT as u64 + total {
            return Err(Error::Truncated("data"));
        }
        Ok(h)
    }

    /// Parse `image` and assemble the set, refusing it when it is not
    /// decrypted data.
    ///
    /// # Errors
    ///
    /// The container is malformed or the set is refused.
    pub fn set(image: &[u8]) -> Result<(NeoHeader, Set)> {
        let h = NeoHeader::parse(image)?;
        let mut at = DATA_AT;
        let mut take = |n: u32| {
            let v = image[at..at + n as usize].to_vec();
            at += n as usize;
            v
        };
        let p = take(h.p);
        let s = take(h.s);
        let m1 = take(h.m1);
        let mut v = vec![take(h.v1)];
        if h.v2 != 0 {
            v.push(take(h.v2));
        }
        let c = take(h.c);
        if h.c % 2 != 0 {
            return Err(Error::BadSize(format!("C ROM of {} bytes is odd", h.c)));
        }
        let set = Set::build(Source::Neo, p, None, s, m1, v, c, &Declared::default())?;
        Ok((h, set))
    }
}
