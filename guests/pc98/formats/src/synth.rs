//! Synthetic PC-98 images and files, built from the layouts alone. Names and
//! contents are made up; no retail data is involved.

use relift_diskimg::{HddFormat, HddGeometry, HddImage};

use crate::fat::FatKind;

/// The layout of a synthetic FAT volume.
#[derive(Debug, Clone, Copy)]
pub struct Layout {
    /// Bytes per logical sector.
    pub bytes_per_sector: u16,
    /// Sectors per cluster.
    pub sectors_per_cluster: u8,
    /// Reserved sectors.
    pub reserved: u16,
    /// Number of FATs.
    pub fats: u8,
    /// Root directory entries.
    pub root_entries: u16,
    /// Total sectors.
    pub total_sectors: u32,
    /// Media byte.
    pub media: u8,
    /// Sectors per FAT.
    pub sectors_per_fat: u16,
    /// Write the BPB into the boot sector.
    pub bpb: bool,
}

impl Layout {
    /// A small FAT12 volume of 1024-byte sectors, 235 data clusters.
    #[must_use]
    pub fn fat12_1024() -> Self {
        Self {
            bytes_per_sector: 1024,
            sectors_per_cluster: 1,
            reserved: 1,
            fats: 2,
            root_entries: 64,
            total_sectors: 240,
            media: 0xF8,
            sectors_per_fat: 1,
            bpb: true,
        }
    }

    /// A FAT16 volume of 2048-byte sectors, one sector per cluster.
    #[must_use]
    pub fn fat16_2048() -> Self {
        Self {
            bytes_per_sector: 2048,
            sectors_per_cluster: 1,
            reserved: 1,
            fats: 2,
            root_entries: 128,
            total_sectors: 5100,
            media: 0xF8,
            sectors_per_fat: 5,
            bpb: true,
        }
    }

    /// A FAT12 volume of 512-byte sectors with 4-sector clusters.
    #[must_use]
    pub fn fat12_512() -> Self {
        Self {
            bytes_per_sector: 512,
            sectors_per_cluster: 4,
            reserved: 1,
            fats: 2,
            root_entries: 112,
            total_sectors: 1440,
            media: 0xF9,
            sectors_per_fat: 3,
            bpb: true,
        }
    }

    /// A FAT12 volume of 256-byte sectors.
    #[must_use]
    pub fn fat12_256() -> Self {
        Self {
            bytes_per_sector: 256,
            sectors_per_cluster: 2,
            reserved: 1,
            fats: 1,
            root_entries: 32,
            total_sectors: 600,
            media: 0xF8,
            sectors_per_fat: 3,
            bpb: true,
        }
    }

    /// The old NEC 2HD floppy: 77 cylinders of 2 heads of 8 sectors of 1024
    /// bytes, media `FE`, no BPB.
    #[must_use]
    pub fn nec_2hd() -> Self {
        Self {
            bytes_per_sector: 1024,
            sectors_per_cluster: 1,
            reserved: 1,
            fats: 2,
            root_entries: 192,
            total_sectors: 1232,
            media: 0xFE,
            sectors_per_fat: 2,
            bpb: false,
        }
    }

    /// The 2DD 640K layout: 512-byte sectors, 2 per cluster.
    #[must_use]
    pub fn dd_640() -> Self {
        Self {
            bytes_per_sector: 512,
            sectors_per_cluster: 2,
            reserved: 1,
            fats: 2,
            root_entries: 112,
            total_sectors: 1280,
            media: 0xFB,
            sectors_per_fat: 2,
            bpb: false,
        }
    }

    fn root_sectors(&self) -> u32 {
        (u32::from(self.root_entries) * 32).div_ceil(u32::from(self.bytes_per_sector))
    }

    /// The first sector of the first FAT.
    #[must_use]
    pub fn fat_sector(&self) -> u32 {
        u32::from(self.reserved)
    }

    /// The first sector of the root directory.
    #[must_use]
    pub fn root_sector(&self) -> u32 {
        u32::from(self.reserved) + u32::from(self.fats) * u32::from(self.sectors_per_fat)
    }

    /// The first sector of the data area.
    #[must_use]
    pub fn data_sector(&self) -> u32 {
        self.root_sector() + self.root_sectors()
    }

    /// The data clusters.
    #[must_use]
    pub fn clusters(&self) -> u32 {
        (self.total_sectors - self.data_sector()) / u32::from(self.sectors_per_cluster)
    }

    /// The FAT variant the cluster count gives.
    #[must_use]
    pub fn kind(&self) -> FatKind {
        if self.clusters() < 4085 {
            FatKind::Fat12
        } else {
            FatKind::Fat16
        }
    }

    /// Byte offset of the FAT entry bytes of `cluster` in the volume (first FAT copy).
    #[must_use]
    pub fn fat_entry_offset(&self, cluster: u32) -> usize {
        let base = self.fat_sector() as usize * usize::from(self.bytes_per_sector);
        match self.kind() {
            FatKind::Fat12 => base + (cluster + cluster / 2) as usize,
            FatKind::Fat16 => base + cluster as usize * 2,
        }
    }
}

/// An item of a synthetic volume.
#[derive(Debug, Clone, Copy)]
pub enum Item<'a> {
    /// A directory at an absolute path.
    Dir(&'a str),
    /// A file at an absolute path with its content.
    File(&'a str, &'a [u8]),
    /// A volume label.
    Label(&'a str),
}

fn short_name(n: &str) -> [u8; 11] {
    let mut out = [b' '; 11];
    if n.starts_with('.') {
        out[..n.len()].copy_from_slice(n.as_bytes());
        return out;
    }
    let (name, ext) = n.rsplit_once('.').unwrap_or((n, ""));
    for (i, b) in name.bytes().take(8).enumerate() {
        out[i] = b.to_ascii_uppercase();
    }
    for (i, b) in ext.bytes().take(3).enumerate() {
        out[8 + i] = b.to_ascii_uppercase();
    }
    out
}

fn entry(name: [u8; 11], attr: u8, cluster: u16, size: u32) -> [u8; 32] {
    let mut e = [0u8; 32];
    e[..11].copy_from_slice(&name);
    e[11] = attr;
    e[22..24].copy_from_slice(&(10u16 << 11 | 30 << 5 | 5).to_le_bytes());
    e[24..26].copy_from_slice(&((46u16 << 9) | (6 << 5) | 15).to_le_bytes());
    e[26..28].copy_from_slice(&cluster.to_le_bytes());
    e[28..32].copy_from_slice(&size.to_le_bytes());
    e
}

fn set_fat(fat: &mut [u8], kind: FatKind, c: usize, v: u16) {
    match kind {
        FatKind::Fat16 => fat[c * 2..c * 2 + 2].copy_from_slice(&v.to_le_bytes()),
        FatKind::Fat12 => {
            let at = c + c / 2;
            let w = u16::from_le_bytes([fat[at], fat[at + 1]]);
            let w = if c & 1 == 1 {
                (w & 0x000F) | (v << 4)
            } else {
                (w & 0xF000) | (v & 0x0FFF)
            };
            fat[at..at + 2].copy_from_slice(&w.to_le_bytes());
        }
    }
}

/// Builds a volume of `layout` holding `items`, which must list a directory
/// before what is inside it. Each directory takes one cluster.
///
/// # Panics
///
/// When an item does not fit or its parent is missing: this is test input.
#[must_use]
pub fn volume(layout: &Layout, items: &[Item<'_>]) -> Vec<u8> {
    let bps = usize::from(layout.bytes_per_sector);
    let cb = bps * usize::from(layout.sectors_per_cluster);
    let kind = layout.kind();
    let mut vol = vec![0u8; layout.total_sectors as usize * bps];
    let mut fat = vec![0u8; usize::from(layout.sectors_per_fat) * bps];
    set_fat(&mut fat, kind, 0, 0xF00 | u16::from(layout.media));
    set_fat(
        &mut fat,
        kind,
        1,
        if kind == FatKind::Fat12 {
            0xFFF
        } else {
            0xFFFF
        },
    );
    let eoc: u16 = if kind == FatKind::Fat12 {
        0xFFF
    } else {
        0xFFFF
    };
    let mut next = 2u32;
    let mut data = vec![0u8; layout.clusters() as usize * cb];
    let mut dirs: Vec<(String, u16, Vec<[u8; 32]>)> = vec![(String::new(), 0, Vec::new())];
    let alloc = |next: &mut u32, fat: &mut [u8], n: usize| -> u16 {
        let first = *next;
        for i in 0..n {
            let c = *next + i as u32;
            let v = if i + 1 == n { eoc } else { (c + 1) as u16 };
            set_fat(fat, kind, c as usize, v);
        }
        *next += n as u32;
        assert!(*next - 2 <= layout.clusters(), "synthetic volume is full");
        first as u16
    };
    for item in items {
        match *item {
            Item::Label(l) => {
                let mut n = [b' '; 11];
                for (i, b) in l.bytes().take(11).enumerate() {
                    n[i] = b.to_ascii_uppercase();
                }
                dirs[0].2.push(entry(n, 0x08, 0, 0));
            }
            Item::Dir(p) | Item::File(p, _) => {
                let (parent, name) = p.rsplit_once('/').expect("an absolute path");
                let at = dirs
                    .iter()
                    .position(|d| d.0 == parent)
                    .expect("the parent directory is listed first");
                match *item {
                    Item::Dir(_) => {
                        let c = alloc(&mut next, &mut fat, 1);
                        let up = dirs[at].1;
                        dirs[at].2.push(entry(short_name(name), 0x10, c, 0));
                        let sub = vec![
                            entry(short_name("."), 0x10, c, 0),
                            entry(short_name(".."), 0x10, up, 0),
                        ];
                        dirs.push((p.to_owned(), c, sub));
                    }
                    Item::File(_, content) => {
                        let first = if content.is_empty() {
                            0
                        } else {
                            let n = content.len().div_ceil(cb);
                            let first = alloc(&mut next, &mut fat, n);
                            let start = (u32::from(first) - 2) as usize * cb;
                            data[start..start + content.len()].copy_from_slice(content);
                            first
                        };
                        dirs[at]
                            .2
                            .push(entry(short_name(name), 0x20, first, content.len() as u32));
                    }
                    Item::Label(_) => {}
                }
            }
        }
    }
    let root_at = layout.root_sector() as usize * bps;
    for (path, cluster, entries) in &dirs {
        let bytes: Vec<u8> = entries.iter().flatten().copied().collect();
        if path.is_empty() {
            assert!(
                bytes.len() <= usize::from(layout.root_entries) * 32,
                "root is full"
            );
            vol[root_at..root_at + bytes.len()].copy_from_slice(&bytes);
        } else {
            assert!(bytes.len() <= cb, "directory cluster is full");
            let start = (u32::from(*cluster) - 2) as usize * cb;
            data[start..start + bytes.len()].copy_from_slice(&bytes);
        }
    }
    let data_at = layout.data_sector() as usize * bps;
    vol[data_at..data_at + data.len()].copy_from_slice(&data);
    for f in 0..usize::from(layout.fats) {
        let at = (layout.fat_sector() as usize + f * usize::from(layout.sectors_per_fat)) * bps;
        vol[at..at + fat.len()].copy_from_slice(&fat);
    }
    if layout.bpb {
        write_boot(layout, &mut vol);
    } else {
        vol[0] = 0xEB;
        vol[4..8].copy_from_slice(b"IPL1");
    }
    vol
}

fn write_boot(l: &Layout, vol: &mut [u8]) {
    vol[0..3].copy_from_slice(&[0xEB, 0x3C, 0x90]);
    vol[3..11].copy_from_slice(b"SYNTH   ");
    vol[11..13].copy_from_slice(&l.bytes_per_sector.to_le_bytes());
    vol[13] = l.sectors_per_cluster;
    vol[14..16].copy_from_slice(&l.reserved.to_le_bytes());
    vol[16] = l.fats;
    vol[17..19].copy_from_slice(&l.root_entries.to_le_bytes());
    if l.total_sectors <= 0xFFFF {
        vol[19..21].copy_from_slice(&(l.total_sectors as u16).to_le_bytes());
    } else {
        vol[32..36].copy_from_slice(&l.total_sectors.to_le_bytes());
    }
    vol[21] = l.media;
    vol[22..24].copy_from_slice(&l.sectors_per_fat.to_le_bytes());
    vol[24..26].copy_from_slice(&8u16.to_le_bytes());
    vol[26..28].copy_from_slice(&2u16.to_le_bytes());
    let n = vol.len();
    vol[n.min(l.bytes_per_sector as usize) - 2..n.min(l.bytes_per_sector as usize)]
        .copy_from_slice(&[0x55, 0xAA]);
}

/// The geometry of the synthetic hard disk: 16 cylinders of 4 heads of 8
/// sectors of 512 bytes.
#[must_use]
pub fn hdd_geometry() -> HddGeometry {
    HddGeometry {
        cylinders: 16,
        heads: 4,
        sectors_per_track: 8,
        sector_size: 512,
    }
}

/// Bytes of one cylinder of [`hdd_geometry`].
pub const HDD_CYLINDER_BYTES: usize = 4 * 8 * 512;

/// The volume of the synthetic hard disk: 1024-byte sectors, 240 of them.
#[must_use]
pub fn hdd_layout() -> Layout {
    Layout::fat12_1024()
}

/// One 32-byte partition table entry.
#[must_use]
pub fn partition_entry(mid: u8, sid: u8, start_cyl: u16, end_cyl: u16, name: &str) -> [u8; 32] {
    let mut e = [0u8; 32];
    e[0] = mid;
    e[1] = sid;
    e[4..8].copy_from_slice(&[0, 0, start_cyl as u8, (start_cyl >> 8) as u8]);
    e[8..12].copy_from_slice(&[0, 0, start_cyl as u8, (start_cyl >> 8) as u8]);
    e[12..16].copy_from_slice(&[7, 3, end_cyl as u8, (end_cyl >> 8) as u8]);
    let mut n = [b' '; 16];
    for (i, b) in name.bytes().take(16).enumerate() {
        n[i] = b;
    }
    e[16..32].copy_from_slice(&n);
    e
}

/// A hard disk of [`hdd_geometry`] with an IPL sector, a partition table
/// holding one bootable FAT12 partition from cylinder 1 on, and `items` in
/// its volume. Returned as the raw sector bytes.
#[must_use]
pub fn hdd_raw(items: &[Item<'_>]) -> Vec<u8> {
    let g = hdd_geometry();
    let mut disk = vec![0u8; g.total_bytes() as usize];
    disk[0] = 0xCB;
    disk[510] = 0x55;
    disk[511] = 0xAA;
    let table = partition_entry(0xA1, 0x81, 1, 15, "SYNTH");
    disk[512..512 + 32].copy_from_slice(&table);
    let vol = volume(&hdd_layout(), items);
    let at = HDD_CYLINDER_BYTES;
    disk[at..at + vol.len()].copy_from_slice(&vol);
    disk
}

/// [`hdd_raw`] wrapped as an HDI file.
#[must_use]
pub fn hdd_hdi(items: &[Item<'_>]) -> Vec<u8> {
    HddImage::from_raw(hdd_geometry(), HddFormat::Hdi, hdd_raw(items)).to_bytes()
}

/// An HDM file (raw 2HD floppy) holding a NEC 2HD volume without a BPB.
#[must_use]
pub fn floppy_2hd_hdm(items: &[Item<'_>]) -> Vec<u8> {
    volume(&Layout::nec_2hd(), items)
}

/// A 2HD floppy volume with a BPB, as an HDM file.
#[must_use]
pub fn floppy_2hd_bpb_hdm(items: &[Item<'_>]) -> Vec<u8> {
    let mut l = Layout::nec_2hd();
    l.bpb = true;
    volume(&l, items)
}

/// A raw 2DD 640K image: 80 cylinders of 2 heads of 8 sectors of 512 bytes.
#[must_use]
pub fn floppy_2dd_raw(items: &[Item<'_>]) -> Vec<u8> {
    volume(&Layout::dd_640(), items)
}

/// An MZ executable with `code` as the load module, the entry at `cs:ip`,
/// the stack at `ss:sp` and the relocations `relocs` as offset and segment.
#[must_use]
pub fn mz(code: &[u8], cs: u16, ip: u16, ss: u16, sp: u16, relocs: &[(u16, u16)]) -> Vec<u8> {
    let table = 28 + relocs.len() * 4;
    let header_paragraphs = table.div_ceil(16).max(2);
    let header = header_paragraphs * 16;
    let total = header + code.len();
    let mut f = vec![0u8; header];
    f[0..2].copy_from_slice(b"MZ");
    f[2..4].copy_from_slice(&((total % 512) as u16).to_le_bytes());
    f[4..6].copy_from_slice(&(total.div_ceil(512) as u16).to_le_bytes());
    f[6..8].copy_from_slice(&(relocs.len() as u16).to_le_bytes());
    f[8..10].copy_from_slice(&(header_paragraphs as u16).to_le_bytes());
    f[10..12].copy_from_slice(&0x10u16.to_le_bytes());
    f[12..14].copy_from_slice(&0xFFFFu16.to_le_bytes());
    f[14..16].copy_from_slice(&ss.to_le_bytes());
    f[16..18].copy_from_slice(&sp.to_le_bytes());
    f[20..22].copy_from_slice(&ip.to_le_bytes());
    f[22..24].copy_from_slice(&cs.to_le_bytes());
    f[24..26].copy_from_slice(&28u16.to_le_bytes());
    for (i, (off, seg)) in relocs.iter().enumerate() {
        f[28 + i * 4..30 + i * 4].copy_from_slice(&off.to_le_bytes());
        f[30 + i * 4..32 + i * 4].copy_from_slice(&seg.to_le_bytes());
    }
    f.extend_from_slice(code);
    f
}

/// A V98 `FONT.ROM` of 0x46800 bytes: patterned bytes where a region
/// `populate` selects (bit 0 ANK 8x8, bit 1 ANK 8x16, bit 2 kanji), zero
/// elsewhere.
#[must_use]
pub fn v98_font(populate: u8) -> Vec<u8> {
    let mut f = vec![0u8; crate::font::V98_SIZE];
    let fill = |f: &mut [u8], from: usize, to: usize| {
        for (i, b) in f[from..to].iter_mut().enumerate() {
            *b = (i as u8) | 1;
        }
    };
    if populate & 1 != 0 {
        fill(&mut f, 0, 0x800);
    }
    if populate & 2 != 0 {
        fill(&mut f, 0x800, 0x1800);
    }
    if populate & 4 != 0 {
        let n = f.len();
        fill(&mut f, 0x1800, n);
    }
    f
}

/// An expanded CG-ROM image of 0x84000 bytes with every region patterned.
#[must_use]
pub fn cgrom_font() -> Vec<u8> {
    let mut f = vec![0u8; crate::font::CGROM_SIZE];
    for (i, b) in f.iter_mut().enumerate() {
        *b = (i as u8) | 1;
    }
    f
}

/// A `font.bmp`: 2048x2048, 1 bit, a 2-entry palette (black, white), rows
/// bottom up, ink as 0 bits. `ank` and `kanji` select which regions get ink.
#[must_use]
pub fn bmp_font(ank: bool, kanji: bool) -> Vec<u8> {
    let mut f = vec![0u8; crate::font::BMP_HEADER];
    f[0..2].copy_from_slice(b"BM");
    let total = crate::font::BMP_HEADER + crate::font::BMP_DATA;
    f[2..6].copy_from_slice(&(total as u32).to_le_bytes());
    f[10..14].copy_from_slice(&(crate::font::BMP_HEADER as u32).to_le_bytes());
    f[14..18].copy_from_slice(&40u32.to_le_bytes());
    f[18..22].copy_from_slice(&2048i32.to_le_bytes());
    f[22..26].copy_from_slice(&2048i32.to_le_bytes());
    f[26..28].copy_from_slice(&1u16.to_le_bytes());
    f[28..30].copy_from_slice(&1u16.to_le_bytes());
    f[34..38].copy_from_slice(&(crate::font::BMP_DATA as u32).to_le_bytes());
    f[58..62].copy_from_slice(&[0xFF, 0xFF, 0xFF, 0]);
    let mut data = vec![0xFFu8; crate::font::BMP_DATA];
    let stride = 256;
    let put = |data: &mut [u8], line: usize, byte: usize| {
        data[(2047 - line) * stride + byte] = 0x18;
    };
    if ank {
        for line in 0..16 {
            put(&mut data, line, 0x41);
        }
    }
    if kanji {
        for line in 0..16 {
            put(&mut data, 16 * 0x30 + line, 2 * 0x24);
        }
    }
    f.extend_from_slice(&data);
    f
}
