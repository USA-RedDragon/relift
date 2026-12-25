//! Synthetic cartridge images for tests and tools; never game data.

use crate::header::{END, MAKER, SLOT, START, VECTORS};

/// What a synthetic image looks like.
#[derive(Clone, Debug)]
pub struct Spec {
    /// The image length.
    pub len: usize,
    /// The two marker bytes.
    pub marker: [u8; 2],
    /// Write no maker string.
    pub no_maker: bool,
    /// The game code, at most 4 bytes.
    pub code: String,
    /// The title, at most 12 bytes.
    pub title: String,
    /// The slot contents: `None` writes a `JRL` to `$21D0` in every slot.
    pub vectors: Option<Vec<[u8; 6]>>,
}

impl Default for Spec {
    fn default() -> Spec {
        Spec {
            len: 64 * 1024,
            marker: *b"MN",
            no_maker: false,
            code: "SYNT".to_string(),
            title: "SYNTH TEST".to_string(),
            vectors: None,
        }
    }
}

/// The bytes of `LD NB,#0` then `JRL` from the slot at `slot` to `target`.
#[must_use]
pub fn jump(slot: u32, target: u32) -> [u8; 6] {
    let rel = target.wrapping_sub(slot + 5) as u16;
    let [lo, hi] = rel.to_le_bytes();
    [0xCE, 0xC4, 0x00, 0xF3, lo, hi]
}

/// Build an image from `spec`; the filler outside the header is a pattern.
#[must_use]
pub fn rom(spec: &Spec) -> Vec<u8> {
    let mut r: Vec<u8> = (0..spec.len).map(|i| (i % 251) as u8).collect();
    if r.len() < END as usize {
        return r;
    }
    let s = START as usize;
    r[s..END as usize].fill(0);
    r[s..s + 2].copy_from_slice(&spec.marker);
    for i in 0..VECTORS.len() {
        let addr = START + 2 + SLOT * i as u32;
        let v = match &spec.vectors {
            Some(v) => v[i],
            None => jump(addr, END),
        };
        r[addr as usize..addr as usize + 6].copy_from_slice(&v);
    }
    if !spec.no_maker {
        r[0x21A4..0x21AC].copy_from_slice(&MAKER);
    }
    let c = spec.code.as_bytes();
    r[0x21AC..0x21AC + c.len().min(4)].copy_from_slice(&c[..c.len().min(4)]);
    let t = spec.title.as_bytes();
    r[0x21B0..0x21B0 + t.len().min(12)].copy_from_slice(&t[..t.len().min(12)]);
    r[0x21BC..0x21BE].copy_from_slice(b"2P");
    r
}
