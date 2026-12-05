//! A module's code lifted and emitted as one unit, in trampoline mode: a
//! call and a return leave the C function, so the runtime can resume the
//! guest at any return address or landing pad (an unwind target of the
//! system's exception dispatcher).

use std::collections::BTreeSet;

use relift_analyze::{Insn, discover};
use relift_cpu_x86::X64;
use relift_emit::{File, Options};
use relift_guest::{Frontend, LiftFailure, Module};
use relift_ir::Op;

use crate::program::{self, Image};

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
    /// The instructions lifted.
    pub instructions: usize,
    /// The instructions that did not lift.
    pub unlifted: Vec<Unlifted>,
    /// The function entries whose address the module hands out as a value:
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

/// The instruction bytes at `pc` as the emitter records them (the first
/// eight, big-endian).
fn raw(module: &Module, pc: u64) -> u64 {
    module.bytes_at(pc).map_or(0, |b| {
        let mut w = [0u8; 8];
        let n = b.len().min(8);
        w[..n].copy_from_slice(&b[..n]);
        u64::from_be_bytes(w)
    })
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

/// Whether the unreached chained fragment `[at, end)` of the function at
/// `parent` holds code: it is not a run of 32-bit offsets into its parent
/// (the jump tables MSVC places inside a function's range, 9 of Mono's 11
/// unreached fragments), and its first instructions decode, up to four or
/// a transfer.
fn looks_like_code(fe: &X64, module: &Module, at: u64, end: u64, parent: u64) -> bool {
    let words: Vec<u32> = (at..end.min(at + 64))
        .step_by(4)
        .filter_map(|a| {
            let b = module.bytes_at(a)?;
            Some(u32::from_le_bytes(b.get(..4)?.try_into().ok()?))
        })
        .collect();
    let into_parent = words
        .iter()
        .filter(|&&w| (parent..at).contains(&(module.base + u64::from(w))))
        .count();
    if words.len() >= 2 && into_parent * 2 >= words.len() {
        return false;
    }
    let mut pc = at;
    for _ in 0..4 {
        let Some(bytes) = module.bytes_at(pc) else {
            return false;
        };
        let Ok(b) = relift_guest::Frontend::lift(fe, &bytes[..bytes.len().min(15)], pc) else {
            return false;
        };
        pc += u64::from(b.len.max(1));
        if !matches!(b.exit.next, relift_ir::Next::Const(n) if n == pc) || pc >= end {
            return true;
        }
    }
    true
}

/// A chained fragment: its start, its end and its parent's start.
type Fragment = (u64, u64, u64);

/// Takes each emitted file with the index of its module.
pub type Sink<'s> = dyn Fn(usize, File) + Sync + 's;

/// Lifts every function discovery finds in image `img`, the program's
/// image number `index`, and emits it as one unit; `image_id` identifies
/// the program to the runtime.
pub fn lift_module(img: &Image, index: usize, image_id: [u8; 32], sink: &Sink<'_>) -> Lifted {
    let fe = X64;
    let mut module = program::module(img);
    let mut analysis = discover(&fe, &module);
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
        .partition(|&(a, end, parent)| looks_like_code(&fe, &module, a, end, parent));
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
        analysis = discover(&fe, &module);
    }
    let mut escaping = program::escapes(img);
    escaping.extend(computed(&analysis));
    escaping.retain(|a| analysis.functions.contains_key(a));
    let granule = fe.granule();
    let funcs: Vec<&relift_analyze::Function> = analysis.functions.values().collect();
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
    let rawf = |pc: u64| raw(&module, pc);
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
        &fe,
        &heads,
        &lend,
        &[],
        &Options {
            unit_name: img.name.clone(),
            unit_symbol: unit_symbol(index),
            module_base: img.base(),
            image_id,
            trampoline: true,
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
        instructions,
        unlifted,
        escaping,
        module,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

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

    /// An unreached fragment that holds 32-bit offsets into its function (a
    /// jump table MSVC put inside the function's range) is named as data and
    /// never rooted: lifting it as code would make bad instructions.
    #[test]
    fn an_unreached_fragment_holding_a_table_is_data_not_a_root() {
        let bytes = crate::program::tests::chained_pe_holding(false, true);
        let img = Image::parse("chained.dll", bytes).expect("parses");
        let l = lift_module(&img, 0, [0; 32], &|_, _| {});
        assert_eq!(l.data_fragments, [0x1_4000_1010]);
        assert!(l.uncovered_fragments.is_empty());
        assert!(!l.module.roots.iter().any(|r| r.addr == 0x1_4000_1010));
    }
}
