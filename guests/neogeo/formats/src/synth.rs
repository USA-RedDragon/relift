//! Synthetic sets and discs for tests and tools; never game data.

use crate::neo::{DATA_AT, MAGIC};
use crate::porder::{SIGNATURE, SIGNATURE_AT, swap_words};

/// What a synthetic set looks like.
#[derive(Clone, Debug)]
pub struct Spec {
    /// P ROM length, at least 0x200.
    pub p: usize,
    /// S ROM length.
    pub s: usize,
    /// M1 ROM length.
    pub m1: usize,
    /// V ROM lengths.
    pub v: Vec<usize>,
    /// Length of each of the two ROMs of every C pair.
    pub c_pairs: Vec<usize>,
    /// Store the P ROM with its words swapped.
    pub swapped: bool,
    /// Leave the `NEO-GEO` signature out of the P ROM.
    pub no_signature: bool,
    /// The NGH word of the P ROM.
    pub ngh: u16,
    /// The game name of a `.neo` header.
    pub name: String,
    /// The manufacturer of a `.neo` header.
    pub manufacturer: String,
    /// The year of a `.neo` header.
    pub year: u16,
}

impl Default for Spec {
    fn default() -> Spec {
        Spec {
            p: 0x400,
            s: 0x80,
            m1: 0x100,
            v: vec![0x200],
            c_pairs: vec![0x100],
            swapped: false,
            no_signature: false,
            ngh: 0x1234,
            name: "Synth Test".to_string(),
            manufacturer: "Synth Maker".to_string(),
            year: 1994,
        }
    }
}

fn pattern(len: usize, seed: u8) -> Vec<u8> {
    (0..len)
        .map(|i| (i % 251) as u8 ^ seed.wrapping_mul(37))
        .collect()
}

/// The P ROM of `spec`, in its stored byte order.
#[must_use]
pub fn p_rom(spec: &Spec) -> Vec<u8> {
    let mut p = pattern(spec.p, 1);
    p[0..4].copy_from_slice(&0x0010_F300u32.to_be_bytes());
    p[4..8].copy_from_slice(&0x00C0_0402u32.to_be_bytes());
    if spec.no_signature {
        p[SIGNATURE_AT..SIGNATURE_AT + 7].fill(0);
    } else {
        p[SIGNATURE_AT..SIGNATURE_AT + 7].copy_from_slice(&SIGNATURE);
    }
    p[0x108..0x10A].copy_from_slice(&spec.ngh.to_be_bytes());
    if spec.swapped { swap_words(&p) } else { p }
}

/// The loose files of `spec` as (name, bytes): `p1.rom`, `s1.rom`,
/// `m1.rom`, `v1.rom`..., `c1.rom`....
#[must_use]
pub fn loose(spec: &Spec) -> Vec<(String, Vec<u8>)> {
    let mut f = vec![("p1.rom".to_string(), p_rom(spec))];
    if spec.s != 0 {
        f.push(("s1.rom".to_string(), pattern(spec.s, 2)));
    }
    if spec.m1 != 0 {
        f.push(("m1.rom".to_string(), pattern(spec.m1, 3)));
    }
    for (i, &n) in spec.v.iter().enumerate() {
        f.push((format!("v{}.rom", i + 1), pattern(n, 4 + i as u8)));
    }
    for (i, &n) in spec.c_pairs.iter().enumerate() {
        f.push((format!("c{}.rom", 2 * i + 1), pattern(n, 20 + 2 * i as u8)));
        f.push((format!("c{}.rom", 2 * i + 2), pattern(n, 21 + 2 * i as u8)));
    }
    f
}

/// A `.neo` container of `spec`.
#[must_use]
pub fn neo(spec: &Spec) -> Vec<u8> {
    let files = loose(spec);
    let part = |prefix: &str| -> Vec<u8> {
        files
            .iter()
            .filter(|(n, _)| n.starts_with(prefix))
            .flat_map(|(_, b)| b.clone())
            .collect()
    };
    let p = part("p");
    let s = part("s");
    let m1 = part("m");
    let v1 = files
        .iter()
        .find(|(n, _)| n == "v1.rom")
        .map_or_else(Vec::new, |(_, b)| b.clone());
    let v2: Vec<u8> = files
        .iter()
        .filter(|(n, _)| n.starts_with('v') && n != "v1.rom")
        .flat_map(|(_, b)| b.clone())
        .collect();
    let cs: Vec<&[u8]> = files
        .iter()
        .filter(|(n, _)| n.starts_with('c'))
        .map(|(_, b)| b.as_slice())
        .collect();
    let c = crate::set::interleave(&cs).unwrap_or_default();
    let mut out = vec![0u8; DATA_AT];
    out[..4].copy_from_slice(&MAGIC);
    for (i, part) in [&p, &s, &m1, &v1, &v2, &c].iter().enumerate() {
        out[4 + 4 * i..8 + 4 * i].copy_from_slice(&(part.len() as u32).to_le_bytes());
    }
    out[28..30].copy_from_slice(&spec.year.to_le_bytes());
    out[30..34].copy_from_slice(&2u32.to_le_bytes());
    out[34..38].copy_from_slice(&7u32.to_le_bytes());
    out[38..42].copy_from_slice(&u32::from(spec.ngh).to_le_bytes());
    let n = spec.name.len().min(32);
    out[42..42 + n].copy_from_slice(&spec.name.as_bytes()[..n]);
    let m = spec.manufacturer.len().min(16);
    out[75..75 + m].copy_from_slice(&spec.manufacturer.as_bytes()[..m]);
    for part in [&p, &s, &m1, &v1, &v2, &c] {
        out.extend_from_slice(part);
    }
    out
}

/// The `IPL.TXT` bytes of `lines` (`name,bank,offset`), CR LF each, ended
/// by `0x1A`.
#[must_use]
pub fn ipl_txt(lines: &[&str]) -> Vec<u8> {
    let mut v = Vec::new();
    for l in lines {
        v.extend_from_slice(l.as_bytes());
        v.extend_from_slice(b"\r\n");
    }
    v.push(0x1A);
    v
}

fn dir_record(name: &[u8], lba: u32, size: u32, dir: bool) -> Vec<u8> {
    let mut len = 33 + name.len();
    len += len % 2;
    let mut r = vec![0u8; len];
    r[0] = len as u8;
    r[2..6].copy_from_slice(&lba.to_le_bytes());
    r[6..10].copy_from_slice(&lba.to_be_bytes());
    r[10..14].copy_from_slice(&size.to_le_bytes());
    r[14..18].copy_from_slice(&size.to_be_bytes());
    r[25] = if dir { 2 } else { 0 };
    r[32] = name.len() as u8;
    r[33..33 + name.len()].copy_from_slice(name);
    r
}

/// A single-track MODE1/2352 disc image holding `files` (name, bytes) in
/// the root directory, and the cue sheet for it named `disc.bin`. The
/// files go from sector 18 on, in order.
#[must_use]
pub fn disc(files: &[(&str, &[u8])]) -> (String, Vec<u8>) {
    let mut sectors: Vec<[u8; 2048]> = vec![[0; 2048]; 18];
    let mut records = vec![
        dir_record(&[0], 17, 2048, true),
        dir_record(&[1], 17, 2048, true),
    ];
    let mut next = 18u32;
    let mut data: Vec<Vec<u8>> = Vec::new();
    for (name, bytes) in files {
        records.push(dir_record(
            format!("{name};1").as_bytes(),
            next,
            bytes.len() as u32,
            false,
        ));
        data.push(bytes.to_vec());
        next += bytes.len().div_ceil(2048).max(1) as u32;
    }
    let pvd = &mut sectors[16];
    pvd[0] = 1;
    pvd[1..6].copy_from_slice(b"CD001");
    pvd[6] = 1;
    pvd[156..156 + 34].copy_from_slice(&{
        let mut r = dir_record(&[0], 17, 2048, true);
        r.resize(34, 0);
        r
    });
    let dir: Vec<u8> = records.concat();
    sectors[17][..dir.len()].copy_from_slice(&dir);
    for d in data {
        for chunk in d.chunks(2048).chain(d.is_empty().then_some(&[][..])) {
            let mut s = [0u8; 2048];
            s[..chunk.len()].copy_from_slice(chunk);
            sectors.push(s);
        }
    }
    let mut bin = Vec::new();
    for (i, s) in sectors.iter().enumerate() {
        let mut raw = vec![0u8; 16];
        raw[1..11].fill(0xFF);
        raw[12..15].copy_from_slice(&[0, 2, (i % 75) as u8]);
        raw[15] = 1;
        raw.extend_from_slice(s);
        raw.resize(2352, 0);
        bin.extend_from_slice(&raw);
    }
    let cue = "FILE \"disc.bin\" BINARY\r\n  TRACK 01 MODE1/2352\r\n    INDEX 01 00:00:00\r\n"
        .to_string();
    (cue, bin)
}
