//! Synthetic disks for tests and tools; never game data.

use crate::image::{Layout, MGT_SIZE, SAD_HEADER, SAD_SIGNATURE, SECTOR};

/// A file to put on a synthetic disk.
#[derive(Clone, Debug)]
pub struct File<'a> {
    /// The type byte.
    pub type_byte: u8,
    /// The name, at most 10 characters.
    pub name: &'a str,
    /// The body after the 9-byte header.
    pub body: &'a [u8],
    /// The load address in the 512K space (CODE).
    pub start: u32,
    /// The execution address, or none.
    pub execute: Option<u32>,
}

fn offset(layout: Layout, track: u8, sector: u8) -> usize {
    let (cyl, side, s) = (
        usize::from(track & 0x7f),
        usize::from(track >> 7),
        usize::from(sector - 1),
    );
    let index = match layout {
        Layout::Mgt => (cyl * 2 + side) * 10 + s,
        Layout::Img | Layout::Sad => (side * 80 + cyl) * 10 + s,
    };
    index * SECTOR + if layout == Layout::Sad { SAD_HEADER } else { 0 }
}

fn triple(v: u32) -> [u8; 3] {
    [
        (v >> 14) as u8 & 0x1f,
        v as u8,
        ((v & 0x3fff) >> 8) as u8 | 0x80,
    ]
}

/// A full 80-track 2-side disk in `layout` holding `files` in order, each
/// chained from track 4 sector 1 onward; `boot` writes `BOOT` at byte 256
/// of the first file's data, as an SBT body carries it.
pub fn disk(layout: Layout, files: &[File<'_>], boot: bool) -> Vec<u8> {
    let mut v = vec![0u8; MGT_SIZE + if layout == Layout::Sad { SAD_HEADER } else { 0 }];
    if layout == Layout::Sad {
        v[..18].copy_from_slice(SAD_SIGNATURE);
        v[18..22].copy_from_slice(&[2, 80, 10, (SECTOR >> 6) as u8]);
    }
    let mut track = 4u8;
    let mut sector = 1u8;
    for (slot, f) in files.iter().enumerate() {
        let mut data = Vec::new();
        let start = f.start.saturating_sub(0x4000);
        data.push(f.type_byte);
        data.extend_from_slice(&((f.body.len() & 0x3fff) as u16).to_le_bytes());
        data.extend_from_slice(&(((start & 0x3fff) | 0x8000) as u16).to_le_bytes());
        data.extend_from_slice(&[0xff, 0xff]);
        data.push((f.body.len() >> 14) as u8);
        data.push((start >> 14) as u8);
        data.extend_from_slice(f.body);
        if boot && slot == 0 && data.len() >= 260 {
            data[256..260].copy_from_slice(b"BOOT");
        }
        let chunks: Vec<&[u8]> = data.chunks(510).collect();
        let first = (track, sector);
        for (i, c) in chunks.iter().enumerate() {
            let at = offset(layout, track, sector);
            v[at..at + c.len()].copy_from_slice(c);
            sector += 1;
            if sector > 10 {
                sector = 1;
                track = if track == 79 { 0x80 } else { track + 1 };
            }
            if i + 1 < chunks.len() {
                v[at + 510] = track;
                v[at + 511] = sector;
            }
        }
        let e = (slot % 2) * 256 + offset(layout, (slot / 20) as u8, ((slot % 20) / 2 + 1) as u8);
        v[e] = f.type_byte;
        let mut name = [b' '; 10];
        name[..f.name.len()].copy_from_slice(f.name.as_bytes());
        v[e + 1..e + 11].copy_from_slice(&name);
        v[e + 11..e + 13].copy_from_slice(&(chunks.len() as u16).to_be_bytes());
        v[e + 13] = first.0;
        v[e + 14] = first.1;
        v[e + 236..e + 239].copy_from_slice(&triple(start));
        let len = f.body.len() as u32;
        v[e + 239] = (len >> 14) as u8;
        v[e + 240..e + 242].copy_from_slice(&((len & 0x3fff) as u16).to_le_bytes());
        match f.execute {
            Some(x) => v[e + 242..e + 245].copy_from_slice(&triple(x)),
            None => v[e + 242..e + 245].copy_from_slice(&[0xff; 3]),
        }
    }
    v
}

/// An SBT file of `len` bytes, signed with `BOOT` when `boot` is set.
pub fn sbt(len: usize, boot: bool) -> Vec<u8> {
    let mut v: Vec<u8> = (0..len).map(|i| (i % 253) as u8).collect();
    if boot && len >= 0x100 - 9 + 4 {
        v[0x100 - 9..0x100 - 9 + 4].copy_from_slice(b"BOOT");
    }
    v
}
