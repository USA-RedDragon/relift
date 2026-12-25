//! Synthetic modules for tests: a code segment and a data segment at the
//! addresses [`crate::bases`] gives, the module info with its export and
//! import tables in the data segment, and SCE relocations for every word
//! and `MOVW`/`MOVT` pair that holds an address. No game data is involved.

use relift_vita_formats::synth::{ElfSpec, long_reloc};

use crate::BASE;

/// `R_ARM_ABS32`.
pub const R_ARM_ABS32: u8 = 2;
/// `R_ARM_THM_MOVW_ABS_NC`.
pub const R_ARM_THM_MOVW_ABS_NC: u8 = 47;
/// `R_ARM_THM_MOVT_ABS`.
pub const R_ARM_THM_MOVT_ABS: u8 = 48;
/// `R_ARM_MOVW_ABS_NC`.
pub const R_ARM_MOVW_ABS_NC: u8 = 43;
/// `R_ARM_MOVT_ABS`.
pub const R_ARM_MOVT_ABS: u8 = 44;

/// A relocation: the address it patches, its ARM code and the address it
/// names.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Reloc {
    /// The address of the word or instruction.
    pub at: u32,
    /// The ARM relocation code.
    pub code: u8,
    /// The address it names (bit 0 set for Thumb code).
    pub target: u32,
}

/// An import library: its NID, name and functions as NID and stub address.
#[derive(Clone, Debug, Default)]
pub struct ImportLib {
    /// Library name.
    pub name: String,
    /// Library NID.
    pub nid: u32,
    /// Functions: NID and stub address.
    pub funcs: Vec<(u32, u32)>,
}

/// A module of two segments: code at [`BASE`], data at the next page.
#[derive(Clone, Debug, Default)]
pub struct Spec {
    /// Module name.
    pub name: String,
    /// The code segment's bytes.
    pub text: Vec<u8>,
    /// The data segment's bytes, before the tables this builder appends.
    pub data: Vec<u8>,
    /// `module_start`, with bit 0 for Thumb.
    pub module_start: Option<u32>,
    /// `module_stop`, with bit 0 for Thumb.
    pub module_stop: Option<u32>,
    /// Functions of the main export library: NID and address.
    pub exports: Vec<(u32, u32)>,
    /// Import libraries.
    pub imports: Vec<ImportLib>,
    /// Relocations of the code and data.
    pub relocs: Vec<Reloc>,
}

/// Where the data segment starts for `text_len` bytes of code.
#[must_use]
pub fn data_base(text_len: usize) -> u32 {
    BASE.wrapping_add((text_len as u32).wrapping_add(0xFFF) & !0xFFF)
}

struct Data {
    base: u32,
    bytes: Vec<u8>,
    relocs: Vec<Reloc>,
}

impl Data {
    fn here(&self) -> u32 {
        self.base + self.bytes.len() as u32
    }

    fn u32(&mut self, v: u32) {
        self.bytes.extend_from_slice(&v.to_le_bytes());
    }

    fn ptr(&mut self, target: u32) {
        let at = self.here();
        self.relocs.push(Reloc {
            at,
            code: R_ARM_ABS32,
            target,
        });
        self.u32(target);
    }

    fn align(&mut self) {
        while !self.bytes.len().is_multiple_of(4) {
            self.bytes.push(0);
        }
    }

    fn words(&mut self, w: impl IntoIterator<Item = u32>) -> u32 {
        self.align();
        let at = self.here();
        for v in w {
            self.u32(v);
        }
        at
    }

    fn cstr(&mut self, s: &str) -> u32 {
        self.align();
        let at = self.here();
        self.bytes.extend_from_slice(s.as_bytes());
        self.bytes.push(0);
        self.align();
        at
    }
}

impl Spec {
    /// Builds the ELF (`ET_SCE_RELEXEC`): code segment read and execute,
    /// data segment read and write with the module info at its end.
    #[must_use]
    pub fn build(&self) -> Vec<u8> {
        let text_base = BASE;
        let mut d = Data {
            base: data_base(self.text.len()),
            bytes: self.data.clone(),
            relocs: Vec::new(),
        };
        let exp_nids = d.words(self.exports.iter().map(|e| e.0));
        let exp_vals = d.here();
        for e in &self.exports {
            d.ptr(e.1);
        }
        let mut imports = Vec::new();
        for i in &self.imports {
            let name = d.cstr(&i.name);
            let nids = d.words(i.funcs.iter().map(|f| f.0));
            let ents = d.here();
            for f in &i.funcs {
                d.ptr(f.1);
            }
            imports.push((i, name, nids, ents));
        }
        d.align();
        let export_top = d.here();
        d.bytes.extend_from_slice(&[0x20, 0]);
        d.bytes.extend_from_slice(&1u16.to_le_bytes());
        d.bytes.extend_from_slice(&0x8000u16.to_le_bytes());
        d.bytes
            .extend_from_slice(&(self.exports.len() as u16).to_le_bytes());
        d.u32(0);
        d.u32(0);
        d.u32(0);
        d.u32(0);
        d.ptr(exp_nids);
        d.ptr(exp_vals);
        let export_end = d.here();
        let import_top = export_end;
        for (i, name, nids, ents) in &imports {
            d.bytes.extend_from_slice(&[0x34, 0]);
            d.bytes.extend_from_slice(&1u16.to_le_bytes());
            d.bytes.extend_from_slice(&0u16.to_le_bytes());
            d.bytes
                .extend_from_slice(&(i.funcs.len() as u16).to_le_bytes());
            d.bytes.extend_from_slice(&0u16.to_le_bytes());
            d.bytes.extend_from_slice(&0u16.to_le_bytes());
            d.u32(0);
            d.u32(i.nid);
            d.ptr(*name);
            d.u32(0);
            d.ptr(*nids);
            d.ptr(*ents);
            for _ in 0..4 {
                d.u32(0);
            }
        }
        let import_end = d.here();
        let info_off = d.bytes.len() as u32;
        d.bytes.extend_from_slice(&0u16.to_le_bytes());
        d.bytes.extend_from_slice(&0x0101u16.to_le_bytes());
        let mut name = self.name.clone().into_bytes();
        name.resize(27, 0);
        d.bytes.extend_from_slice(&name);
        d.bytes.push(0);
        d.u32(0);
        for w in [export_top, export_end, import_top, import_end] {
            d.u32(w - d.base);
        }
        d.u32(0);
        for _ in 0..3 {
            d.u32(0);
        }
        for e in [self.module_start, self.module_stop] {
            d.u32(e.map_or(u32::MAX, |a| a.wrapping_sub(text_base)));
        }
        for _ in 0..4 {
            d.u32(0);
        }
        let segs = [(text_base, self.text.len() as u32), (d.base, 0)];
        let place = |a: u32| -> (u8, u32) {
            if a >= d.base {
                (1, a - d.base)
            } else {
                (0, a - segs[0].0)
            }
        };
        let mut rela = Vec::new();
        for r in self.relocs.iter().chain(&d.relocs) {
            let (datseg, offset) = place(r.at);
            let (symseg, addend) = place(r.target);
            rela.extend(long_reloc(symseg, r.code, datseg, offset, addend));
        }
        let mut spec = ElfSpec::new()
            .segment(self.text.clone())
            .segment(d.bytes)
            .relocs(rela);
        spec.entry = 1 << 30 | info_off;
        let mut elf = spec.build();
        let flags = 52 + 32 + 24;
        elf[flags..flags + 4].copy_from_slice(&6u32.to_le_bytes());
        elf
    }
}
