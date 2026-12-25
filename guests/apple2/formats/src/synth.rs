//! Synthetic images for tests and tools: file systems with a fake volume
//! table and catalog, and the containers around them. Never game data.

use crate::crc::crc32;
use crate::nib;
use crate::sector::{self, Layout, Order, SectorImage};
use crate::track::{Disk, QUARTER_TRACKS};

/// A file of a synthetic DOS 3.3 disk.
#[derive(Clone, Copy, Debug)]
pub struct DosFile<'a> {
    /// The name, up to 30 characters.
    pub name: &'a str,
    /// The type byte: 0 text, 1 integer BASIC, 2 Applesauce, 4 binary.
    pub kind: u8,
    /// Whether the file is locked.
    pub locked: bool,
    /// The sector count the catalog shows.
    pub sectors: u16,
}

/// A file of a synthetic ProDOS disk.
#[derive(Clone, Copy, Debug)]
pub struct ProFile<'a> {
    /// The name, up to 15 characters.
    pub name: &'a str,
    /// The file type byte.
    pub file_type: u8,
    /// The blocks used.
    pub blocks: u16,
    /// The end of file.
    pub eof: u32,
}

/// A 140 KiB image of position-dependent bytes in `order`.
#[must_use]
pub fn pattern_image(order: Order) -> SectorImage {
    let mut img = SectorImage::blank(order);
    for t in 0..sector::TRACKS {
        for s in 0..img.per_track {
            let bytes: Vec<u8> = (0..256usize)
                .map(|i| {
                    (i.wrapping_mul(7) ^ (t * 31 + s * 17 + (i >> 3))).wrapping_add(i >> 5) as u8
                })
                .collect();
            img.set_physical(t, s, &bytes);
        }
    }
    img
}

fn dos_name(name: &str) -> [u8; 30] {
    let mut n = [0xA0u8; 30];
    for (d, c) in n.iter_mut().zip(name.bytes()) {
        *d = c.to_ascii_uppercase() | 0x80;
    }
    n
}

/// A DOS 3.3 volume in DOS order: VTOC at track 17 sector 0, the standard
/// catalog chain of sectors 15 down to 1, and `files` as entries. File data is not
/// present: the entries point at track 1.
///
/// # Panics
///
/// More than 7 files per catalog sector times 14 sectors are given.
#[must_use]
pub fn dos33_disk(volume: u8, files: &[DosFile<'_>]) -> Vec<u8> {
    assert!(files.len() <= 7 * 14, "too many files for the catalog");
    let mut img = SectorImage::blank(Order::Dos);
    let mut v = [0u8; 256];
    v[0] = 4;
    v[1] = 17;
    v[2] = 15;
    v[3] = 3;
    v[6] = volume;
    v[0x27] = 122;
    v[0x30] = 18;
    v[0x31] = 1;
    v[0x34] = 35;
    v[0x35] = 16;
    v[0x37] = 1;
    for t in 0..35usize {
        let free: u32 = if t == 17 || t == 0 { 0 } else { 0xFFFF_0000 };
        v[0x38 + 4 * t..0x38 + 4 * t + 4].copy_from_slice(&free.to_be_bytes());
    }
    img.set_dos_sector(17, 0, &v);
    for k in 0..15usize {
        let sector_no = 15 - k;
        let mut c = [0u8; 256];
        if k + 1 < 15 {
            c[1] = 17;
            c[2] = (sector_no - 1) as u8;
        }
        for (i, f) in files.iter().skip(7 * k).take(7).enumerate() {
            let e = &mut c[11 + 35 * i..11 + 35 * (i + 1)];
            e[0] = 1;
            e[1] = 0;
            e[2] = f.kind | if f.locked { 0x80 } else { 0 };
            e[3..33].copy_from_slice(&dos_name(f.name));
            e[33..35].copy_from_slice(&f.sectors.to_le_bytes());
        }
        img.set_dos_sector(17, sector_no, &c);
    }
    img.data
}

fn pro_name(dst: &mut [u8], len_nibble: u8, name: &str) {
    dst[0] = (dst[0] & 0xF0) | len_nibble;
    for (d, c) in dst[1..16].iter_mut().zip(name.bytes()) {
        *d = c.to_ascii_uppercase();
    }
}

fn pro_entry(e: &mut [u8], f: &ProFile<'_>, key: u16, storage: u8) {
    e[0] = storage << 4;
    pro_name(e, f.name.len().min(15) as u8, f.name);
    e[0x10] = f.file_type;
    e[0x11..0x13].copy_from_slice(&key.to_le_bytes());
    e[0x13..0x15].copy_from_slice(&f.blocks.to_le_bytes());
    e[0x15..0x18].copy_from_slice(&f.eof.to_le_bytes()[..3]);
    e[0x1E] = 0xC3;
}

/// A ProDOS volume in ProDOS order: the volume directory at blocks 2 to 5,
/// `files` as entries, and optionally one subdirectory (block 7) holding
/// `sub` files. File data is not present.
///
/// # Panics
///
/// More than 12 root files are given.
#[must_use]
pub fn prodos_disk(
    volume: &str,
    files: &[ProFile<'_>],
    sub: Option<(&str, &[ProFile<'_>])>,
) -> Vec<u8> {
    assert!(files.len() <= 12, "too many root files");
    let mut img = SectorImage::blank(Order::Prodos);
    let mut b2 = vec![0u8; 512];
    b2[2] = 3;
    b2[4] = 0xF0;
    pro_name(&mut b2[4..], volume.len().min(15) as u8, volume);
    b2[0x23] = 0x27;
    b2[0x24] = 0x0D;
    let count = files.len() + usize::from(sub.is_some());
    b2[0x25..0x27].copy_from_slice(&(count as u16).to_le_bytes());
    b2[0x27..0x29].copy_from_slice(&6u16.to_le_bytes());
    b2[0x29..0x2B].copy_from_slice(&280u16.to_le_bytes());
    let mut slot = 0usize;
    for (i, f) in files.iter().enumerate() {
        let at = 4 + 0x27 * (i + 1);
        pro_entry(&mut b2[at..at + 0x27], f, 20 + i as u16, 1);
        slot = i + 1;
    }
    if let Some((name, items)) = sub {
        let at = 4 + 0x27 * (slot + 1);
        let d = ProFile {
            name,
            file_type: 0x0F,
            blocks: 1,
            eof: 512,
        };
        pro_entry(&mut b2[at..at + 0x27], &d, 7, 0xD);
        let mut b7 = vec![0u8; 512];
        b7[4] = 0xE0;
        pro_name(&mut b7[4..], name.len().min(15) as u8, name);
        b7[0x23] = 0x27;
        b7[0x24] = 0x0D;
        b7[0x25..0x27].copy_from_slice(&(items.len() as u16).to_le_bytes());
        for (i, f) in items.iter().enumerate().take(12) {
            let at = 4 + 0x27 * (i + 1);
            pro_entry(&mut b7[at..at + 0x27], f, 40 + i as u16, 1);
        }
        img.set_block(7, &b7);
    }
    img.set_block(2, &b2);
    let mut b3 = vec![0u8; 512];
    b3[0] = 2;
    b3[2] = 4;
    img.set_block(3, &b3);
    let mut b4 = vec![0u8; 512];
    b4[0] = 3;
    b4[2] = 5;
    img.set_block(4, &b4);
    let mut b5 = vec![0u8; 512];
    b5[0] = 4;
    img.set_block(5, &b5);
    img.data
}

/// A 13-sector disk in physical order with a pattern in every sector.
#[must_use]
pub fn d13_image() -> SectorImage {
    pattern_image(Order::Physical)
}

/// The `.nib` bytes of `img`: 6656 disk bytes a track, sync as 8-bit `FF`.
#[must_use]
pub fn nib_file(img: &SectorImage) -> Vec<u8> {
    let disk = sector::nibblize(img, Layout::default());
    let mut out = Vec::with_capacity(nib::LEN);
    for t in 0..sector::TRACKS {
        let mut n = disk
            .quarter(4 * t)
            .map(|x| x.nibbles(1))
            .unwrap_or_default();
        n.resize(nib::TRACK_LEN, 0xFF);
        out.extend(n);
    }
    out
}

fn chunk(id: &[u8; 4], data: &[u8]) -> Vec<u8> {
    let mut v = id.to_vec();
    v.extend((data.len() as u32).to_le_bytes());
    v.extend(data);
    v
}

fn seal(magic: &[u8; 4], body: Vec<u8>) -> Vec<u8> {
    let mut v = magic.to_vec();
    v.extend([0xFF, 0x0A, 0x0D, 0x0A]);
    v.extend(crc32(&body).to_le_bytes());
    v.extend(body);
    v
}

/// What a synthetic WOZ file says about itself.
#[derive(Clone, Debug)]
pub struct WozSpec<'a> {
    /// INFO version: 1 for WOZ 1; 2 or 3 for WOZ 2.
    pub info_version: u8,
    /// Compatible hardware bits.
    pub hardware: u16,
    /// Write protected flag.
    pub write_protected: bool,
    /// META pairs; an empty list writes no META chunk.
    pub meta: &'a [(&'a str, &'a str)],
    /// Add a WRIT chunk of a few bytes.
    pub writ: bool,
    /// Add a FLUX chunk (INFO version 3).
    pub flux: bool,
}

impl Default for WozSpec<'_> {
    fn default() -> Self {
        WozSpec {
            info_version: 2,
            hardware: 0x0017,
            write_protected: false,
            meta: &[],
            writ: false,
            flux: false,
        }
    }
}

fn info(spec: &WozSpec<'_>, largest: u16) -> Vec<u8> {
    let mut d = vec![0u8; 60];
    d[0] = spec.info_version;
    d[1] = 1;
    d[2] = u8::from(spec.write_protected);
    d[3] = 1;
    d[4] = 1;
    let mut creator = *b"relift synth                    ";
    creator[..12].copy_from_slice(b"relift synth");
    d[5..37].copy_from_slice(&creator);
    if spec.info_version >= 2 {
        d[37] = 1;
        d[38] = 1;
        d[39] = 32;
        d[40..42].copy_from_slice(&spec.hardware.to_le_bytes());
        d[44..46].copy_from_slice(&largest.to_le_bytes());
    }
    if spec.info_version >= 3 {
        d[46..48].copy_from_slice(&0x0100u16.to_le_bytes());
        d[48..50].copy_from_slice(&1u16.to_le_bytes());
    }
    d
}

fn tmap(disk: &Disk) -> Vec<u8> {
    (0..QUARTER_TRACKS)
        .map(|q| disk.map[q].map_or(0xFF, |i| i as u8))
        .collect()
}

fn meta_chunk(spec: &WozSpec<'_>) -> Vec<u8> {
    if spec.meta.is_empty() {
        return Vec::new();
    }
    let text: Vec<String> = spec.meta.iter().map(|(k, v)| format!("{k}\t{v}")).collect();
    chunk(b"META", text.join("\n").as_bytes())
}

/// A WOZ 1 file of the tracks of `disk` (each at most 6646 bytes).
///
/// # Panics
///
/// A track is longer than a WOZ 1 record holds.
#[must_use]
pub fn woz1(disk: &Disk, spec: &WozSpec<'_>) -> Vec<u8> {
    let mut trks = Vec::new();
    for t in &disk.tracks {
        assert!(t.bits.len() <= 6646, "track too long for WOZ 1");
        let mut r = vec![0u8; 6656];
        r[..t.bits.len()].copy_from_slice(&t.bits);
        r[6646..6648].copy_from_slice(&(t.bits.len() as u16).to_le_bytes());
        r[6648..6650].copy_from_slice(&(t.bit_count as u16).to_le_bytes());
        r[6650..6652].copy_from_slice(&0xFFFFu16.to_le_bytes());
        trks.extend(r);
    }
    let mut body = chunk(
        b"INFO",
        &info(
            &WozSpec {
                info_version: 1,
                ..spec.clone()
            },
            0,
        ),
    );
    body.extend(chunk(b"TMAP", &tmap(disk)));
    body.extend(chunk(b"TRKS", &trks));
    body.extend(meta_chunk(spec));
    seal(b"WOZ1", body)
}

/// A WOZ 2 file of the tracks of `disk`.
#[must_use]
pub fn woz2(disk: &Disk, spec: &WozSpec<'_>) -> Vec<u8> {
    let mut entries = vec![0u8; QUARTER_TRACKS * 8];
    let mut data = Vec::new();
    let mut block = 3u16;
    let mut largest = 0u16;
    for (i, t) in disk.tracks.iter().enumerate() {
        if t.bit_count == 0 {
            continue;
        }
        let blocks = t.bits.len().div_ceil(512) as u16;
        let e = &mut entries[i * 8..i * 8 + 8];
        e[0..2].copy_from_slice(&block.to_le_bytes());
        e[2..4].copy_from_slice(&blocks.to_le_bytes());
        e[4..8].copy_from_slice(&t.bit_count.to_le_bytes());
        let mut padded = t.bits.clone();
        padded.resize(usize::from(blocks) * 512, 0);
        data.extend(padded);
        block += blocks;
        largest = largest.max(blocks);
    }
    let mut trks = entries;
    trks.extend(data);
    let mut body = chunk(b"INFO", &info(spec, largest));
    body.extend(chunk(b"TMAP", &tmap(disk)));
    body.extend(chunk(b"TRKS", &trks));
    body.extend(meta_chunk(spec));
    if spec.writ {
        body.extend(chunk(b"WRIT", &[1, 2, 3, 4]));
    }
    if spec.flux {
        body.extend(chunk(b"FLUX", &[0xFFu8; QUARTER_TRACKS]));
    }
    seal(b"WOZ2", body)
}

/// Replace the CRC of a WOZ file so it no longer matches.
#[must_use]
pub fn corrupt_crc(mut woz: Vec<u8>) -> Vec<u8> {
    woz[8] ^= 0x5A;
    woz
}

/// A 2IMG file around `data`: `format` 0 (DOS), 1 (ProDOS) or 2 (nibble),
/// `blocks` for ProDOS order, `dos_volume` for the volume flag, and an
/// optional comment.
#[must_use]
pub fn twoimg(
    data: &[u8],
    format: u32,
    blocks: u32,
    dos_volume: Option<u8>,
    comment: Option<&str>,
) -> Vec<u8> {
    let mut h = vec![0u8; 64];
    h[0..4].copy_from_slice(b"2IMG");
    h[4..8].copy_from_slice(b"RLFT");
    h[8..10].copy_from_slice(&64u16.to_le_bytes());
    h[10..12].copy_from_slice(&1u16.to_le_bytes());
    h[12..16].copy_from_slice(&format.to_le_bytes());
    let flags = dos_volume.map_or(0, |v| 0x100 | u32::from(v));
    h[16..20].copy_from_slice(&flags.to_le_bytes());
    h[20..24].copy_from_slice(&blocks.to_le_bytes());
    h[24..28].copy_from_slice(&64u32.to_le_bytes());
    h[28..32].copy_from_slice(&(data.len() as u32).to_le_bytes());
    let mut out = h;
    out.extend(data);
    if let Some(c) = comment {
        let at = out.len() as u32;
        out[32..36].copy_from_slice(&at.to_le_bytes());
        out[36..40].copy_from_slice(&(c.len() as u32).to_le_bytes());
        out.extend(c.as_bytes());
    }
    out
}

/// A 12 KiB image whose reset vector is `reset`.
#[must_use]
pub fn rom_12k(reset: u16) -> Vec<u8> {
    let mut r = vec![0xEAu8; 12288];
    r[12284..12286].copy_from_slice(&reset.to_le_bytes());
    r
}

/// A 16 KiB image whose reset vector is `reset`.
#[must_use]
pub fn rom_16k(reset: u16) -> Vec<u8> {
    let mut r = vec![0xEAu8; 16384];
    r[16380..16382].copy_from_slice(&reset.to_le_bytes());
    r
}
