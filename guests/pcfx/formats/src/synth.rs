//! Synthetic discs for tests and tools; never game data.

use crate::boot::ID;
use crate::disc::USER;

/// What a synthetic boot record holds.
#[derive(Clone, Debug)]
pub struct Spec {
    /// The title bytes (Shift-JIS), at most 32.
    pub title: Vec<u8>,
    /// The program bytes, padded to whole sectors.
    pub program: Vec<u8>,
    /// The program's first sector in the track.
    pub sector: u32,
    /// The load address.
    pub load: u32,
    /// The entry address.
    pub entry: u32,
    /// The maker id.
    pub maker_id: [u8; 4],
    /// The version.
    pub version: u16,
    /// Sectors after the program (the track's tail).
    pub tail: usize,
}

impl Default for Spec {
    fn default() -> Spec {
        Spec {
            title: b"SYNTH TEST".to_vec(),
            program: (0..3000u32).map(|i| (i % 249) as u8).collect(),
            sector: 2,
            load: 0x8000,
            entry: 0x8000,
            maker_id: *b"ZZ\0\0",
            version: 0x0100,
            tail: 4,
        }
    }
}

/// The cooked (2048-byte sector) data track of `spec`.
#[must_use]
pub fn track(spec: &Spec) -> Vec<u8> {
    let prog = spec.program.len().div_ceil(USER);
    let total = spec.sector as usize + prog + spec.tail;
    let mut d = vec![0u8; total * USER];
    d[..ID.len()].copy_from_slice(ID);
    d[ID.len()] = b' ';
    let r = &mut d[USER..2 * USER];
    let n = spec.title.len().min(32);
    r[..n].copy_from_slice(&spec.title[..n]);
    r[0x20..0x24].copy_from_slice(&spec.sector.to_le_bytes());
    r[0x24..0x28].copy_from_slice(&(prog as u32).to_le_bytes());
    r[0x28..0x2C].copy_from_slice(&spec.load.to_le_bytes());
    r[0x2C..0x30].copy_from_slice(&spec.entry.to_le_bytes());
    r[0x30..0x34].copy_from_slice(&spec.maker_id);
    r[0x34..0x34 + 5].copy_from_slice(b"synth");
    r[0x74..0x76].copy_from_slice(&spec.version.to_le_bytes());
    r[0x76..0x78].copy_from_slice(&1u16.to_le_bytes());
    r[0x78..0x80].copy_from_slice(b"20261225");
    let at = spec.sector as usize * USER;
    d[at..at + spec.program.len()].copy_from_slice(&spec.program);
    d
}

const SYNC: [u8; 12] = [0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0];

fn msf(lba: u32) -> [u8; 3] {
    let f = lba + 150;
    let bcd = |v: u32| (((v / 10) << 4) | (v % 10)) as u8;
    [bcd(f / 4500), bcd(f / 75 % 60), bcd(f % 75)]
}

/// Raw 2352-byte Mode 1 sectors of a cooked track that starts at `lba`.
#[must_use]
pub fn raw(cooked: &[u8], lba: u32) -> Vec<u8> {
    let mut out = Vec::with_capacity(cooked.len() / USER * 2352);
    for (i, sec) in cooked.chunks(USER).enumerate() {
        let mut s = vec![0u8; 2352];
        s[..12].copy_from_slice(&SYNC);
        s[12..15].copy_from_slice(&msf(lba + i as u32));
        s[15] = 1;
        s[16..16 + sec.len()].copy_from_slice(sec);
        out.extend(s);
    }
    out
}

/// `sectors` of invented CD-DA samples, distinct per `seed`.
#[must_use]
pub fn audio(sectors: usize, seed: u8) -> Vec<u8> {
    (0..sectors * 2352)
        .map(|i| (i as u8).wrapping_mul(7).wrapping_add(seed))
        .collect()
}
