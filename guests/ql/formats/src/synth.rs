//! Synthetic media for tests and for `relift-qlimg build`: microdrive and
//! floppy images laid out as the QL's own drivers write them, file
//! headers, jobs and ROMs.

use crate::exe::{FLAG, ROM_FLAG};
use crate::floppy;
use crate::header::{FileHeader, FileType, HEADER_LEN};
use crate::mdv::{
    self, FILE_FREE, FILE_MAP, FILE_NONE, IMAGE_LEN, RECORD_LEN, SECTOR_LEN, checksum,
};

/// A file to put on a synthetic medium.
#[derive(Clone, Debug)]
pub struct File<'a> {
    /// Its name.
    pub name: &'a str,
    /// Its type.
    pub kind: FileType,
    /// Its data space (for an executable job).
    pub data_space: u32,
    /// Its data.
    pub data: &'a [u8],
}

/// The header of `f` as a directory stores it.
#[must_use]
pub fn header(f: &File<'_>) -> FileHeader {
    FileHeader {
        length: (f.data.len() + HEADER_LEN) as u32,
        access: 0,
        kind: f.kind,
        data_space: f.data_space,
        extra: 0,
        name: f.name.as_bytes().to_vec(),
        update: 0,
        version: 0,
        file_id: 0,
        backup: 0,
    }
}

fn pad_name(name: &str) -> [u8; 10] {
    let mut n = [b' '; 10];
    for (d, s) in n.iter_mut().zip(name.bytes()) {
        *d = s;
    }
    n
}

fn put_sum(v: &mut [u8], from: usize, len: usize) {
    let s = checksum(&v[from..from + len]).to_le_bytes();
    v[from + len] = s[0];
    v[from + len + 1] = s[1];
}

fn record(
    r: &mut [u8],
    name: &[u8; 10],
    random: u16,
    number: u8,
    file: u8,
    block: u8,
    data: &[u8],
) {
    r[10] = 0xff;
    r[11] = 0xff;
    let h = mdv::OFF_HEADER;
    r[h] = 0xff;
    r[h + 1] = number;
    r[h + 2..h + 12].copy_from_slice(name);
    r[h + 12..h + 14].copy_from_slice(&random.to_be_bytes());
    put_sum(r, h, 14);
    r[38] = 0xff;
    r[39] = 0xff;
    let b = mdv::OFF_BLOCK;
    r[b] = file;
    r[b + 1] = block;
    put_sum(r, b, 2);
    r[50] = 0xff;
    r[51] = 0xff;
    let d = mdv::OFF_DATA;
    r[d..d + data.len()].copy_from_slice(data);
    put_sum(r, d, SECTOR_LEN);
}

fn with_header(h: &FileHeader, data: &[u8]) -> Vec<u8> {
    let mut v = h.to_bytes().to_vec();
    v.extend_from_slice(data);
    v
}

/// coverage: ql/formats mdv.write
///
/// A formatted microdrive image holding `files`, sectors in descending
/// order along the tape, the map in sector 0, the directory and the files
/// from sector 1 up.
///
/// # Panics
///
/// The files need more than 254 sectors.
#[must_use]
pub fn mdv(name: &str, random: u16, files: &[File<'_>]) -> Vec<u8> {
    let name = pad_name(name);
    let mut dir = vec![0u8; HEADER_LEN];
    for f in files {
        dir.extend_from_slice(&header(f).to_bytes());
    }
    let dlen = dir.len() as u32;
    dir[0..4].copy_from_slice(&dlen.to_be_bytes());
    let mut contents: Vec<Vec<u8>> = vec![dir];
    for f in files {
        contents.push(with_header(&header(f), f.data));
    }
    let mut map = vec![(FILE_FREE, 0u8); 256];
    map[255] = (FILE_NONE, 0);
    map[0] = (FILE_MAP, 0);
    let mut data: Vec<Vec<u8>> = vec![vec![0u8; SECTOR_LEN]; 255];
    let mut next = 1usize;
    for (file, c) in contents.iter().enumerate() {
        let chunks: Vec<&[u8]> = if c.is_empty() {
            vec![&[][..]]
        } else {
            c.chunks(SECTOR_LEN).collect()
        };
        for (block, chunk) in chunks.into_iter().enumerate() {
            assert!(next < 255, "the files fit the cartridge");
            map[next] = (file as u8, block as u8);
            data[next][..chunk.len()].copy_from_slice(chunk);
            next += 1;
        }
    }
    let hint = ((next - 1) * 2) as u16;
    let mut m: Vec<u8> = map.iter().flat_map(|&(f, b)| [f, b]).collect();
    m[0x1fe..0x200].copy_from_slice(&hint.to_be_bytes());
    data[0] = m;
    let mut img = vec![0u8; IMAGE_LEN];
    for (rec, r) in img.as_chunks_mut::<RECORD_LEN>().0.iter_mut().enumerate() {
        let number = (254 - rec) as u8;
        let (file, block) = map[usize::from(number)];
        record(
            r,
            &name,
            random,
            number,
            file,
            block,
            &data[usize::from(number)],
        );
    }
    img
}

/// The double-density `QL5A` logical-to-physical table.
pub const DD_LGPH: [u8; 18] = [
    0x00, 0x03, 0x06, 0x80, 0x83, 0x86, 0x01, 0x04, 0x07, 0x81, 0x84, 0x87, 0x02, 0x05, 0x08, 0x82,
    0x85, 0x88,
];
/// The double-density `QL5A` physical-to-logical table.
pub const DD_PHLG: [u8; 18] = [
    0x00, 0x06, 0x0c, 0x01, 0x07, 0x0d, 0x02, 0x08, 0x0e, 0x03, 0x09, 0x0f, 0x04, 0x0a, 0x10, 0x05,
    0x0b, 0x11,
];
/// The high-density `QL5B` logical-to-physical table.
pub const HD_LGPH: [u8; 36] = [
    0x00, 0x02, 0x04, 0x06, 0x08, 0x0a, 0x0c, 0x0e, 0x10, 0x80, 0x82, 0x84, 0x86, 0x88, 0x8a, 0x8c,
    0x8e, 0x90, 0x01, 0x03, 0x05, 0x07, 0x09, 0x0b, 0x0d, 0x0f, 0x11, 0x81, 0x83, 0x85, 0x87, 0x89,
    0x8b, 0x8d, 0x8f, 0x91,
];

/// A floppy density.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Density {
    /// 720 KiB: 80 cylinders, 2 sides, 9 sectors, skew 5, `QL5A`.
    Double,
    /// 1440 KiB: 80 cylinders, 2 sides, 18 sectors, skew 2, `QL5B`.
    High,
}

/// coverage: ql/formats flp.write
///
/// A formatted floppy image holding `files`, laid out as the level-2
/// driver formats one: the map from group 0, the directory in the next
/// group, the files after it.
///
/// # Panics
///
/// The files do not fit.
#[must_use]
pub fn floppy(density: Density, name: &str, random: u16, files: &[File<'_>]) -> Vec<u8> {
    let (id, strk, soff, lgph): (&[u8; 4], u16, u16, &[u8]) = match density {
        Density::Double => (b"QL5A", 9, 5, &DD_LGPH),
        Density::High => (b"QL5B", 18, 2, &HD_LGPH),
    };
    let scyl = strk * 2;
    let cyls = 80u16;
    let allc = 3u16;
    let total = scyl * cyls;
    let groups = usize::from(total / allc);
    let glen = usize::from(allc) * floppy::SECTOR_LEN;
    let map_len = floppy::MAP_START + groups * 3;
    let map_groups = map_len.div_ceil(glen);
    let mut dir = vec![0u8; HEADER_LEN];
    for f in files {
        dir.extend_from_slice(&header(f).to_bytes());
    }
    let mut contents: Vec<Vec<u8>> = vec![dir.clone()];
    for f in files {
        contents.push(with_header(&header(f), f.data));
    }
    let mut map = vec![0u8; map_groups * glen];
    let mut gdata: Vec<Vec<u8>> = vec![Vec::new(); groups];
    let mut set = |g: usize, file: u16, block: u16| {
        let e = &mut map[floppy::MAP_START + g * 3..floppy::MAP_START + g * 3 + 3];
        e[0] = (file >> 4) as u8;
        e[1] = (((file & 0xf) << 4) as u8) | ((block >> 8) as u8);
        e[2] = block as u8;
    };
    for g in 0..groups {
        set(g, 0xfd0, 0);
    }
    for g in 0..map_groups {
        set(g, floppy::FILE_MAP, g as u16);
    }
    let mut next = map_groups;
    for (file, c) in contents.iter().enumerate() {
        for (block, chunk) in c.chunks(glen).enumerate() {
            assert!(next < groups, "the files fit the floppy");
            set(next, file as u16, block as u16);
            gdata[next] = chunk.to_vec();
            next += 1;
        }
    }
    let used = next * usize::from(allc);
    map[0..4].copy_from_slice(id);
    map[4..14].copy_from_slice(&pad_name(name));
    map[0x0e..0x10].copy_from_slice(&random.to_be_bytes());
    map[0x14..0x16].copy_from_slice(&(total - used as u16).to_be_bytes());
    map[0x16..0x18].copy_from_slice(&total.to_be_bytes());
    map[0x18..0x1a].copy_from_slice(&total.to_be_bytes());
    map[0x1a..0x1c].copy_from_slice(&strk.to_be_bytes());
    map[0x1c..0x1e].copy_from_slice(&scyl.to_be_bytes());
    map[0x1e..0x20].copy_from_slice(&cyls.to_be_bytes());
    map[0x20..0x22].copy_from_slice(&allc.to_be_bytes());
    let eod = dir.len() as u32;
    let eod = ((eod / 512) << 16) | (eod % 512);
    map[0x22..0x26].copy_from_slice(&eod.to_be_bytes());
    map[0x26..0x28].copy_from_slice(&soff.to_be_bytes());
    map[0x28..0x28 + lgph.len()].copy_from_slice(lgph);
    if density == Density::Double {
        map[0x3a..0x4c].copy_from_slice(&DD_PHLG);
    }
    for b in &mut map[0x4c..0x60] {
        *b = 0xff;
    }
    for (g, chunk) in map.chunks(glen).enumerate() {
        gdata[g] = chunk.to_vec();
    }
    let mut img = vec![0u8; usize::from(total) * floppy::SECTOR_LEN];
    let geo = Geometry {
        strk: usize::from(strk),
        scyl: usize::from(scyl),
        soff: usize::from(soff),
        lgph,
    };
    for (g, d) in gdata.iter().enumerate() {
        for (s, chunk) in d.chunks(floppy::SECTOR_LEN).enumerate() {
            let o = geo.offset(g * usize::from(allc) + s);
            img[o..o + chunk.len()].copy_from_slice(chunk);
        }
    }
    img
}

struct Geometry<'a> {
    strk: usize,
    scyl: usize,
    soff: usize,
    lgph: &'a [u8],
}

impl Geometry<'_> {
    fn offset(&self, l: usize) -> usize {
        let cyl = l / self.scyl;
        let t = self.lgph[l % self.scyl];
        let side = usize::from(t >> 7);
        let sec = (usize::from(t & 0x7f) + cyl * self.soff) % self.strk;
        ((cyl * (self.scyl / self.strk) + side) * self.strk + sec) * floppy::SECTOR_LEN
    }
}

/// A job: `BRA.S` over the header to `code`, the flag, the name.
#[must_use]
pub fn job(name: &str, code: &[u8]) -> Vec<u8> {
    let mut v = vec![0u8; 6];
    v.extend_from_slice(&FLAG.to_be_bytes());
    v.extend_from_slice(&(name.len() as u16).to_be_bytes());
    v.extend_from_slice(name.as_bytes());
    if v.len() % 2 == 1 {
        v.push(0);
    }
    let disp = (v.len() - 2) as u8;
    v[0] = 0x60;
    v[1] = disp;
    v.extend_from_slice(code);
    v
}

/// A ROM of `len` bytes with `procs` and `functions` (name, entry offset)
/// in its table.
#[must_use]
pub fn rom(name: &str, len: usize, procs: &[(&str, u16)], functions: &[(&str, u16)]) -> Vec<u8> {
    let mut v = ROM_FLAG.to_be_bytes().to_vec();
    v.extend_from_slice(&[0, 0, 0, 0]);
    v.extend_from_slice(&(name.len() as u16).to_be_bytes());
    v.extend_from_slice(name.as_bytes());
    if v.len() % 2 == 1 {
        v.push(0);
    }
    if !procs.is_empty() || !functions.is_empty() {
        let at = v.len() as u16;
        v[4..6].copy_from_slice(&at.to_be_bytes());
        for t in [procs, functions] {
            v.extend_from_slice(&(t.len() as u16).to_be_bytes());
            for &(n, entry) in t {
                let here = v.len() as i32;
                let off = (i32::from(entry) - here) as i16;
                v.extend_from_slice(&off.to_be_bytes());
                v.push(n.len() as u8);
                v.extend_from_slice(n.as_bytes());
                if v.len() % 2 == 1 {
                    v.push(0);
                }
            }
            v.extend_from_slice(&[0, 0]);
        }
    }
    v.resize(len.max(v.len()), 0);
    v
}
