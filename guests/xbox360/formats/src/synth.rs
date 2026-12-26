//! Builds small valid XEX2 files for tests: a PE basefile from sections, an
//! import list and a function table, wrapped in a container that is stored
//! as is or basic-compressed; and a way to wrap the loadable segments of a
//! big-endian ppc64 ELF so that a compiler's output can be loaded.
//!
//! The writer is the format's inverse of [`crate::Xex::parse`] and contains
//! no cryptography: the encryption field is written as none unless a test
//! overrides it to check the refusal.

use crate::error::{Result, format};
use crate::pe::{
    MACHINE_POWERPCBE, RuntimeFunction, SCN_CNT_CODE, SCN_CNT_INITIALIZED_DATA,
    SCN_CNT_UNINITIALIZED_DATA, SCN_MEM_EXECUTE, SCN_MEM_READ, SCN_MEM_WRITE,
};
use crate::xex::{
    ExecutionInfo, ImportKind, KEY_BOUNDING_PATH, KEY_ENTRY_POINT, KEY_EXECUTION_INFO,
    KEY_FILE_FORMAT, KEY_FS_CACHE_SIZE, KEY_HEAP_SIZE, KEY_IMAGE_BASE, KEY_IMPORT_LIBRARIES,
    KEY_ORIGINAL_BASE, KEY_ORIGINAL_PE_NAME, KEY_RESOURCE_INFO, KEY_STACK_SIZE, KEY_SYSTEM_FLAGS,
    KEY_TLS_INFO, MAGIC, RawHeader, Resource, THUNK_SIZE, Tls, Version,
};

/// Alignment of sections and of the stored sections in the basefile.
pub const ALIGN: u32 = 0x1000;
/// Size of the PE headers the writer emits.
pub const HEADERS_SIZE: u32 = 0x1000;
/// The version every written import library carries.
pub const LIBRARY_VERSION: Version = Version {
    major: 2,
    minor: 0,
    build: 1888,
    qfe: 0,
};
/// The minimum version every written import library carries.
pub const LIBRARY_MIN_VERSION: Version = Version {
    major: 2,
    minor: 0,
    build: 1838,
    qfe: 0,
};
/// A zero run at least this long ends a data block of basic compression.
pub const ZERO_RUN: usize = 64;

const MAX_SECTIONS: usize = 64;
const SECURITY_FIXED: usize = 0x184;
const NOP: u32 = 0x6000_0000;
const BLR: u32 = 0x4E80_0020;

/// One section of the basefile.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct Section {
    /// Name, at most eight bytes.
    pub name: String,
    /// Address relative to the image base.
    pub rva: u32,
    /// Stored bytes.
    pub data: Vec<u8>,
    /// Size in memory (at least the stored bytes).
    pub mem_size: u32,
    /// PE characteristics.
    pub flags: u32,
}

impl Section {
    /// A readable, executable code section.
    pub fn code(name: &str, rva: u32, data: Vec<u8>) -> Section {
        Section {
            name: name.into(),
            rva,
            mem_size: data.len() as u32,
            data,
            flags: SCN_CNT_CODE | SCN_MEM_EXECUTE | SCN_MEM_READ,
        }
    }

    /// A readable, writable initialized data section.
    pub fn data(name: &str, rva: u32, data: Vec<u8>) -> Section {
        Section {
            name: name.into(),
            rva,
            mem_size: data.len() as u32,
            data,
            flags: SCN_CNT_INITIALIZED_DATA | SCN_MEM_READ | SCN_MEM_WRITE,
        }
    }

    /// A readable, writable zero-filled section.
    pub fn bss(name: &str, rva: u32, mem_size: u32) -> Section {
        Section {
            name: name.into(),
            rva,
            data: Vec::new(),
            mem_size,
            flags: SCN_CNT_UNINITIALIZED_DATA | SCN_MEM_READ | SCN_MEM_WRITE,
        }
    }
}

/// One import to emit.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ImportSpec {
    /// Library name.
    pub library: String,
    /// Export ordinal.
    pub ordinal: u16,
    /// Variable slot or thunk stub.
    pub kind: ImportKind,
}

impl ImportSpec {
    /// A thunk import.
    pub fn thunk(library: &str, ordinal: u16) -> ImportSpec {
        ImportSpec {
            library: library.into(),
            ordinal,
            kind: ImportKind::Thunk,
        }
    }

    /// A variable import.
    pub fn variable(library: &str, ordinal: u16) -> ImportSpec {
        ImportSpec {
            library: library.into(),
            ordinal,
            kind: ImportKind::Variable,
        }
    }
}

/// What to build.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Spec {
    /// Image base address.
    pub base: u32,
    /// Absolute entry point.
    pub entry: u32,
    /// The sections, with relative addresses at least [`ALIGN`].
    pub sections: Vec<Section>,
    /// The imports; thunks go to a `.thunk` section and variable slots to a
    /// `.slots` section placed after the given sections.
    pub imports: Vec<ImportSpec>,
    /// The function table, written to a `.pdata` section.
    pub functions: Vec<RuntimeFunction>,
    /// Store the basefile basic-compressed.
    pub basic: bool,
    /// Module flags.
    pub module_flags: u32,
    /// Default stack size header.
    pub stack_size: Option<u32>,
    /// Default heap size header.
    pub heap_size: Option<u32>,
    /// Default file system cache size header.
    pub fs_cache_size: Option<u32>,
    /// System flags header.
    pub system_flags: Option<u32>,
    /// Execution info header.
    pub execution: Option<ExecutionInfo>,
    /// TLS info header.
    pub tls: Option<Tls>,
    /// Resource info header.
    pub resources: Vec<Resource>,
    /// Original PE name header.
    pub original_pe_name: Option<String>,
    /// Bounding path header.
    pub bounding_path: Option<String>,
    /// Original base address header.
    pub original_base: Option<u32>,
    /// Further headers written as they are.
    pub extra_headers: Vec<RawHeader>,
    /// Write this encryption type (0 when `None`).
    pub encryption: Option<u16>,
    /// Write this compression type and no block list, whatever `basic` says.
    pub compression: Option<u16>,
    /// Imports whose record words the given sections already hold, at these
    /// absolute addresses (a thunk a test program links in its own code).
    pub placed: Vec<(ImportSpec, u32)>,
}

impl Default for Spec {
    fn default() -> Spec {
        Spec {
            base: 0x8200_0000,
            entry: 0x8200_1000,
            sections: Vec::new(),
            imports: Vec::new(),
            functions: Vec::new(),
            basic: false,
            module_flags: 1,
            stack_size: None,
            heap_size: None,
            fs_cache_size: None,
            system_flags: None,
            execution: None,
            tls: None,
            resources: Vec::new(),
            original_pe_name: None,
            bounding_path: None,
            original_base: None,
            extra_headers: Vec::new(),
            encryption: None,
            compression: None,
            placed: Vec::new(),
        }
    }
}

/// A built file and where its imports ended up.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Built {
    /// The XEX2 file.
    pub bytes: Vec<u8>,
    /// The PE basefile before compression.
    pub basefile: Vec<u8>,
    /// Absolute address of each import record, in the order of the spec.
    pub import_addresses: Vec<u32>,
}

impl Spec {
    /// A spec with one code section at the base plus `0x1000`, an optional
    /// data section after it, and the entry at the start of the code.
    pub fn flat(code: &[u8], data: &[u8]) -> Spec {
        let mut s = Spec::default();
        s.sections
            .push(Section::code(".text", ALIGN, code.to_vec()));
        if !data.is_empty() {
            let rva = ALIGN + align(code.len() as u32, ALIGN).max(ALIGN);
            s.sections.push(Section::data(".data", rva, data.to_vec()));
        }
        s.entry = s.base + ALIGN;
        s
    }
}

fn align(v: u32, a: u32) -> u32 {
    v.div_ceil(a) * a
}

fn put32(v: &mut Vec<u8>, w: u32) {
    v.extend(w.to_be_bytes());
}

fn put16(v: &mut Vec<u8>, w: u16) {
    v.extend(w.to_be_bytes());
}

fn set32(v: &mut [u8], at: usize, w: u32) {
    v[at..at + 4].copy_from_slice(&w.to_be_bytes());
}

fn set16(v: &mut [u8], at: usize, w: u16) {
    v[at..at + 2].copy_from_slice(&w.to_be_bytes());
}

/// The record word of an import: type, library index, ordinal.
pub fn record_word(kind: ImportKind, library_index: u8, ordinal: u16) -> u32 {
    let t = match kind {
        ImportKind::Variable => 0u32,
        ImportKind::Thunk => 1,
    };
    t << 24 | u32::from(library_index) << 16 | u32::from(ordinal)
}

/// Splits `pe` into basic-compression pairs and the stored bytes.
pub fn compress_basic(pe: &[u8]) -> (Vec<(u32, u32)>, Vec<u8>) {
    let n = pe.len();
    let mut pairs = Vec::new();
    let mut stored = Vec::new();
    let mut i = 0;
    while i < n {
        let start = i;
        let mut j = i;
        while j < n
            && !(pe[j] == 0 && j + ZERO_RUN <= n && pe[j..j + ZERO_RUN].iter().all(|&c| c == 0))
        {
            j += 1;
        }
        let mut z = j;
        while z < n && pe[z] == 0 {
            z += 1;
        }
        stored.extend_from_slice(&pe[start..j]);
        pairs.push(((j - start) as u32, (z - j) as u32));
        i = z;
    }
    (pairs, stored)
}

type PeParts = (Vec<u8>, Vec<u32>, Vec<Section>, u32);

fn build_pe(spec: &Spec) -> Result<PeParts> {
    let mut sections = spec.sections.clone();
    let mut end = sections
        .iter()
        .map(|s| s.rva + s.mem_size.max(s.data.len() as u32))
        .max()
        .unwrap_or(HEADERS_SIZE)
        .max(HEADERS_SIZE);
    for s in &sections {
        if s.rva < HEADERS_SIZE {
            return format(format!("section {} overlaps the headers", s.name));
        }
        if s.name.len() > 8 {
            return format(format!(
                "section name {} is longer than eight bytes",
                s.name
            ));
        }
    }
    let mut addresses = vec![0u32; spec.imports.len()];
    let mut libs: Vec<&str> = Vec::new();
    for i in spec
        .imports
        .iter()
        .chain(spec.placed.iter().map(|(i, _)| i))
    {
        if !libs.contains(&i.library.as_str()) {
            libs.push(&i.library);
        }
    }
    let lib_of = |name: &str| libs.iter().position(|l| *l == name).unwrap_or(0) as u8;

    let thunk_ids: Vec<usize> = (0..spec.imports.len())
        .filter(|&k| spec.imports[k].kind == ImportKind::Thunk)
        .collect();
    if !thunk_ids.is_empty() {
        let rva = align(end, ALIGN);
        let mut d = Vec::new();
        for (n, &k) in thunk_ids.iter().enumerate() {
            let im = &spec.imports[k];
            addresses[k] = spec.base + rva + n as u32 * THUNK_SIZE;
            put32(
                &mut d,
                record_word(im.kind, lib_of(&im.library), im.ordinal),
            );
            put32(&mut d, NOP);
            put32(&mut d, NOP);
            put32(&mut d, BLR);
        }
        end = rva + d.len() as u32;
        sections.push(Section::code(".thunk", rva, d));
    }
    let var_ids: Vec<usize> = (0..spec.imports.len())
        .filter(|&k| spec.imports[k].kind == ImportKind::Variable)
        .collect();
    if !var_ids.is_empty() {
        let rva = align(end, ALIGN);
        let mut d = Vec::new();
        for (n, &k) in var_ids.iter().enumerate() {
            let im = &spec.imports[k];
            addresses[k] = spec.base + rva + n as u32 * 4;
            put32(
                &mut d,
                record_word(im.kind, lib_of(&im.library), im.ordinal),
            );
        }
        end = rva + d.len() as u32;
        sections.push(Section::data(".slots", rva, d));
    }
    let mut exception = (0u32, 0u32);
    if !spec.functions.is_empty() {
        let rva = align(end, ALIGN);
        let mut d = Vec::new();
        for f in &spec.functions {
            let (a, b) = f.encode();
            put32(&mut d, a);
            put32(&mut d, b);
        }
        exception = (rva, d.len() as u32);
        end = rva + d.len() as u32;
        let mut s = Section::data(".pdata", rva, d);
        s.flags = SCN_CNT_INITIALIZED_DATA | SCN_MEM_READ;
        sections.push(s);
    }
    if sections.len() > MAX_SECTIONS {
        return format("too many sections");
    }
    let size_of_image = align(end, ALIGN);

    let mut raw_at = HEADERS_SIZE;
    let mut raws = Vec::new();
    for s in &sections {
        if s.data.is_empty() {
            raws.push((0u32, 0u32));
        } else {
            let sz = align(s.data.len() as u32, ALIGN);
            raws.push((sz, raw_at));
            raw_at += sz;
        }
    }

    let mut f = vec![0u8; raw_at as usize];
    f[0..2].copy_from_slice(b"MZ");
    set32(&mut f, 0x3C, 0x80);
    let nt = 0x80;
    f[nt..nt + 4].copy_from_slice(b"PE\0\0");
    set16(&mut f, nt + 4, MACHINE_POWERPCBE);
    set16(&mut f, nt + 6, sections.len() as u16);
    set16(&mut f, nt + 20, 224);
    set16(&mut f, nt + 22, 0x0102);
    let opt = nt + 24;
    set16(&mut f, opt, 0x010B);
    set32(&mut f, opt + 16, spec.entry.wrapping_sub(spec.base));
    set32(&mut f, opt + 28, spec.base);
    set32(&mut f, opt + 32, ALIGN);
    set32(&mut f, opt + 36, ALIGN);
    set32(&mut f, opt + 56, size_of_image);
    set32(&mut f, opt + 60, HEADERS_SIZE);
    set16(&mut f, opt + 68, 2);
    set32(&mut f, opt + 72, 0x10_0000);
    set32(&mut f, opt + 76, 0x1000);
    set32(&mut f, opt + 92, 16);
    set32(&mut f, opt + 96 + 24, exception.0);
    set32(&mut f, opt + 96 + 28, exception.1);
    let table = opt + 224;
    for (i, s) in sections.iter().enumerate() {
        let at = table + i * 40;
        f[at..at + s.name.len()].copy_from_slice(s.name.as_bytes());
        set32(&mut f, at + 8, s.mem_size.max(s.data.len() as u32));
        set32(&mut f, at + 12, s.rva);
        set32(&mut f, at + 16, raws[i].0);
        set32(&mut f, at + 20, raws[i].1);
        set32(&mut f, at + 36, s.flags);
        if !s.data.is_empty() {
            let o = raws[i].1 as usize;
            f[o..o + s.data.len()].copy_from_slice(&s.data);
        }
    }
    Ok((f, addresses, sections, size_of_image))
}

fn block(key: u32, data: Vec<u8>) -> RawHeader {
    RawHeader {
        key,
        value: 0,
        data,
    }
}

fn words(key: u32, w: &[u32]) -> RawHeader {
    block(key, w.iter().flat_map(|x| x.to_be_bytes()).collect())
}

fn string_block(key: u32, s: &str) -> RawHeader {
    let mut d = s.as_bytes().to_vec();
    d.push(0);
    while !d.len().is_multiple_of(4) {
        d.push(0);
    }
    block(key, d)
}

fn inline(key: u32, value: u32) -> RawHeader {
    RawHeader {
        key,
        value,
        data: Vec::new(),
    }
}

fn libraries_block(all: &[(&ImportSpec, u32)]) -> RawHeader {
    let mut libs: Vec<&str> = Vec::new();
    for (i, _) in all {
        if !libs.contains(&i.library.as_str()) {
            libs.push(&i.library);
        }
    }
    let mut strings = Vec::new();
    for l in &libs {
        strings.extend(l.as_bytes());
        strings.push(0);
        while !strings.len().is_multiple_of(4) {
            strings.push(0);
        }
    }
    let mut d = Vec::new();
    put32(&mut d, strings.len() as u32);
    put32(&mut d, libs.len() as u32);
    d.extend(strings);
    for (li, l) in libs.iter().enumerate() {
        let recs: Vec<u32> = all
            .iter()
            .filter(|(i, _)| i.library == *l)
            .map(|&(_, a)| a)
            .collect();
        put32(&mut d, (40 + 4 * recs.len()) as u32);
        d.extend([0u8; 20]);
        put32(&mut d, li as u32);
        put32(&mut d, LIBRARY_VERSION.to_word());
        put32(&mut d, LIBRARY_MIN_VERSION.to_word());
        put16(&mut d, li as u16);
        put16(&mut d, recs.len() as u16);
        for r in recs {
            put32(&mut d, r);
        }
    }
    block(KEY_IMPORT_LIBRARIES, d)
}

/// Builds the file.
pub fn build(spec: &Spec) -> Result<Built> {
    let (pe, addresses, sections, size_of_image) = build_pe(spec)?;
    let mut hs: Vec<RawHeader> = Vec::new();
    let enc = spec.encryption.unwrap_or(0);
    let mut ff = Vec::new();
    put16(&mut ff, enc);
    let stored = match (spec.compression, spec.basic) {
        (Some(k), _) => {
            put16(&mut ff, k);
            pe.clone()
        }
        (None, true) => {
            let (pairs, stored) = compress_basic(&pe);
            put16(&mut ff, 1);
            for (d, z) in pairs {
                put32(&mut ff, d);
                put32(&mut ff, z);
            }
            stored
        }
        (None, false) => {
            put16(&mut ff, 0);
            pe.clone()
        }
    };
    hs.push(block(KEY_FILE_FORMAT, ff));
    hs.push(inline(KEY_ENTRY_POINT, spec.entry));
    hs.push(inline(KEY_IMAGE_BASE, spec.base));
    if let Some(v) = spec.original_base {
        hs.push(inline(KEY_ORIGINAL_BASE, v));
    }
    if let Some(v) = spec.stack_size {
        hs.push(inline(KEY_STACK_SIZE, v));
    }
    if let Some(v) = spec.heap_size {
        hs.push(inline(KEY_HEAP_SIZE, v));
    }
    if let Some(v) = spec.fs_cache_size {
        hs.push(inline(KEY_FS_CACHE_SIZE, v));
    }
    if let Some(v) = spec.system_flags {
        hs.push(inline(KEY_SYSTEM_FLAGS, v));
    }
    if let Some(e) = &spec.execution {
        hs.push(words(
            KEY_EXECUTION_INFO,
            &[
                e.media_id,
                e.version.to_word(),
                e.base_version.to_word(),
                e.title_id,
                u32::from(e.platform) << 24
                    | u32::from(e.executable_type) << 16
                    | u32::from(e.disc_number) << 8
                    | u32::from(e.disc_count),
                e.savegame_id,
            ],
        ));
    }
    if let Some(t) = &spec.tls {
        hs.push(words(
            KEY_TLS_INFO,
            &[
                t.slot_count,
                t.raw_data_address,
                t.data_size,
                t.raw_data_size,
            ],
        ));
    }
    if !spec.resources.is_empty() {
        let mut d = Vec::new();
        for r in &spec.resources {
            let mut n = [0u8; 8];
            let k = r.name.len().min(8);
            n[..k].copy_from_slice(&r.name.as_bytes()[..k]);
            d.extend(n);
            put32(&mut d, r.address);
            put32(&mut d, r.size);
        }
        hs.push(block(KEY_RESOURCE_INFO, d));
    }
    let all: Vec<(&ImportSpec, u32)> = spec
        .imports
        .iter()
        .zip(addresses.iter().copied())
        .chain(spec.placed.iter().map(|(i, a)| (i, *a)))
        .collect();
    if !all.is_empty() {
        hs.push(libraries_block(&all));
    }
    if let Some(s) = &spec.original_pe_name {
        hs.push(string_block(KEY_ORIGINAL_PE_NAME, s));
    }
    if let Some(s) = &spec.bounding_path {
        hs.push(string_block(KEY_BOUNDING_PATH, s));
    }
    hs.extend(spec.extra_headers.iter().cloned());

    let mut table_end = 0x18 + 8 * hs.len();
    let mut values = Vec::new();
    let mut body: Vec<u8> = Vec::new();
    for h in &hs {
        match h.key & 0xFF {
            0 | 1 => values.push(h.value),
            low => {
                let at = (table_end + body.len()) as u32;
                if low == 0xFF {
                    put32(&mut body, h.data.len() as u32 + 4);
                }
                body.extend(&h.data);
                while !body.len().is_multiple_of(4) {
                    body.push(0);
                }
                values.push(at);
            }
        }
    }
    table_end += body.len();
    let security_at = table_end;
    let page = 0x10000;
    let sec_header = SECURITY_FIXED + 24 * sections.len();
    let pe_at = align((security_at + sec_header) as u32, ALIGN) as usize;

    let mut out = Vec::new();
    out.extend(MAGIC);
    put32(&mut out, spec.module_flags);
    put32(&mut out, pe_at as u32);
    put32(&mut out, 0);
    put32(&mut out, security_at as u32);
    put32(&mut out, hs.len() as u32);
    for (h, v) in hs.iter().zip(&values) {
        put32(&mut out, h.key);
        put32(&mut out, *v);
    }
    out.extend(body);
    let mut sec = vec![0u8; sec_header];
    set32(&mut sec, 0, sec_header as u32);
    set32(&mut sec, 4, size_of_image);
    set32(&mut sec, 0x108, 0x174);
    set32(&mut sec, 0x110, spec.base);
    set32(&mut sec, 0x180, sections.len() as u32);
    for (i, s) in sections.iter().enumerate() {
        let pages = s.mem_size.max(s.data.len() as u32).div_ceil(page);
        let info = if s.flags & SCN_MEM_EXECUTE != 0 {
            1
        } else if s.flags & SCN_MEM_WRITE == 0 {
            2
        } else {
            3
        };
        set32(&mut sec, SECURITY_FIXED + 24 * i, pages << 4 | info);
    }
    out.extend(sec);
    out.resize(pe_at, 0);
    out.extend(&stored);
    Ok(Built {
        bytes: out,
        basefile: pe,
        import_addresses: addresses,
    })
}

fn rd16(b: &[u8], at: usize) -> Result<u16> {
    crate::bytes::u16_at(b, at, "ELF field")
}

fn rd32(b: &[u8], at: usize) -> Result<u32> {
    crate::bytes::u32_at(b, at, "ELF field")
}

fn rd64(b: &[u8], at: usize) -> Result<u64> {
    Ok(u64::from(rd32(b, at)?) << 32 | u64::from(rd32(b, at + 4)?))
}

/// Builds a [`Spec`] from the loadable segments of a big-endian ppc64 ELF.
///
/// The segments become sections of the same names (`.seg0`, `.seg1`, ...)
/// with the permissions of their flags, relative to the page-aligned lowest
/// address. The entry is `e_entry`, or with `descriptor` the first doubleword
/// at `e_entry` (a function descriptor of the 64-bit ELF ABI), truncated to
/// 32 bits. Segments must lie below 4 GiB and must not share a page.
pub fn from_elf(elf: &[u8], descriptor: bool) -> Result<Spec> {
    if crate::bytes::slice(elf, 0, 6, "ELF header")?[..4] != *b"\x7fELF" {
        return format("not an ELF file");
    }
    if elf[4] != 2 || elf[5] != 2 {
        return format("not a 64-bit big-endian ELF");
    }
    if rd16(elf, 18)? != 21 {
        return format("not a ppc64 ELF");
    }
    let e_entry = rd64(elf, 24)?;
    let phoff = rd64(elf, 32)? as usize;
    let phentsize = rd16(elf, 54)? as usize;
    let phnum = rd16(elf, 56)? as usize;
    if phentsize < 56 {
        return format("program header size is below 56");
    }
    struct Seg {
        vaddr: u64,
        filesz: u64,
        memsz: u64,
        off: usize,
        flags: u32,
    }
    let mut segs = Vec::new();
    for i in 0..phnum {
        let at = phoff + i * phentsize;
        if rd32(elf, at)? != 1 {
            continue;
        }
        segs.push(Seg {
            flags: rd32(elf, at + 4)?,
            off: rd64(elf, at + 8)? as usize,
            vaddr: rd64(elf, at + 16)?,
            filesz: rd64(elf, at + 32)?,
            memsz: rd64(elf, at + 40)?,
        });
    }
    if segs.is_empty() {
        return format("no loadable segments");
    }
    let lo = segs.iter().map(|s| s.vaddr).min().unwrap_or(0) & !0xFFF;
    let mut spec = Spec::default();
    let mut ranges: Vec<(u64, u64)> = Vec::new();
    for (i, s) in segs.iter().enumerate() {
        let hi = s.vaddr + s.memsz.max(s.filesz);
        if hi > 0x1_0000_0000 {
            return format("a segment lies above 4 GiB");
        }
        let (pa, pb) = (s.vaddr & !0xFFF, (hi + 0xFFF) & !0xFFF);
        if ranges.iter().any(|&(a, b)| pa < b && a < pb) {
            return format("two segments share a page");
        }
        ranges.push((pa, pb));
        let data = crate::bytes::slice(elf, s.off, s.filesz as usize, "segment bytes")?.to_vec();
        let mut flags = 0;
        if s.flags & 1 != 0 {
            flags |= SCN_CNT_CODE | SCN_MEM_EXECUTE;
        }
        if s.flags & 2 != 0 {
            flags |= SCN_MEM_WRITE;
        }
        if s.flags & 4 != 0 || flags != 0 {
            flags |= SCN_MEM_READ;
        }
        flags |= if s.filesz == 0 {
            SCN_CNT_UNINITIALIZED_DATA
        } else if s.flags & 1 == 0 {
            SCN_CNT_INITIALIZED_DATA
        } else {
            0
        };
        spec.sections.push(Section {
            name: format!(".seg{i}"),
            rva: (s.vaddr - lo) as u32 + HEADERS_SIZE,
            data,
            mem_size: s.memsz.max(s.filesz) as u32,
            flags,
        });
    }
    spec.base = (lo as u32).wrapping_sub(HEADERS_SIZE);
    let entry = if descriptor {
        let seg = segs
            .iter()
            .find(|s| e_entry >= s.vaddr && e_entry + 8 <= s.vaddr + s.filesz)
            .ok_or_else(|| {
                crate::Error::Format("entry descriptor is outside the segments".into())
            })?;
        rd64(elf, seg.off + (e_entry - seg.vaddr) as usize)?
    } else {
        e_entry
    };
    spec.entry = entry as u32;
    Ok(spec)
}

/// One symbol of an ELF symbol table.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ElfSymbol {
    /// The name.
    pub name: String,
    /// The value: an address for a defined symbol.
    pub value: u64,
    /// The size in bytes.
    pub size: u64,
    /// `st_info`: the type in the low four bits, the binding above.
    pub info: u8,
}

struct ElfSection {
    kind: u32,
    name: u32,
    addr: u64,
    off: usize,
    size: usize,
    link: usize,
    entsize: usize,
}

fn elf_sections(elf: &[u8]) -> Result<Vec<ElfSection>> {
    let shoff = rd64(elf, 40)? as usize;
    let shentsize = rd16(elf, 58)? as usize;
    let shnum = rd16(elf, 60)? as usize;
    if shnum > 0 && shentsize < 64 {
        return format("section header size is below 64");
    }
    (0..shnum)
        .map(|i| {
            let at = shoff + i * shentsize;
            Ok(ElfSection {
                name: rd32(elf, at)?,
                kind: rd32(elf, at + 4)?,
                addr: rd64(elf, at + 16)?,
                off: rd64(elf, at + 24)? as usize,
                size: rd64(elf, at + 32)? as usize,
                link: rd32(elf, at + 40)? as usize,
                entsize: rd64(elf, at + 56)? as usize,
            })
        })
        .collect()
}

fn cstr(b: &[u8], at: usize) -> String {
    let tail = b.get(at..).unwrap_or(&[]);
    let n = tail.iter().position(|&c| c == 0).unwrap_or(tail.len());
    String::from_utf8_lossy(&tail[..n]).into_owned()
}

/// The symbols of every symbol table of a big-endian ppc64 ELF.
pub fn elf_symbols(elf: &[u8]) -> Result<Vec<ElfSymbol>> {
    let secs = elf_sections(elf)?;
    let mut out = Vec::new();
    for t in secs.iter().filter(|s| s.kind == 2) {
        let strtab = secs
            .get(t.link)
            .map(|s| crate::bytes::slice(elf, s.off, s.size, "string table"))
            .transpose()?
            .unwrap_or(&[]);
        let entsize = t.entsize.max(24);
        for k in 0..t.size / entsize {
            let s = t.off + k * entsize;
            out.push(ElfSymbol {
                name: cstr(strtab, rd32(elf, s)? as usize),
                info: crate::bytes::slice(elf, s + 4, 1, "symbol info")?[0],
                value: rd64(elf, s + 8)?,
                size: rd64(elf, s + 16)?,
            });
        }
    }
    Ok(out)
}

/// The address of the ELF section named `name`, when there is one.
pub fn elf_section_addr(elf: &[u8], name: &str) -> Result<Option<u64>> {
    let rd = rd16(elf, 62)? as usize;
    let secs = elf_sections(elf)?;
    let Some(names) = secs.get(rd) else {
        return Ok(None);
    };
    let names = crate::bytes::slice(elf, names.off, names.size, "section names")?;
    Ok(secs
        .iter()
        .find(|s| cstr(names, s.name as usize) == name)
        .map(|s| s.addr))
}

/// The `.pdata` entries of the function symbols of a big-endian ppc64 ELF:
/// every `STT_FUNC` symbol with a size below 4 GiB, as a 32-bit function
/// whose length is its size in instructions, in address order, leaving out
/// the symbols at the addresses of `skip` (import thunks a program links
/// itself).
pub fn elf_functions(elf: &[u8], skip: &[u32]) -> Result<Vec<RuntimeFunction>> {
    let mut out: Vec<RuntimeFunction> = elf_symbols(elf)?
        .into_iter()
        .filter(|s| s.info & 15 == 2 && s.size > 0 && s.value < 0x1_0000_0000)
        .filter(|s| !skip.contains(&(s.value as u32)))
        .map(|s| RuntimeFunction {
            begin: s.value as u32,
            prolog_len: 0,
            length: s.size.div_ceil(4) as u32,
            is_32bit: true,
            has_exception: false,
        })
        .collect();
    out.sort_by_key(|f| f.begin);
    out.dedup_by_key(|f| f.begin);
    Ok(out)
}
