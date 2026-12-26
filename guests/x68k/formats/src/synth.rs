//! Synthetic images for tests and tools; never game data.

use crate::floppy::XDF_LEN;

/// A node of a synthetic directory tree.
#[derive(Clone, Debug)]
pub enum Node {
    /// A file: the full name with extension as raw bytes, and its content.
    File(Vec<u8>, Vec<u8>),
    /// A directory: its name and its children.
    Dir(Vec<u8>, Vec<Node>),
}

/// A file node from text and bytes.
#[must_use]
pub fn file(name: &str, data: &[u8]) -> Node {
    Node::File(name.as_bytes().to_vec(), data.to_vec())
}

/// A directory node from text.
#[must_use]
pub fn dir(name: &str, children: Vec<Node>) -> Node {
    Node::Dir(name.as_bytes().to_vec(), children)
}

/// The parameters of a synthetic Human68k volume.
#[derive(Clone, Debug)]
pub struct FsSpec {
    /// Bytes per sector.
    pub bytes_per_sector: usize,
    /// Sectors per cluster.
    pub sectors_per_cluster: usize,
    /// Reserved sectors.
    pub reserved: usize,
    /// Number of FATs.
    pub fats: usize,
    /// Root directory entries.
    pub root_entries: usize,
    /// Sectors per FAT.
    pub fat_sectors: usize,
    /// Total sectors.
    pub total_sectors: usize,
    /// Media descriptor.
    pub media: u8,
    /// FAT16 instead of FAT12.
    pub fat16: bool,
    /// Big-endian BPB at 0x12 and big-endian fields; else little-endian at 0x0B.
    pub big: bool,
    /// Write no BPB at all.
    pub no_bpb: bool,
    /// The volume label, raw bytes.
    pub label: Vec<u8>,
}

impl FsSpec {
    /// A 2HD floppy volume: 1232 sectors of 1024 bytes, 2 FATs of 2 sectors.
    #[must_use]
    pub fn floppy() -> FsSpec {
        FsSpec {
            bytes_per_sector: 1024,
            sectors_per_cluster: 1,
            reserved: 1,
            fats: 2,
            root_entries: 192,
            fat_sectors: 2,
            total_sectors: 1232,
            media: 0xFE,
            fat16: false,
            big: true,
            no_bpb: false,
            label: Vec::new(),
        }
    }

    /// A small FAT16 hard disk volume of 8192 sectors of 1024 bytes.
    #[must_use]
    pub fn hard() -> FsSpec {
        FsSpec {
            bytes_per_sector: 1024,
            sectors_per_cluster: 1,
            reserved: 1,
            fats: 2,
            root_entries: 1024,
            fat_sectors: 16,
            total_sectors: 8192,
            media: 0xF7,
            fat16: true,
            big: true,
            no_bpb: false,
            label: Vec::new(),
        }
    }
}

struct Layout<'a> {
    spec: &'a FsSpec,
    fat: Vec<u32>,
    next: u32,
    data: Vec<u8>,
}

fn split_name(name: &[u8]) -> ([u8; 8], [u8; 3], [u8; 10]) {
    let dot = name.iter().rposition(|&b| b == b'.').filter(|&i| i > 0);
    let (base, ext) = match dot {
        Some(i) => (&name[..i], &name[i + 1..]),
        None => (name, &name[..0]),
    };
    let mut n = [b' '; 8];
    let mut n2 = [0u8; 10];
    let mut e = [b' '; 3];
    for (i, &b) in base.iter().enumerate().take(8) {
        n[i] = b;
    }
    for (i, &b) in base.iter().skip(8).enumerate().take(10) {
        n2[i] = b;
    }
    for (i, &b) in ext.iter().enumerate().take(3) {
        e[i] = b;
    }
    if n[0] == 0xE5 {
        n[0] = 0x05;
    }
    (n, e, n2)
}

impl Layout<'_> {
    fn cluster_bytes(&self) -> usize {
        self.spec.bytes_per_sector * self.spec.sectors_per_cluster
    }

    fn alloc(&mut self, bytes: &[u8]) -> u16 {
        let cb = self.cluster_bytes();
        let n = bytes.len().div_ceil(cb).max(1);
        let first = self.next;
        for i in 0..n {
            let c = first + u32::try_from(i).unwrap_or(0);
            let end = if i + 1 == n { 0xFFFF } else { c + 1 };
            while self.fat.len() <= c as usize {
                self.fat.push(0);
            }
            self.fat[c as usize] = end;
        }
        self.next += u32::try_from(n).unwrap_or(0);
        self.data.resize(self.data.len() + n * cb, 0);
        let at = (first as usize - 2) * cb;
        self.data[at..at + bytes.len()].copy_from_slice(bytes);
        u16::try_from(first).unwrap_or(0)
    }

    fn entry(&self, name: &[u8], attr: u8, cluster: u16, size: u32) -> [u8; 32] {
        let (n, e, n2) = split_name(name);
        let mut r = [0u8; 32];
        r[..8].copy_from_slice(&n);
        r[8..11].copy_from_slice(&e);
        r[11] = attr;
        r[12..22].copy_from_slice(&n2);
        let time: u16 = (12 << 11) | (30 << 5) | 15;
        let date: u16 = ((2026 - 1980) << 9) | (12 << 5) | 25;
        if self.spec.big {
            r[0x16..0x18].copy_from_slice(&time.to_be_bytes());
            r[0x18..0x1A].copy_from_slice(&date.to_be_bytes());
        } else {
            r[0x16..0x18].copy_from_slice(&time.to_le_bytes());
            r[0x18..0x1A].copy_from_slice(&date.to_le_bytes());
        }
        r[0x1A..0x1C].copy_from_slice(&cluster.to_le_bytes());
        r[0x1C..0x20].copy_from_slice(&size.to_le_bytes());
        r
    }

    fn dir_bytes(&mut self, nodes: &[Node], parent: Option<u16>, own: u16) -> Vec<u8> {
        let mut out = Vec::new();
        if let Some(p) = parent {
            let mut dot = self.entry(b".", 0x10, own, 0);
            dot[..8].copy_from_slice(b".       ");
            let mut dd = self.entry(b"..", 0x10, p, 0);
            dd[..8].copy_from_slice(b"..      ");
            out.extend_from_slice(&dot);
            out.extend_from_slice(&dd);
        }
        for n in nodes {
            match n {
                Node::File(name, data) => {
                    let c = if data.is_empty() { 0 } else { self.alloc(data) };
                    let size = u32::try_from(data.len()).unwrap_or(0);
                    out.extend_from_slice(&self.entry(name, 0x20, c, size));
                }
                Node::Dir(name, kids) => {
                    let reserved = self.next;
                    let cb = self.cluster_bytes();
                    let need = ((kids.len() + 2) * 32).div_ceil(cb).max(1);
                    let first = u16::try_from(reserved).unwrap_or(0);
                    self.alloc(&vec![0; need * cb]);
                    let body = self.dir_bytes(kids, Some(own), first);
                    let at = (reserved as usize - 2) * cb;
                    self.data[at..at + body.len()].copy_from_slice(&body);
                    out.extend_from_slice(&self.entry(name, 0x10, first, 0));
                }
            }
        }
        out
    }
}

/// Build a Human68k volume of `spec` holding `tree`.
///
/// # Panics
///
/// The tree does not fit the volume or the root directory.
#[must_use]
pub fn human68k(spec: &FsSpec, tree: &[Node]) -> Vec<u8> {
    let mut l = Layout {
        spec,
        fat: vec![0, 0],
        next: 2,
        data: Vec::new(),
    };
    let mut root = Vec::new();
    if !spec.label.is_empty() {
        let mut e = [b' '; 32];
        e[..11].fill(b' ');
        for (i, &b) in spec.label.iter().enumerate().take(11) {
            e[i] = b;
        }
        e[11..].fill(0);
        e[11] = 0x08;
        root.extend_from_slice(&e);
    }
    root.extend(l.dir_bytes(tree, None, 0));
    assert!(root.len() <= spec.root_entries * 32, "root directory full");
    let bps = spec.bytes_per_sector;
    let mut out = vec![0u8; spec.total_sectors * bps];
    out[0] = 0x60;
    out[1] = 0x3C;
    if !spec.no_bpb {
        if spec.big {
            out[0x12..0x14].copy_from_slice(&u16::try_from(bps).unwrap_or(0).to_be_bytes());
            out[0x14] = u8::try_from(spec.sectors_per_cluster).unwrap_or(0);
            out[0x15] = u8::try_from(spec.fats).unwrap_or(0);
            out[0x16..0x18]
                .copy_from_slice(&u16::try_from(spec.reserved).unwrap_or(0).to_be_bytes());
            out[0x18..0x1A]
                .copy_from_slice(&u16::try_from(spec.root_entries).unwrap_or(0).to_be_bytes());
            match u16::try_from(spec.total_sectors) {
                Ok(t) => out[0x1A..0x1C].copy_from_slice(&t.to_be_bytes()),
                Err(_) => out[0x1E..0x22]
                    .copy_from_slice(&u32::try_from(spec.total_sectors).unwrap_or(0).to_be_bytes()),
            }
            out[0x1C] = spec.media;
            out[0x1D] = u8::try_from(spec.fat_sectors).unwrap_or(0);
        } else {
            out[11..13].copy_from_slice(&u16::try_from(bps).unwrap_or(0).to_le_bytes());
            out[13] = u8::try_from(spec.sectors_per_cluster).unwrap_or(0);
            out[14..16].copy_from_slice(&u16::try_from(spec.reserved).unwrap_or(0).to_le_bytes());
            out[16] = u8::try_from(spec.fats).unwrap_or(0);
            out[17..19]
                .copy_from_slice(&u16::try_from(spec.root_entries).unwrap_or(0).to_le_bytes());
            out[19..21]
                .copy_from_slice(&u16::try_from(spec.total_sectors).unwrap_or(0).to_le_bytes());
            out[21] = spec.media;
            out[22..24]
                .copy_from_slice(&u16::try_from(spec.fat_sectors).unwrap_or(0).to_le_bytes());
        }
    }
    l.fat[0] = u32::from(spec.media) | if spec.fat16 { 0xFF00 } else { 0xF00 };
    l.fat[1] = if spec.fat16 { 0xFFFF } else { 0xFFF };
    let mut fat = vec![0u8; spec.fat_sectors * bps];
    for (n, &v) in l.fat.iter().enumerate() {
        if spec.fat16 {
            let b = if spec.big {
                u16::try_from(v & 0xFFFF).unwrap_or(0).to_be_bytes()
            } else {
                u16::try_from(v & 0xFFFF).unwrap_or(0).to_le_bytes()
            };
            fat[n * 2..n * 2 + 2].copy_from_slice(&b);
        } else {
            let v = if v == 0xFFFF { 0xFFF } else { v };
            let off = n + n / 2;
            let mut w = u32::from(u16::from_le_bytes([fat[off], fat[off + 1]]));
            if n % 2 == 1 {
                w = (w & 0x000F) | (v << 4);
            } else {
                w = (w & 0xF000) | v;
            }
            fat[off..off + 2].copy_from_slice(&u16::try_from(w).unwrap_or(0).to_le_bytes());
        }
    }
    for i in 0..spec.fats {
        let at = (spec.reserved + i * spec.fat_sectors) * bps;
        out[at..at + fat.len()].copy_from_slice(&fat);
    }
    let root_at = (spec.reserved + spec.fats * spec.fat_sectors) * bps;
    out[root_at..root_at + root.len()].copy_from_slice(&root);
    let data_at = root_at + (spec.root_entries * 32).div_ceil(bps) * bps;
    assert!(data_at + l.data.len() <= out.len(), "volume full");
    out[data_at..data_at + l.data.len()].copy_from_slice(&l.data);
    out
}

/// A 2HD raw image (XDF/HDM) holding `tree` on a Human68k volume.
#[must_use]
pub fn xdf(tree: &[Node]) -> Vec<u8> {
    let v = human68k(&FsSpec::floppy(), tree);
    assert_eq!(v.len(), XDF_LEN);
    v
}

/// Wrap a raw 2HD image in a DIM container. Tracks whose index is in
/// `skip` are marked absent and left out.
#[must_use]
pub fn dim_from_xdf(raw: &[u8], skip: &[usize]) -> Vec<u8> {
    let mut out = vec![0u8; 0x100];
    out[0] = 0;
    out[0xAB..0xAB + 11].copy_from_slice(b"DIFC HEADER");
    let track = 8 * 1024;
    for t in 0..154 {
        if skip.contains(&t) {
            continue;
        }
        out[1 + t] = 1;
        out.extend_from_slice(&raw[t * track..(t + 1) * track]);
    }
    out
}

/// Wrap a raw 2HD image in a D88 container.
#[must_use]
pub fn d88_from_xdf(raw: &[u8], label: &str) -> Vec<u8> {
    let track = 8 * 1024;
    let mut out = vec![0u8; 0x2B0];
    out[..label.len()].copy_from_slice(label.as_bytes());
    out[0x1B] = 0x20;
    for t in 0..154 {
        let off = u32::try_from(out.len()).unwrap_or(0);
        out[0x20 + t * 4..0x24 + t * 4].copy_from_slice(&off.to_le_bytes());
        for s in 0..8 {
            let mut h = [0u8; 16];
            h[0] = u8::try_from(t / 2).unwrap_or(0);
            h[1] = u8::try_from(t % 2).unwrap_or(0);
            h[2] = u8::try_from(s + 1).unwrap_or(0);
            h[3] = 3;
            h[4..6].copy_from_slice(&8u16.to_le_bytes());
            h[14..16].copy_from_slice(&1024u16.to_le_bytes());
            out.extend_from_slice(&h);
            let at = t * track + s * 1024;
            out.extend_from_slice(&raw[at..at + 1024]);
        }
    }
    let len = u32::try_from(out.len()).unwrap_or(0);
    out[0x1C..0x20].copy_from_slice(&len.to_le_bytes());
    out
}

/// A partition of a synthetic HDS.
#[derive(Clone, Debug)]
pub struct Part {
    /// The 8-byte name.
    pub name: [u8; 8],
    /// The volume bytes.
    pub bytes: Vec<u8>,
}

/// A `Human68k` partition around `bytes`.
#[must_use]
pub fn human_part(bytes: Vec<u8>) -> Part {
    Part {
        name: *b"Human68k",
        bytes,
    }
}

/// Build an HDS image: header, table, partitions from record 32 on.
#[must_use]
pub fn hds(parts: &[Part]) -> Vec<u8> {
    let mut out = vec![0u8; 32 * 1024];
    let mut starts = Vec::new();
    for p in parts {
        starts.push((out.len() / 1024, p.bytes.len() / 1024));
        out.extend_from_slice(&p.bytes);
    }
    let total = out.len() / 512;
    out[..8].copy_from_slice(b"X68SCSI1");
    out[8..10].copy_from_slice(&0x0200u16.to_be_bytes());
    out[0x0A..0x0E].copy_from_slice(&u32::try_from(total - 1).unwrap_or(0).to_be_bytes());
    out[0x0E..0x10].copy_from_slice(&0x0100u16.to_be_bytes());
    out[0x10..0x10 + 18].copy_from_slice(b"synthetic SxSI HDD");
    out[0x800..0x804].copy_from_slice(b"X68K");
    let end = u32::try_from(out.len() / 1024).unwrap_or(0);
    out[0x804..0x808].copy_from_slice(&end.to_be_bytes());
    out[0x808..0x80C].copy_from_slice(&u32::try_from(total - 1).unwrap_or(0).to_be_bytes());
    out[0x80C..0x810].copy_from_slice(&u32::try_from(total - 1).unwrap_or(0).to_be_bytes());
    for (i, (p, (start, records))) in parts.iter().zip(starts).enumerate() {
        let at = 0x810 + i * 16;
        out[at..at + 8].copy_from_slice(&p.name);
        let word = (2u32 << 24) | u32::try_from(start).unwrap_or(0);
        out[at + 8..at + 12].copy_from_slice(&word.to_be_bytes());
        out[at + 12..at + 16].copy_from_slice(&u32::try_from(records).unwrap_or(0).to_be_bytes());
    }
    out
}

/// A raw SASI image of `sectors` 256-byte sectors with a pattern.
#[must_use]
pub fn hdf(sectors: usize) -> Vec<u8> {
    (0..sectors * 256).map(|i| (i % 251) as u8).collect()
}

/// A raw 2HD image of 1232 sectors, each filled with its own sector number.
#[must_use]
pub fn numbered_xdf() -> Vec<u8> {
    let mut v = Vec::with_capacity(XDF_LEN);
    for s in 0..1232usize {
        v.extend(std::iter::repeat_n((s % 251) as u8, 1024));
    }
    v
}

/// A synthetic `.X` file. `fixups` are offsets into text plus data of
/// big-endian longs that the loader relocates.
#[must_use]
pub fn hu(
    text: &[u8],
    data: &[u8],
    bss: u32,
    fixups: &[u32],
    entry: u32,
    symbols: &[u8],
) -> Vec<u8> {
    let mut reloc = Vec::new();
    let mut prev = 0u32;
    for &f in fixups {
        let d = f - prev;
        prev = f;
        if d <= 0xFFFF && d != 1 {
            reloc.extend_from_slice(&u16::try_from(d).unwrap_or(0).to_be_bytes());
        } else {
            reloc.extend_from_slice(&1u16.to_be_bytes());
            reloc.extend_from_slice(&d.to_be_bytes());
        }
    }
    let mut out = vec![0u8; 64];
    out[..2].copy_from_slice(b"HU");
    out[8..12].copy_from_slice(&entry.to_be_bytes());
    out[12..16].copy_from_slice(&u32::try_from(text.len()).unwrap_or(0).to_be_bytes());
    out[16..20].copy_from_slice(&u32::try_from(data.len()).unwrap_or(0).to_be_bytes());
    out[20..24].copy_from_slice(&bss.to_be_bytes());
    out[24..28].copy_from_slice(&u32::try_from(reloc.len()).unwrap_or(0).to_be_bytes());
    out[28..32].copy_from_slice(&u32::try_from(symbols.len()).unwrap_or(0).to_be_bytes());
    out.extend_from_slice(text);
    out.extend_from_slice(data);
    out.extend_from_slice(&reloc);
    out.extend_from_slice(symbols);
    out
}

/// A `.X` file with a hand-written relocation stream.
#[must_use]
pub fn hu_raw_reloc(text: &[u8], reloc: &[u8]) -> Vec<u8> {
    let mut out = vec![0u8; 64];
    out[..2].copy_from_slice(b"HU");
    out[12..16].copy_from_slice(&u32::try_from(text.len()).unwrap_or(0).to_be_bytes());
    out[24..28].copy_from_slice(&u32::try_from(reloc.len()).unwrap_or(0).to_be_bytes());
    out.extend_from_slice(text);
    out.extend_from_slice(reloc);
    out
}
