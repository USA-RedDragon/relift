//! Synthetic inputs: ELF files with SCE types, relocation streams, module
//! images with export and import tables, a SELF wrapper and a `PARAM.SFO`.
//! Every test builds its input here; no game data is involved.

use crate::elf::{ET_SCE_RELEXEC, PT_LOAD, PT_SCE_RELA};

/// One loadable segment of a synthetic ELF.
#[derive(Clone, Debug)]
pub struct SegSpec {
    /// The file bytes.
    pub data: Vec<u8>,
    /// The size in memory.
    pub memsz: u32,
    /// The virtual address.
    pub vaddr: u32,
}

/// A synthetic ELF.
#[derive(Clone, Debug)]
pub struct ElfSpec {
    /// `e_type`.
    pub e_type: u16,
    /// `e_machine`.
    pub machine: u16,
    /// `e_entry`.
    pub entry: u32,
    /// Loadable segments.
    pub segments: Vec<SegSpec>,
    /// Bodies of `PT_SCE_RELA` segments.
    pub rela: Vec<Vec<u8>>,
}

impl ElfSpec {
    /// A relocatable executable with no segments.
    pub fn new() -> Self {
        Self {
            e_type: ET_SCE_RELEXEC,
            machine: 40,
            entry: 0,
            segments: Vec::new(),
            rela: Vec::new(),
        }
    }

    /// Adds a segment whose memory size is its length.
    pub fn segment(mut self, data: Vec<u8>) -> Self {
        let memsz = data.len() as u32;
        self.segments.push(SegSpec {
            data,
            memsz,
            vaddr: 0,
        });
        self
    }

    /// Adds a relocation stream.
    pub fn relocs(mut self, body: Vec<u8>) -> Self {
        self.rela.push(body);
        self
    }

    /// Serializes the ELF.
    pub fn build(&self) -> Vec<u8> {
        let count = self.segments.len() + self.rela.len();
        let mut out = vec![0u8; 52 + 32 * count];
        out[..4].copy_from_slice(b"\x7fELF");
        out[4] = 1;
        out[5] = 1;
        out[6] = 1;
        out[16..18].copy_from_slice(&self.e_type.to_le_bytes());
        out[18..20].copy_from_slice(&self.machine.to_le_bytes());
        out[20..24].copy_from_slice(&1u32.to_le_bytes());
        out[24..28].copy_from_slice(&self.entry.to_le_bytes());
        out[28..32].copy_from_slice(&52u32.to_le_bytes());
        out[40..42].copy_from_slice(&52u16.to_le_bytes());
        out[42..44].copy_from_slice(&32u16.to_le_bytes());
        out[44..46].copy_from_slice(&(count as u16).to_le_bytes());
        let mut headers = Vec::new();
        for s in &self.segments {
            while !out.len().is_multiple_of(16) {
                out.push(0);
            }
            headers.push((
                PT_LOAD,
                out.len() as u32,
                s.vaddr,
                s.data.len() as u32,
                s.memsz,
            ));
            out.extend_from_slice(&s.data);
        }
        for r in &self.rela {
            while !out.len().is_multiple_of(16) {
                out.push(0);
            }
            headers.push((PT_SCE_RELA, out.len() as u32, 0, r.len() as u32, 0));
            out.extend_from_slice(r);
        }
        for (i, (kind, off, vaddr, filesz, memsz)) in headers.into_iter().enumerate() {
            let at = 52 + 32 * i;
            for (j, v) in [kind, off, vaddr, 0, filesz, memsz, 5, 16]
                .into_iter()
                .enumerate()
            {
                out[at + 4 * j..at + 4 * j + 4].copy_from_slice(&v.to_le_bytes());
            }
        }
        out
    }
}

impl Default for ElfSpec {
    fn default() -> Self {
        Self::new()
    }
}

/// A format 0 (12-byte) relocation entry.
pub fn long_reloc(symseg: u8, code: u8, datseg: u8, offset: u32, addend: u32) -> Vec<u8> {
    let w0 = (u32::from(symseg) << 4) | (u32::from(code) << 8) | (u32::from(datseg) << 16);
    let mut v = Vec::new();
    for w in [w0, addend, offset] {
        v.extend_from_slice(&w.to_le_bytes());
    }
    v
}

/// A format 1 (8-byte) relocation entry; `addend` must fit 12 bits.
pub fn short_reloc(symseg: u8, code: u8, datseg: u8, offset: u32, addend: u32) -> Vec<u8> {
    let w0 = 1
        | (u32::from(symseg) << 4)
        | (u32::from(code) << 8)
        | (u32::from(datseg) << 16)
        | ((offset & 0xfff) << 20);
    let w1 = (offset >> 12) | (addend << 20);
    let mut v = Vec::new();
    for w in [w0, w1] {
        v.extend_from_slice(&w.to_le_bytes());
    }
    v
}

/// The NID and address pairs of one library table.
pub type Pairs = Vec<(u32, u32)>;

/// An export library of a synthetic module.
#[derive(Clone, Debug, Default)]
pub struct ExportSpec {
    /// Library name, `None` for the unnamed main entry.
    pub library: Option<String>,
    /// Library NID.
    pub nid: u32,
    /// Functions as NID and segment offset.
    pub funcs: Pairs,
    /// Variables as NID and segment offset.
    pub vars: Pairs,
}

/// An import library of a synthetic module.
#[derive(Clone, Debug, Default)]
pub struct ImportSpec {
    /// Library name.
    pub library: String,
    /// Library NID.
    pub nid: u32,
    /// Use the 0x24-byte entry; TLS variables are then dropped.
    pub short: bool,
    /// Functions as NID and stub offset.
    pub funcs: Pairs,
    /// Variables as NID and slot offset.
    pub vars: Pairs,
    /// TLS variables as NID and slot offset.
    pub tls: Pairs,
}

/// A synthetic module in one segment.
#[derive(Clone, Debug, Default)]
pub struct ModuleSpec {
    /// Module name.
    pub name: String,
    /// Module NID.
    pub nid: u32,
    /// Export libraries.
    pub exports: Vec<ExportSpec>,
    /// Import libraries.
    pub imports: Vec<ImportSpec>,
}

struct Buf {
    data: Vec<u8>,
    relocs: Vec<(u32, u32)>,
}

impl Buf {
    fn at(&self) -> u32 {
        self.data.len() as u32
    }

    fn u8(&mut self, v: u8) {
        self.data.push(v);
    }

    fn u16(&mut self, v: u16) {
        self.data.extend_from_slice(&v.to_le_bytes());
    }

    fn u32(&mut self, v: u32) {
        self.data.extend_from_slice(&v.to_le_bytes());
    }

    fn ptr(&mut self, target: u32) {
        self.relocs.push((self.at(), target));
        self.u32(target);
    }

    fn zero_ptr(&mut self) {
        self.u32(0);
    }

    fn cstr(&mut self, s: &str) -> u32 {
        let at = self.at();
        self.data.extend_from_slice(s.as_bytes());
        self.u8(0);
        while !self.data.len().is_multiple_of(4) {
            self.u8(0);
        }
        at
    }

    fn words(&mut self, words: &[u32]) -> u32 {
        let at = self.at();
        for w in words {
            self.u32(*w);
        }
        at
    }
}

impl ModuleSpec {
    /// Builds a one-segment ELF with the module info at the end of the
    /// segment and `e_entry` naming it, and the relocation stream that turns
    /// the library table pointers into addresses. Entries with an offset and
    /// addend below 0x1000 use the short form.
    pub fn build(&self) -> Vec<u8> {
        let mut b = Buf {
            data: vec![0; 0x20],
            relocs: Vec::new(),
        };
        let mut export_entries = Vec::new();
        for e in &self.exports {
            let name = e.library.as_deref().map(|n| b.cstr(n));
            let nids: Vec<u32> = e.funcs.iter().chain(&e.vars).map(|p| p.0).collect();
            let vals: Vec<u32> = e.funcs.iter().chain(&e.vars).map(|p| p.1).collect();
            let nid_at = b.words(&nids);
            let val_at = b.words(&vals);
            export_entries.push((e, name, nid_at, val_at));
        }
        let mut import_entries = Vec::new();
        for i in &self.imports {
            let name = b.cstr(&i.library);
            let tables: Vec<(u32, u32)> = [&i.funcs, &i.vars, &i.tls]
                .into_iter()
                .map(|t| {
                    let nids: Vec<u32> = t.iter().map(|p| p.0).collect();
                    let vals: Vec<u32> = t.iter().map(|p| p.1).collect();
                    (b.words(&nids), b.words(&vals))
                })
                .collect();
            import_entries.push((i, name, tables));
        }
        let export_top = b.at();
        for (e, name, nid_at, val_at) in &export_entries {
            b.u8(0x20);
            b.u8(0);
            b.u16(1);
            b.u16(1);
            b.u16(e.funcs.len() as u16);
            b.u32(e.vars.len() as u32);
            b.u32(0);
            b.u32(e.nid);
            match name {
                Some(n) => b.ptr(*n),
                None => b.zero_ptr(),
            }
            b.ptr(*nid_at);
            b.ptr(*val_at);
        }
        let export_end = b.at();
        let import_top = b.at();
        for (i, name, t) in &import_entries {
            b.u8(if i.short { 0x24 } else { 0x34 });
            b.u8(0);
            b.u16(1);
            b.u16(0);
            b.u16(i.funcs.len() as u16);
            b.u16(i.vars.len() as u16);
            b.u16(if i.short { 0 } else { i.tls.len() as u16 });
            if i.short {
                b.u32(i.nid);
                b.ptr(*name);
                for (n, v) in t.iter().take(2) {
                    b.ptr(*n);
                    b.ptr(*v);
                }
            } else {
                b.u32(0);
                b.u32(i.nid);
                b.ptr(*name);
                b.u32(0);
                for (n, v) in t {
                    b.ptr(*n);
                    b.ptr(*v);
                }
            }
        }
        let import_end = b.at();
        let info_at = b.at();
        b.u16(0);
        b.u16(0x0101);
        let mut name = self.name.clone().into_bytes();
        name.resize(27, 0);
        b.data.extend_from_slice(&name);
        b.u8(0);
        b.u32(0);
        for w in [export_top, export_end, import_top, import_end, self.nid] {
            b.u32(w);
        }
        for w in [0u32; 9] {
            b.u32(w);
        }
        let mut rela = Vec::new();
        for (at, target) in &b.relocs {
            if *at < 0x1000 && *target < 0x1000 {
                rela.extend(short_reloc(0, 2, 0, *at, *target));
            } else {
                rela.extend(long_reloc(0, 2, 0, *at, *target));
            }
        }
        let mut spec = ElfSpec::new().segment(b.data).relocs(rela);
        spec.entry = info_at;
        spec.build()
    }
}

/// Wraps an ELF in an SCE header. `encryption` and `compression` fill every
/// segment info record (1 or 2 as the format defines).
pub fn sce_self(elf: &[u8], encryption: u64, compression: u64) -> Vec<u8> {
    let phnum = usize::from(u16::from_le_bytes([elf[44], elf[45]]));
    let info_at = 0x80u64;
    let elf_at = info_at + (phnum as u64) * 0x20;
    let total = elf_at + elf.len() as u64;
    let mut out = vec![0u8; 0x80];
    out[..4].copy_from_slice(b"SCE\0");
    out[4..8].copy_from_slice(&3u32.to_le_bytes());
    out[10..12].copy_from_slice(&1u16.to_le_bytes());
    for (at, v) in [
        (0x10, elf_at),
        (0x18, elf.len() as u64),
        (0x20, total),
        (0x40, elf_at),
        (0x58, info_at),
    ] {
        out[at..at + 8].copy_from_slice(&v.to_le_bytes());
    }
    for _ in 0..phnum {
        for v in [elf_at, elf.len() as u64, compression, encryption] {
            out.extend_from_slice(&v.to_le_bytes());
        }
    }
    out.extend_from_slice(elf);
    out
}

/// A `PARAM.SFO` with string and integer entries.
pub fn sfo(strings: &[(&str, &str)], ints: &[(&str, u32)]) -> Vec<u8> {
    let count = strings.len() + ints.len();
    let mut keys = Vec::new();
    let mut data = Vec::new();
    let mut index = Vec::new();
    for (k, v) in strings {
        index.extend_from_slice(&(keys.len() as u16).to_le_bytes());
        index.extend_from_slice(&0x0204u16.to_le_bytes());
        index.extend_from_slice(&(v.len() as u32 + 1).to_le_bytes());
        index.extend_from_slice(&(v.len() as u32 + 1).to_le_bytes());
        index.extend_from_slice(&(data.len() as u32).to_le_bytes());
        keys.extend_from_slice(k.as_bytes());
        keys.push(0);
        data.extend_from_slice(v.as_bytes());
        data.push(0);
    }
    for (k, v) in ints {
        index.extend_from_slice(&(keys.len() as u16).to_le_bytes());
        index.extend_from_slice(&0x0404u16.to_le_bytes());
        index.extend_from_slice(&4u32.to_le_bytes());
        index.extend_from_slice(&4u32.to_le_bytes());
        index.extend_from_slice(&(data.len() as u32).to_le_bytes());
        keys.extend_from_slice(k.as_bytes());
        keys.push(0);
        data.extend_from_slice(&v.to_le_bytes());
    }
    let key_off = 20 + index.len();
    let data_off = key_off + keys.len();
    let mut out = b"\0PSF".to_vec();
    for w in [0x101u32, key_off as u32, data_off as u32, count as u32] {
        out.extend_from_slice(&w.to_le_bytes());
    }
    out.extend_from_slice(&index);
    out.extend_from_slice(&keys);
    out.extend_from_slice(&data);
    out
}
