//! Synthetic files for tests and tools; never Apple or game data. Every
//! builder writes the layout the readers expect from public format facts
//! and fills code and data with plain counting patterns.

pub mod hfsplus;

use crate::oldworld;
use crate::pef::hash::{hash_index, hash_word};

/// A section to put in a synthetic container.
#[derive(Debug, Clone)]
pub struct Section {
    /// Its name, or `None` for `nameOffset` -1.
    pub name: Option<&'static str>,
    /// `sectionKind`.
    pub kind: u8,
    /// `shareKind`.
    pub share: u8,
    /// `alignment`.
    pub alignment: u8,
    /// `defaultAddress`.
    pub default_address: u32,
    /// The bytes stored in the container (a pattern program for kind 2).
    pub data: Vec<u8>,
    /// `unpackedSize`; `None` for the length of `data`.
    pub unpacked: Option<u32>,
    /// `totalSize`; `None` for `unpackedSize`.
    pub total: Option<u32>,
}

impl Section {
    /// A code section of `len` bytes of a counting pattern.
    pub fn code(len: usize) -> Section {
        Section {
            name: Some("code"),
            kind: 0,
            share: 4,
            alignment: 4,
            default_address: 0,
            data: (0..len).map(|i| (i % 251) as u8).collect(),
            unpacked: None,
            total: None,
        }
    }

    /// An unpacked data section of `data` with `bss` zero bytes after it.
    pub fn data(data: Vec<u8>, bss: u32) -> Section {
        let len = data.len() as u32;
        Section {
            name: Some("data"),
            kind: 1,
            share: 1,
            alignment: 4,
            default_address: 0,
            data,
            unpacked: None,
            total: Some(len + bss),
        }
    }

    /// A pattern-initialized data section of program `pidata` unpacking to
    /// `unpacked` bytes, with `bss` zero bytes after them.
    pub fn pattern(pidata: Vec<u8>, unpacked: u32, bss: u32) -> Section {
        Section {
            name: Some("data"),
            kind: 2,
            share: 1,
            alignment: 4,
            default_address: 0,
            data: pidata,
            unpacked: Some(unpacked),
            total: Some(unpacked + bss),
        }
    }
}

/// An imported library and its symbols: `(class byte, name)`, with flag
/// 0x80 of the class byte for weak.
#[derive(Debug, Clone)]
pub struct Library {
    /// Its name.
    pub name: &'static str,
    /// The options byte (0x80 init before, 0x40 weak).
    pub options: u8,
    /// Its symbols.
    pub symbols: Vec<(u8, &'static str)>,
}

/// An exported symbol: `(name, class, section, value)`.
pub type Export = (&'static str, u8, i16, u32);

/// The loader section of a synthetic container.
#[derive(Debug, Clone, Default)]
pub struct Loader {
    /// `(mainSection, mainOffset)`; `None` for -1.
    pub main: Option<(i32, u32)>,
    /// `(initSection, initOffset)`.
    pub init: Option<(i32, u32)>,
    /// `(termSection, termOffset)`.
    pub term: Option<(i32, u32)>,
    /// The imported libraries.
    pub libraries: Vec<Library>,
    /// `(section, blocks)` per relocated section.
    pub relocs: Vec<(u16, Vec<u16>)>,
    /// The exports.
    pub exports: Vec<Export>,
    /// `exportHashTablePower`.
    pub hash_power: u32,
}

fn put32(v: &mut Vec<u8>, x: u32) {
    v.extend_from_slice(&x.to_be_bytes());
}

fn align(v: &mut Vec<u8>, to: usize) {
    while !v.len().is_multiple_of(to) {
        v.push(0);
    }
}

impl Loader {
    /// The loader section's bytes.
    pub fn bytes(&self) -> Vec<u8> {
        let mut strings = Vec::new();
        let mut string = |s: &str, nul: bool| {
            let at = strings.len() as u32;
            strings.extend_from_slice(s.as_bytes());
            if nul {
                strings.push(0);
            }
            at
        };
        let mut libs = Vec::new();
        let mut syms = Vec::new();
        let mut first = 0u32;
        for l in &self.libraries {
            put32(&mut libs, string(l.name, true));
            put32(&mut libs, 0x0100_0000);
            put32(&mut libs, 0x0100_8000);
            put32(&mut libs, l.symbols.len() as u32);
            put32(&mut libs, first);
            libs.extend_from_slice(&[l.options, 0, 0, 0]);
            for &(class, name) in &l.symbols {
                put32(&mut syms, (u32::from(class) << 24) | string(name, true));
            }
            first += l.symbols.len() as u32;
        }
        let nslot = 1usize << self.hash_power;
        let mut order: Vec<usize> = (0..self.exports.len()).collect();
        let slot_of = |i: usize| {
            hash_index(hash_word(self.exports[i].0.as_bytes()), self.hash_power) as usize
        };
        order.sort_by_key(|&i| slot_of(i));
        let mut slots = vec![(0u32, 0u32); nslot];
        for (pos, &i) in order.iter().enumerate() {
            let s = &mut slots[slot_of(i)];
            if s.0 == 0 {
                s.1 = pos as u32;
            }
            s.0 += 1;
        }
        let mut keys = Vec::new();
        let mut exps = Vec::new();
        for &i in &order {
            let (name, class, section, value) = self.exports[i];
            put32(&mut keys, hash_word(name.as_bytes()));
            put32(&mut exps, (u32::from(class) << 24) | string(name, false));
            put32(&mut exps, value);
            exps.extend_from_slice(&section.to_be_bytes());
        }
        let mut relheads = Vec::new();
        let mut relarea = Vec::new();
        for (section, blocks) in &self.relocs {
            relheads.extend_from_slice(&section.to_be_bytes());
            relheads.extend_from_slice(&[0, 0]);
            put32(&mut relheads, blocks.len() as u32);
            put32(&mut relheads, relarea.len() as u32);
            for b in blocks {
                relarea.extend_from_slice(&b.to_be_bytes());
            }
        }
        let reloc_at = 56 + libs.len() + syms.len() + relheads.len();
        let strings_at = reloc_at + relarea.len();
        let mut hash_at = strings_at + strings.len();
        hash_at += (4 - hash_at % 4) % 4;
        let pair = |p: Option<(i32, u32)>| p.unwrap_or((-1, 0));
        let mut v = Vec::new();
        for (s, o) in [pair(self.main), pair(self.init), pair(self.term)] {
            put32(&mut v, s as u32);
            put32(&mut v, o);
        }
        for x in [
            self.libraries.len() as u32,
            first,
            self.relocs.len() as u32,
            reloc_at as u32,
            strings_at as u32,
            hash_at as u32,
            self.hash_power,
            self.exports.len() as u32,
        ] {
            put32(&mut v, x);
        }
        v.extend(libs);
        v.extend(syms);
        v.extend(relheads);
        v.extend(relarea);
        v.extend(strings);
        align(&mut v, 4);
        for (count, start) in slots {
            put32(&mut v, (count << 18) | start);
        }
        v.extend(keys);
        v.extend(exps);
        v
    }
}

/// A PEF container of architecture `arch` holding `sections` (instantiated
/// kinds first) and, when given, a loader section after them.
pub fn pef(arch: &[u8; 4], sections: &[Section], loader: Option<&Loader>) -> Vec<u8> {
    let mut all: Vec<Section> = sections.to_vec();
    if let Some(l) = loader {
        all.push(Section {
            name: Some("loader"),
            kind: 4,
            share: 0,
            alignment: 4,
            default_address: 0,
            data: l.bytes(),
            unpacked: Some(0),
            total: Some(0),
        });
    }
    let inst = all
        .iter()
        .filter(|s| matches!(s.kind, 0 | 1 | 2 | 3 | 6))
        .count();
    let mut names = Vec::new();
    let name_offsets: Vec<i32> = all
        .iter()
        .map(|s| match s.name {
            Some(n) => {
                let at = names.len() as i32;
                names.extend_from_slice(n.as_bytes());
                names.push(0);
                at
            }
            None => -1,
        })
        .collect();
    let mut v = Vec::new();
    v.extend_from_slice(b"Joy!peff");
    v.extend_from_slice(arch);
    for x in [1u32, 0xB5A2_1C00, 0x0100_0000, 0x0100_0000, 0x0100_8000] {
        put32(&mut v, x);
    }
    v.extend_from_slice(&(all.len() as u16).to_be_bytes());
    v.extend_from_slice(&(inst as u16).to_be_bytes());
    put32(&mut v, 0);
    let headers_at = v.len();
    v.resize(headers_at + all.len() * 28, 0);
    v.extend(names);
    for (i, s) in all.iter().enumerate() {
        align(&mut v, 16);
        let at = v.len() as u32;
        v.extend_from_slice(&s.data);
        let packed = s.data.len() as u32;
        let unpacked = s.unpacked.unwrap_or(packed);
        let total = s.total.unwrap_or(unpacked);
        let h = headers_at + i * 28;
        let mut f = Vec::new();
        for x in [
            name_offsets[i] as u32,
            s.default_address,
            total,
            unpacked,
            packed,
            at,
        ] {
            put32(&mut f, x);
        }
        f.extend_from_slice(&[s.kind, s.share, s.alignment, 0]);
        v[h..h + 28].copy_from_slice(&f);
    }
    v
}

/// One pattern instruction: `opcode` with its first count `count` (in the
/// byte when 1 to 31, else as an argument), then `args` and `data`.
pub fn pi(opcode: u8, count: usize, args: &[usize], data: &[u8]) -> Vec<u8> {
    let mut v = Vec::new();
    if (1..32).contains(&count) {
        v.push((opcode << 5) | count as u8);
    } else {
        v.push(opcode << 5);
        arg(&mut v, count);
    }
    for &a in args {
        arg(&mut v, a);
    }
    v.extend_from_slice(data);
    v
}

fn arg(v: &mut Vec<u8>, x: usize) {
    let mut parts = vec![(x & 0x7F) as u8];
    let mut x = x >> 7;
    while x != 0 {
        parts.push(0x80 | (x & 0x7F) as u8);
        x >>= 7;
    }
    v.extend(parts.iter().rev());
}

/// A `cfrg` member: `(architecture, usage, where, offset, length, name)`.
pub type Member = ([u8; 4], u8, u8, u32, u32, &'static str);

/// A version 1 `cfrg` resource of `members`.
pub fn cfrg(members: &[Member]) -> Vec<u8> {
    let mut v = vec![0u8; 32];
    v[10..12].copy_from_slice(&1u16.to_be_bytes());
    v[30..32].copy_from_slice(&(members.len() as u16).to_be_bytes());
    for &(arch, usage, place, offset, length, name) in members {
        let mut m = Vec::new();
        m.extend_from_slice(&arch);
        m.extend_from_slice(&[0, 0, 0, 1]);
        put32(&mut m, 0x0100_8000);
        put32(&mut m, 0x0100_0000);
        put32(&mut m, 0x0001_0000);
        m.extend_from_slice(&[0, 0, usage, place]);
        put32(&mut m, offset);
        put32(&mut m, length);
        put32(&mut m, 0);
        m.extend_from_slice(&[0, 0]);
        let size = (43 + name.len()).div_ceil(4) * 4;
        m.extend_from_slice(&0u16.to_be_bytes());
        m.extend_from_slice(&(size as u16).to_be_bytes());
        m.push(name.len() as u8);
        m.extend_from_slice(name.as_bytes());
        m.resize(size, 0);
        v.extend(m);
    }
    v
}

/// An Old World ROM image of `size` bytes with a counting pattern, the
/// `$077D` version word, a 68k part of three quarters of it with correct
/// checksums, and a ConfigInfo with correct sums at `configinfo`.
pub fn oldworld(size: usize, configinfo: Option<usize>) -> Vec<u8> {
    let mut v: Vec<u8> = (0..size).map(|i| (i % 253) as u8).collect();
    let m68k = size / 4 * 3;
    v[8..10].copy_from_slice(&oldworld::PPC_ROM_VERSION.to_be_bytes());
    v[0x12..0x14].copy_from_slice(&0x10F2u16.to_be_bytes());
    v[0x40..0x44].copy_from_slice(&(m68k as u32).to_be_bytes());
    v[..4].fill(0);
    v[0x30..0x40].fill(0);
    let mut lanes = [0u32; 4];
    for (i, &c) in v[..m68k].iter().enumerate() {
        lanes[i % 4] = lanes[i % 4].wrapping_add(u32::from(c));
    }
    for (i, l) in lanes.iter().enumerate() {
        v[0x30 + 4 * i..0x34 + 4 * i].copy_from_slice(&l.to_be_bytes());
    }
    let sum = v[..m68k]
        .chunks(2)
        .map(|w| (u32::from(w[0]) << 8) | u32::from(w[1]))
        .fold(0u32, u32::wrapping_add);
    v[..4].copy_from_slice(&sum.to_be_bytes());
    if let Some(at) = configinfo {
        let base = (-(at as i64)) as u32;
        let mut f = Vec::new();
        for x in [
            base,
            size as u32,
            2,
            0,
            m68k as u32,
            0x30_0000,
            0x100,
            0x30_1000,
            0x1000,
            0x31_0000,
            0x8000,
            0x32_0000,
            0x4000,
            0x33_0000,
            0x800,
        ] {
            put32(&mut f, x);
        }
        let mut ver = *b"Boot synthetic\0\0";
        ver[15] = 0;
        f.extend_from_slice(&ver);
        v[at + 40..at + 40 + f.len()].copy_from_slice(&f);
        let sums = oldworld::configinfo_sums(&v, at);
        v[at..at + 40].copy_from_slice(&sums);
    }
    v
}

/// LZSS data of `plain` made of literals only (every flag byte `$FF`).
pub fn lzss_literals(plain: &[u8]) -> Vec<u8> {
    let mut out = Vec::new();
    for chunk in plain.chunks(8) {
        out.push(0xFF);
        out.extend_from_slice(chunk);
    }
    out
}

/// A parcel child: `(type, flags, lzss, name, data)`; `data` is stored
/// LZSS-compressed with literals when `lzss` is set.
pub type Child = ([u8; 4], u32, bool, &'static str, Vec<u8>);

/// A parcel: `(type, flags, a, b, children)`.
pub type Parcel = ([u8; 4], u32, &'static str, &'static str, Vec<Child>);

fn fixed(v: &mut Vec<u8>, s: &str, len: usize) {
    let at = v.len();
    v.extend_from_slice(s.as_bytes());
    v.resize(at + len, 0);
}

/// A `prcl` blob of `parcels`, children's data after each node header,
/// with a CRC-32 on children whose flags have bit 4.
pub fn parcels(parcels: &[Parcel]) -> Vec<u8> {
    let mut v = Vec::new();
    v.extend_from_slice(b"prcl");
    put32(&mut v, 0x0100_0000);
    put32(&mut v, 0x14);
    put32(&mut v, 0);
    put32(&mut v, 0);
    let mut link_at = 12;
    for (ostype, flags, a, b, children) in parcels {
        let at = v.len();
        v[link_at..link_at + 4].copy_from_slice(&(at as u32).to_be_bytes());
        link_at = at;
        let hdr = 88 + children.len() * 60;
        v.resize(at + hdr, 0);
        let mut entries = Vec::new();
        for (cty, cflags, lz, name, data) in children {
            let packed = if *lz {
                lzss_literals(data)
            } else {
                data.clone()
            };
            let ptr = v.len() as u32;
            v.extend_from_slice(&packed);
            align(&mut v, 4);
            let mut e = Vec::new();
            e.extend_from_slice(cty);
            put32(&mut e, *cflags);
            e.extend_from_slice(if *lz { b"lzss" } else { &[0; 4] });
            put32(&mut e, data.len() as u32);
            let ck = if cflags & 4 != 0 {
                crate::newworld::crc32(&packed)
            } else {
                0
            };
            put32(&mut e, ck);
            put32(&mut e, packed.len() as u32);
            put32(&mut e, ptr);
            fixed(&mut e, name, 32);
            entries.extend(e);
        }
        let mut n = Vec::new();
        put32(&mut n, 0);
        n.extend_from_slice(ostype);
        put32(&mut n, hdr as u32);
        put32(&mut n, *flags);
        put32(&mut n, children.len() as u32);
        put32(&mut n, 60);
        fixed(&mut n, a, 32);
        fixed(&mut n, b, 32);
        n.extend(entries);
        v[at..at + hdr].copy_from_slice(&n);
    }
    v
}

/// A `Mac OS ROM` bootinfo file: the `<CHRP-BOOT>` script (CR line ends)
/// naming a synthetic ELF stand-in and `payload` (a parcel blob, or LZSS
/// data when `lzss` is set) through its constants.
pub fn newworld(payload: &[u8], lzss: bool) -> Vec<u8> {
    let base = if lzss { "lzss" } else { "parcels" };
    let elf: Vec<u8> = b"\x7fELF synthetic stand-in".to_vec();
    let script = |elf_at: usize, pay_at: usize, info: usize| {
        format!(
            "<CHRP-BOOT>\r<COMPATIBLE>\rMacRISC MacRISC2 MacRISC3\r</COMPATIBLE>\r<DESCRIPTION>\rSynthetic Mac OS ROM\r</DESCRIPTION>\r<BOOT-SCRIPT>\rh# {elf_at:08X} constant elf-offset\rh# {:08X} constant elf-size\rh# {pay_at:08X} constant {base}-offset\rh# {:08X} constant {base}-size\rh# {info:08X} constant info-size\r\" /chosen\" find-package\r</BOOT-SCRIPT>\r<OS-BADGE-ICONS>\r1010\r0000\r</OS-BADGE-ICONS>\r</CHRP-BOOT>\r",
            elf.len(),
            payload.len()
        )
    };
    let len = script(0, 0, 0).len() + 1;
    let elf_at = len.div_ceil(16) * 16;
    let pay_at = elf_at + elf.len();
    let info = pay_at + payload.len();
    let mut v = script(elf_at, pay_at, info).into_bytes();
    v.push(4);
    v.resize(elf_at, 0);
    v.extend(elf);
    v.extend_from_slice(payload);
    v
}
