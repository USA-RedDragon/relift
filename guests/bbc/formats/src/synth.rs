//! Synthetic images for tests and tools; never game data or Acorn ROMs.

use std::io::Write;

use crate::catalogue::{Boot, FILES};
use crate::cfs::SYNC;
use crate::crc16;
use crate::disc::{SECTOR, TRACK};
use crate::uef::MAGIC;

/// A file to put on a synthetic disc.
#[derive(Clone, Debug)]
pub struct DiscFile<'a> {
    /// The directory letter.
    pub dir: char,
    /// The name, up to 7 characters.
    pub name: &'a str,
    /// The load address (18 bits).
    pub load: u32,
    /// The execution address (18 bits).
    pub exec: u32,
    /// Whether it is locked.
    pub locked: bool,
    /// The contents.
    pub data: &'a [u8],
}

/// One side of a DFS disc of `sectors` sectors holding `files`, laid out from
/// sector 2 upward in order (the catalogue lists them last-written first, as
/// DFS does, which is the reverse of their order on disc).
///
/// # Panics
///
/// More than 31 files, or the files do not fit.
#[must_use]
pub fn side(title: &str, boot: Boot, sectors: u32, files: &[DiscFile<'_>]) -> Vec<u8> {
    assert!(files.len() <= FILES, "a DFS catalogue holds 31 files");
    let mut img = vec![0u8; sectors as usize * SECTOR];
    for (i, &b) in title.as_bytes().iter().take(12).enumerate() {
        let at = if i < 8 { i } else { SECTOR + i - 8 };
        img[at] = b;
    }
    img[SECTOR + 4] = 0x01;
    img[SECTOR + 6] = boot.number() << 4;
    let next = write(&mut img, 0, 2, sectors, files);
    assert!(next <= sectors, "the files fit on the side");
    img
}

/// A Watford DFS side: the first 31 files in the Acorn catalogue, the rest in
/// the second catalogue in sectors 2 and 3, the data from sector 4 upward.
///
/// # Panics
///
/// More than 62 files, or the files do not fit.
#[must_use]
pub fn watford(title: &str, boot: Boot, sectors: u32, files: &[DiscFile<'_>]) -> Vec<u8> {
    assert!(files.len() <= 2 * FILES, "Watford DFS holds 62 files");
    let split = files.len().min(FILES);
    let mut img = side(title, boot, sectors, &[]);
    img[2 * SECTOR..2 * SECTOR + 8].copy_from_slice(&[0xAA; 8]);
    let next = write(&mut img, 0, 4, sectors, &files[..split]);
    let next = write(&mut img, 2, next, sectors, &files[split..]);
    assert!(next <= sectors, "the files fit on the side");
    img
}

fn write(img: &mut [u8], cat: usize, first: u32, sectors: u32, files: &[DiscFile<'_>]) -> u32 {
    let (s0, s1) = (cat * SECTOR, (cat + 1) * SECTOR);
    img[s1 + 5] = (files.len() * 8) as u8;
    img[s1 + 6] = (img[s1 + 6] & 0xF0) | ((sectors >> 8) as u8 & 3);
    img[s1 + 7] = sectors as u8;
    let mut starts = Vec::with_capacity(files.len());
    let mut next = first;
    for f in files {
        starts.push(next);
        next += (f.data.len() as u32).div_ceil(SECTOR as u32);
    }
    if next > sectors {
        return next;
    }
    for (slot, (i, f)) in files.iter().enumerate().rev().enumerate() {
        let start = starts[i];
        let at = start as usize * SECTOR;
        img[at..at + f.data.len()].copy_from_slice(f.data);
        let n = 8 + slot * 8;
        let mut name = [b' '; 7];
        for (k, &b) in f.name.as_bytes().iter().take(7).enumerate() {
            name[k] = b;
        }
        img[s0 + n..s0 + n + 7].copy_from_slice(&name);
        img[s0 + n + 7] = (f.dir as u8) | if f.locked { 0x80 } else { 0 };
        let len = f.data.len() as u32;
        let e = s1 + n;
        img[e..e + 2].copy_from_slice(&(f.load as u16).to_le_bytes());
        img[e + 2..e + 4].copy_from_slice(&(f.exec as u16).to_le_bytes());
        img[e + 4..e + 6].copy_from_slice(&(len as u16).to_le_bytes());
        img[e + 6] = (((f.exec >> 16) as u8 & 3) << 6)
            | (((len >> 16) as u8 & 3) << 4)
            | (((f.load >> 16) as u8 & 3) << 2)
            | ((start >> 8) as u8 & 3);
        img[e + 7] = start as u8;
    }
    next
}

/// A DSD image from two sides of whole tracks: the tracks interleaved.
///
/// # Panics
///
/// The sides differ in length or are not whole tracks.
#[must_use]
pub fn dsd(side0: &[u8], side1: &[u8]) -> Vec<u8> {
    assert_eq!(side0.len(), side1.len(), "the sides are the same size");
    assert_eq!(side0.len() % TRACK, 0, "the sides are whole tracks");
    let mut out = Vec::with_capacity(side0.len() * 2);
    for (a, b) in side0.chunks(TRACK).zip(side1.chunks(TRACK)) {
        out.extend_from_slice(a);
        out.extend_from_slice(b);
    }
    out
}

/// The tape bytes of a file written by the cassette filing system in blocks
/// of `block` bytes (256 on a real machine).
///
/// # Panics
///
/// `block` is 0.
#[must_use]
pub fn cfs_file(name: &str, load: u32, exec: u32, data: &[u8], block: usize) -> Vec<u8> {
    assert!(block > 0, "a block holds data");
    let mut out = Vec::new();
    let chunks: Vec<&[u8]> = if data.is_empty() {
        vec![&[]]
    } else {
        data.chunks(block).collect()
    };
    let last = chunks.len() - 1;
    for (i, c) in chunks.iter().enumerate() {
        out.push(SYNC);
        let mut h = Vec::new();
        h.extend_from_slice(name.as_bytes());
        h.push(0);
        h.extend_from_slice(&load.to_le_bytes());
        h.extend_from_slice(&exec.to_le_bytes());
        h.extend_from_slice(&(i as u16).to_le_bytes());
        h.extend_from_slice(&(c.len() as u16).to_le_bytes());
        h.push(if i == last { 0x80 } else { 0 } | if c.is_empty() { 0x40 } else { 0 });
        h.extend_from_slice(&[0; 4]);
        out.extend_from_slice(&h);
        out.extend_from_slice(&crc16(&h).to_be_bytes());
        if !c.is_empty() {
            out.extend_from_slice(c);
            out.extend_from_slice(&crc16(c).to_be_bytes());
        }
    }
    out
}

/// A UEF file of version 0.10 holding `chunks` (id, data).
#[must_use]
pub fn uef(chunks: &[(u16, &[u8])]) -> Vec<u8> {
    let mut out = MAGIC.to_vec();
    out.extend_from_slice(&[10, 0]);
    for (id, data) in chunks {
        out.extend_from_slice(&id.to_le_bytes());
        out.extend_from_slice(&(data.len() as u32).to_le_bytes());
        out.extend_from_slice(data);
    }
    out
}

/// `bytes` compressed as one gzip member.
///
/// # Panics
///
/// The in-memory encoder fails.
#[must_use]
pub fn gzip(bytes: &[u8]) -> Vec<u8> {
    let mut e = flate2::write::GzEncoder::new(Vec::new(), flate2::Compression::default());
    e.write_all(bytes).expect("in-memory gzip");
    e.finish().expect("in-memory gzip")
}

/// A 16 KiB sideways ROM with the given header fields; the language and
/// service entries are `JMP`s to 0x8100 and 0x8200, and the code is `RTS`.
#[must_use]
pub fn rom(
    rom_type: u8,
    version: u8,
    title: &str,
    version_string: Option<&str>,
    copyright: &str,
) -> Vec<u8> {
    let mut img = vec![0x60u8; 16384];
    img[0..3].copy_from_slice(&[0x4C, 0x00, 0x81]);
    img[3..6].copy_from_slice(&[0x4C, 0x00, 0x82]);
    img[6] = rom_type;
    img[8] = version;
    let mut at = 9;
    img[at..at + title.len()].copy_from_slice(title.as_bytes());
    at += title.len();
    if let Some(v) = version_string {
        img[at] = 0;
        at += 1;
        img[at..at + v.len()].copy_from_slice(v.as_bytes());
        at += v.len();
    }
    img[7] = at as u8;
    img[at] = 0;
    at += 1;
    img[at..at + copyright.len()].copy_from_slice(copyright.as_bytes());
    at += copyright.len();
    img[at] = 0;
    at += 1;
    if rom_type & 0x20 != 0 {
        img[at..at + 4].copy_from_slice(&0x8000_u32.to_le_bytes());
    }
    img
}
