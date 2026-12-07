//! An RPX as lifted C and a load image for the runtime.
//!
//! The program is the RPX's loaded sections at their addresses. Every
//! import the RPX names is given a stub address in a window below the code
//! (`IMPORT_BASE`, one word each); the runtime binds a host function to
//! each stub in the dispatch table, so a call through the import table
//! runs the runtime's own implementation of the Cafe OS function. Discovery
//! starts from the entry point, every function symbol and every code
//! address a word of the data sections holds.

use std::collections::{BTreeMap, BTreeSet};

use relift_analyze::{Analysis, Insn, discover};
use relift_emit::{Head, Options, Output};
use relift_guest::{Module, Root, RootKind, Section, SectionKind};
use relift_wiiu_formats::{Image, Import, Rpx};

use crate::frontend;

/// The address of the first import stub: one word each, below the code.
pub const IMPORT_BASE: u32 = 0x01FF_0000;

/// The type of an ELF function symbol.
const STT_FUNC: u8 = 2;

/// A loaded RPX.
#[derive(Debug, Clone)]
pub struct Program {
    /// The relocated image.
    pub image: Image,
    /// `r13`, the base of the small data areas.
    pub sda: u32,
    /// `r2`, the base of the read-only small data areas.
    pub sda2: u32,
    /// The main thread's stack size.
    pub stack: u32,
    /// The addresses of the function symbols.
    pub functions: Vec<(u32, String)>,
    /// The exports of the RPX, with their addresses.
    pub exports: Vec<(String, u32)>,
}

/// Why a file is not a program.
pub type Error = relift_wiiu_formats::Error;

impl Program {
    /// Reads and loads an RPX: imports get stub addresses in order.
    ///
    /// # Errors
    ///
    /// The bytes are not an RPX, or a relocation does not apply.
    pub fn load(bytes: &[u8]) -> Result<Program, Error> {
        let rpx = Rpx::parse(bytes)?;
        let mut next = IMPORT_BASE;
        let image = rpx.load(&mut |_: &Import| {
            let at = next;
            next += 4;
            at
        })?;
        let fi = rpx.file_info.as_ref();
        let functions = rpx
            .symbols
            .iter()
            .filter(|s| s.info & 15 == STT_FUNC && (0x0200_0000..0x1000_0000).contains(&s.value))
            .map(|s| (s.value, s.name.clone()))
            .collect();
        Ok(Program {
            image,
            sda: fi.map_or(0, relift_wiiu_formats::FileInfo::sda_base),
            sda2: fi.map_or(0, relift_wiiu_formats::FileInfo::sda2_base),
            stack: fi.map_or(0, relift_wiiu_formats::FileInfo::stack_size),
            functions,
            exports: rpx
                .exports
                .iter()
                .map(|e| (e.name.clone(), e.addr))
                .collect(),
        })
    }

    /// The executable segment.
    fn text(&self) -> &relift_wiiu_formats::rpx::Segment {
        self.image
            .segments
            .iter()
            .find(|s| s.exec)
            .expect("an RPX has code")
    }

    /// The module the analysis sees: the code, with the entry point, the
    /// function symbols and the code addresses the data words hold as roots.
    pub fn module(&self) -> Module {
        let t = self.text();
        let (lo, hi) = (u64::from(t.addr), u64::from(t.addr) + t.data.len() as u64);
        let mut roots = vec![Root {
            addr: u64::from(self.image.entry),
            kind: RootKind::Entry,
            name: None,
        }];
        let mut seen = BTreeSet::from([u64::from(self.image.entry)]);
        for (addr, name) in &self.functions {
            if seen.insert(u64::from(*addr)) {
                roots.push(Root {
                    addr: u64::from(*addr),
                    kind: RootKind::Symbol,
                    name: Some(name.clone()),
                });
            }
        }
        for s in self.image.segments.iter().filter(|s| !s.exec) {
            for w in s.data.as_chunks::<4>().0 {
                let v = u64::from(u32::from_be_bytes([w[0], w[1], w[2], w[3]]));
                if (lo..hi).contains(&v) && v % 4 == 0 && seen.insert(v) {
                    roots.push(Root {
                        addr: v,
                        kind: RootKind::Pointer,
                        name: None,
                    });
                }
            }
        }
        // The read-only data goes into the image too, at its own address, so
        // the jump-table pass can read the tables (newlib's printf switches
        // through a table in .rodata). The gap between the code and the data
        // is zero pages the allocator never touches.
        let rodata: Vec<_> = self
            .image
            .segments
            .iter()
            .filter(|s| {
                !s.exec
                    && s.name.starts_with(".rodata")
                    && u64::from(s.addr) >= hi
                    && s.addr < 0xC000_0000
                    && !s.data.is_empty()
            })
            .collect();
        let end = rodata
            .iter()
            .map(|s| u64::from(s.addr) + s.data.len() as u64)
            .max()
            .unwrap_or(hi);
        let mut image = vec![0u8; usize::try_from(end - lo).expect("the image fits")];
        image[..t.data.len()].copy_from_slice(&t.data);
        let mut sections = vec![Section {
            addr: lo,
            size: hi - lo,
            kind: SectionKind::Code,
        }];
        for s in rodata {
            let o = usize::try_from(u64::from(s.addr) - lo).expect("the image fits");
            image[o..o + s.data.len()].copy_from_slice(&s.data);
            sections.push(Section {
                addr: u64::from(s.addr),
                size: s.data.len() as u64,
                kind: SectionKind::ReadOnly,
            });
        }
        Module {
            name: "rpx".into(),
            base: lo,
            image,
            sections,
            roots,
            pads: Vec::new(),
        }
    }

    /// The imports in stub order, with each stub address.
    pub fn imports(&self) -> &[(Import, u32)] {
        &self.image.imports
    }

    /// The load image the runtime reads (`runtime/guests/wiiu/image.c`):
    /// big-endian words and bytes, no padding.
    ///
    /// ```text
    /// "RLWU" u32 version(1)
    /// u32 entry, u32 sda(r13), u32 sda2(r2), u32 stack size
    /// u32 segments, then each: u32 addr, u32 size, u32 flags(1 exec, 2 write), bytes
    /// u32 imports, then each: u32 stub, u32 func(1/0), u32 len module, bytes, u32 len name, bytes
    /// u32 exports, then each: u32 addr, u32 len name, bytes
    /// ```
    pub fn to_image(&self) -> Vec<u8> {
        let mut o = b"RLWU".to_vec();
        let w = |o: &mut Vec<u8>, v: u32| o.extend_from_slice(&v.to_be_bytes());
        w(&mut o, 1);
        w(&mut o, self.image.entry);
        w(&mut o, self.sda);
        w(&mut o, self.sda2);
        w(&mut o, self.stack);
        w(&mut o, self.image.segments.len() as u32);
        for s in &self.image.segments {
            w(&mut o, s.addr);
            w(&mut o, s.data.len() as u32);
            w(&mut o, u32::from(s.exec) | u32::from(s.write) << 1);
            o.extend_from_slice(&s.data);
        }
        w(&mut o, self.image.imports.len() as u32);
        for (i, at) in &self.image.imports {
            w(&mut o, *at);
            w(&mut o, u32::from(i.func));
            for text in [&i.module, &i.name] {
                w(&mut o, text.len() as u32);
                o.extend_from_slice(text.as_bytes());
            }
        }
        w(&mut o, self.exports.len() as u32);
        for (name, at) in &self.exports {
            w(&mut o, *at);
            w(&mut o, name.len() as u32);
            o.extend_from_slice(name.as_bytes());
        }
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
}

/// Lifts every function discovery finds in the program's code.
pub fn lift(p: &Program) -> Lifted {
    let fe = frontend();
    let analysis: Analysis = discover(&fe, &p.module());
    emit(&fe, p, &analysis)
}

fn emit(fe: &relift_cpu_ppc::Ppc, p: &Program, a: &Analysis) -> Lifted {
    use relift_analyze::EntryKind;
    let mut fns = Vec::new();
    let (mut lifted, mut data) = (0, 0);
    let mut failed = Vec::new();
    for f in a.functions.values() {
        let not_code = f.kind == EntryKind::AddressTaken
            && f.insts.values().any(|i| matches!(i, Insn::Failed(_)));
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
        let insts = f
            .insts
            .iter()
            .map(|(&pc, i)| {
                let raw = p.module_word(pc).map_or(0, u64::from);
                let e = match i {
                    Insn::Lifted(b) => relift_emit::Insn::Lifted { block: b, raw },
                    Insn::Failed(e) => relift_emit::Insn::Failed(e),
                };
                (pc, e)
            })
            .collect();
        let mut ef = relift_emit::Function {
            entry: f.entry,
            name: format!("wiiu_{:08x}", f.entry),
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
        unit_name: "wiiu".into(),
        unit_symbol: "rl_unit_wiiu".into(),
        module_base: u64::from(p.text().addr),
        ..Options::default()
    };
    let output = relift_emit::emit(fe, &fns, &[], &opts);
    Lifted {
        output,
        functions: fns.len(),
        lifted,
        failed,
        data_entries: data,
    }
}

impl Program {
    /// The big-endian word at code address `pc`.
    fn module_word(&self, pc: u64) -> Option<u32> {
        let t = self.text();
        let off = usize::try_from(pc.checked_sub(u64::from(t.addr))?).ok()?;
        t.data
            .get(off..off + 4)
            .map(|w| u32::from_be_bytes([w[0], w[1], w[2], w[3]]))
    }
}
