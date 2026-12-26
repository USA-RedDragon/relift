//! A program discovered and emitted as C. Discovery starts at the entry,
//! the init and fini functions and arrays, the defined exports, the
//! unwind table's function starts and every code address a relocation
//! stores. The executable segment also holds read-only data, so when the
//! file has an unwind table a relocated pointer outside the span its
//! function starts cover is data, not a root; a pointer root whose code
//! does not lift is data too and is dropped.
//! A computed transfer through a PLT slot is a call into a system library,
//! reported with its NID. Nothing that does not lift stops the run: the
//! report names it.

use std::collections::{BTreeMap, BTreeSet};

use relift_analyze::{Analysis, EntryKind, Insn};
use relift_cpu_x86::X64;
use relift_emit::{Head, Options, Output};
use relift_guest::{Module, Root, RootKind};
use relift_ir::{BinOp, Block, Flow, Next, Op, Value};

use crate::program::{Import, Program};

/// The frontend every lift goes through: x86-64 for the PS4's AMD Jaguar,
/// its memory accesses x86-TSO ordered when `ordered`, for a weakly
/// ordered host ([`relift_cpu_x86::lift::tso`]).
pub fn frontend(ordered: bool) -> X64 {
    X64::jaguar().ordered(ordered)
}

/// An instruction that did not lift.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Unlifted {
    /// Where.
    pub at: u64,
    /// The function that holds it.
    pub function: u64,
    /// Why, as the frontend says.
    pub message: String,
    /// Its first bytes, big-endian.
    pub raw: u64,
}

/// The result of discovery.
#[derive(Debug)]
pub struct Discovered {
    /// The module analysed.
    pub module: Module,
    /// The functions kept.
    pub analysis: Analysis,
    /// Pointer roots taken from relocations (inside the unwind table's
    /// span when there is one).
    pub pointers: usize,
    /// Pointer roots dropped because their code does not lift.
    pub data_entries: usize,
    /// The instructions that did not lift, by address.
    pub unlifted: Vec<Unlifted>,
    /// Instructions lifted.
    pub instructions: usize,
    /// Computed transfers (by address) through a PLT slot, with the import.
    pub library_calls: BTreeMap<u64, Import>,
    /// Computed transfers whose target discovery did not resolve (no jump
    /// table, no PLT slot): calls through registers and vtables, whose
    /// targets are the roots found from relocations and the unwind table
    /// and are looked up in the lifted function table at run time.
    pub unresolved: Vec<u64>,
}

/// What lifting a program produced.
#[derive(Debug)]
pub struct Lifted {
    /// The discovery.
    pub found: Discovered,
    /// The emitted C.
    pub output: Output,
}

fn raw_of(module: &Module, pc: u64) -> u64 {
    module.bytes_at(pc).map_or(0, |b| {
        let mut w = [0u8; 8];
        let n = b.len().min(8);
        w[..n].copy_from_slice(&b[..n]);
        u64::from_be_bytes(w)
    })
}

fn constant(b: &Block, v: Value) -> Option<u64> {
    match b.insts.get(v.index())?.op {
        Op::Const(c) => Some(c.get() as u64),
        Op::Ext(_, x) | Op::Extract(x, 0) => constant(b, x),
        Op::Bin(BinOp::Add, x, y) => Some(constant(b, x)?.wrapping_add(constant(b, y)?)),
        _ => None,
    }
}

fn loaded_from(b: &Block, v: Value) -> Option<u64> {
    match b.insts.get(v.index())?.op {
        Op::Load { addr, .. } => constant(b, addr),
        Op::Ext(_, x) | Op::Extract(x, 0) => loaded_from(b, x),
        _ => None,
    }
}

/// The PLT slot a block's computed transfer loads its target from
/// (`jmp qword ptr [rip + slot]`, `call qword ptr [rip + slot]`).
fn slot_target(b: &Block, slots: &BTreeSet<u64>) -> Option<u64> {
    let Next::Dynamic(v) = b.exit.next else {
        return None;
    };
    let a = loaded_from(b, v)?;
    slots.contains(&a).then_some(a)
}

/// Runs discovery over `p`.
pub fn discover(p: &Program) -> Discovered {
    discover_ordered(p, false)
}

/// Runs discovery over `p`, its blocks x86-TSO ordered when `ordered`.
pub fn discover_ordered(p: &Program, ordered: bool) -> Discovered {
    let fe = frontend(ordered);
    let mut roots = p.named_roots();
    let mut known: BTreeSet<u64> = roots.iter().map(|r| r.addr).collect();
    for &a in &p.unwind_roots() {
        if known.insert(a) {
            roots.push(Root {
                addr: a,
                kind: RootKind::Unwind,
                name: None,
            });
        }
    }
    let named = known.clone();
    let unwind = p.unwind_roots();
    let mut pointer_roots = 0;
    let span = unwind
        .iter()
        .min()
        .copied()
        .zip(unwind.iter().max().copied());
    for &a in &p.pointers {
        let in_code = span.is_none_or(|(lo, hi)| (lo..=hi).contains(&a));
        if in_code && known.insert(a) {
            pointer_roots += 1;
            roots.push(Root {
                addr: a,
                kind: RootKind::Pointer,
                name: None,
            });
        }
    }
    let module = p.module(roots);
    let mut analysis = relift_analyze::discover(&fe, &module);
    let bad: Vec<u64> = analysis
        .functions
        .values()
        .filter(|f| {
            f.kind == EntryKind::AddressTaken
                && !named.contains(&f.entry)
                && f.insts.values().any(|i| matches!(i, Insn::Failed(_)))
        })
        .map(|f| f.entry)
        .collect();
    for e in &bad {
        analysis.functions.remove(e);
    }
    let slots = p.import_slots();
    let mut unlifted = Vec::new();
    let mut instructions = 0;
    let mut library_calls = BTreeMap::new();
    let mut unresolved = BTreeSet::new();
    let mut seen = BTreeSet::new();
    for f in analysis.functions.values() {
        for (&pc, i) in &f.insts {
            match i {
                Insn::Lifted(b) => {
                    if seen.insert(pc) {
                        instructions += 1;
                    }
                    let dynamic = matches!(b.exit.next, Next::Dynamic(_))
                        && matches!(b.exit.flow, Flow::Jump | Flow::Call { .. });
                    if dynamic {
                        if let Some(i) = slot_target(b, &slots).and_then(|s| p.import_at(s)) {
                            library_calls.insert(pc, i.clone());
                        } else if !f.tables.contains_key(&pc) {
                            unresolved.insert(pc);
                        }
                    }
                }
                Insn::Failed(e) => {
                    if seen.insert(pc) {
                        unlifted.push(Unlifted {
                            at: pc,
                            function: f.entry,
                            message: e.message.clone(),
                            raw: raw_of(&module, pc),
                        });
                    }
                }
            }
        }
    }
    unlifted.sort_by_key(|u| u.at);
    Discovered {
        module,
        analysis,
        pointers: pointer_roots,
        data_entries: bad.len(),
        unlifted,
        instructions,
        library_calls,
        unresolved: unresolved.into_iter().collect(),
    }
}

fn host_name(entry: u64) -> String {
    format!("orbis_{entry:012x}")
}

/// Discovers and emits `p` as C.
pub fn lift(p: &Program) -> Lifted {
    lift_ordered(p, false)
}

/// Discovers and emits `p` as C, its memory accesses x86-TSO ordered when
/// `ordered`.
pub fn lift_ordered(p: &Program, ordered: bool) -> Lifted {
    let fe = frontend(ordered);
    let found = discover_ordered(p, ordered);
    let funcs: Vec<relift_emit::Function<'_>> = found
        .analysis
        .functions
        .values()
        .map(|f| {
            let mut ef = relift_emit::Function {
                entry: f.entry,
                name: host_name(f.entry),
                guest_name: f.name.clone(),
                span: 0,
                insts: f
                    .insts
                    .iter()
                    .map(|(&pc, i)| {
                        let e = match i {
                            Insn::Lifted(b) => relift_emit::Insn::Lifted {
                                block: b,
                                raw: raw_of(&found.module, pc),
                            },
                            Insn::Failed(e) => relift_emit::Insn::Failed(e),
                        };
                        (pc, e)
                    })
                    .collect(),
                tables: f.tables.clone(),
                pads: f.pads.clone(),
                guesses: BTreeMap::new(),
                entries: BTreeMap::new(),
            };
            ef.span = Head::of(&ef).span;
            ef
        })
        .collect();
    let opts = Options {
        unit_name: "orbis".into(),
        unit_symbol: "rl_unit_orbis".into(),
        module_base: p.base,
        ..Options::default()
    };
    let output = relift_emit::emit(&fe, &funcs, &[], &opts);
    drop(funcs);
    Lifted { found, output }
}
