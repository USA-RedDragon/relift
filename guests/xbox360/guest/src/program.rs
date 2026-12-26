//! A decrypted XEX as lifted C and a load image for the runtime.
//!
//! The program is the XEX's PE image at its base. Every thunk import (a
//! 16-byte stub `xboxkrnl.exe` or `xam.xex` names by ordinal) is left out of
//! the code: the runtime binds a host function to the stub's address, so a
//! call to it runs the runtime's implementation of the export. Every
//! variable import is a slot the runtime fills with the address of the
//! export's storage. Discovery starts from the entry point, every `.pdata`
//! function start, the save and restore helper entries
//! ([`crate::helpers`]), and every word of the data that holds a code
//! address, and follows calls and jump tables from there. Nothing is
//! interpreted at run time: an instruction that does not lift, or a jump
//! discovery could not resolve, is listed in [`Lifted`].

use std::collections::{BTreeMap, BTreeSet};

use relift_analyze::{Analysis, EntryKind, Insn, Transfer, TransferKind, discover};
use relift_emit::{Head, Options, Output};
use relift_guest::{EntryRegs, Frontend, Module, Root, RootKind, Section, SectionKind};
use relift_xbox360_formats::{Image, ImportKind, Xex, xex::THUNK_SIZE};

use crate::frontend;
use crate::helpers::{self, Helper};

/// Why a file is not a program.
pub type Error = relift_xbox360_formats::Error;

/// The main thread's stack when the XEX names none (256 KiB).
pub const DEFAULT_STACK: u32 = 0x4_0000;

/// A loaded XEX.
#[derive(Debug, Clone)]
pub struct Program {
    /// The loaded image.
    pub image: Image,
    /// The save and restore helpers found in the code.
    pub helpers: Vec<Helper>,
    /// `r2` at every function entry, for code built with a TOC (a test
    /// program from an ELF toolchain). Xbox 360 code has none.
    pub toc: Option<u32>,
}

impl Program {
    /// Reads and loads a decrypted XEX.
    ///
    /// # Errors
    ///
    /// The bytes are not a decrypted XEX2, or its basefile is malformed.
    pub fn load(bytes: &[u8]) -> Result<Program, Error> {
        let image = Xex::parse(bytes)?.load()?;
        let helpers = helpers::find(&image);
        Ok(Program {
            image,
            helpers,
            toc: None,
        })
    }

    /// The main thread's stack size: the XEX's, or [`DEFAULT_STACK`].
    pub fn stack_size(&self) -> u32 {
        match self.image.stack_size {
            0 => DEFAULT_STACK,
            s => s,
        }
    }

    /// The thunk stubs as address ranges.
    fn thunks(&self) -> Vec<std::ops::Range<u64>> {
        self.image
            .thunk_addresses()
            .into_iter()
            .map(|a| u64::from(a)..u64::from(a) + u64::from(THUNK_SIZE))
            .collect()
    }

    /// The code ranges: the executable sections less the thunk stubs.
    pub fn code_ranges(&self) -> Vec<std::ops::Range<u64>> {
        let thunks = self.thunks();
        let mut out = Vec::new();
        for s in self.image.sections.iter().filter(|s| s.exec) {
            let mut at = u64::from(s.addr);
            let end = at + u64::from(s.size);
            let mut cuts: Vec<&std::ops::Range<u64>> = thunks
                .iter()
                .filter(|t| t.start < end && t.end > at)
                .collect();
            cuts.sort_by_key(|t| t.start);
            for t in cuts {
                if t.start > at {
                    out.push(at..t.start);
                }
                at = at.max(t.end);
            }
            if at < end {
                out.push(at..end);
            }
        }
        out
    }

    /// Whether `v` is an instruction address of the code.
    pub fn is_code(&self, v: u64) -> bool {
        v.is_multiple_of(4) && self.code_ranges().iter().any(|r| r.contains(&v))
    }

    /// The roots of discovery: the entry, the `.pdata` starts, the helper
    /// entries and the code addresses data words hold.
    pub fn roots(&self) -> Vec<Root> {
        let code = self.code_ranges();
        let in_code = |v: u64| v.is_multiple_of(4) && code.iter().any(|r| r.contains(&v));
        let mut roots = Vec::new();
        let mut seen = BTreeSet::new();
        let mut push = |addr: u64, kind: RootKind, name: Option<String>| {
            if in_code(addr) && seen.insert(addr) {
                roots.push(Root { addr, kind, name });
            }
        };
        push(u64::from(self.image.entry), RootKind::Entry, None);
        for h in &self.helpers {
            push(u64::from(h.addr), RootKind::Symbol, Some(h.name()));
        }
        for f in &self.image.functions {
            push(u64::from(f.begin), RootKind::Unwind, None);
        }
        for s in self.image.sections.iter().filter(|s| !s.exec) {
            let Some(b) = self.image.bytes(s.addr, s.size as usize) else {
                continue;
            };
            for w in b.as_chunks::<4>().0 {
                push(u64::from(u32::from_be_bytes(*w)), RootKind::Pointer, None);
            }
        }
        roots
    }

    /// The module the analysis sees: the image from its base, the code
    /// ranges, the other sections as data, and the roots.
    pub fn module(&self) -> Module {
        let base = u64::from(self.image.base);
        let mut sections: Vec<Section> = self
            .code_ranges()
            .into_iter()
            .map(|r| Section {
                addr: r.start,
                size: r.end - r.start,
                kind: SectionKind::Code,
            })
            .collect();
        for s in self.image.sections.iter().filter(|s| !s.exec) {
            sections.push(Section {
                addr: u64::from(s.addr),
                size: u64::from(s.size),
                kind: if s.write {
                    SectionKind::Data
                } else {
                    SectionKind::ReadOnly
                },
            });
        }
        let r2 = relift_cpu_ppc::regs::gpr(2);
        Module {
            name: "xex".into(),
            base,
            image: self.image.memory.clone(),
            sections,
            roots: self.roots(),
            pads: Vec::new(),
            entry_regs: EntryRegs {
                all: self.toc.map(|t| (r2, u64::from(t))).into_iter().collect(),
                by_entry: BTreeMap::new(),
            },
        }
    }

    /// The big-endian instruction word at code address `pc`.
    fn code_word(&self, pc: u64) -> Option<u32> {
        self.image.word(u32::try_from(pc).ok()?)
    }

    /// The load image the runtime reads (`runtime/guests/xbox360/image.c`):
    /// big-endian words and bytes, no padding.
    ///
    /// ```text
    /// "RLX3" u32 version(1)
    /// u32 base, u32 size, u32 entry, u32 stack size
    /// u32 TLS slots, u32 TLS raw data address, u32 TLS data size, u32 TLS raw size
    /// u32 sections, then each: u32 addr, u32 size, u32 flags(1 exec, 2 write)
    /// u32 imports, then each: u32 record address, u32 kind(1 thunk, 0 variable),
    ///     u32 ordinal, u32 len library, bytes
    /// u32 len memory, bytes (the image from base)
    /// ```
    pub fn to_image(&self) -> Vec<u8> {
        let im = &self.image;
        let mut o = b"RLX3".to_vec();
        let w = |o: &mut Vec<u8>, v: u32| o.extend_from_slice(&v.to_be_bytes());
        w(&mut o, 1);
        w(&mut o, im.base);
        w(&mut o, im.size);
        w(&mut o, im.entry);
        w(&mut o, self.stack_size());
        let t = im.tls.unwrap_or_default();
        for v in [
            t.slot_count,
            t.raw_data_address,
            t.data_size,
            t.raw_data_size,
        ] {
            w(&mut o, v);
        }
        w(&mut o, im.sections.len() as u32);
        for s in &im.sections {
            w(&mut o, s.addr);
            w(&mut o, s.size);
            w(&mut o, u32::from(s.exec) | u32::from(s.write) << 1);
        }
        w(&mut o, im.imports.len() as u32);
        for i in &im.imports {
            w(&mut o, i.address);
            w(&mut o, u32::from(i.kind == ImportKind::Thunk));
            w(&mut o, u32::from(i.ordinal));
            w(&mut o, i.library.len() as u32);
            o.extend_from_slice(i.library.as_bytes());
        }
        w(&mut o, im.memory.len() as u32);
        o.extend_from_slice(&im.memory);
        o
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
    /// happened to point at.
    pub data_entries: usize,
    /// The computed jumps discovery did not resolve, with the function that
    /// holds each. Indirect calls are not listed: their targets are entries
    /// discovery found, which dispatch reaches.
    pub unresolved: Vec<(u64, Transfer)>,
    /// The instructions of a `.pdata` function that lie outside its
    /// `.pdata` bounds, as (function, instruction).
    pub outside: Vec<(u64, u64)>,
}

/// Lifts every function discovery finds in the program's code.
pub fn lift(p: &Program) -> Lifted {
    let fe = frontend();
    let analysis: Analysis = discover(&fe, &p.module());
    emit(&fe, p, &analysis)
}

fn emit(fe: &relift_cpu_ppc::Ppc, p: &Program, a: &Analysis) -> Lifted {
    let preserved = fe.preserved();
    let bounds: BTreeMap<u64, u64> = p
        .image
        .functions
        .iter()
        .map(|f| (u64::from(f.begin), u64::from(f.end())))
        .collect();
    let mut fns = Vec::new();
    let (mut lifted, mut data) = (0, 0);
    let mut failed = Vec::new();
    let mut unresolved = Vec::new();
    let mut outside = Vec::new();
    for f in a.functions.values() {
        let fails = f.insts.values().any(|i| matches!(i, Insn::Failed(_)));
        let pointed = matches!(
            f.kind,
            EntryKind::AddressTaken | EntryKind::Root(RootKind::Pointer)
        );
        if fails && pointed {
            data += 1;
            continue;
        }
        for (&pc, i) in &f.insts {
            match i {
                Insn::Lifted(_) => lifted += 1,
                Insn::Failed(e) => failed.push((pc, format!("in {:#x}: {}", f.entry, e.message))),
            }
        }
        if let Some(&end) = bounds.get(&f.entry) {
            outside.extend(
                f.insts
                    .keys()
                    .filter(|&&pc| pc < f.entry || pc >= end)
                    .map(|&pc| (f.entry, pc)),
            );
        }
        unresolved.extend(
            relift_analyze::unresolved_transfers(f, &preserved)
                .into_iter()
                .filter(|t| t.kind == TransferKind::Jump)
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
            name: format!("xbox360_{:08x}", f.entry),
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
    let module_base = p
        .code_ranges()
        .first()
        .map_or(u64::from(p.image.base), |r| r.start);
    let opts = Options {
        unit_name: "xbox360".into(),
        unit_symbol: "rl_unit_xbox360".into(),
        module_base,
        ..Options::default()
    };
    let output = relift_emit::emit(fe, &fns, &[], &opts);
    Lifted {
        output,
        functions: fns.len(),
        lifted,
        failed,
        data_entries: data,
        unresolved,
        outside,
    }
}
