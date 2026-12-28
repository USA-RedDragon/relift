//! Synthetic 3DS files for tests: 3DSX, RomFS, ExeFS, SMDH, NCCH and CRO
//! images built from specs, with valid hashes and tables.

use sha2::{Digest, Sha256};

use crate::bytes::align_up;
use crate::cro::{HASHES, HEADER_SIZE};
use crate::lz;
use crate::romfs::{bucket_count, path_hash};
use crate::x3dsx::PAGE;

fn sha(d: &[u8]) -> [u8; 32] {
    Sha256::digest(d).into()
}

fn put32(v: &mut [u8], at: usize, x: u32) {
    v[at..at + 4].copy_from_slice(&x.to_le_bytes());
}

fn put64(v: &mut [u8], at: usize, x: u64) {
    v[at..at + 8].copy_from_slice(&x.to_le_bytes());
}

fn pad_to(v: &mut Vec<u8>, align: usize) {
    let n = align_up(v.len() as u64, align as u64) as usize;
    v.resize(n, 0);
}

fn utf16le(s: &str) -> Vec<u8> {
    s.encode_utf16().flat_map(u16::to_le_bytes).collect()
}

/// `len` deterministic bytes from `seed`.
pub fn pattern(len: usize, seed: u8) -> Vec<u8> {
    (0..len)
        .map(|i| {
            (i as u8)
                .wrapping_mul(31)
                .wrapping_add(seed)
                .rotate_left(i as u32 % 7)
        })
        .collect()
}

/// A word list as little-endian bytes.
pub fn words(w: &[u32]) -> Vec<u8> {
    w.iter().flat_map(|x| x.to_le_bytes()).collect()
}

/// A 3DSX file.
#[derive(Clone, Debug, Default)]
pub struct X3dsxSpec {
    /// Code words, before relocation.
    pub code: Vec<u32>,
    /// Read-only data words.
    pub rodata: Vec<u32>,
    /// Initialized data words.
    pub data: Vec<u32>,
    /// BSS bytes, a multiple of 4.
    pub bss: u32,
    /// Absolute relocation runs per segment.
    pub abs: [Vec<(u16, u16)>; 3],
    /// Relative relocation runs per segment.
    pub rel: [Vec<(u16, u16)>; 3],
    /// An SMDH to embed.
    pub smdh: Option<Vec<u8>>,
    /// A level 3 RomFS to embed.
    pub romfs: Option<Vec<u8>>,
}

/// Build a 3DSX file.
pub fn x3dsx(spec: &X3dsxSpec) -> Vec<u8> {
    let ext = spec.smdh.is_some() || spec.romfs.is_some();
    let hs: usize = if ext { 44 } else { 32 };
    let mut out = vec![0u8; hs + 24];
    out[..4].copy_from_slice(b"3DSX");
    out[4..6].copy_from_slice(&(hs as u16).to_le_bytes());
    out[6..8].copy_from_slice(&8u16.to_le_bytes());
    put32(&mut out, 16, spec.code.len() as u32 * 4);
    put32(&mut out, 20, spec.rodata.len() as u32 * 4);
    put32(&mut out, 24, spec.data.len() as u32 * 4 + spec.bss);
    put32(&mut out, 28, spec.bss);
    for i in 0..3 {
        put32(&mut out, hs + 8 * i, spec.abs[i].len() as u32);
        put32(&mut out, hs + 8 * i + 4, spec.rel[i].len() as u32);
    }
    out.extend(words(&spec.code));
    out.extend(words(&spec.rodata));
    out.extend(words(&spec.data));
    for i in 0..3 {
        for (skip, patch) in spec.abs[i].iter().chain(&spec.rel[i]) {
            out.extend(skip.to_le_bytes());
            out.extend(patch.to_le_bytes());
        }
    }
    if ext {
        pad_to(&mut out, 4);
        let smdh_at = out.len();
        if let Some(s) = &spec.smdh {
            out.extend(s);
            put32(&mut out, 32, smdh_at as u32);
            put32(&mut out, 36, s.len() as u32);
        }
        if let Some(r) = &spec.romfs {
            pad_to(&mut out, 4);
            let at = out.len();
            put32(&mut out, 40, at as u32);
            out.extend(r);
        }
    }
    out
}

struct DirNode {
    name: String,
    parent: usize,
    dirs: Vec<usize>,
    files: Vec<usize>,
}

/// Build a bare level 3 RomFS from `(path, data)` pairs.
pub fn romfs_level3(files: &[(&str, Vec<u8>)]) -> Vec<u8> {
    let mut dirs = vec![DirNode {
        name: String::new(),
        parent: 0,
        dirs: Vec::new(),
        files: Vec::new(),
    }];
    let mut leaf: Vec<(usize, String, &Vec<u8>)> = Vec::new();
    let mut sorted: Vec<&(&str, Vec<u8>)> = files.iter().collect();
    sorted.sort_by(|a, b| a.0.cmp(b.0));
    for (path, data) in sorted {
        let parts: Vec<&str> = path.split('/').collect();
        let mut cur = 0;
        for part in &parts[..parts.len() - 1] {
            let existing = dirs[cur]
                .dirs
                .iter()
                .copied()
                .find(|d| dirs[*d].name == *part);
            cur = match existing {
                Some(d) => d,
                None => {
                    dirs.push(DirNode {
                        name: (*part).to_owned(),
                        parent: cur,
                        dirs: Vec::new(),
                        files: Vec::new(),
                    });
                    let id = dirs.len() - 1;
                    dirs[cur].dirs.push(id);
                    id
                }
            };
        }
        leaf.push((cur, parts[parts.len() - 1].to_owned(), data));
        let id = leaf.len() - 1;
        dirs[cur].files.push(id);
    }
    let mut order = vec![0usize];
    let mut i = 0;
    while i < order.len() {
        let d = order[i];
        order.extend(dirs[d].dirs.iter().copied());
        i += 1;
    }
    let mut dir_off = vec![0u32; dirs.len()];
    let mut at = 0u32;
    for d in &order {
        dir_off[*d] = at;
        at += 0x18 + align_up(utf16le(&dirs[*d].name).len() as u64, 4) as u32;
    }
    let dir_meta_len = at;
    let mut file_order = Vec::new();
    for d in &order {
        file_order.extend(dirs[*d].files.iter().copied());
    }
    let mut file_off = vec![0u32; leaf.len()];
    let mut at = 0u32;
    for f in &file_order {
        file_off[*f] = at;
        at += 0x20 + align_up(utf16le(&leaf[*f].1).len() as u64, 4) as u32;
    }
    let file_meta_len = at;
    let dir_buckets = bucket_count(dirs.len() as u32);
    let file_buckets = bucket_count(leaf.len() as u32);
    let mut dir_table = vec![0xFFFF_FFFFu32; dir_buckets as usize];
    let mut file_table = vec![0xFFFF_FFFFu32; file_buckets as usize];
    let mut dir_meta = vec![0u8; dir_meta_len as usize];
    for d in &order {
        let n = &dirs[*d];
        let o = dir_off[*d] as usize;
        let name = utf16le(&n.name);
        let parent_off = dir_off[n.parent];
        let sibling = if *d == 0 {
            0xFFFF_FFFF
        } else {
            let sib = &dirs[n.parent].dirs;
            let p = sib.iter().position(|x| x == d).unwrap_or(0);
            sib.get(p + 1).map_or(0xFFFF_FFFF, |x| dir_off[*x])
        };
        let slot = (path_hash(&name, parent_off) % dir_buckets) as usize;
        put32(&mut dir_meta, o, parent_off);
        put32(&mut dir_meta, o + 4, sibling);
        put32(
            &mut dir_meta,
            o + 8,
            n.dirs.first().map_or(0xFFFF_FFFF, |x| dir_off[*x]),
        );
        put32(
            &mut dir_meta,
            o + 12,
            n.files.first().map_or(0xFFFF_FFFF, |x| file_off[*x]),
        );
        put32(&mut dir_meta, o + 16, dir_table[slot]);
        put32(&mut dir_meta, o + 20, name.len() as u32);
        dir_meta[o + 24..o + 24 + name.len()].copy_from_slice(&name);
        if *d != 0 {
            dir_table[slot] = dir_off[*d];
        }
    }
    let mut file_meta = vec![0u8; file_meta_len as usize];
    let mut data = Vec::new();
    for f in &file_order {
        let (d, fname, content) = &leaf[*f];
        let o = file_off[*f] as usize;
        let name = utf16le(fname);
        let sib = &dirs[*d].files;
        let p = sib.iter().position(|x| x == f).unwrap_or(0);
        let sibling = sib.get(p + 1).map_or(0xFFFF_FFFF, |x| file_off[*x]);
        let slot = (path_hash(&name, dir_off[*d]) % file_buckets) as usize;
        pad_to(&mut data, 16);
        put32(&mut file_meta, o, dir_off[*d]);
        put32(&mut file_meta, o + 4, sibling);
        put64(&mut file_meta, o + 8, data.len() as u64);
        put64(&mut file_meta, o + 16, content.len() as u64);
        put32(&mut file_meta, o + 24, file_table[slot]);
        put32(&mut file_meta, o + 28, name.len() as u32);
        file_meta[o + 32..o + 32 + name.len()].copy_from_slice(&name);
        file_table[slot] = file_off[*f];
        data.extend(*content);
    }
    let mut out = vec![0u8; 0x28];
    let dht = out.len() as u32;
    out.extend(dir_table.iter().flat_map(|x| x.to_le_bytes()));
    let dmt = out.len() as u32;
    out.extend(&dir_meta);
    let fht = out.len() as u32;
    out.extend(file_table.iter().flat_map(|x| x.to_le_bytes()));
    let fmt = out.len() as u32;
    out.extend(&file_meta);
    pad_to(&mut out, 16);
    let data_at = out.len() as u32;
    out.extend(&data);
    put32(&mut out, 0, 0x28);
    put32(&mut out, 4, dht);
    put32(&mut out, 8, dir_buckets * 4);
    put32(&mut out, 12, dmt);
    put32(&mut out, 16, dir_meta_len);
    put32(&mut out, 20, fht);
    put32(&mut out, 24, file_buckets * 4);
    put32(&mut out, 28, fmt);
    put32(&mut out, 32, file_meta_len);
    put32(&mut out, 36, data_at);
    out
}

/// Wrap a level 3 image in an IVFC container.
pub fn romfs_ivfc(level3: &[u8]) -> Vec<u8> {
    const BLOCK: usize = 0x1000;

    fn padded(data: &[u8]) -> Vec<u8> {
        let mut data = data.to_vec();
        pad_to(&mut data, BLOCK);
        data
    }

    fn block_hashes(data: &[u8]) -> Vec<u8> {
        data.as_chunks::<BLOCK>()
            .0
            .iter()
            .flat_map(|chunk| sha(chunk))
            .collect()
    }

    let data3 = padded(level3);
    let hashes2 = block_hashes(&data3);
    let data2 = padded(&hashes2);
    let hashes1 = block_hashes(&data2);
    let data1 = padded(&hashes1);
    let master = block_hashes(&data1);

    let mut out = vec![0u8; 0x60];
    out[..4].copy_from_slice(b"IVFC");
    put32(&mut out, 4, 0x10000);
    put32(&mut out, 8, master.len() as u32);
    put32(&mut out, 0x58, 0x5C);
    let levels = [
        (0, hashes1.len()),
        (data1.len(), hashes2.len()),
        (data1.len() + data2.len(), level3.len()),
    ];
    for (i, (off, size)) in levels.into_iter().enumerate() {
        put64(&mut out, 0xC + 0x18 * i, off as u64);
        put64(&mut out, 0x14 + 0x18 * i, size as u64);
        put32(&mut out, 0x1C + 0x18 * i, BLOCK.ilog2());
    }
    out.extend(master);
    pad_to(&mut out, BLOCK);
    out.extend(data3);
    out.extend(data1);
    out.extend(data2);
    out
}

/// Build an ExeFS from up to ten `(name, data)` files.
pub fn exefs(files: &[(&str, Vec<u8>)]) -> Vec<u8> {
    let mut out = vec![0u8; 0x200];
    let mut body = Vec::new();
    for (i, (name, data)) in files.iter().enumerate() {
        pad_to(&mut body, 0x200);
        out[16 * i..16 * i + name.len()].copy_from_slice(name.as_bytes());
        put32(&mut out, 16 * i + 8, body.len() as u32);
        put32(&mut out, 16 * i + 12, data.len() as u32);
        let at = 0x1E0 - 32 * i;
        out[at..at + 32].copy_from_slice(&sha(data));
        body.extend(data);
    }
    pad_to(&mut body, 0x200);
    out.extend(body);
    out
}

/// What a synthetic extended header says.
#[derive(Clone, Debug)]
pub struct ExHeaderSpec {
    /// Application name.
    pub name: String,
    /// `.code` is compressed.
    pub compress: bool,
    /// Text address and size.
    pub text: (u32, u32),
    /// Rodata address and size.
    pub rodata: (u32, u32),
    /// Data address and size.
    pub data: (u32, u32),
    /// BSS size.
    pub bss: u32,
    /// Stack size.
    pub stack: u32,
    /// Program ID.
    pub program_id: u64,
    /// Service names.
    pub services: Vec<String>,
    /// Kernel descriptor words, padded with `0xFFFFFFFF`.
    pub kernel: Vec<u32>,
    /// Dependency program IDs.
    pub dependencies: Vec<u64>,
    /// Flag0 byte.
    pub flag0: u8,
    /// Flag2 byte.
    pub flag2: u8,
}

impl Default for ExHeaderSpec {
    fn default() -> Self {
        ExHeaderSpec {
            name: "SYNTH".to_owned(),
            compress: false,
            text: (0x0010_0000, 0x400),
            rodata: (0x0010_1000, 0x200),
            data: (0x0010_2000, 0x100),
            bss: 0x80,
            stack: 0x4000,
            program_id: 0x0004_0000_0012_3400,
            services: vec![
                "fs:USER".to_owned(),
                "gsp::Gpu".to_owned(),
                "hid:USER".to_owned(),
            ],
            kernel: vec![
                0xE200_0000 | 0x1A | (0x2B << 7) | (0x7F << 14) | (0x7F << 21),
                0xF000_0000 | 0x00FF_FFFE,
                0xF100_0000 | 0x0001_0007,
                0xFC00_0000 | 0x0000_0222,
                0xFE00_0000 | 0x0000_0200,
                0xFF00_0000 | 0x0000_0101,
                0xFF80_0000 | 0x0001_F000,
                0xFF90_0000 | 0x0001_F800,
                0xFFE0_0000 | 0x0001_FF00,
                0xFFF0_0000 | 0x0001_FF01,
            ],
            dependencies: vec![0x0004_0130_0000_3302],
            flag0: 0x00,
            flag2: 0x01,
        }
    }
}

/// Build the 0x800-byte extended header with its access descriptor area.
pub fn exheader(spec: &ExHeaderSpec) -> Vec<u8> {
    let mut v = vec![0u8; 0x800];
    v[..spec.name.len()].copy_from_slice(spec.name.as_bytes());
    v[0xD] = u8::from(spec.compress) | 2;
    v[0xE] = 3;
    for (at, (addr, size)) in [(0x10, spec.text), (0x20, spec.rodata), (0x30, spec.data)] {
        put32(&mut v, at, addr);
        put32(
            &mut v,
            at + 4,
            align_up(u64::from(size), 0x1000) as u32 / 0x1000,
        );
        put32(&mut v, at + 8, size);
    }
    put32(&mut v, 0x1C, spec.stack);
    put32(&mut v, 0x3C, spec.bss);
    for (i, d) in spec.dependencies.iter().enumerate() {
        put64(&mut v, 0x40 + 8 * i, *d);
    }
    put64(&mut v, 0x1C0, 0x80000);
    put64(&mut v, 0x1C8, 0x0004_0000_0012_3400);
    let a = 0x200;
    put64(&mut v, a, spec.program_id);
    put32(&mut v, a + 8, 0x0004_0138);
    v[a + 0xC] = 2;
    v[a + 0xD] = spec.flag2;
    v[a + 0xE] = spec.flag0;
    v[a + 0xF] = 0x30;
    put32(&mut v, a + 0x10, 0x0000_0900);
    put64(&mut v, a + 0x30, 0x1234);
    v[a + 0x48] = 0x81;
    for (i, s) in spec.services.iter().enumerate() {
        v[a + 0x50 + 8 * i..a + 0x50 + 8 * i + s.len()].copy_from_slice(s.as_bytes());
    }
    for i in 0..28 {
        put32(
            &mut v,
            a + 0x170 + 4 * i,
            spec.kernel.get(i).copied().unwrap_or(0xFFFF_FFFF),
        );
    }
    v[a + 0x1F0] = 0x03;
    v[a + 0x1FF] = 2;
    v
}

/// What a synthetic NCCH holds.
#[derive(Clone, Debug)]
pub struct NcchSpec {
    /// The extended header; `None` makes a CFA.
    pub exheader: Option<ExHeaderSpec>,
    /// The `.code` before compression.
    pub code: Vec<u8>,
    /// Extra ExeFS files.
    pub extra: Vec<(String, Vec<u8>)>,
    /// RomFS files; empty means no RomFS.
    pub romfs: Vec<(String, Vec<u8>)>,
    /// Byte 7 of the flags.
    pub flag7: u8,
}

impl Default for NcchSpec {
    fn default() -> Self {
        NcchSpec {
            exheader: Some(ExHeaderSpec::default()),
            code: pattern(0x700, 1),
            extra: vec![("icon".to_owned(), crate::synth::smdh(&SmdhSpec::default()))],
            romfs: vec![
                ("hello.txt".to_owned(), b"hello".to_vec()),
                ("dir/a.bin".to_owned(), pattern(100, 2)),
                ("dir/sub/b.bin".to_owned(), pattern(33, 3)),
            ],
            flag7: 4,
        }
    }
}

/// Build a decrypted (or, with `flag7`, otherwise flagged) NCCH.
pub fn ncch(spec: &NcchSpec) -> Vec<u8> {
    let mut out = vec![0u8; 0x200];
    out[0x100..0x104].copy_from_slice(b"NCCH");
    put64(&mut out, 0x108, 0x0004_0000_0012_3400);
    out[0x110..0x112].copy_from_slice(b"01");
    out[0x112] = 2;
    put64(&mut out, 0x118, 0x0004_0000_0012_3400);
    out[0x150..0x150 + 10].copy_from_slice(b"CTR-P-SYNT");
    out[0x188 + 4] = 1;
    out[0x188 + 5] = if spec.exheader.is_some() { 3 } else { 1 } | (4 << 2);
    out[0x188 + 7] = spec.flag7;
    let mut plain = None;
    if let Some(e) = &spec.exheader {
        let x = exheader(e);
        put32(&mut out, 0x180, 0x400);
        let h = sha(&x[..0x400]);
        out[0x160..0x180].copy_from_slice(&h);
        out.extend(&x);
        pad_to(&mut out, 0x200);
        let at = out.len();
        out.extend(b"[SDK+SYNTH:Library_1_0_0]\0");
        pad_to(&mut out, 0x200);
        plain = Some((at, out.len() - at));
    }
    if let Some((at, len)) = plain {
        put32(&mut out, 0x190, (at / 0x200) as u32);
        put32(&mut out, 0x194, (len / 0x200) as u32);
    }
    let mut files: Vec<(String, Vec<u8>)> = Vec::new();
    if spec.exheader.is_some() {
        let code = if spec.exheader.as_ref().is_some_and(|e| e.compress) {
            lz::compress(&spec.code).unwrap_or_else(|_| spec.code.clone())
        } else {
            spec.code.clone()
        };
        files.push((".code".to_owned(), code));
    }
    files.extend(spec.extra.iter().cloned());
    if !files.is_empty() {
        let refs: Vec<(&str, Vec<u8>)> =
            files.iter().map(|(n, d)| (n.as_str(), d.clone())).collect();
        let fs = exefs(&refs);
        let at = out.len();
        put32(&mut out, 0x1A0, (at / 0x200) as u32);
        put32(&mut out, 0x1A4, (fs.len() / 0x200) as u32);
        put32(&mut out, 0x1A8, 1);
        let h = sha(&fs[..0x200]);
        out[0x1C0..0x1E0].copy_from_slice(&h);
        out.extend(fs);
    }
    if !spec.romfs.is_empty() {
        pad_to(&mut out, 0x1000);
        let refs: Vec<(&str, Vec<u8>)> = spec
            .romfs
            .iter()
            .map(|(n, d)| (n.as_str(), d.clone()))
            .collect();
        let rf = romfs_ivfc(&romfs_level3(&refs));
        let at = out.len();
        put32(&mut out, 0x1B0, (at / 0x200) as u32);
        put32(&mut out, 0x1B4, (rf.len() / 0x200) as u32);
        put32(&mut out, 0x1B8, 1);
        let h = sha(&rf[..0x200]);
        out[0x1E0..0x200].copy_from_slice(&h);
        out.extend(rf);
    }
    let total = (out.len() / 0x200) as u32;
    put32(&mut out, 0x104, total);
    out
}

/// What a synthetic SMDH holds.
#[derive(Clone, Debug)]
pub struct SmdhSpec {
    /// English short description.
    pub short: String,
    /// English long description.
    pub long: String,
    /// English publisher.
    pub publisher: String,
    /// Japanese short description.
    pub japanese: String,
    /// Region lockout word.
    pub regions: u32,
    /// Flags word.
    pub flags: u32,
    /// RGB565 color of every pixel of the large icon, except pixel
    /// `(1, 9)` which is 0xF800.
    pub fill: u16,
}

impl Default for SmdhSpec {
    fn default() -> Self {
        SmdhSpec {
            short: "Synth App".to_owned(),
            long: "A synthetic application".to_owned(),
            publisher: "relift tests".to_owned(),
            japanese: "テスト".to_owned(),
            regions: 0x7FFF_FFFF,
            flags: 0x81,
            fill: 0x07E0,
        }
    }
}

/// Build an SMDH with one marked pixel in each icon.
pub fn smdh(spec: &SmdhSpec) -> Vec<u8> {
    let mut v = vec![0u8; crate::smdh::SIZE];
    v[..4].copy_from_slice(b"SMDH");
    v[4] = 0;
    let titles = [
        (0usize, &spec.japanese, "", ""),
        (1, &spec.short, &spec.long, &spec.publisher),
    ];
    for (i, short, long, publisher) in titles {
        let at = 8 + 0x200 * i;
        let put = |v: &mut [u8], off: usize, s: &str| {
            let b = utf16le(s);
            v[off..off + b.len()].copy_from_slice(&b);
        };
        put(&mut v, at, short);
        put(
            &mut v,
            at + 0x80,
            if long.is_empty() { short } else { long },
        );
        put(
            &mut v,
            at + 0x180,
            if publisher.is_empty() { "-" } else { publisher },
        );
    }
    v[0x2008] = 0x12;
    put32(&mut v, 0x2008 + 0x10, spec.regions);
    put32(&mut v, 0x2008 + 0x14, 0x55AA);
    put32(&mut v, 0x2008 + 0x20, spec.flags);
    v[0x2008 + 0x24] = 2;
    v[0x2008 + 0x25] = 1;
    for (at, size) in [(0x2040usize, 24usize), (0x24C0, 48)] {
        for y in 0..size {
            for x in 0..size {
                let px = if (x, y) == (1, 9) { 0xF800 } else { spec.fill };
                let i = crate::smdh::tiled_index(x, y, size) * 2;
                v[at + i..at + i + 2].copy_from_slice(&px.to_le_bytes());
            }
        }
    }
    v
}

/// What a synthetic CRO holds.
#[derive(Clone, Debug)]
pub struct CroSpec {
    /// Module name.
    pub name: String,
    /// Code bytes.
    pub code: Vec<u8>,
    /// Data bytes.
    pub data: Vec<u8>,
    /// BSS bytes.
    pub bss: u32,
}

impl Default for CroSpec {
    fn default() -> Self {
        CroSpec {
            name: "synth.cro".to_owned(),
            code: pattern(0x40, 4),
            data: pattern(0x20, 5),
            bss: 0x10,
        }
    }
}

/// Build a CRO with one named and one indexed export, one import module
/// with an indexed and an anonymous import, a named import, and one
/// internal relocation.
pub fn cro(spec: &CroSpec) -> Vec<u8> {
    let tables = HASHES + HEADER_SIZE;
    let counts = [3usize, 1, 1, 1, 1, 3, 1, 1, 1, 0, 1, 0];
    let sizes = [12usize, 8, 4, 8, 20, 12, 8, 8, 8, 8, 12, 12];
    let mut offs = [0usize; 12];
    let mut at = tables;
    for i in 0..12 {
        offs[i] = at;
        at += counts[i] * sizes[i];
    }
    let code_at = align_up(at as u64, 0x20) as usize;
    let name_at = align_up((code_at + spec.code.len()) as u64, 0x20) as usize;
    let mut strings = Vec::new();
    let mut add = |s: &str| {
        let o = strings.len();
        strings.extend(s.as_bytes());
        strings.push(0);
        o
    };
    let mod_name = add(&spec.name);
    let export_name = add("exported");
    let import_mod = add("other.cro");
    let import_name = add("wanted");
    let strings_at = name_at;
    let data_at = align_up((strings_at + strings.len()) as u64, 0x20) as usize;
    let total = align_up((data_at + spec.data.len()) as u64, PAGE as u64) as usize;
    let mut v = vec![0u8; total];
    v[code_at..code_at + spec.code.len()].copy_from_slice(&spec.code);
    v[strings_at..strings_at + strings.len()].copy_from_slice(&strings);
    v[data_at..data_at + spec.data.len()].copy_from_slice(&spec.data);
    let seg = |s: u32, o: u32| (o << 4) | s;
    let w = |v: &mut Vec<u8>, at: usize, x: u32| put32(v, at, x);
    v[HASHES..HASHES + 4].copy_from_slice(b"CRO0");
    let h = HASHES;
    w(&mut v, h + 4, (strings_at + mod_name) as u32);
    w(&mut v, h + 0x10, total as u32);
    w(&mut v, h + 0x14, spec.bss);
    w(&mut v, h + 0x20, seg(0, 4));
    w(&mut v, h + 0x24, seg(0, 0));
    w(&mut v, h + 0x28, 0xFFFF_FFFF);
    w(&mut v, h + 0x2C, 0xFFFF_FFFF);
    w(&mut v, h + 0x30, code_at as u32);
    w(&mut v, h + 0x34, spec.code.len() as u32);
    w(&mut v, h + 0x38, data_at as u32);
    w(&mut v, h + 0x3C, spec.data.len() as u32);
    w(&mut v, h + 0x40, (strings_at + mod_name) as u32);
    w(&mut v, h + 0x44, spec.name.len() as u32 + 1);
    let table_fields = [
        0x48, 0x50, 0x58, 0x68, 0x70, 0x78, 0x80, 0x88, 0x90, 0xA0, 0xA8, 0xB0,
    ];
    for i in 0..12 {
        w(&mut v, h + table_fields[i], offs[i] as u32);
        w(&mut v, h + table_fields[i] + 4, counts[i] as u32);
    }
    w(&mut v, h + 0x60, (strings_at + export_name) as u32);
    w(&mut v, h + 0x64, (import_name - export_name) as u32);
    w(&mut v, h + 0x98, (strings_at + import_mod) as u32);
    w(&mut v, h + 0x9C, (strings.len() - import_mod) as u32);
    let segs = [
        (code_at as u32, spec.code.len() as u32, 0u32),
        (data_at as u32, spec.data.len() as u32, 2),
        (0, spec.bss, 3),
    ];
    for (i, (o, s, k)) in segs.iter().enumerate() {
        w(&mut v, offs[0] + 12 * i, *o);
        w(&mut v, offs[0] + 12 * i + 4, *s);
        w(&mut v, offs[0] + 12 * i + 8, *k);
    }
    w(&mut v, offs[1], (strings_at + export_name) as u32);
    w(&mut v, offs[1] + 4, seg(0, 8));
    w(&mut v, offs[2], seg(1, 4));
    w(&mut v, offs[3] + 6, 0);
    let m = offs[4];
    w(&mut v, m, (strings_at + import_mod) as u32);
    w(&mut v, m + 4, offs[7] as u32);
    w(&mut v, m + 8, 1);
    w(&mut v, m + 12, offs[8] as u32);
    w(&mut v, m + 16, 1);
    let r = offs[5];
    let reloc = |v: &mut Vec<u8>, at: usize, target: u32, kind: u8, last: u8, addend: u32| {
        put32(v, at, target);
        v[at + 4] = kind;
        v[at + 5] = last;
        put32(v, at + 8, addend);
    };
    reloc(&mut v, r, seg(0, 0x10), 28, 1, 0);
    reloc(&mut v, r + 12, seg(0, 0x14), 2, 0, 4);
    reloc(&mut v, r + 24, seg(1, 0), 2, 1, 0);
    w(&mut v, offs[6], (strings_at + import_name) as u32);
    w(&mut v, offs[6] + 4, r as u32);
    w(&mut v, offs[7], 3);
    w(&mut v, offs[7] + 4, (r + 12) as u32);
    w(&mut v, offs[8], seg(0, 4));
    w(&mut v, offs[8] + 4, (r + 24) as u32);
    let i = offs[10];
    put32(&mut v, i, seg(1, 8));
    v[i + 4] = 2;
    v[i + 5] = 1;
    put32(&mut v, i + 8, 0x10);
    let b = [(code_at, name_at), (name_at, data_at)];
    let first = sha(&v[HASHES..code_at]);
    v[0..32].copy_from_slice(&first);
    for (k, (a, z)) in b.iter().enumerate() {
        let d = sha(&v[*a..*z]);
        v[32 * (k + 1)..32 * (k + 2)].copy_from_slice(&d);
    }
    let d = sha(&v[data_at..data_at + spec.data.len()]);
    v[96..128].copy_from_slice(&d);
    v
}

/// `data` as an LZ10 (`kind` 0x10) or LZ11 (0x11) stream of literals only,
/// the form a compressed font archive takes, for tests of the decoder.
pub fn lz_literal(kind: u8, data: &[u8]) -> Vec<u8> {
    let n = data.len() as u32;
    let mut v = vec![kind];
    if kind == 0x11 && n > 0xFF_FFFF {
        v.extend_from_slice(&[0, 0, 0]);
        v.extend_from_slice(&n.to_le_bytes());
    } else {
        v.extend_from_slice(&n.to_le_bytes()[..3]);
    }
    for chunk in data.chunks(8) {
        v.push(0);
        v.extend_from_slice(chunk);
    }
    v
}

/// A shared font block as a console holds it in memory: the 0x80-byte
/// header (status 2, `region`, the font's size), then `font` (a BCFNT whose
/// pointers are file offsets, with the offsets of those pointers) renamed
/// `CFNU`, its pointers relocated to `base + 0x80`.
pub fn shared_font_block(font: &[u8], pointers: &[u32], region: u32, base: u32) -> Vec<u8> {
    let mut v = vec![0u8; 0x80];
    put32(&mut v, 0, 2);
    put32(&mut v, 4, region);
    put32(&mut v, 8, font.len() as u32);
    v.extend_from_slice(font);
    v[0x80..0x84].copy_from_slice(b"CFNU");
    for &p in pointers {
        let at = 0x80 + p as usize;
        let off = u32::from_le_bytes([v[at], v[at + 1], v[at + 2], v[at + 3]]);
        if off != 0 {
            put32(&mut v, at, base + 0x80 + off);
        }
    }
    v
}
