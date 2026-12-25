//! Synthetic images for tests and tools: formatted OFS and FFS volumes
//! with files, bootblocks, hunk executables, hard disk images with a Rigid
//! Disk Block, and ROM-shaped files. Never game or ROM data.

use crate::adf::{Adf, Density, SECTOR};
use crate::be::{block_checksum, put_bstr, put_u32};
use crate::bootblock::{self, DosType};
use crate::fs::{self, MAX_NAME, RESERVED, ST_FILE, ST_ROOT, ST_USERDIR, T_DATA, T_HEADER, T_LIST};
use crate::hunk;
use crate::kickstart;
use crate::rdb::{ID_PART, ID_RDSK};

/// The date every synthetic entry carries: 1 January 1990, 12:00.
pub const DATE: (u32, u32, u32) = (4383, 720, 0);

/// A file or directory to put on a synthetic volume.
#[derive(Clone, Debug)]
pub enum Node {
    /// A file at a `/`-separated path, with its bytes.
    File(String, Vec<u8>),
    /// A directory at a `/`-separated path.
    Dir(String),
}

/// A synthetic volume.
#[derive(Clone, Debug)]
pub struct Volume {
    /// The filesystem.
    pub dos: DosType,
    /// The volume name.
    pub name: String,
    /// The blocks in the volume.
    pub blocks: u32,
    /// The bytes per block.
    pub bsize: usize,
    /// Files and directories, parents before children.
    pub nodes: Vec<Node>,
    /// Code for the bootblock (from offset 12), making it bootable.
    pub boot_code: Option<Vec<u8>>,
}

impl Volume {
    /// An empty double-density floppy volume.
    #[must_use]
    pub fn floppy(dos: DosType, name: &str) -> Volume {
        Volume {
            dos,
            name: name.into(),
            blocks: 1760,
            bsize: SECTOR,
            nodes: Vec::new(),
            boot_code: None,
        }
    }

    /// Add a file.
    #[must_use]
    pub fn file(mut self, path: &str, data: &[u8]) -> Volume {
        self.nodes.push(Node::File(path.into(), data.to_vec()));
        self
    }

    /// Add a directory.
    #[must_use]
    pub fn dir(mut self, path: &str) -> Volume {
        self.nodes.push(Node::Dir(path.into()));
        self
    }

    /// Lay the volume out and return its bytes.
    #[must_use]
    pub fn build(&self) -> Vec<u8> {
        Builder::new(self).run()
    }

    /// The volume as a floppy image (it must be 1760 or 3520 blocks).
    #[must_use]
    pub fn adf(&self) -> Adf {
        Adf::parse(self.build()).expect("a floppy-sized volume")
    }
}

struct Builder<'a> {
    v: &'a Volume,
    img: Vec<u8>,
    next: u32,
    used: Vec<bool>,
    dirs: Vec<(String, u32)>,
}

impl<'a> Builder<'a> {
    fn new(v: &'a Volume) -> Builder<'a> {
        let mut used = vec![false; v.blocks as usize];
        used[0] = true;
        used[1] = true;
        Builder {
            v,
            img: vec![0; v.blocks as usize * v.bsize],
            next: fs::root_block(u64::from(v.blocks)),
            used,
            dirs: Vec::new(),
        }
    }

    fn alloc(&mut self) -> u32 {
        let n = self.v.blocks;
        for _ in 0..n {
            let b = self.next;
            self.next = if self.next + 1 >= n {
                RESERVED
            } else {
                self.next + 1
            };
            if !self.used[b as usize] {
                self.used[b as usize] = true;
                return b;
            }
        }
        panic!("the synthetic volume is full");
    }

    fn blk(&mut self, n: u32) -> &mut [u8] {
        let s = n as usize * self.v.bsize;
        &mut self.img[s..s + self.v.bsize]
    }

    fn seal(&mut self, n: u32, at: usize) {
        let b = self.blk(n);
        put_u32(b, at, 0);
        let c = block_checksum(b, at);
        put_u32(b, at, c);
    }

    fn header(&mut self, n: u32, st: i32, name: &str, parent: u32) {
        let bs = self.v.bsize;
        let b = self.blk(n);
        put_u32(b, 0, T_HEADER);
        put_u32(b, 4, n);
        put_bstr(b, bs - 80, &latin(name), MAX_NAME);
        put_u32(b, bs - 92, DATE.0);
        put_u32(b, bs - 88, DATE.1);
        put_u32(b, bs - 84, DATE.2);
        put_u32(b, bs - 12, parent);
        put_u32(b, bs - 4, st as u32);
    }

    fn link(&mut self, dir: u32, entry: u32, name: &str) {
        let bs = self.v.bsize;
        let slot = fs::hash(&latin(name), self.v.dos.intl(), fs::ht_size(bs));
        let head = {
            let d = self.blk(dir);
            crate::be::u32_at(d, 24 + slot * 4)
        };
        put_u32(self.blk(entry), bs - 16, head);
        put_u32(self.blk(dir), 24 + slot * 4, entry);
    }

    fn parent_of(&self, path: &str) -> (u32, String) {
        let root = fs::root_block(u64::from(self.v.blocks));
        match path.rsplit_once('/') {
            Some((dir, leaf)) => {
                let d = self
                    .dirs
                    .iter()
                    .find(|(p, _)| p == dir)
                    .map(|&(_, b)| b)
                    .expect("parent directory listed before its child");
                (d, leaf.into())
            }
            None => (root, path.into()),
        }
    }

    fn run(mut self) -> Vec<u8> {
        let v = self.v;
        let bs = v.bsize;
        let root = self.alloc();
        let pages = (v.blocks as usize - 2).div_ceil((bs / 4 - 1) * 32);
        let bm: Vec<u32> = (0..pages).map(|_| self.alloc()).collect();
        assert!(pages <= 25, "synthetic volumes keep the bitmap in the root");
        {
            let b = self.blk(root);
            put_u32(b, 0, T_HEADER);
            put_u32(b, 12, fs::ht_size(bs) as u32);
            put_u32(b, bs - 200, 0xFFFF_FFFF);
            for (i, &p) in bm.iter().enumerate() {
                put_u32(b, bs - 196 + i * 4, p);
            }
            for (k, off) in [
                (0, 92),
                (1, 88),
                (2, 84),
                (0, 40),
                (1, 36),
                (2, 32),
                (0, 28),
                (1, 24),
                (2, 20),
            ] {
                let val = [DATE.0, DATE.1, DATE.2][k];
                put_u32(b, bs - off, val);
            }
            put_bstr(b, bs - 80, &latin(&v.name), MAX_NAME);
            put_u32(b, bs - 4, ST_ROOT as u32);
        }
        for node in &v.nodes {
            match node {
                Node::Dir(path) => {
                    let (parent, leaf) = self.parent_of(path);
                    let n = self.alloc();
                    self.header(n, ST_USERDIR, &leaf, parent);
                    self.link(parent, n, &leaf);
                    self.dirs.push((path.clone(), n));
                }
                Node::File(path, data) => {
                    let (parent, leaf) = self.parent_of(path);
                    let n = self.alloc();
                    self.header(n, ST_FILE, &leaf, parent);
                    put_u32(self.blk(n), bs - 188, data.len() as u32);
                    self.link(parent, n, &leaf);
                    self.write_data(n, data);
                }
            }
        }
        let mut dirty: Vec<u32> = vec![root];
        dirty.extend(self.dirs.iter().map(|&(_, b)| b));
        for i in 0..v.blocks {
            let b = self.blk(i);
            if crate::be::u32_at(b, 0) == T_HEADER || crate::be::u32_at(b, 0) == T_LIST {
                dirty.push(i);
            }
        }
        dirty.sort_unstable();
        dirty.dedup();
        for n in dirty {
            self.seal(n, 20);
        }
        let per = (bs / 4 - 1) * 32;
        for (p, &page) in bm.iter().enumerate() {
            for i in 0..per {
                let k = p * per + i;
                let blk = k + 2;
                if blk < v.blocks as usize && !self.used[blk] {
                    let word_at = 4 + (i / 32) * 4;
                    let w = crate::be::u32_at(self.blk(page), word_at) | 1 << (i % 32);
                    put_u32(self.blk(page), word_at, w);
                }
            }
            self.seal(page, 0);
        }
        {
            let b = &mut self.img[..1024];
            put_u32(b, 0, v.dos.longword());
            if let Some(code) = &v.boot_code {
                put_u32(b, 8, 880);
                b[12..12 + code.len()].copy_from_slice(code);
                bootblock::fix_checksum(b);
            }
        }
        self.img
    }

    fn write_data(&mut self, file: u32, data: &[u8]) {
        let bs = self.v.bsize;
        let ffs = self.v.dos.ffs();
        let chunk = if ffs { bs } else { bs - 24 };
        let pieces: Vec<&[u8]> = data.chunks(chunk).collect();
        let blocks: Vec<u32> = pieces.iter().map(|_| self.alloc()).collect();
        for (i, (&b, piece)) in blocks.iter().zip(&pieces).enumerate() {
            let blk = self.blk(b);
            if ffs {
                blk[..piece.len()].copy_from_slice(piece);
            } else {
                put_u32(blk, 0, T_DATA);
                put_u32(blk, 4, file);
                put_u32(blk, 8, i as u32 + 1);
                put_u32(blk, 12, piece.len() as u32);
                put_u32(blk, 16, blocks.get(i + 1).copied().unwrap_or(0));
                blk[24..24 + piece.len()].copy_from_slice(piece);
                self.seal(b, 20);
            }
        }
        let ht = fs::ht_size(bs);
        let mut holder = file;
        for (g, group) in blocks.chunks(ht).enumerate() {
            if g > 0 {
                let ext = self.alloc();
                let b = self.blk(ext);
                put_u32(b, 0, T_LIST);
                put_u32(b, 4, ext);
                put_u32(b, bs - 12, file);
                put_u32(b, bs - 4, ST_FILE as u32);
                put_u32(self.blk(holder), bs - 8, ext);
                holder = ext;
            }
            let h = self.blk(holder);
            put_u32(h, 8, group.len() as u32);
            if g == 0 {
                put_u32(h, 16, group[0]);
            }
            for (i, &d) in group.iter().enumerate() {
                put_u32(h, 24 + (ht - 1 - i) * 4, d);
            }
        }
    }
}

fn latin(s: &str) -> Vec<u8> {
    s.chars().map(|c| c as u32 as u8).collect()
}

/// A non-DOS floppy whose bootblock is `code` (from offset 12) under the
/// `DOS` magic with a right checksum, the rest of the disk zero: the
/// shape of a trackloaded disk.
#[must_use]
pub fn boot_floppy(code: &[u8]) -> Adf {
    let mut adf = Adf::blank(Density::Double);
    let b = &mut adf.data[..1024];
    put_u32(b, 0, DosType::OFS.longword());
    put_u32(b, 8, 880);
    b[12..12 + code.len()].copy_from_slice(code);
    bootblock::fix_checksum(b);
    adf
}

/// One hunk of a synthetic load file.
#[derive(Clone, Debug)]
pub struct SynthHunk {
    /// `HUNK_CODE`, `HUNK_DATA` or `HUNK_BSS`.
    pub ty: u32,
    /// The memory flags (bits 30 and 31 of the size).
    pub mem_bits: u32,
    /// The bytes (a multiple of 4; for BSS only the length counts).
    pub data: Vec<u8>,
    /// Relocations: (target hunk, offsets).
    pub relocs: Vec<(u32, Vec<u32>)>,
    /// Write the relocations as `HUNK_RELOC32SHORT`.
    pub short: bool,
    /// Symbols: (name, offset).
    pub symbols: Vec<(String, u32)>,
}

impl SynthHunk {
    /// A code hunk.
    #[must_use]
    pub fn code(data: &[u8]) -> SynthHunk {
        SynthHunk {
            ty: hunk::HUNK_CODE,
            mem_bits: 0,
            data: pad4(data),
            relocs: Vec::new(),
            short: false,
            symbols: Vec::new(),
        }
    }

    /// A data hunk.
    #[must_use]
    pub fn data(data: &[u8]) -> SynthHunk {
        SynthHunk {
            ty: hunk::HUNK_DATA,
            ..SynthHunk::code(data)
        }
    }

    /// A BSS hunk of `len` bytes.
    #[must_use]
    pub fn bss(len: usize) -> SynthHunk {
        SynthHunk {
            ty: hunk::HUNK_BSS,
            ..SynthHunk::code(&vec![0; len])
        }
    }
}

fn pad4(d: &[u8]) -> Vec<u8> {
    let mut v = d.to_vec();
    v.resize(d.len().div_ceil(4) * 4, 0);
    v
}

/// A load file of `hunks`.
#[must_use]
pub fn hunk_file(hunks: &[SynthHunk]) -> Vec<u8> {
    let mut o = Vec::new();
    let l = |o: &mut Vec<u8>, v: u32| o.extend_from_slice(&v.to_be_bytes());
    l(&mut o, hunk::HUNK_HEADER);
    l(&mut o, 0);
    l(&mut o, hunks.len() as u32);
    l(&mut o, 0);
    l(&mut o, hunks.len() as u32 - 1);
    for h in hunks {
        l(&mut o, (h.data.len() as u32 / 4) | h.mem_bits);
    }
    for h in hunks {
        l(&mut o, h.ty);
        l(&mut o, h.data.len() as u32 / 4);
        if h.ty != hunk::HUNK_BSS {
            o.extend_from_slice(&h.data);
        }
        if !h.relocs.is_empty() {
            if h.short {
                l(&mut o, hunk::HUNK_RELOC32SHORT);
                let mut w = Vec::new();
                for (t, offs) in &h.relocs {
                    w.push(offs.len() as u16);
                    w.push(*t as u16);
                    w.extend(offs.iter().map(|&x| x as u16));
                }
                w.push(0);
                if w.len() % 2 == 1 {
                    w.push(0);
                }
                for x in w {
                    o.extend_from_slice(&x.to_be_bytes());
                }
            } else {
                l(&mut o, hunk::HUNK_RELOC32);
                for (t, offs) in &h.relocs {
                    l(&mut o, offs.len() as u32);
                    l(&mut o, *t);
                    for &x in offs {
                        l(&mut o, x);
                    }
                }
                l(&mut o, 0);
            }
        }
        if !h.symbols.is_empty() {
            l(&mut o, hunk::HUNK_SYMBOL);
            for (name, v) in &h.symbols {
                let n = pad4(name.as_bytes());
                l(&mut o, n.len() as u32 / 4);
                o.extend_from_slice(&n);
                l(&mut o, *v);
            }
            l(&mut o, 0);
        }
        l(&mut o, hunk::HUNK_END);
    }
    o
}

/// A hard disk image: an RDB at block 0, one PART block per volume at
/// blocks 1 up, then the volumes one after another, each on whole
/// cylinders of 1 head and 32 blocks (`blocks` is rounded up to that).
#[must_use]
pub fn hard_disk(volumes: &[(&str, Volume)]) -> Vec<u8> {
    let per_cyl = 32u32;
    let mut cyl = 2u32;
    let mut parts = Vec::new();
    for (name, v) in volumes {
        let cyls = v.blocks.div_ceil(per_cyl);
        let mut vol = v.clone();
        vol.blocks = cyls * per_cyl;
        parts.push((name.to_string(), cyl, cyl + cyls - 1, vol));
        cyl += cyls;
    }
    let mut img = vec![0u8; (cyl * per_cyl) as usize * 512];
    {
        let r = &mut img[..512];
        put_u32(r, 0, ID_RDSK);
        put_u32(r, 4, 64);
        put_u32(r, 12, 7);
        put_u32(r, 16, 512);
        put_u32(r, 24, 0xFFFF_FFFF);
        put_u32(r, 28, if parts.is_empty() { 0xFFFF_FFFF } else { 1 });
        put_u32(r, 32, 0xFFFF_FFFF);
        put_u32(r, 36, 0xFFFF_FFFF);
        put_u32(r, 64, cyl);
        put_u32(r, 68, per_cyl);
        put_u32(r, 72, 1);
        let c = block_checksum(&r[..256], 8);
        put_u32(r, 8, c);
    }
    let count = parts.len();
    for (i, (name, low, high, vol)) in parts.into_iter().enumerate() {
        let at = (i + 1) * 512;
        {
            let p = &mut img[at..at + 512];
            put_u32(p, 0, ID_PART);
            put_u32(p, 4, 64);
            put_u32(p, 12, 7);
            put_u32(
                p,
                16,
                if i + 1 < count {
                    i as u32 + 2
                } else {
                    0xFFFF_FFFF
                },
            );
            put_u32(p, 20, 1);
            put_bstr(p, 36, name.as_bytes(), 31);
            let env = [
                16,
                128,
                0,
                1,
                1,
                per_cyl,
                2,
                0,
                0,
                low,
                high,
                30,
                0,
                0x7FFF_FFFF,
                0xFFFF_FFFE,
                0,
                vol.dos.longword(),
            ];
            for (k, &e) in env.iter().enumerate() {
                put_u32(p, 128 + k * 4, e);
            }
            let c = block_checksum(&p[..256], 8);
            put_u32(p, 8, c);
        }
        let s = (low * per_cyl) as usize * 512;
        let bytes = vol.build();
        img[s..s + bytes.len()].copy_from_slice(&bytes);
    }
    img
}

/// A ROM-shaped file of `size` bytes: the `$1114` (or `$1111` for 256 KiB)
/// magic, a `JMP` to `base + 2`, the version words, a body of `fill`,
/// `marker` at offset 0x100, and the right checksum. It is no Kickstart:
/// only the identification is real.
#[must_use]
pub fn rom(size: usize, base: u32, version: (u16, u16), marker: &[u8]) -> Vec<u8> {
    let mut r = vec![0xFFu8; size];
    let magic: u32 = if size == 0x4_0000 {
        0x1111_4EF9
    } else {
        0x1114_4EF9
    };
    put_u32(&mut r, 0, magic);
    put_u32(&mut r, 4, base + 0xD2);
    r[12..14].copy_from_slice(&version.0.to_be_bytes());
    r[14..16].copy_from_slice(&version.1.to_be_bytes());
    r[0x100..0x100 + marker.len()].copy_from_slice(marker);
    put_u32(&mut r, size - 24, 0);
    let c = kickstart::checksum(&r);
    put_u32(&mut r, size - 24, c);
    r
}
