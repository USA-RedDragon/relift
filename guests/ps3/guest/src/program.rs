//! A decrypted PPU ELF as lifted C.
//!
//! The program is the ELF's loadable segments at their addresses. Code is
//! found ahead of time: discovery starts from the entry descriptor's code,
//! every function descriptor (a code address followed by the TOC) in the
//! data, every export, and every word of the data that points into the
//! code, and follows calls and jump tables from there. Nothing is
//! interpreted at run time, so a computed transfer that discovery cannot
//! resolve is listed by [`Lifted::unresolved`] and stops the program by
//! name if it is reached.
//!
//! Every imported function gets a descriptor in a window outside every
//! region the console gives a process ([`IMPORT_BASE`], 8 bytes each: code address, TOC 0) and a code address
//! in the window after the descriptors (4 bytes each). The loader writes
//! each descriptor's address into the import's stub slot; the runtime binds
//! its own implementation to the code address by library and FNID, so a
//! call through `.sceStub.text` runs the runtime's LV2 library function.

use std::collections::{BTreeMap, BTreeSet, HashMap};

use relift_analyze::{Analysis, EntryKind, Insn, Transfer, discover, unresolved_transfers};
use relift_emit::{Head, Options, Output};
use relift_guest::{EntryRegs, Frontend, Module, Root, RootKind, Section, SectionKind};
use relift_ps3_formats::Ppu;

use crate::frontend;

/// The address of the first import descriptor: above the mmapper and
/// shared memory regions and below RSX local memory (ps3-guest.md section
/// 9), so no user memory allocation can cover it.
pub const IMPORT_BASE: u32 = 0x7000_0000;

/// Why a file is not a program.
pub type Error = relift_ps3_formats::Error;

/// One imported function.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Import {
    /// The library it comes from, such as `sysPrxForUser`.
    pub library: String,
    /// Its FNID.
    pub nid: u32,
    /// Its name, when a caller named it ([`Program::name_imports`]).
    pub name: Option<String>,
    /// The stub slot the loader fills with [`Import::desc`].
    pub slot: u32,
    /// The address of its descriptor in the import window.
    pub desc: u32,
    /// The code address its descriptor holds, which the runtime binds.
    pub code: u32,
}

/// A loaded PPU program.
#[derive(Debug, Clone)]
pub struct Program {
    /// The parsed ELF.
    pub ppu: Ppu,
    /// The imported functions in table order.
    pub imports: Vec<Import>,
}

impl Program {
    /// Reads a decrypted PPU ELF; imported functions get descriptors in
    /// table order.
    ///
    /// # Errors
    ///
    /// The bytes are not a decrypted PPU ELF, or its tables are malformed.
    pub fn load(bytes: &[u8]) -> Result<Program, Error> {
        let ppu = Ppu::parse(bytes)?;
        let count = ppu.imports.iter().map(|l| l.funcs.len()).sum::<usize>() as u32;
        let mut imports = Vec::new();
        for lib in &ppu.imports {
            for f in &lib.funcs {
                let i = imports.len() as u32;
                imports.push(Import {
                    library: lib.library.clone(),
                    nid: f.nid,
                    name: None,
                    slot: f.slot,
                    desc: IMPORT_BASE + 8 * i,
                    code: IMPORT_BASE + 8 * count + 4 * i,
                });
            }
        }
        Ok(Program { ppu, imports })
    }

    /// Names the imports whose FNID is the FNID of one of `names`.
    pub fn name_imports<'a>(&mut self, names: impl IntoIterator<Item = &'a str>) {
        let index: HashMap<u32, &str> = relift_ps3_formats::fnid::index(names);
        for i in &mut self.imports {
            if let Some(n) = index.get(&i.nid) {
                i.name = Some((*n).to_owned());
            }
        }
    }

    /// The executable segment.
    fn text(&self) -> &relift_ps3_formats::Segment {
        self.ppu
            .segments
            .iter()
            .find(|s| s.executable())
            .expect("a PPU program has code")
    }

    /// The range of code addresses.
    fn code_range(&self) -> std::ops::Range<u64> {
        let t = self.text();
        t.vaddr..t.vaddr + t.data.len() as u64
    }

    /// Whether `v` is an instruction address in the code.
    fn is_code(&self, v: u64) -> bool {
        self.code_range().contains(&v) && v.is_multiple_of(4)
    }

    /// The big-endian word at `addr` of the loaded file data.
    fn word(&self, addr: u64) -> Option<u32> {
        self.ppu.u32_at(addr, "word").ok()
    }

    /// The aligned pairs of words in the data whose first word points
    /// into the code, as (code, second word).
    fn code_pairs(&self) -> Vec<(u64, u32)> {
        let mut out = Vec::new();
        for s in self.ppu.segments.iter().filter(|s| !s.executable()) {
            for w in s.data.as_chunks::<8>().0 {
                let code = u64::from(u32::from_be_bytes([w[0], w[1], w[2], w[3]]));
                if self.is_code(code) {
                    out.push((code, u32::from_be_bytes([w[4], w[5], w[6], w[7]])));
                }
            }
        }
        out
    }

    /// The TOC the program's functions share: the second word most of the
    /// code-pointing pairs in the data hold (`.opd`). The entry descriptor's
    /// own second word is the startup code's, which may differ.
    pub fn toc(&self) -> u32 {
        let mut count: BTreeMap<u32, usize> = BTreeMap::new();
        for (_, toc) in self.code_pairs() {
            *count.entry(toc).or_default() += 1;
        }
        count
            .into_iter()
            .max_by_key(|&(toc, n)| (n, toc))
            .map_or(self.ppu.toc, |(toc, _)| toc)
    }

    /// The code addresses of the function descriptors in the data: aligned
    /// pairs of words whose first points into the code and whose second is
    /// the program's TOC ([`Program::toc`]) or the entry descriptor's.
    pub fn descriptors(&self) -> Vec<u64> {
        let toc = self.toc();
        self.code_pairs()
            .into_iter()
            .filter(|&(_, t)| t == toc || t == self.ppu.toc)
            .map(|(code, _)| code)
            .collect()
    }

    /// The TOC each function starts with (`r2`), for analysis to read the
    /// TOC's words through: the program's TOC ([`Program::toc`]) for every
    /// function, and the second word of its descriptor for a function whose
    /// descriptor holds another one, such as the entry descriptor's. A
    /// function that two descriptors give different TOCs starts with none.
    pub fn entry_regs(&self) -> EntryRegs {
        let toc = self.toc();
        let r2 = relift_cpu_ppc::regs::gpr(2);
        let mut tocs: BTreeMap<u64, BTreeSet<u32>> = BTreeMap::new();
        tocs.entry(u64::from(self.ppu.entry))
            .or_default()
            .insert(self.ppu.toc);
        for (code, t) in self.code_pairs() {
            if t == toc || t == self.ppu.toc {
                tocs.entry(code).or_default().insert(t);
            }
        }
        let by_entry = tocs
            .into_iter()
            .filter(|(_, ts)| ts.len() > 1 || !ts.contains(&toc))
            .map(|(code, ts)| {
                let regs = match ts.iter().collect::<Vec<_>>()[..] {
                    [&t] => vec![(r2, u64::from(t))],
                    _ => Vec::new(),
                };
                (code, regs)
            })
            .collect();
        EntryRegs {
            all: vec![(r2, u64::from(toc))],
            by_entry,
        }
    }

    /// The module the analysis sees: the code segment, the other segments
    /// as data, the roots and the TOC every function starts with
    /// ([`Program::entry_regs`]).
    pub fn module(&self) -> Module {
        let t = self.text();
        let range = self.code_range();
        let mut roots = Vec::new();
        let mut seen = BTreeSet::new();
        let mut push = |addr: u64, kind: RootKind, name: Option<String>| {
            if seen.insert(addr) {
                roots.push(Root { addr, kind, name });
            }
        };
        push(u64::from(self.ppu.entry), RootKind::Entry, None);
        for lib in &self.ppu.exports {
            for f in &lib.funcs {
                let at = u64::from(f.addr);
                let code = if self.is_code(at) {
                    Some(at)
                } else {
                    self.word(at).map(u64::from).filter(|&c| self.is_code(c))
                };
                if let Some(c) = code {
                    push(
                        c,
                        RootKind::Symbol,
                        Some(format!("{}_{:08x}", lib.library, f.nid)),
                    );
                }
            }
        }
        for c in self.descriptors() {
            push(c, RootKind::Symbol, None);
        }
        for s in self.ppu.segments.iter().filter(|s| !s.executable()) {
            for w in s.data.as_chunks::<4>().0 {
                let v = u64::from(u32::from_be_bytes([w[0], w[1], w[2], w[3]]));
                if self.is_code(v) {
                    push(v, RootKind::Pointer, None);
                }
            }
        }
        let mut image = t.data.clone();
        let mut sections = vec![Section {
            addr: range.start,
            size: range.end - range.start,
            kind: SectionKind::Code,
        }];
        for s in self
            .ppu
            .segments
            .iter()
            .filter(|s| !s.executable() && !s.data.is_empty())
        {
            let offset = image.len();
            image.extend_from_slice(&s.data);
            sections.push(Section {
                addr: s.vaddr,
                size: s.data.len() as u64,
                kind: if s.writable() {
                    SectionKind::PackedData(offset)
                } else {
                    SectionKind::PackedReadOnly(offset)
                },
            });
        }
        Module {
            name: "ppu".into(),
            base: range.start,
            image,
            sections,
            roots,
            pads: Vec::new(),
            entry_regs: self.entry_regs(),
        }
    }

    /// The big-endian instruction word at code address `pc`.
    fn code_word(&self, pc: u64) -> Option<u32> {
        if self.is_code(pc) {
            self.word(pc)
        } else {
            None
        }
    }
}

/// The result of lifting a program.
#[derive(Debug)]
pub struct Lifted {
    /// The emitted C.
    pub output: Output,
    /// The functions emitted.
    pub functions: usize,
    /// The instructions lifted.
    pub lifted: usize,
    /// The instructions that did not lift, with the address and the reason.
    pub failed: Vec<(u64, String)>,
    /// Entries dropped because their code does not lift: data a word
    /// happened to point at, such as a jump table the TOC holds the
    /// address of.
    pub data_entries: usize,
    /// The imported functions in table order.
    pub imports: Vec<Import>,
    /// The computed transfers discovery did not resolve, with the function
    /// that holds each: the named stops of the emitted code. Calls through
    /// the import stubs are among them; the runtime answers those through
    /// the descriptors it bound.
    pub unresolved: Vec<(u64, Transfer)>,
    /// The SPU images the program embeds, each lifted to a unit of its
    /// own ([`crate::spu`]), one per distinct content hash.
    pub spu: Vec<crate::spu::Image>,
}

/// Lifts every function discovery finds in the program's code, and every
/// SPU image it embeds.
pub fn lift(p: &Program) -> Lifted {
    let fe = frontend();
    let analysis: Analysis = discover(&fe, &p.module());
    let mut l = emit(&fe, p, &analysis);
    l.spu = spu_images(p);
    l
}

/// The embedded SPU images lifted, one per distinct content hash.
fn spu_images(p: &Program) -> Vec<crate::spu::Image> {
    let mut seen = BTreeSet::new();
    let mut out = Vec::new();
    for e in &p.ppu.spu_images {
        let Some(bytes) = p.ppu.segments.iter().find_map(|s| {
            let off = e.addr.checked_sub(s.vaddr)? as usize;
            s.data.get(off..off + e.len)
        }) else {
            continue;
        };
        if let Ok(img) = crate::spu::lift(bytes)
            && seen.insert(img.hash)
        {
            out.push(img);
        }
    }
    out
}

fn emit(fe: &relift_cpu_ppc::Ppc, p: &Program, a: &Analysis) -> Lifted {
    let preserved = fe.preserved();
    let mut fns = Vec::new();
    let (mut lifted, mut data) = (0, 0);
    let mut failed = Vec::new();
    let mut unresolved = Vec::new();
    for f in a.functions.values() {
        let not_code = matches!(
            f.kind,
            EntryKind::AddressTaken | EntryKind::Root(RootKind::Pointer)
        ) && f.insts.values().any(|i| matches!(i, Insn::Failed(_)));
        if not_code {
            data += 1;
            continue;
        }
        for (&pc, i) in &f.insts {
            match i {
                Insn::Lifted(_) => lifted += 1,
                Insn::Failed(e) => failed.push((pc, format!("in {:#x}: {}", f.entry, e.message))),
            }
        }
        unresolved.extend(
            unresolved_transfers(f, &preserved)
                .into_iter()
                .map(|t| (f.entry, t)),
        );
        let insts = f
            .insts
            .iter()
            .map(|(&pc, i)| {
                let raw = p.code_word(pc).map_or(0, u64::from);
                let e = match i {
                    Insn::Lifted(b) => relift_emit::Insn::Lifted { block: b, raw },
                    Insn::Failed(e) => relift_emit::Insn::Failed(e),
                };
                (pc, e)
            })
            .collect();
        let mut ef = relift_emit::Function {
            entry: f.entry,
            name: format!("ps3_{:08x}", f.entry),
            guest_name: f.name.clone(),
            span: 0,
            insts,
            tables: f.tables.clone(),
            pads: f.pads.clone(),
            guesses: BTreeMap::new(),
            entries: BTreeMap::new(),
        };
        ef.span = Head::of(&ef).span;
        fns.push(ef);
    }
    let opts = Options {
        unit_name: "ps3".into(),
        unit_symbol: "rl_unit_ps3".into(),
        module_base: p.code_range().start,
        ..Options::default()
    };
    let output = relift_emit::emit(fe, &fns, &[], &opts);
    Lifted {
        output,
        functions: fns.len(),
        lifted,
        failed,
        data_entries: data,
        imports: p.imports.clone(),
        unresolved,
        spu: Vec::new(),
    }
}
