//! Builds small PPU ELF files for tests: one load segment holding an entry
//! descriptor, library tables, the process and PRX parameters and any
//! embedded blobs, with the program headers a PS3 executable carries.

use crate::fnid::fnid;

/// Load address of the synthetic image.
pub const BASE: u64 = 0x1_0000;
const IMAGE_OFFSET: usize = 0x1000;

/// An import library to build.
#[derive(Debug, Clone, Default)]
pub struct ImportSpec {
    /// Library name.
    pub library: String,
    /// Function symbol names (hashed with [`fnid`]).
    pub funcs: Vec<String>,
    /// Variable NIDs.
    pub vars: Vec<u32>,
}

/// An export library to build.
#[derive(Debug, Clone, Default)]
pub struct ExportSpec {
    /// Library name; `None` writes a null name pointer.
    pub library: Option<String>,
    /// Function (NID, address) pairs.
    pub funcs: Vec<(u32, u32)>,
    /// Variable (NID, address) pairs.
    pub vars: Vec<(u32, u32)>,
}

/// What to build.
#[derive(Debug, Clone)]
pub struct Spec {
    /// OS ABI byte.
    pub os_abi: u8,
    /// ELF type.
    pub e_type: u16,
    /// Entry code address stored in the descriptor.
    pub entry: u32,
    /// TOC stored in the descriptor.
    pub toc: u32,
    /// Process parameter: (sdk version, priority, stack size, page size), or none.
    pub proc_param: Option<(u32, i32, u32, u32)>,
    /// A `PT_TLS` of this many initialized and total bytes.
    pub tls: Option<(u64, u64)>,
    /// Import libraries.
    pub imports: Vec<ImportSpec>,
    /// Export libraries.
    pub exports: Vec<ExportSpec>,
    /// Blobs appended to the image, 16-byte aligned (SPU ELFs, for example).
    pub blobs: Vec<Vec<u8>>,
    /// Bytes of zero fill after the file bytes of the segment.
    pub bss: u64,
}

impl Default for Spec {
    fn default() -> Spec {
        Spec {
            os_abi: 0x66,
            e_type: 2,
            entry: 0x1_0100,
            toc: 0x1_8000,
            proc_param: None,
            tls: None,
            imports: Vec::new(),
            exports: Vec::new(),
            blobs: Vec::new(),
            bss: 0,
        }
    }
}

/// Addresses of what [`build`] placed.
#[derive(Debug, Clone, Default)]
pub struct Layout {
    /// Address of the entry descriptor.
    pub entry_desc: u64,
    /// Address of each blob.
    pub blobs: Vec<u64>,
    /// Address of each import library's function slot table.
    pub import_slots: Vec<u64>,
}

fn put32(v: &mut Vec<u8>, x: u32) {
    v.extend_from_slice(&x.to_be_bytes());
}

fn put16(v: &mut Vec<u8>, x: u16) {
    v.extend_from_slice(&x.to_be_bytes());
}

fn align(v: &mut Vec<u8>, to: usize) {
    while !v.len().is_multiple_of(to) {
        v.push(0);
    }
}

fn here(v: &[u8]) -> u32 {
    (BASE as usize + v.len()) as u32
}

fn cstr(v: &mut Vec<u8>, s: &str) -> u32 {
    let at = here(v);
    v.extend_from_slice(s.as_bytes());
    v.push(0);
    align(v, 4);
    at
}

/// Builds the file and reports where things landed.
pub fn build_with_layout(spec: &Spec) -> (Vec<u8>, Layout) {
    let mut img = Vec::new();
    let mut lay = Layout {
        entry_desc: BASE,
        ..Layout::default()
    };
    put32(&mut img, spec.entry);
    put32(&mut img, spec.toc);

    struct Lib {
        name: u32,
        nids: u32,
        slots: u32,
        vnids: u32,
        vslots: u32,
    }
    let mut libs = Vec::new();
    for imp in &spec.imports {
        let name = cstr(&mut img, &imp.library);
        let nids = here(&img);
        for f in &imp.funcs {
            put32(&mut img, fnid(f));
        }
        let vnids = here(&img);
        for v in &imp.vars {
            put32(&mut img, *v);
        }
        let slots = here(&img);
        lay.import_slots.push(u64::from(slots));
        for _ in &imp.funcs {
            put32(&mut img, 0);
        }
        let vslots = here(&img);
        for _ in &imp.vars {
            put32(&mut img, 0);
        }
        libs.push(Lib {
            name,
            nids,
            slots,
            vnids,
            vslots,
        });
    }
    let mut elibs = Vec::new();
    for exp in &spec.exports {
        let name = exp.library.as_ref().map_or(0, |n| cstr(&mut img, n));
        let nids = here(&img);
        for (n, _) in exp.funcs.iter().chain(&exp.vars) {
            put32(&mut img, *n);
        }
        let addrs = here(&img);
        for (_, a) in exp.funcs.iter().chain(&exp.vars) {
            put32(&mut img, *a);
        }
        elibs.push((name, nids, addrs));
    }

    let libent_start = here(&img);
    for (exp, (name, nids, addrs)) in spec.exports.iter().zip(&elibs) {
        img.push(0x1c);
        img.push(0);
        put16(&mut img, 1);
        put16(&mut img, 0x8000);
        put16(&mut img, exp.funcs.len() as u16);
        put16(&mut img, exp.vars.len() as u16);
        put16(&mut img, 0);
        put32(&mut img, 0);
        put32(&mut img, *name);
        put32(&mut img, *nids);
        put32(&mut img, *addrs);
    }
    let libent_end = here(&img);
    let libstub_start = here(&img);
    for (imp, lib) in spec.imports.iter().zip(&libs) {
        img.push(0x2c);
        img.push(0);
        put16(&mut img, 1);
        put16(&mut img, 9);
        put16(&mut img, imp.funcs.len() as u16);
        put16(&mut img, imp.vars.len() as u16);
        put16(&mut img, 0);
        put32(&mut img, 0);
        put32(&mut img, lib.name);
        put32(&mut img, lib.nids);
        put32(&mut img, lib.slots);
        put32(&mut img, lib.vnids);
        put32(&mut img, lib.vslots);
        put32(&mut img, 0);
        put32(&mut img, 0);
    }
    let libstub_end = here(&img);
    align(&mut img, 16);

    let prx_at = BASE + img.len() as u64;
    for w in [
        0x40,
        crate::elf::PRX_PARAM_MAGIC,
        4,
        0x0047_5001,
        libent_start,
        libent_end,
        libstub_start,
        libstub_end,
    ] {
        put32(&mut img, w);
    }
    img.resize(img.len() + 32, 0);

    let proc_at = BASE + img.len() as u64;
    if let Some((sdk, prio, stack, page)) = spec.proc_param {
        for w in [
            0x40,
            crate::elf::PROC_PARAM_MAGIC,
            1,
            sdk,
            prio as u32,
            stack,
            page,
            0,
            0,
        ] {
            put32(&mut img, w);
        }
        img.resize(img.len() + 28, 0);
    }

    for b in &spec.blobs {
        align(&mut img, 16);
        lay.blobs.push(BASE + img.len() as u64);
        img.extend_from_slice(b);
    }
    align(&mut img, 16);

    let mut phs: Vec<[u64; 7]> = Vec::new();
    let filesz = img.len() as u64;
    phs.push([
        1,
        7,
        IMAGE_OFFSET as u64,
        BASE,
        filesz,
        filesz + spec.bss,
        0x1_0000,
    ]);
    if let Some((f, m)) = spec.tls {
        phs.push([7, 4, IMAGE_OFFSET as u64, BASE, f.min(filesz), m, 8]);
    }
    if spec.proc_param.is_some() {
        phs.push([
            0x6000_0001,
            4,
            IMAGE_OFFSET as u64 + (proc_at - BASE),
            proc_at,
            0x40,
            0x40,
            4,
        ]);
    }
    phs.push([
        0x6000_0002,
        4,
        IMAGE_OFFSET as u64 + (prx_at - BASE),
        prx_at,
        0x40,
        0x40,
        4,
    ]);

    let mut out = Vec::new();
    out.extend_from_slice(&[0x7f, b'E', b'L', b'F', 2, 2, 1, spec.os_abi]);
    out.extend_from_slice(&[0; 8]);
    put16(&mut out, spec.e_type);
    put16(&mut out, 21);
    put32(&mut out, 1);
    out.extend_from_slice(&BASE.to_be_bytes());
    out.extend_from_slice(&64u64.to_be_bytes());
    out.extend_from_slice(&0u64.to_be_bytes());
    put32(&mut out, 0);
    put16(&mut out, 64);
    put16(&mut out, 56);
    put16(&mut out, phs.len() as u16);
    put16(&mut out, 64);
    put16(&mut out, 0);
    put16(&mut out, 0);
    for p in &phs {
        put32(&mut out, p[0] as u32);
        put32(&mut out, p[1] as u32);
        for x in [p[2], p[3], p[3], p[4], p[5], p[6]] {
            out.extend_from_slice(&x.to_be_bytes());
        }
    }
    out.resize(IMAGE_OFFSET, 0);
    out.extend_from_slice(&img);
    (out, lay)
}

/// Builds the file.
pub fn build(spec: &Spec) -> Vec<u8> {
    build_with_layout(spec).0
}

/// Builds an SPU ELF: segments of (local store address, bytes, memory size), entry, and no section headers.
pub fn spu_elf(entry: u32, segments: &[(u32, &[u8], u32)]) -> Vec<u8> {
    let mut out = Vec::new();
    out.extend_from_slice(&[0x7f, b'E', b'L', b'F', 1, 2, 1, 0]);
    out.extend_from_slice(&[0; 8]);
    put16(&mut out, 2);
    put16(&mut out, 23);
    put32(&mut out, 1);
    put32(&mut out, entry);
    put32(&mut out, 52);
    put32(&mut out, 0);
    put32(&mut out, 0);
    put16(&mut out, 52);
    put16(&mut out, 32);
    put16(&mut out, segments.len() as u16);
    put16(&mut out, 40);
    put16(&mut out, 0);
    put16(&mut out, 0);
    let mut at = 52 + 32 * segments.len() as u32;
    for (vaddr, data, memsz) in segments {
        for w in [1, at, *vaddr, *vaddr, data.len() as u32, *memsz, 5, 16] {
            put32(&mut out, w);
        }
        at += data.len() as u32;
    }
    for (_, data, _) in segments {
        out.extend_from_slice(data);
    }
    out
}
