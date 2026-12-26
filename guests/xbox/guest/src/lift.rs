//! A program discovered and emitted as C. Discovery starts at the entry,
//! the TLS callbacks and every word of data that points into code; a
//! pointer root whose code does not lift is data and is dropped. Nothing
//! that does not lift stops the run: the report names it.

use std::collections::{BTreeMap, BTreeSet};

use relift_analyze::{Analysis, EntryKind, Insn};
use relift_cpu_x86::{X86, X86Sys};
use relift_emit::{Head, Options, Output};
use relift_guest::{Module, Root, RootKind};
use relift_ir::{Block, Flow, Next, Op, Value};

use crate::program::Program;

/// The frontend every lift of an XBE goes through: titles run at CPL 0
/// on a Pentium III, so the system templates ([`X86::system`]) whose
/// privileged instructions call the runtime's Xbox layer; its memory
/// accesses x86-TSO ordered when `ordered`, for a weakly ordered host
/// ([`relift_cpu_x86::lift::tso`]).
pub fn frontend(ordered: bool) -> X86Sys {
    X86::system().ordered(ordered)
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
    /// Whether it is a privileged or I/O instruction (the CPL0 template
    /// mode lifts these).
    pub privileged: bool,
}

/// The result of discovery.
#[derive(Debug)]
pub struct Discovered {
    /// The module analysed.
    pub module: Module,
    /// The functions kept.
    pub analysis: Analysis,
    /// Pointer candidates found in data.
    pub candidates: usize,
    /// Pointer roots dropped because their code does not lift.
    pub data_entries: usize,
    /// The instructions that did not lift, by address.
    pub unlifted: Vec<Unlifted>,
    /// Instructions lifted.
    pub instructions: usize,
    /// Computed transfers (by address) through a kernel import slot, with
    /// the ordinal imported.
    pub kernel_calls: BTreeMap<u64, u32>,
    /// Computed transfers whose target discovery did not resolve (no jump
    /// table, no import slot).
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

fn is_privileged(raw: u64) -> bool {
    let b = raw.to_be_bytes();
    let mut i = 0;
    while i < 7
        && matches!(
            b[i],
            0x66 | 0x67 | 0xF2 | 0xF3 | 0x2E | 0x36 | 0x3E | 0x26 | 0x64 | 0x65
        )
    {
        i += 1;
    }
    match b[i] {
        0x6C..=0x6F | 0xE4..=0xE7 | 0xEC..=0xEF | 0xF4 | 0xFA | 0xFB | 0xCF => true,
        0x0F => matches!(
            b[i + 1],
            0x00 | 0x01 | 0x06 | 0x08 | 0x09 | 0x20..=0x23 | 0x30 | 0x32 | 0x33 | 0x35
        ),
        _ => false,
    }
}

fn raw_of(module: &Module, pc: u64) -> u64 {
    module.bytes_at(pc).map_or(0, |b| {
        let mut w = [0u8; 8];
        let n = b.len().min(8);
        w[..n].copy_from_slice(&b[..n]);
        u64::from_be_bytes(w)
    })
}

fn constant(b: &Block, v: Value) -> Option<u128> {
    match b.insts.get(v.index())?.op {
        Op::Const(c) => Some(c.get()),
        Op::Ext(_, x) | Op::Extract(x, 0) => constant(b, x),
        Op::Bin(relift_ir::BinOp::Add, x, y) => {
            Some(constant(b, x)?.wrapping_add(constant(b, y)?) & 0xFFFF_FFFF)
        }
        _ => None,
    }
}

fn loaded_from(b: &Block, v: Value) -> Option<u128> {
    match b.insts.get(v.index())?.op {
        Op::Load { addr, .. } => constant(b, addr),
        Op::Ext(_, x) | Op::Extract(x, 0) => loaded_from(b, x),
        _ => None,
    }
}

/// The thunk slot a block's computed transfer loads its target from, when
/// the block holds both (`call dword ptr [slot]`).
fn slot_target(b: &Block, slots: &BTreeSet<u64>) -> Option<u32> {
    let Next::Dynamic(v) = b.exit.next else {
        return None;
    };
    let a = u32::try_from(loaded_from(b, v)?).ok()?;
    slots.contains(&u64::from(a)).then_some(a)
}

fn root(addr: u32) -> Root {
    Root {
        addr: u64::from(addr),
        kind: RootKind::Pointer,
        name: None,
    }
}

/// Runs discovery over `p`.
pub fn discover(p: &Program) -> Discovered {
    discover_ordered(p, false)
}

/// Runs discovery over `p`, its blocks x86-TSO ordered when `ordered`.
pub fn discover_ordered(p: &Program, ordered: bool) -> Discovered {
    let fe = frontend(ordered);
    let candidates = p.pointer_candidates();
    let mut roots = p.named_roots();
    let known: BTreeSet<u64> = roots.iter().map(|r| r.addr).collect();
    roots.extend(
        candidates
            .iter()
            .filter(|&&c| !known.contains(&u64::from(c)))
            .map(|&c| root(c)),
    );
    let module = p.module(roots);
    let mut analysis = relift_analyze::discover(&fe, &module);
    let mut data_entries = 0;
    let bad: Vec<u64> = analysis
        .functions
        .values()
        .filter(|f| {
            f.kind == EntryKind::AddressTaken
                && !known.contains(&f.entry)
                && f.insts.values().any(|i| matches!(i, Insn::Failed(_)))
        })
        .map(|f| f.entry)
        .collect();
    for e in &bad {
        analysis.functions.remove(e);
        data_entries += 1;
    }
    let slots = p.import_slots();
    let mut unlifted = Vec::new();
    let mut instructions = 0;
    let mut kernel_calls = BTreeMap::new();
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
                            kernel_calls.insert(pc, i.ordinal);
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
                            privileged: is_privileged(raw_of(&module, pc)),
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
        candidates: candidates.len(),
        data_entries,
        unlifted,
        instructions,
        kernel_calls,
        unresolved: unresolved.into_iter().collect(),
    }
}

fn host_name(entry: u64) -> String {
    format!("xbox_{entry:08x}")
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
        unit_name: "xbox".into(),
        unit_symbol: "rl_unit_xbox".into(),
        module_base: u64::from(p.base),
        ..Options::default()
    };
    let output = relift_emit::emit(&fe, &funcs, &[], &opts);
    drop(funcs);
    Lifted { found, output }
}
