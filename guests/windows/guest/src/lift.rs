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

/// Takes each emitted file with the index of its module.
pub type Sink<'s> = dyn Fn(usize, File) + Sync + 's;

/// Lifts every function discovery finds in image `img`, the program's
/// image number `index`, and emits it as one unit; `image_id` identifies
/// the program to the runtime.
pub fn lift_module(img: &Image, index: usize, image_id: [u8; 32], sink: &Sink<'_>) -> Lifted {
    let fe = X64;
    let module = program::module(img);
    let analysis = discover(&fe, &module);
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
        files,
        functions: funcs.len(),
        instructions,
        unlifted,
        escaping,
        module,
    }
}
