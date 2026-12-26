//! A module's code lifted and emitted as one unit, in trampoline mode: a
//! call and a return leave the C function, so the runtime can resume the
//! guest at any return address or landing pad (an unwind target of the
//! system's exception dispatcher).

use std::collections::BTreeSet;

use relift_analyze::{Insn, Progress, discover_with};
use relift_cpu_arm64::cpu::{Cpu, Va};
use relift_cpu_arm64::decode::Features;
use relift_cpu_arm64::frontend::Arm64;
use relift_cpu_x86::{X64, X86};
use relift_emit::{File, Options};
use relift_guest::{Frontend, LiftFailure, Module};
use relift_ir::Op;

use crate::program::{self, Image, Isa};

/// The CPU an ARM64 Windows program is lifted for: the Snapdragon X, with
/// the 47-bit user address space of Windows on Arm. Windows leaves top-byte
/// ignore off; the nearest generated layout ignores the top byte of data
/// addresses, which only a program that faults on a tagged pointer can see.
pub const ARM64_CPU: Cpu = Cpu::new(Features::SNAPDRAGON_X, Va::BITS47_TBID);

/// A frontend a Windows image lifts with, and how it reads the raw
/// instruction the emitter records.
pub trait Target: Frontend + Sync {
    /// The raw instruction at `pc`, for the emitter's reports (0 when
    /// unreadable).
    fn raw(&self, module: &Module, pc: u64) -> u64;

    /// The frontend itself.
    fn as_frontend(&self) -> &(dyn Frontend + Sync);
}

/// The first eight bytes of the x86 instruction at `pc`, big-endian.
fn x86_raw(module: &Module, pc: u64) -> u64 {
    module.bytes_at(pc).map_or(0, |b| {
        let mut w = [0u8; 8];
        let n = b.len().min(8);
        w[..n].copy_from_slice(&b[..n]);
        u64::from_be_bytes(w)
    })
}

impl Target for X64 {
    fn raw(&self, module: &Module, pc: u64) -> u64 {
        x86_raw(module, pc)
    }

    fn as_frontend(&self) -> &(dyn Frontend + Sync) {
        self
    }
}

impl Target for X86 {
    fn raw(&self, module: &Module, pc: u64) -> u64 {
        x86_raw(module, pc)
    }

    fn as_frontend(&self) -> &(dyn Frontend + Sync) {
        self
    }
}

impl Target for Arm64 {
    /// The instruction word.
    fn raw(&self, module: &Module, pc: u64) -> u64 {
        module.bytes_at(pc).and_then(|b| b.get(..4)).map_or(0, |w| {
            u64::from(u32::from_le_bytes([w[0], w[1], w[2], w[3]]))
        })
    }

    fn as_frontend(&self) -> &(dyn Frontend + Sync) {
        self
    }
}

/// The frontend of `isa`; x86 code with x86-TSO ordered memory accesses
/// when `ordered`, for a weakly ordered host ([`relift_cpu_x86::lift::tso`]).
pub fn frontend(isa: Isa, ordered: bool) -> &'static dyn Target {
    static X: X64 = X64::WIN64;
    static XO: X64 = X64::WIN64.ordered(true);
    static A: Arm64 = Arm64 { cpu: ARM64_CPU };
    static I: X86 = X86;
    static IO: X86 = X86.ordered(true);
    match (isa, ordered) {
        (Isa::X64, false) => &X,
        (Isa::X64, true) => &XO,
        (Isa::Arm64, _) => &A,
        (Isa::X86, false) => &I,
        (Isa::X86, true) => &IO,
    }
}

/// The C symbol of the unit of module `index`.
pub fn unit_symbol(index: usize) -> String {
    format!("rl_unit_win_{index}")
}

/// An instruction that did not lift.
#[derive(Clone, Debug)]
pub struct Unlifted {
    /// Where.
    pub at: u64,
    /// Why.
    pub failure: LiftFailure,
}

/// What one module lifted to.
#[derive(Clone, Debug)]
pub struct Lifted {
    /// The names of the unit's files.
    pub files: Vec<String>,
    /// The functions in the unit.
    pub functions: usize,
    /// Lifted function starts, excluding interior resume labels.
    pub entries: BTreeSet<u64>,
    /// The instructions lifted.
    pub instructions: usize,
    /// The instructions that did not lift.
    pub unlifted: Vec<Unlifted>,
    /// The function entries whose address the module hands out as a value:
    // coverage: windows/runtime ldr.exports
    /// the entry point, exports, TLS callbacks, language handlers, code
    /// pointers in relocated data and code addresses the code computes.
    /// Each gets a reverse thunk, so the system can call it.
    pub escaping: BTreeSet<u64>,
    /// The module analysis read.
    pub module: Module,
    /// The chained `.pdata` fragments no function discovery found held, so
    /// they were rooted on their own (`program::chained_fragments`).
    pub uncovered_fragments: Vec<u64>,
    /// Unreached chained fragments that hold data, not code (a jump table
    /// MSVC places inside its function's range): reported, never rooted.
    pub data_fragments: Vec<u64>,
}

/// The function entries `a`'s code materializes as constants (a `lea` of a
/// function, an immediate), which may leave the module as callbacks.
fn computed(a: &relift_analyze::Analysis) -> BTreeSet<u64> {
    let mut out = BTreeSet::new();
    for f in a.functions.values() {
        for i in f.insts.values() {
            let Insn::Lifted(b) = i else { continue };
            for inst in &b.insts {
                if let Op::Const(c) = inst.op
                    && let Ok(v) = u64::try_from(c.get())
                    && a.functions.contains_key(&v)
                {
                    out.insert(v);
                }
            }
        }
    }
    out
}

fn function<'f>(
    f: &'f relift_analyze::Function,
    granule: u64,
    rawf: &dyn Fn(u64) -> u64,
) -> relift_emit::Function<'f> {
    relift_emit::Function {
        entry: f.entry,
        name: program::host_name(f.entry),
        guest_name: f.name.clone(),
        span: f.span(granule),
        insts: f
            .insts
            .iter()
            .map(|(&pc, i)| {
                let e = match i {
                    Insn::Lifted(b) => relift_emit::Insn::Lifted {
                        block: b,
                        raw: rawf(pc),
                    },
                    Insn::Failed(e) => relift_emit::Insn::Failed(e),
                };
                (pc, e)
            })
            .collect(),
        tables: f.tables.clone(),
        pads: f.pads.clone(),
        guesses: std::collections::BTreeMap::new(),
        entries: std::collections::BTreeMap::new(),
    }
}

/// Whether the unreached chained fragment at `at` is data its function
/// `parent` uses as a table: an instruction of the parent loads from memory
/// with the fragment's address (or its offset from the image base, the
/// form MSVC's `[base + index * scale + rva]` table loads take) as a
/// constant. That is the evidence, not whether the bytes decode: a byte
/// table of small numbers decodes as `add` instructions (Mono +0x16428c).
fn is_table(analysis: &relift_analyze::Analysis, module: &Module, at: u64, parent: u64) -> bool {
    let Some(f) = analysis.functions.get(&parent) else {
        return false;
    };
    let wanted = [u128::from(at), u128::from(at - module.base)];
    f.insts.values().any(|i| {
        let relift_analyze::Insn::Lifted(b) = i else {
            return false;
        };
        b.insts
            .iter()
            .any(|i| matches!(i.op, relift_ir::Op::Load { .. }))
            && b.insts
                .iter()
                .any(|i| matches!(i.op, relift_ir::Op::Const(k) if wanted.contains(&k.get())))
    })
}

/// A chained fragment: its start, its end and its parent's start.
type Fragment = (u64, u64, u64);

/// Takes each emitted file with the index of its module.
pub type Sink<'s> = dyn Fn(usize, File) + Sync + 's;

/// Page-aligned code addresses the code materializes as constants, which
/// discovery passes over (most such constants are sizes, not code): a
/// PE function that starts on a page boundary and is reached only through
/// its address, such as an atexit callback taken by `lea`. Each must start
/// an instruction boundary of no discovered instruction's interior.
fn page_entries(a: &relift_analyze::Analysis, module: &relift_guest::Module) -> BTreeSet<u64> {
    let mut found = BTreeSet::new();
    let mut spans = Vec::new();
    for f in a.functions.values() {
        for (&pc, i) in &f.insts {
            let Insn::Lifted(b) = i else { continue };
            spans.push((pc, pc + u64::from(b.len)));
            for inst in &b.insts {
                if let Op::Const(c) = inst.op
                    && let Ok(v) = u64::try_from(c.get())
                    && v % 0x1000 == 0
                    && module.is_code(v)
                    && !a.functions.contains_key(&v)
                {
                    found.insert(v);
                }
            }
        }
    }
    found.retain(|&v| !spans.iter().any(|&(lo, hi)| v > lo && v < hi));
    found
}

/// Drops address-taken entries that start strictly inside an instruction
/// of another function: a plain integer that equals a code address (an
/// image placed low makes many), never a target the code jumps to.
fn drop_collisions(a: &mut relift_analyze::Analysis) {
    let mut inside = BTreeSet::new();
    let entries: Vec<u64> = a
        .functions
        .values()
        .filter(|f| f.kind == relift_analyze::EntryKind::AddressTaken)
        .map(|f| f.entry)
        .collect();
    for f in a.functions.values() {
        for (&pc, i) in &f.insts {
            if let Insn::Lifted(b) = i {
                let end = pc + u64::from(b.len);
                for &e in entries.iter().filter(|&&e| e > pc && e < end) {
                    inside.insert(e);
                }
            }
        }
    }
    a.functions.retain(|e, _| !inside.contains(e));
}

/// Lifts every function discovery finds in image `img`, the program's
/// image number `index`, and emits it as one unit; `image_id` identifies
/// the program to the runtime.
pub fn lift_module(img: &Image, index: usize, image_id: [u8; 32], sink: &Sink<'_>) -> Lifted {
    lift_redirected(img, index, image_id, sink, &BTreeSet::new())
}

/// Keep redirected entries in discovery but omit them from the emitter's
/// named callees. Calls and tail jumps must resolve through the same dispatch
/// table as pointers to those entries.
pub fn lift_redirected(
    img: &Image,
    index: usize,
    image_id: [u8; 32],
    sink: &Sink<'_>,
    redirects: &BTreeSet<u64>,
) -> Lifted {
    lift_redirected_with(img, index, image_id, sink, redirects, false, &mut |_, _| {})
}

/// As [`lift_module`], x86 code ordered when `ordered`, reporting analyzer
/// events with the one-based discovery pass. Each reanalysis starts its
/// counts over with the expanded root set.
pub fn lift_module_with(
    img: &Image,
    index: usize,
    image_id: [u8; 32],
    sink: &Sink<'_>,
    ordered: bool,
    on: &mut dyn FnMut(usize, Progress),
) -> Lifted {
    lift_redirected_with(img, index, image_id, sink, &BTreeSet::new(), ordered, on)
}

/// As [`lift_redirected`], x86 code x86-TSO ordered when `ordered`,
/// reporting analyzer events with the one-based pass.
pub fn lift_redirected_with(
    img: &Image,
    index: usize,
    image_id: [u8; 32],
    sink: &Sink<'_>,
    redirects: &BTreeSet<u64>,
    ordered: bool,
    on: &mut dyn FnMut(usize, Progress),
) -> Lifted {
    let fe = frontend(img.isa(), ordered);
    let mut pass = 0;
    let mut analyze = |module: &Module| {
        pass += 1;
        discover_with(fe.as_frontend(), module, &mut |event| on(pass, event))
    };
    let mut module = program::module(img);
    let mut analysis = analyze(&module);
    // A chained fragment is reached through its parent's code. One that no
    // discovered function holds is rooted after all when it holds code
    // (reached only through a path discovery does not follow), and named;
    // one that holds data (a jump table MSVC put inside its function's
    // range) is named and not rooted. Neither is a silent hole.
    let held: BTreeSet<u64> = analysis
        .functions
        .values()
        .flat_map(|f| f.insts.keys().copied())
        .collect();
    let (code, data): (Vec<Fragment>, Vec<Fragment>) = program::chained_fragments(img)
        .into_iter()
        .filter(|(a, _, _)| !held.contains(a))
        .partition(|&(a, _, parent)| !is_table(&analysis, &module, a, parent));
    let uncovered: Vec<u64> = code.into_iter().map(|(a, _, _)| a).collect();
    let data: Vec<u64> = data.into_iter().map(|(a, _, _)| a).collect();
    if !uncovered.is_empty() {
        module
            .roots
            .extend(uncovered.iter().map(|&addr| relift_guest::Root {
                addr,
                kind: relift_guest::RootKind::Unwind,
                name: None,
            }));
        analysis = analyze(&module);
    }
    let paged = page_entries(&analysis, &module);
    if !paged.is_empty() {
        module
            .roots
            .extend(paged.into_iter().map(|addr| relift_guest::Root {
                addr,
                kind: relift_guest::RootKind::Pointer,
                name: None,
            }));
        analysis = analyze(&module);
    }
    drop_collisions(&mut analysis);
    let mut escaping = program::escapes(img);
    escaping.extend(computed(&analysis));
    escaping.retain(|a| analysis.functions.contains_key(a));
    let granule = fe.granule();
    let funcs: Vec<&relift_analyze::Function> = analysis
        .functions
        .values()
        .filter(|f| !redirects.contains(&f.entry))
        .collect();
    let mut unlifted = Vec::new();
    let mut instructions = 0;
    for f in &funcs {
        for (&pc, i) in &f.insts {
            match i {
                Insn::Lifted(_) => instructions += 1,
                Insn::Failed(e) => unlifted.push(Unlifted {
                    at: pc,
                    failure: e.clone(),
                }),
            }
        }
    }
    unlifted.sort_by_key(|u| u.at);
    unlifted.dedup_by_key(|u| u.at);
    let rawf = |pc: u64| fe.raw(&module, pc);
    let heads: Vec<relift_emit::Head> = funcs
        .iter()
        .map(|f| relift_emit::Head {
            entry: f.entry,
            name: program::host_name(f.entry),
            guest_name: f.name.clone(),
            span: f.span(granule),
            pads: f.pads.clone(),
        })
        .collect();
    let lend = |ks: &[usize], each: &mut dyn FnMut(usize, &relift_emit::Function<'_>)| {
        for &k in ks {
            each(k, &function(funcs[k], granule, &rawf));
        }
    };
    let mut files = Vec::new();
    relift_emit::emit_streamed(
        fe.as_frontend(),
        &heads,
        &lend,
        &[],
        &Options {
            unit_name: img.name.clone(),
            unit_symbol: unit_symbol(index),
            module_base: img.base(),
            image_id,
            trampoline: true,
            entry_guard: true,
            preempt_resume: false,
            ..Options::default()
        },
        &mut |_, _| {},
        &mut |f| {
            files.push(f.name.clone());
            sink(index, f);
        },
    );
    Lifted {
        uncovered_fragments: uncovered,
        data_fragments: data,
        files,
        functions: funcs.len(),
        entries: analysis.functions.keys().copied().collect(),
        instructions,
        unlifted,
        escaping,
        module,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn discovery_reports_both_passes_when_a_fragment_needs_rooting() {
        let bytes = crate::program::tests::chained_pe_with(false);
        let img = Image::parse("chained.dll", bytes).expect("parses");
        let mut passes = BTreeSet::new();
        let mut observe = |pass: usize, event| {
            if let relift_analyze::Progress::Found { explored: 1, .. } = event {
                passes.insert(pass);
            }
        };
        let _ = lift_module_with(&img, 0, [0; 32], &|_, _| {}, false, &mut observe);
        assert_eq!(passes, BTreeSet::from([1, 2]));
    }

    /// A chained fragment its parent reaches is lifted inside the parent;
    /// one that nothing reaches is lifted on its own and named, never left
    /// as a hole.
    #[test]
    fn a_chained_fragment_no_function_reaches_is_rooted_and_named() {
        for (reach, named) in [(true, Vec::<u64>::new()), (false, vec![0x1_4000_1010])] {
            let bytes = crate::program::tests::chained_pe_with(reach);
            let img = Image::parse("chained.dll", bytes).expect("parses");
            let l = lift_module(&img, 0, [0; 32], &|_, _| {});
            assert_eq!(l.uncovered_fragments, named, "reach {reach}");
            let held = l.module.roots.iter().any(|r| r.addr == 0x1_4000_1010);
            assert_eq!(
                held, !reach,
                "reach {reach}: the fragment is a root only when nothing reaches it"
            );
            assert!(l.data_fragments.is_empty());
        }
    }

    /// An unreached fragment its function loads from (a table MSVC put
    /// inside the function's range) is named as data and never rooted, even
    /// when its bytes decode: lifting it as code would make bad instructions.
    #[test]
    fn an_unreached_fragment_holding_a_table_is_data_not_a_root() {
        let bytes = crate::program::tests::chained_pe_holding(false, true);
        let img = Image::parse("chained.dll", bytes).expect("parses");
        let l = lift_module(&img, 0, [0; 32], &|_, _| {});
        assert_eq!(l.data_fragments, [0x1_4000_1010]);
        assert!(l.uncovered_fragments.is_empty());
        assert!(!l.module.roots.iter().any(|r| r.addr == 0x1_4000_1010));
    }

    /// An ARM64 image lifts with the A64 frontend: its entry function
    /// (`mov x0, #1`, `ret`) is found and every instruction lifts.
    #[test]
    fn an_arm64_image_lifts_with_the_a64_frontend() {
        let bytes = crate::program::tests::arm64_pe(&[0xD280_0020, 0xD65F_03C0]);
        let img = Image::parse("a.exe", bytes).expect("parses");
        let l = lift_module(&img, 0, [0; 32], &|_, _| {});
        assert!(l.entries.contains(&0x1_4000_1000));
        assert_eq!(l.instructions, 2);
        assert!(l.unlifted.is_empty(), "{:?}", l.unlifted);
        assert_eq!(frontend(Isa::Arm64, true).as_frontend().granule(), 4);
    }

    /// The C an i386 image `code` lifts to, x86-TSO ordered when `ordered`.
    fn i386_c(code: &[u8], ordered: bool) -> String {
        let img =
            Image::parse("a.exe", crate::program::tests::i386_pe(code, 0, 0)).expect("parses");
        let text = std::sync::Mutex::new(String::new());
        let sink = |_: usize, f: File| {
            text.lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner)
                .push_str(&f.text);
        };
        let l = lift_module_with(&img, 0, [0; 32], &sink, ordered, &mut |_, _| {});
        assert!(l.unlifted.is_empty(), "{:?}", l.unlifted);
        text.into_inner()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
    }

    /// Ordered, a guest store (`mov [eax], ecx`) lowers to a release store
    /// and a load (`mov edx, [eax]`) to an acquire load; unordered, neither
    /// appears and the C is the default frontend's.
    #[test]
    fn an_ordered_i386_image_stores_release_and_loads_acquire() {
        let code = [0x89, 0x08, 0x8B, 0x10, 0xC3];
        let on = i386_c(&code, true);
        assert!(on.contains("rl_stlr("), "{on}");
        assert!(on.contains("rl_ldapr("), "{on}");
        let off = i386_c(&code, false);
        assert!(
            !off.contains("rl_stlr(") && !off.contains("rl_ldapr("),
            "{off}"
        );
        let img =
            Image::parse("a.exe", crate::program::tests::i386_pe(&code, 0, 0)).expect("parses");
        let text = std::sync::Mutex::new(String::new());
        let sink = |_: usize, f: File| {
            text.lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner)
                .push_str(&f.text);
        };
        let _ = lift_module(&img, 0, [0; 32], &sink);
        assert_eq!(
            off,
            text.into_inner()
                .unwrap_or_else(std::sync::PoisonError::into_inner)
        );
    }

    /// An i386 image lifts with the IA-32 frontend: its entry, the
    /// function its relocated data points at and its `/SAFESEH` handler
    /// are found, every instruction lifts, and the last two escape.
    #[test]
    fn an_i386_image_lifts_with_the_ia32_frontend() {
        use crate::program::tests::{I386_CODE, i386_pe};
        let img = Image::parse("a.exe", i386_pe(&I386_CODE, 6, 9)).expect("parses");
        let l = lift_module(&img, 0, [0; 32], &|_, _| {});
        assert_eq!(
            l.entries.iter().copied().collect::<Vec<_>>(),
            [0x40_1000, 0x40_1006, 0x40_1009]
        );
        assert_eq!(l.instructions, 5);
        assert!(l.unlifted.is_empty(), "{:?}", l.unlifted);
        assert!(l.escaping.contains(&0x40_1006) && l.escaping.contains(&0x40_1009));
        assert!(!l.files.is_empty());
    }
}
