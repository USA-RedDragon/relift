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
//!
//! Discovery keeps each function as its outline (where its instructions
//! lie, its jump tables and its failures, a few bytes per instruction) and
//! drops a function's lifted code as soon as its report is taken, so a
//! large program fits; emission lifts the outlines again.

use std::collections::{BTreeMap, BTreeSet};

use relift_analyze::{EntryKind, Insn, Layout, Outline};
use relift_cpu_x86::X64;
use relift_emit::{Head, Options, Output};
use relift_guest::{Module, Root, RootKind};
use relift_ir::{BinOp, Block, Flow, Next, Op, Value};

use crate::program::{Import, Program};

/// The program's x86-64 frontend: PS4 AMD Jaguar or PS5 AMD Zen 2,
/// its memory accesses x86-TSO ordered when `ordered`, for a weakly
/// ordered host ([`relift_cpu_x86::lift::tso`]).
pub fn frontend(p: &Program, ordered: bool) -> X64 {
    let cpu = if p.ps5 { X64::zen2() } else { X64::jaguar() };
    cpu.ordered(ordered).compact_arithmetic_flags(true)
}

/// An instruction that did not lift.
#[derive(Clone, Debug, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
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
    /// The functions kept, as outlines.
    pub layout: Layout,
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
    /// Private continuation bodies keyed by the jump that reads their slot.
    pub(crate) jumps: BTreeMap<u64, BTreeSet<u64>>,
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
    discover_ordered_with(p, ordered, &mut |_| {})
}

/// As [`discover_ordered`], reporting exploration and outline counts to `on`.
pub fn discover_ordered_with(
    p: &Program,
    ordered: bool,
    on: &mut dyn FnMut(relift_analyze::Progress),
) -> Discovered {
    let (module, named, pointers) = discovery_input(p);
    discover_input(p, ordered, module, &named, pointers, on)
}

pub(super) fn discovery_input(p: &Program) -> (Module, BTreeSet<u64>, usize) {
    let mut roots = p.named_roots();
    let mut known: BTreeSet<u64> = roots.iter().map(|r| r.addr).collect();
    let unwind = p.unwind_roots();
    for &a in &unwind {
        if known.insert(a) {
            roots.push(Root {
                addr: a,
                kind: RootKind::Unwind,
                name: None,
            });
        }
    }
    let named = known.clone();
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
    (p.module(roots), named, pointer_roots)
}

pub(super) fn discover_input(
    p: &Program,
    ordered: bool,
    module: Module,
    named: &BTreeSet<u64>,
    pointer_roots: usize,
    on: &mut dyn FnMut(relift_analyze::Progress),
) -> Discovered {
    let fe = frontend(p, ordered);
    let slots = p.import_slots();
    let (mut layout, seen) =
        relift_analyze::outline_visit(&fe, &module, on, &|f: &relift_analyze::Function| {
            let mut out = Vec::new();
            for (&pc, i) in &f.insts {
                if let Insn::Lifted(b) = i
                    && matches!(b.exit.next, Next::Dynamic(_))
                    && matches!(b.exit.flow, Flow::Jump | Flow::Call { .. })
                {
                    match slot_target(b, &slots) {
                        Some(s) => out.push((pc, Some(s))),
                        None if !f.tables.contains_key(&pc) => out.push((pc, None)),
                        None => {}
                    }
                }
            }
            (f.entry, out)
        });
    let bad: Vec<u64> = layout
        .functions
        .values()
        .filter(|o| {
            o.kind == EntryKind::AddressTaken && !named.contains(&o.entry) && !o.failed.is_empty()
        })
        .map(|o| o.entry)
        .collect();
    for e in &bad {
        layout.functions.remove(e);
    }
    let granule = relift_guest::Frontend::granule(&fe);
    let mut pcs = Vec::new();
    let mut unlifted = Vec::new();
    let mut failed = BTreeSet::new();
    for o in layout.functions.values() {
        for (first, n) in o.runs.iter() {
            pcs.extend((0..u64::from(n)).map(|k| first + k * granule));
        }
        for (pc, e) in &o.failed {
            if failed.insert(*pc) {
                unlifted.push(Unlifted {
                    at: *pc,
                    function: o.entry,
                    message: e.message.clone(),
                    raw: raw_of(&module, *pc),
                });
            }
        }
    }
    pcs.sort_unstable();
    pcs.dedup();
    let instructions = pcs.len() - failed.len();
    drop(pcs);
    let mut library_calls = BTreeMap::new();
    let mut unresolved = BTreeSet::new();
    for (entry, out) in seen {
        if !layout.functions.contains_key(&entry) {
            continue;
        }
        for (pc, slot) in out {
            match slot.and_then(|s| p.import_at(s)) {
                Some(i) => {
                    library_calls.insert(pc, i.clone());
                }
                None => {
                    unresolved.insert(pc);
                }
            }
        }
    }
    unlifted.sort_by_key(|u| u.at);
    let mut result = Discovered {
        module,
        layout,
        pointers: pointer_roots,
        data_entries: bad.len(),
        unlifted,
        instructions,
        library_calls,
        unresolved: unresolved.into_iter().collect(),
        jumps: BTreeMap::new(),
    };
    result.add_continuations(p, ordered, None);
    result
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
    let found = discover_ordered(p, ordered);
    let mut files = Vec::new();
    let undefined = found.emit_c(p, ordered, None, &mut |f| files.push(f));
    let output = Output { files, undefined };
    Lifted { found, output }
}

/// Internal emission policy; ordinary builds retain independent bodies.
#[derive(Default)]
pub struct Emission<'a> {
    /// Only these continuation entries may share a body.
    pub share: Option<&'a BTreeSet<u64>>,
}

impl Discovered {
    /// Add dispatch copies only within the supplied exact function starts.
    /// Omit the filter for all unresolved transfers in unwind records.
    pub fn add_continuations(
        &mut self,
        p: &Program,
        ordered: bool,
        only: Option<&BTreeSet<u64>>,
    ) -> relift_analyze::ContinuationStats {
        let fe = frontend(p, ordered);
        let unresolved: BTreeSet<_> = self.unresolved.iter().copied().collect();
        let ranges = p.function_ranges();
        let mut high = 0;
        let mut ambiguous = 0;
        let selected: Vec<_> = ranges
            .iter()
            .enumerate()
            .filter_map(|(i, r)| {
                let overlap = high > r.start || ranges.get(i + 1).is_some_and(|n| n.start < r.end);
                high = high.max(r.end);
                if !(only.is_none_or(|set| set.contains(&r.start))
                    && unresolved.range(r.clone()).next().is_some())
                {
                    return None;
                }
                if overlap {
                    ambiguous += 1;
                    return None;
                }
                Some(r.clone())
            })
            .collect();
        let mut stats = relift_analyze::continuations_for(
            &fe,
            &self.module,
            &mut self.layout,
            &selected,
            &unresolved,
        );
        let mut relocations = BTreeSet::new();
        if let Some(d) = &p.elf.dynamic {
            relocations.extend(
                d.rela
                    .iter()
                    .chain(&d.jmprel)
                    .map(|r| r.offset.saturating_add(p.bias)),
            );
            relocations.extend(d.relr.iter().map(|v| v.saturating_add(p.bias)));
        }
        let immutable = |at: u64| {
            relocations
                .range(at.saturating_sub(7)..=at.saturating_add(3))
                .next()
                .is_none()
                && p.elf
                    .segments
                    .iter()
                    .filter(|s| s.kind == relift_orbis_formats::elf::PT_LOAD)
                    .all(|s| {
                        let lo = s.vaddr.saturating_add(p.bias);
                        let end = lo.saturating_add(s.memsz);
                        end <= at
                            || lo > at.saturating_add(3)
                            || (s.flags & 2 == 0
                                && at >= lo
                                && at - lo <= s.filesz.saturating_sub(4)
                                && s.filesz >= 4)
                    })
        };
        let extra = relift_analyze::register_continuations_for(
            &fe,
            &self.module,
            &mut self.layout,
            &selected,
            &unresolved,
            &immutable,
            &|code| code.wrapping_sub(relift_cpu_x86::lift::INT_BASE) <= u32::from(u8::MAX),
        );
        stats.owners.extend(extra.owners);
        stats.jumps = extra.jumps;
        for (site, targets) in &stats.jumps {
            self.jumps.entry(*site).or_default().extend(targets);
        }
        stats.tables += extra.tables;
        stats.incomplete_sites += extra.incomplete_sites;
        stats.ambiguous += extra.ambiguous;
        stats.ambiguous += ambiguous;
        if stats.owners.is_empty() {
            return stats;
        }
        let mut fresh = BTreeSet::new();
        let mut misses = unresolved;
        let slots = p.import_slots();
        for entry in stats.owners.keys() {
            let o = &self.layout.functions[entry];
            for (pc, i) in o.lift(&fe, &self.module).insts {
                fresh.insert(pc);
                if let Insn::Lifted(b) = i
                    && matches!(b.exit.next, Next::Dynamic(_))
                    && matches!(b.exit.flow, Flow::Jump | Flow::Call { .. })
                {
                    if let Some(import) = slot_target(&b, &slots).and_then(|s| p.import_at(s)) {
                        self.library_calls.insert(pc, import.clone());
                    } else {
                        misses.insert(pc);
                    }
                }
            }
        }
        for (e, o) in &self.layout.functions {
            if !stats.owners.contains_key(e) {
                for pc in o.pcs() {
                    fresh.remove(&pc);
                }
            }
        }
        self.instructions += fresh.len();
        self.unresolved = misses.into_iter().collect();
        stats
    }

    /// Identifies a unit's module, frontend, effective options and lifting code.
    pub fn emit_key(&self, p: &Program, ordered: bool, tool: &str, unit: &str) -> String {
        let input = crate::checkpoint::input_key(p, ordered, tool, &self.module);
        format!("{input} {:?}", unit_options(p.base, unit))
    }

    /// Emits the outlines a group at a time, handing completed files to `sink`.
    /// `p` and `ordered` must match discovery. Returns the number of emitted
    /// undefined-instruction stops.
    pub fn emit_c(
        &self,
        p: &Program,
        ordered: bool,
        store: Option<&dyn relift_emit::Store>,
        sink: &mut dyn FnMut(relift_emit::File),
    ) -> usize {
        self.emit_unit(p, ordered, store, "orbis", sink)
    }

    /// As [`Self::emit_c`], with a distinct C unit name for a companion.
    pub fn emit_unit(
        &self,
        p: &Program,
        ordered: bool,
        store: Option<&dyn relift_emit::Store>,
        unit: &str,
        sink: &mut dyn FnMut(relift_emit::File),
    ) -> usize {
        self.emit_configured(p, ordered, store, unit, Emission::default(), sink)
    }

    /// As [`Self::emit_unit`], optionally grouping continuation entries.
    pub fn emit_configured(
        &self,
        p: &Program,
        ordered: bool,
        store: Option<&dyn relift_emit::Store>,
        unit: &str,
        policy: Emission<'_>,
        sink: &mut dyn FnMut(relift_emit::File),
    ) -> usize {
        let fe = frontend(p, ordered);
        let mut outlines: Vec<_> = self.layout.functions.values().collect();
        let starts = p.function_ranges();
        let mut owners = BTreeMap::new();
        for o in &outlines {
            if o.kind == EntryKind::Root(RootKind::Table)
                && let Some(i) = starts
                    .partition_point(|r| r.start <= o.entry)
                    .checked_sub(1)
                && starts[i].contains(&o.entry)
            {
                owners.insert(o.entry, starts[i].start);
            }
        }
        let mut additional = Vec::new();
        let mut wrappers = BTreeMap::new();
        if let Some(share) = policy.share {
            let groups = sharing(&fe, &self.module, &outlines, &starts, share);
            for group in groups {
                let first = group[0].entry;
                let mut entries = BTreeMap::new();
                for member in &group[1..] {
                    additional.push(head(member));
                    entries.insert(member.entry, host_name(member.entry));
                }
                wrappers.insert(first, entries);
            }
            let extra: BTreeSet<_> = additional.iter().map(|h| h.entry).collect();
            outlines.retain(|o| !extra.contains(&o.entry));
        }
        let heads: Vec<_> = outlines.iter().map(|o| head(o)).collect();
        let lend = |ks: &[usize], each: &mut dyn FnMut(usize, &relift_emit::Function<'_>)| {
            let group: Vec<_> = ks.iter().map(|&k| outlines[k]).collect();
            let mut next = ks.iter();
            relift_analyze::lift_each(&fe, &self.module, &group, &mut |_, f| {
                let k = *next.next().expect("one index per outline");
                each(
                    k,
                    &relift_emit::Function {
                        entry: f.entry,
                        name: heads[k].name.clone(),
                        guest_name: f.name.clone(),
                        span: heads[k].span,
                        insts: f
                            .insts
                            .iter()
                            .map(|(&pc, i)| {
                                let e = match i {
                                    Insn::Lifted(b) => relift_emit::Insn::Lifted {
                                        block: b,
                                        raw: raw_of(&self.module, pc),
                                    },
                                    Insn::Failed(e) => relift_emit::Insn::Failed(e),
                                };
                                (pc, e)
                            })
                            .collect(),
                        tables: f.tables.clone(),
                        pads: f.pads.clone(),
                        guesses: BTreeMap::new(),
                        entries: wrappers.get(&f.entry).cloned().unwrap_or_default(),
                    },
                );
            });
        };
        let mut opts = Options {
            indexed_guards: store.is_none(),
            ..unit_options(p.base, unit)
        };
        for (&site, targets) in &self.jumps {
            for &target in targets {
                let Some(&owner) = owners.get(&target) else {
                    continue;
                };
                opts.jump_fallbacks
                    .entry(owner)
                    .or_default()
                    .entry(site)
                    .or_default()
                    .insert(target, host_name(target));
            }
        }
        let from = relift_emit::Stream {
            heads: &heads,
            lend: &lend,
            store,
        };
        relift_emit::emit_continuations(&fe, &from, &opts, &owners, &additional, sink)
    }
}

fn unit_options(base: u64, unit: &str) -> Options {
    Options {
        unit_name: unit.into(),
        unit_symbol: format!("rl_unit_{unit}"),
        module_base: base,
        indexed_guards: true,
        ..Options::default()
    }
}
fn head(o: &Outline) -> Head {
    Head {
        entry: o.entry,
        name: host_name(o.entry),
        guest_name: o.name.clone(),
        span: o.span(),
        pads: o.pads.clone(),
    }
}

/// Share only a complete suffix of an existing body. Each copy must retain
/// its own internal edges: a tail exit cannot become a local jump. A failed
/// candidate may start the next group but never belongs to two groups.
fn sharing<'a>(
    fe: &X64,
    module: &Module,
    outlines: &[&'a Outline],
    ranges: &[std::ops::Range<u64>],
    share: &BTreeSet<u64>,
) -> Vec<Vec<&'a Outline>> {
    let mut groups = Vec::new();
    let mut high = 0;
    for (i, r) in ranges.iter().enumerate() {
        let ambiguous = high > r.start || ranges.get(i + 1).is_some_and(|n| n.start < r.end);
        high = high.max(r.end);
        if ambiguous || share.range(r.clone()).next().is_none() {
            continue;
        }
        let eligible = |o: &Outline| {
            o.entry > r.start
                && share.contains(&o.entry)
                && o.kind == EntryKind::Root(RootKind::Table)
                && o.failed.is_empty()
                && o.tables.is_empty()
                && o.pads.is_empty()
                && o.reach <= r.end
                && o.contains(o.entry)
                && o.pcs().next().is_some_and(|pc| pc >= r.start)
        };
        let mut k = outlines.partition_point(|o| o.entry <= r.start);
        let end = outlines.partition_point(|o| o.entry < r.end);
        while k < end {
            let first = outlines[k];
            k += 1;
            if !eligible(first) || k == end || !eligible(outlines[k]) {
                continue;
            }
            let body = first.lift(fe, module);
            let mut group = vec![first];
            while k < end {
                let other = outlines[k];
                if !eligible(other) {
                    break;
                }
                let pcs: BTreeSet<_> = other.pcs().collect();
                if !pcs.iter().all(|pc| {
                    body.insts.get(pc).is_some_and(|insn| {
                        relift_analyze::successors(module, &BTreeSet::new(), other.entry, insn)
                            .iter()
                            .all(|target| !body.insts.contains_key(target) || pcs.contains(target))
                    })
                }) {
                    break;
                }
                group.push(other);
                k += 1;
            }
            if group.len() > 1 {
                groups.push(group);
            }
        }
    }
    groups
}
