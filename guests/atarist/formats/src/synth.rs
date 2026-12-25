//! Builders of synthetic inputs for tests: formatted FAT12 volumes with
//! files, executable boot sectors, GEMDOS executables, TOS-shaped ROM headers
//! and cartridges. No real software is involved.

use crate::boot::{EXECUTABLE_SUM, seal};
use crate::sectors::Geometry;

const SPC: u8 = 2;
const ROOT_ENTRIES: u16 = 112;

fn dir_entry(name: &str, attr: u8, cluster: u16, size: u32) -> [u8; 32] {
    let mut e = [b' '; 32];
    let (base, ext) = if name.starts_with('.') {
        (name, "")
    } else {
        name.split_once('.').unwrap_or((name, ""))
    };
    for (i, c) in base.bytes().take(8).enumerate() {
        e[i] = c.to_ascii_uppercase();
    }
    for (i, c) in ext.bytes().take(3).enumerate() {
        e[8 + i] = c.to_ascii_uppercase();
    }
    e[11] = attr;
    e[12..32].fill(0);
    e[26..28].copy_from_slice(&cluster.to_le_bytes());
    e[28..32].copy_from_slice(&size.to_le_bytes());
    e
}

struct Builder {
    raw: Vec<u8>,
    fat: Vec<u16>,
    data_first: usize,
    next: u16,
}

impl Builder {
    fn alloc(&mut self, bytes: &[u8]) -> u16 {
        let cluster_bytes = usize::from(SPC) * 512;
        let n = bytes.len().div_ceil(cluster_bytes).max(1);
        let first = self.next;
        for i in 0..n {
            let c = self.next;
            self.next += 1;
            self.fat[usize::from(c)] = if i + 1 == n { 0xFFF } else { c + 1 };
            let at = (self.data_first + (usize::from(c) - 2) * usize::from(SPC)) * 512;
            let chunk = &bytes
                [(i * cluster_bytes).min(bytes.len())..((i + 1) * cluster_bytes).min(bytes.len())];
            self.raw[at..at + chunk.len()].copy_from_slice(chunk);
        }
        first
    }
}

/// The bytes of a FAT12 volume of `geometry`, formatted as TOS formats it, holding `files`.
/// A path may have one directory level (`AUTO/RUN.PRG`).
///
/// # Panics
///
/// The files do not fit.
#[must_use]
pub fn floppy(geometry: Geometry, files: &[(&str, &[u8])]) -> Vec<u8> {
    let total = geometry.bytes() / 512;
    let clusters = total / usize::from(SPC);
    let spf = ((clusters + 2) * 3 / 2).div_ceil(512);
    let root_first = 1 + 2 * spf;
    let root_sectors = usize::from(ROOT_ENTRIES) * 32 / 512;
    let mut b = Builder {
        raw: vec![0u8; geometry.bytes()],
        fat: vec![0u16; clusters + 2],
        data_first: root_first + root_sectors,
        next: 2,
    };
    b.fat[0] = 0xFF9;
    b.fat[1] = 0xFFF;
    let boot = &mut b.raw[..512];
    boot[0] = 0x60;
    boot[1] = 0x38;
    boot[8..11].copy_from_slice(&[0x12, 0x34, 0x56]);
    boot[11..13].copy_from_slice(&512u16.to_le_bytes());
    boot[13] = SPC;
    boot[14..16].copy_from_slice(&1u16.to_le_bytes());
    boot[16] = 2;
    boot[17..19].copy_from_slice(&ROOT_ENTRIES.to_le_bytes());
    boot[19..21].copy_from_slice(&(total as u16).to_le_bytes());
    boot[21] = 0xF9;
    boot[22..24].copy_from_slice(&(spf as u16).to_le_bytes());
    boot[24..26].copy_from_slice(&u16::from(geometry.sectors).to_le_bytes());
    boot[26..28].copy_from_slice(&u16::from(geometry.sides).to_le_bytes());
    let mut root: Vec<[u8; 32]> = Vec::new();
    let mut dirs: Vec<(String, Vec<[u8; 32]>)> = Vec::new();
    for (path, data) in files {
        let c = b.alloc(data);
        let (dir, name) = path.rsplit_once('/').unwrap_or(("", path));
        let e = dir_entry(name, 0, c, data.len() as u32);
        if dir.is_empty() {
            root.push(e);
        } else if let Some(d) = dirs.iter_mut().find(|d| d.0 == dir) {
            d.1.push(e);
        } else {
            dirs.push((dir.to_string(), vec![e]));
        }
    }
    for (name, entries) in dirs {
        let mut body: Vec<u8> = Vec::new();
        body.extend(dir_entry(".", 0x10, 0, 0));
        body.extend(dir_entry("..", 0x10, 0, 0));
        for e in &entries {
            body.extend(e);
        }
        body.resize(usize::from(SPC) * 512, 0);
        let c = b.alloc(&body);
        root.push(dir_entry(&name, 0x10, c, 0));
    }
    for (i, e) in root.iter().enumerate() {
        let at = root_first * 512 + i * 32;
        b.raw[at..at + 32].copy_from_slice(e);
    }
    let mut fat_bytes = vec![0u8; spf * 512];
    for (n, &v) in b.fat.iter().enumerate() {
        let at = n * 3 / 2;
        if n.is_multiple_of(2) {
            fat_bytes[at] = v as u8;
            fat_bytes[at + 1] = (fat_bytes[at + 1] & 0xF0) | ((v >> 8) as u8 & 0x0F);
        } else {
            fat_bytes[at] = (fat_bytes[at] & 0x0F) | ((v as u8 & 0x0F) << 4);
            fat_bytes[at + 1] = (v >> 4) as u8;
        }
    }
    for copy in 0..2 {
        let at = (1 + copy * spf) * 512;
        b.raw[at..at + fat_bytes.len()].copy_from_slice(&fat_bytes);
    }
    b.raw
}

/// Make the boot sector of a raw image executable with `code` after the parameter block.
pub fn make_bootable(raw: &mut [u8], code: &[u8]) {
    raw[0] = 0x60;
    raw[1] = 0x1C;
    raw[0x1E..0x1E + code.len()].copy_from_slice(code);
    seal(&mut raw[..512], EXECUTABLE_SUM);
}

/// A GEMDOS executable with `text`, `data`, `bss` bytes of BSS and fixups at `relocs`
/// (sorted offsets into text and data).
#[must_use]
pub fn program(text: &[u8], data: &[u8], bss: u32, relocs: &[u32]) -> Vec<u8> {
    let mut out = Vec::new();
    out.extend_from_slice(&crate::prg::MAGIC.to_be_bytes());
    for v in [text.len() as u32, data.len() as u32, bss, 0, 0, 0] {
        out.extend_from_slice(&v.to_be_bytes());
    }
    out.extend_from_slice(&0u16.to_be_bytes());
    out.extend_from_slice(text);
    out.extend_from_slice(data);
    match relocs.split_first() {
        None => out.extend_from_slice(&0u32.to_be_bytes()),
        Some((&first, rest)) => {
            out.extend_from_slice(&first.to_be_bytes());
            let mut at = first;
            for &r in rest {
                let mut d = r - at;
                while d > 254 {
                    out.push(1);
                    d -= 254;
                }
                out.push(d as u8);
                at = r;
            }
            out.push(0);
        }
    }
    out
}

/// A ROM of `size` bytes with a TOS-shaped header at `base`, version `version`, PAL or not.
#[must_use]
pub fn tos_rom(size: usize, base: u32, version: u16, pal: bool) -> Vec<u8> {
    let mut r = vec![0u8; size];
    r[0..2].copy_from_slice(&0x602Eu16.to_be_bytes());
    r[2..4].copy_from_slice(&version.to_be_bytes());
    r[4..8].copy_from_slice(&(base + 0x30).to_be_bytes());
    r[8..12].copy_from_slice(&base.to_be_bytes());
    r[0x18..0x1C].copy_from_slice(&0x0101_2000u32.to_be_bytes());
    r[0x1C..0x1E].copy_from_slice(&u16::from(pal).to_be_bytes());
    r
}

/// A 128 KiB application cartridge holding programs `names`, each a 4-byte stub.
#[must_use]
pub fn cartridge(names: &[&str]) -> Vec<u8> {
    let mut r = vec![0u8; crate::rom::CART_SIZE];
    r[0..4].copy_from_slice(&crate::rom::CART_APPLICATION.to_be_bytes());
    let mut at = 4usize;
    for (i, name) in names.iter().enumerate() {
        let next = if i + 1 == names.len() {
            0
        } else {
            0x00FA_0000 + (at + 64) as u32
        };
        r[at..at + 4].copy_from_slice(&next.to_be_bytes());
        r[at + 8..at + 12].copy_from_slice(&(0x00FA_0000 + 0x1000 + i as u32 * 4).to_be_bytes());
        r[at + 16..at + 20].copy_from_slice(&4u32.to_be_bytes());
        r[at + 20..at + 20 + name.len()].copy_from_slice(name.as_bytes());
        at += 64;
    }
    r
}
