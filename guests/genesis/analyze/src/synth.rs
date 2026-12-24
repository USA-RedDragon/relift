//! Synthetic cartridges for tests: a header from
//! `relift_genesis_formats::synth`, every vector at a halt stub, and code
//! words placed at chosen addresses. Never game data.

use relift_genesis_formats::synth::{Spec, rom};

/// The address of the default handler: `bra.s *`.
pub const STUB: u32 = 0x200;

/// A cartridge being built.
#[derive(Clone, Debug)]
pub struct Cart {
    /// The bytes.
    pub bytes: Vec<u8>,
}

impl Cart {
    /// A 64 KiB cartridge whose vectors all point at [`STUB`], with the
    /// stack at `$FFFE00` and the filler of the formats crate elsewhere.
    #[must_use]
    pub fn new() -> Cart {
        Cart::sized(0x1_0000)
    }

    /// As [`Cart::new`] with `len` bytes.
    #[must_use]
    pub fn sized(len: usize) -> Cart {
        let mut c = Cart {
            bytes: rom(&Spec {
                len,
                checksum: false,
                ..Spec::default()
            }),
        };
        c.long(0, 0xFF_FE00);
        for v in 1..64 {
            c.long(v * 4, STUB);
        }
        c.words(STUB, &[0x60FE]);
        c
    }

    /// Sets vector `v` to `target`.
    pub fn vector(&mut self, v: u32, target: u32) -> &mut Cart {
        self.long(v * 4, target)
    }

    /// Writes the big-endian `words` at `at`.
    pub fn words(&mut self, at: u32, words: &[u16]) -> &mut Cart {
        for (k, w) in words.iter().enumerate() {
            let a = at as usize + 2 * k;
            self.bytes[a..a + 2].copy_from_slice(&w.to_be_bytes());
        }
        self
    }

    /// Writes the long `v` at `at`.
    pub fn long(&mut self, at: u32, v: u32) -> &mut Cart {
        let a = at as usize;
        self.bytes[a..a + 4].copy_from_slice(&v.to_be_bytes());
        self
    }

    /// Writes `b` at `at`.
    pub fn raw(&mut self, at: u32, b: &[u8]) -> &mut Cart {
        let a = at as usize;
        self.bytes[a..a + b.len()].copy_from_slice(b);
        self
    }
}

impl Default for Cart {
    fn default() -> Cart {
        Cart::new()
    }
}

/// The two words of a long.
#[must_use]
pub fn hl(v: u32) -> [u16; 2] {
    [(v >> 16) as u16, v as u16]
}
