//! Builds small Sony ELF files for tests with one load segment or separate
//! RX and RW loads. The string table, symbols and relocations live either
//! in `PT_SCE_DYNLIBDATA` (as on PS4) or in loaded data under standard tags.

use crate::elf::{
    EM_X86_64, ET_SCE_DYNEXEC, Layout, PROC_PARAM_MAGIC, PT_DYNAMIC, PT_LOAD, PT_SCE_DYNLIBDATA,
    PT_SCE_PROCPARAM, PT_SCE_VERSION, dt, r,
};
use crate::nid::{NidName, nid};

/// Load address of the synthetic image.
pub const BASE: u64 = 0x40_0000;
const PAGE: u64 = 0x4000;

/// A library to import from.
#[derive(Debug, Clone, Default)]
pub struct ImportSpec {
    /// Library name.
    pub library: String,
    /// Library id.
    pub library_id: u16,
    /// Module name.
    pub module: String,
    /// Module id.
    pub module_id: u16,
    /// Function names, hashed to NIDs.
    pub funcs: Vec<String>,
}

/// A library to export.
#[derive(Debug, Clone, Default)]
pub struct ExportSpec {
    /// Library name.
    pub library: String,
    /// Library id.
    pub library_id: u16,
    /// Function names, hashed to NIDs, with their offsets in the code.
    pub funcs: Vec<(String, u64)>,
}

/// What to build.
#[derive(Debug, Clone)]
pub struct Spec {
    /// `e_type`.
    pub e_type: u16,
    /// Code bytes at the start of the image.
    pub code: Vec<u8>,
    /// Entry offset in the code.
    pub entry: u64,
    /// Where the dynamic tables go.
    pub layout: Layout,
    /// The module's own name and id.
    pub module: (String, u16),
    /// Imports.
    pub imports: Vec<ImportSpec>,
    /// Exports.
    pub exports: Vec<ExportSpec>,
    /// SDK version for a process parameter, or none.
    pub sdk_version: Option<u64>,
    /// Bytes of a `PT_SCE_VERSION` segment, or none.
    pub version: Option<Vec<u8>>,
    /// Whether the module and library tags take their PS5 numbers.
    pub ps5_tags: bool,
}

impl Default for Spec {
    fn default() -> Spec {
        Spec {
            e_type: ET_SCE_DYNEXEC,
            code: vec![0xC3],
            entry: 0,
            layout: Layout::Dynlibdata,
            module: ("synthetic".into(), 0),
            imports: Vec::new(),
            exports: Vec::new(),
            sdk_version: Some(0x0100_0000),
            version: None,
            ps5_tags: false,
        }
    }
}

fn put(v: &mut Vec<u8>, at: usize, b: &[u8]) {
    if v.len() < at + b.len() {
        v.resize(at + b.len(), 0);
    }
    v[at..at + b.len()].copy_from_slice(b);
}

fn align(v: &mut Vec<u8>, a: usize) {
    while !v.len().is_multiple_of(a) {
        v.push(0);
    }
}

struct Strings(Vec<u8>);

impl Strings {
    fn add(&mut self, s: &str) -> u64 {
        let at = self.0.len() as u64;
        self.0.extend_from_slice(s.as_bytes());
        self.0.push(0);
        at
    }
}

fn sym(out: &mut Vec<u8>, name: u64, info: u8, shndx: u16, value: u64) {
    out.extend_from_slice(&(name as u32).to_le_bytes());
    out.push(info);
    out.push(0);
    out.extend_from_slice(&shndx.to_le_bytes());
    out.extend_from_slice(&value.to_le_bytes());
    out.extend_from_slice(&0u64.to_le_bytes());
}

fn rela(out: &mut Vec<u8>, offset: u64, kind: u32, sym: u32, addend: i64) {
    out.extend_from_slice(&offset.to_le_bytes());
    out.extend_from_slice(&((u64::from(sym) << 32) | u64::from(kind)).to_le_bytes());
    out.extend_from_slice(&addend.to_le_bytes());
}

/// Builds the file `spec` describes.
pub fn build(spec: &Spec) -> Vec<u8> {
    build_with_pointers(spec, &[])
}

/// Append RELATIVE relocations for (slot, target) offsets in the code image.
pub fn build_with_pointers(spec: &Spec, pointers: &[(u64, u64)]) -> Vec<u8> {
    build_image(spec, pointers, None, None, BASE)
}

/// Put the code in an RX load and `data` at the next 16 KiB boundary in
/// an RW load. The GOT follows `data`, aligned to 16 bytes.
pub fn build_split(spec: &Spec, data: &[u8]) -> Vec<u8> {
    build_split_with_pointers(spec, data, &[])
}

pub fn build_split_with_pointers(spec: &Spec, data: &[u8], pointers: &[(u64, u64)]) -> Vec<u8> {
    build_image(spec, pointers, Some(data), None, BASE)
}

/// Like [`build_split`], with one named import bound as an ELF data object.
pub fn build_split_object(spec: &Spec, data: &[u8], object: &str) -> Vec<u8> {
    build_image(spec, &[], Some(data), Some(object), BASE)
}

pub fn build_split_at(spec: &Spec, data: &[u8], base: u64) -> Vec<u8> {
    build_image(spec, &[], Some(data), None, base)
}

fn build_image(
    spec: &Spec,
    pointers: &[(u64, u64)],
    data: Option<&[u8]>,
    object: Option<&str>,
    base: u64,
) -> Vec<u8> {
    let mut strs = Strings(vec![0]);
    let mut syms = Vec::new();
    sym(&mut syms, 0, 0, 0, 0);
    let mut nsyms = 1u32;
    let mut image = spec.code.clone();
    let image_offset = if data.is_some() { PAGE } else { 0x1000 };
    let split = data.map(|bytes| {
        assert!(!image.is_empty());
        align(&mut image, PAGE as usize);
        let start = image.len() as u64;
        image.extend_from_slice(bytes);
        start
    });
    align(&mut image, 16);
    let got = image.len() as u64;
    let mut jmprel = Vec::new();
    for imp in &spec.imports {
        for f in &imp.funcs {
            let n = NidName {
                nid: nid(f),
                library: imp.library_id,
                module: imp.module_id,
            };
            let at = strs.add(&n.text());
            let data = Some(f.as_str()) == object;
            sym(&mut syms, at, if data { 0x11 } else { 0x12 }, 0, 0);
            let slot = base + image.len() as u64;
            image.extend_from_slice(&0u64.to_le_bytes());
            rela(
                &mut jmprel,
                slot,
                if data { r::GLOB_DAT } else { r::JUMP_SLOT },
                nsyms,
                0,
            );
            nsyms += 1;
        }
    }
    for exp in &spec.exports {
        for (f, off) in &exp.funcs {
            let n = NidName {
                nid: nid(f),
                library: exp.library_id,
                module: spec.module.1,
            };
            let at = strs.add(&n.text());
            sym(&mut syms, at, 0x12, 1, base + off);
            nsyms += 1;
        }
    }
    let mut relas = Vec::new();
    align(&mut image, 8);
    let data_ptr = base + image.len() as u64;
    image.extend_from_slice(&0u64.to_le_bytes());
    rela(&mut relas, data_ptr, r::RELATIVE, 0, spec.entry as i64);

    let in_load = |addr: u64, len: u64| {
        addr.checked_add(len).is_some_and(|end| {
            end <= spec.code.len() as u64
                || split.zip(data).is_some_and(|(start, bytes)| {
                    addr >= start && end <= start + bytes.len() as u64
                })
        })
    };
    for &(slot, target) in pointers {
        assert!(in_load(slot, 8) && in_load(target, 1));
        rela(
            &mut relas,
            base + slot,
            r::RELATIVE,
            0,
            (base + target) as i64,
        );
    }

    let proc_param = spec.sdk_version.map(|sdk| {
        align(&mut image, 8);
        let at = image.len() as u64;
        image.extend_from_slice(&0x40u64.to_le_bytes());
        image.extend_from_slice(&PROC_PARAM_MAGIC.to_le_bytes());
        image.extend_from_slice(&3u32.to_le_bytes());
        image.extend_from_slice(&sdk.to_le_bytes());
        image.resize(at as usize + 0x40, 0);
        at
    });

    let mut dynamic: Vec<(u64, u64)> = Vec::new();
    let tag = |t: u64| match (spec.ps5_tags, t) {
        (true, dt::SCE_MODULE_INFO) => dt::SCE_MODULE_INFO_PS5,
        (true, dt::SCE_NEEDED_MODULE) => dt::SCE_NEEDED_MODULE_PS5,
        (true, dt::SCE_IMPORT_LIB) => dt::SCE_IMPORT_LIB_PS5,
        (true, dt::SCE_EXPORT_LIB) => dt::SCE_EXPORT_LIB_PS5,
        _ => t,
    };
    let module_name = strs.add(&spec.module.0);
    dynamic.push((
        tag(dt::SCE_MODULE_INFO),
        (u64::from(spec.module.1) << 48) | (1 << 40) | module_name,
    ));
    let mut seen_modules = Vec::new();
    for imp in &spec.imports {
        if !seen_modules.contains(&imp.module_id) {
            seen_modules.push(imp.module_id);
            let at = strs.add(&imp.module);
            dynamic.push((
                tag(dt::SCE_NEEDED_MODULE),
                (u64::from(imp.module_id) << 48) | (1 << 40) | at,
            ));
        }
        let at = strs.add(&imp.library);
        dynamic.push((
            tag(dt::SCE_IMPORT_LIB),
            (u64::from(imp.library_id) << 48) | (1 << 32) | at,
        ));
        dynamic.push((
            dt::SCE_IMPORT_LIB_ATTR,
            (u64::from(imp.library_id) << 48) | 9,
        ));
    }
    for exp in &spec.exports {
        let at = strs.add(&exp.library);
        dynamic.push((
            tag(dt::SCE_EXPORT_LIB),
            (u64::from(exp.library_id) << 48) | (1 << 32) | at,
        ));
    }
    dynamic.push((dt::INIT, base + spec.entry));

    let mut dynlib = Vec::new();
    let tables = |base: u64, dynlib: &mut Vec<u8>| {
        let mut at = |b: &[u8]| {
            align(dynlib, 8);
            let o = base + dynlib.len() as u64;
            dynlib.extend_from_slice(b);
            o
        };
        (at(&strs.0), at(&syms), at(&relas), at(&jmprel))
    };
    match spec.layout {
        Layout::Dynlibdata => {
            let (s, y, ra, j) = tables(0, &mut dynlib);
            dynamic.extend([
                (dt::SCE_STRTAB, s),
                (dt::SCE_STRSZ, strs.0.len() as u64),
                (dt::SCE_SYMTAB, y),
                (dt::SCE_SYMTABSZ, syms.len() as u64),
                (dt::SCE_SYMENT, 24),
                (dt::SCE_RELA, ra),
                (dt::SCE_RELASZ, relas.len() as u64),
                (dt::SCE_RELAENT, 24),
                (dt::SCE_JMPREL, j),
                (dt::SCE_PLTRELSZ, jmprel.len() as u64),
                (dt::SCE_PLTREL, 7),
                (dt::SCE_PLTGOT, base + got),
            ]);
        }
        Layout::Standard => {
            align(&mut image, 8);
            let mut hash = Vec::new();
            hash.extend_from_slice(&1u32.to_le_bytes());
            hash.extend_from_slice(&nsyms.to_le_bytes());
            hash.extend_from_slice(&0u32.to_le_bytes());
            hash.resize(12 + 4 * nsyms as usize, 0);
            let mut extra = Vec::new();
            let start = base + image.len() as u64;
            let (s, y, ra, j) = tables(start, &mut extra);
            align(&mut extra, 8);
            let h = start + extra.len() as u64;
            extra.extend_from_slice(&hash);
            image.extend_from_slice(&extra);
            dynamic.extend([
                (dt::STRTAB, s),
                (dt::STRSZ, strs.0.len() as u64),
                (dt::SYMTAB, y),
                (dt::HASH, h),
                (dt::RELA, ra),
                (dt::RELASZ, relas.len() as u64),
                (dt::JMPREL, j),
                (dt::PLTRELSZ, jmprel.len() as u64),
                (dt::PLTGOT, base + got),
            ]);
        }
    }
    dynamic.push((dt::NULL, 0));
    align(&mut image, 8);
    let dyn_at = image.len() as u64;
    for (t, v) in &dynamic {
        image.extend_from_slice(&t.to_le_bytes());
        image.extend_from_slice(&v.to_le_bytes());
    }
    let dyn_len = image.len() as u64 - dyn_at;

    let load = |flags: u64, start: u64, size: u64| {
        [
            u64::from(PT_LOAD) | (flags << 32),
            image_offset + start,
            base + start,
            size,
            size,
            PAGE,
            0,
        ]
    };
    let mut phdrs = match split {
        Some(start) => vec![
            load(5, 0, spec.code.len() as u64),
            load(6, start, image.len() as u64 - start),
        ],
        None => vec![load(7, 0, image.len() as u64)],
    };
    phdrs.push([
        u64::from(PT_DYNAMIC) | (6 << 32),
        image_offset + dyn_at,
        base + dyn_at,
        dyn_len,
        dyn_len,
        8,
        0,
    ]);
    if let Some(p) = proc_param {
        phdrs.push([
            u64::from(PT_SCE_PROCPARAM) | (4 << 32),
            image_offset + p,
            base + p,
            0x40,
            0x40,
            8,
            0,
        ]);
    }
    let dynlib_off = (image_offset + image.len() as u64).next_multiple_of(16);
    if spec.layout == Layout::Dynlibdata {
        phdrs.push([
            u64::from(PT_SCE_DYNLIBDATA) | (4 << 32),
            dynlib_off,
            0,
            dynlib.len() as u64,
            0,
            16,
            0,
        ]);
    }
    let version_off = (dynlib_off + dynlib.len() as u64).next_multiple_of(16);
    if let Some(v) = &spec.version {
        phdrs.push([
            u64::from(PT_SCE_VERSION),
            version_off,
            0,
            v.len() as u64,
            v.len() as u64,
            1,
            0,
        ]);
    }

    let mut out = Vec::new();
    put(&mut out, 0, &[0x7F, b'E', b'L', b'F', 2, 1, 1, 9]);
    put(&mut out, 0x10, &spec.e_type.to_le_bytes());
    put(&mut out, 0x12, &EM_X86_64.to_le_bytes());
    put(&mut out, 0x14, &1u32.to_le_bytes());
    put(&mut out, 0x18, &(base + spec.entry).to_le_bytes());
    put(&mut out, 0x20, &0x40u64.to_le_bytes());
    put(&mut out, 0x34, &64u16.to_le_bytes());
    put(&mut out, 0x36, &56u16.to_le_bytes());
    put(&mut out, 0x38, &(phdrs.len() as u16).to_le_bytes());
    for (i, p) in phdrs.iter().enumerate() {
        let at = 0x40 + 56 * i;
        put(&mut out, at, &p[0].to_le_bytes());
        put(&mut out, at + 8, &p[1].to_le_bytes());
        put(&mut out, at + 16, &p[2].to_le_bytes());
        put(&mut out, at + 24, &p[2].to_le_bytes());
        put(&mut out, at + 32, &p[3].to_le_bytes());
        put(&mut out, at + 40, &p[4].to_le_bytes());
        put(&mut out, at + 48, &p[5].to_le_bytes());
    }
    put(&mut out, image_offset as usize, &image);
    if spec.layout == Layout::Dynlibdata {
        put(&mut out, dynlib_off as usize, &dynlib);
    }
    if let Some(v) = &spec.version {
        put(&mut out, version_off as usize, v);
    }
    out
}

/// Wraps `elf` in a PS4 fake SELF as homebrew tool chains write one: a
/// digest entry and a block entry for each load, `PT_SCE_RELRO` and
/// `PT_SCE_DYNLIBDATA` segment with file bytes, every segment in the clear,
/// and the extended information with `auth_id` and a zero digest. `props`
/// is or-ed into every block entry, so a test can mark one encrypted.
pub fn fake_self(elf: &[u8], auth_id: u64, props: u64) -> Vec<u8> {
    wrap(elf, auth_id, props, crate::elf::SELF_MAGIC_PS4)
}

/// Wraps `elf` in a PS5 fake SELF: the layout of [`fake_self`] under the
/// PS5 magic. Both put the `PT_SCE_VERSION` bytes after the container.
pub fn ps5_self(elf: &[u8], auth_id: u64, props: u64) -> Vec<u8> {
    wrap(elf, auth_id, props, crate::elf::SELF_MAGIC_PS5)
}

fn wrap(elf: &[u8], auth_id: u64, props: u64, magic: [u8; 4]) -> Vec<u8> {
    use crate::elf::PT_SCE_RELRO;
    use crate::fself::{ENTRY_LEN, EXT_LEN, HEADER_LEN, PROP_BLOCKS, PROP_DIGESTS, PROP_SIGNED};
    let rd = |at: usize, n: usize| {
        let mut a = [0u8; 8];
        a[..n].copy_from_slice(&elf[at..at + n]);
        u64::from_le_bytes(a)
    };
    let phnum = rd(0x38, 2) as usize;
    let mut segs = Vec::new();
    let mut version = None;
    for i in 0..phnum {
        let at = 0x40 + 56 * i;
        let kind = rd(at, 4) as u32;
        let (off, filesz) = (rd(at + 8, 8), rd(at + 32, 8));
        if filesz > 0 && matches!(kind, PT_LOAD | PT_SCE_RELRO | PT_SCE_DYNLIBDATA) {
            segs.push((i as u64, off as usize, filesz as usize));
        }
        if kind == PT_SCE_VERSION && filesz > 0 {
            version = Some(&elf[off as usize..(off + filesz) as usize]);
        }
    }
    let count = segs.len() * 2;
    let eh = HEADER_LEN as usize + count * ENTRY_LEN as usize;
    let ext = (eh + 64 + 56 * phnum + 15) & !15;
    let meta = ext + EXT_LEN as usize;
    let mut data = meta + 0x20 * segs.len();
    let mut entries = Vec::new();
    let mut blobs = Vec::new();
    for (n, &(seg, off, filesz)) in segs.iter().enumerate() {
        let digest_at = meta + 0x20 * n;
        entries.push([
            PROP_SIGNED | PROP_DIGESTS | ((2 * n as u64 + 1) << 20),
            digest_at as u64,
            0x20,
            0x20,
        ]);
        entries.push([
            PROP_SIGNED | PROP_BLOCKS | props | (seg << 20),
            data as u64,
            filesz as u64,
            filesz as u64,
        ]);
        blobs.push((data, &elf[off..off + filesz]));
        data = (data + filesz + 15) & !15;
    }
    let mut out = vec![0u8; data];
    put(&mut out, 0, &magic);
    put(&mut out, 4, &[0, 1, 1, 0x12]);
    put(&mut out, 8, &0x101u32.to_le_bytes());
    put(&mut out, 0x0C, &(meta as u16).to_le_bytes());
    put(&mut out, 0x0E, &((data - meta) as u16).to_le_bytes());
    put(&mut out, 0x10, &(data as u64).to_le_bytes());
    put(&mut out, 0x18, &(count as u16).to_le_bytes());
    put(&mut out, 0x1A, &0x22u16.to_le_bytes());
    for (i, e) in entries.iter().enumerate() {
        for (k, v) in e.iter().enumerate() {
            put(
                &mut out,
                HEADER_LEN as usize + i * 32 + k * 8,
                &v.to_le_bytes(),
            );
        }
    }
    put(&mut out, eh, &elf[..64 + 56 * phnum]);
    put(&mut out, ext, &auth_id.to_le_bytes());
    put(&mut out, ext + 8, &1u64.to_le_bytes());
    for (at, b) in blobs {
        put(&mut out, at, b);
    }
    if let Some(v) = version {
        out.extend_from_slice(v);
    }
    out
}
