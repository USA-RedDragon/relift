//! Dispatch coverage for a register-indexed signed relative load. No length is inferred.
use super::{ContinuationStats, copy, decode};
use crate::{Insn, Layout, Lifter, module_pads};
use relift_guest::{Frontend, Module, SectionKind};
use relift_ir::{BinOp, Block, Endian, ExtKind, Flow, Next, Op};
use std::collections::{BTreeMap, BTreeSet};
use std::ops::Range;

#[derive(Clone, Copy, PartialEq, Eq)]
enum Expr {
    Unknown,
    Constant(u64),
    Scaled,
    Address(u64),
    Word(u64),
    Offset(u64),
    Target(u64),
}

fn add(a: Expr, b: Expr) -> Expr {
    use Expr::{Address, Constant, Offset, Scaled, Target, Unknown};
    match (a, b) {
        (Constant(base), Scaled) | (Scaled, Constant(base)) => Address(base),
        (Offset(base), Constant(c)) | (Constant(c), Offset(base)) if base == c => Target(base),
        (Address(base), Constant(c)) | (Constant(c), Address(base)) => {
            Address(base.wrapping_add(c))
        }
        (Constant(a), Constant(b)) => Constant(a.wrapping_add(b)),
        _ => Unknown,
    }
}
fn step(b: &Block, regs: &mut BTreeMap<relift_ir::Reg, Expr>) -> Option<u64> {
    use Expr::{Address, Constant, Offset, Scaled, Target, Unknown, Word};
    let mut values = Vec::<Expr>::new();
    let mut sets = Vec::new();
    for i in &b.insts {
        let value = match (i.width.map(|w| w.bits()), &i.op) {
            (Some(64), Op::Const(c)) => Constant(c.get() as u64),
            (Some(64), Op::Get(r)) => regs.get(r).copied().unwrap_or(Unknown),
            (Some(64), Op::Bin(BinOp::Shl, _, shift))
                if matches!(values[shift.index()], Constant(2)) =>
            {
                Scaled
            }
            (Some(64), Op::Bin(BinOp::Add, x, y)) => add(values[x.index()], values[y.index()]),
            (
                Some(32),
                Op::Load {
                    addr,
                    endian: Endian::Little,
                    ..
                },
            ) => match values[addr.index()] {
                Address(base) => Word(base),
                _ => Unknown,
            },
            (Some(64), Op::Ext(ExtKind::Sign, v)) => match values[v.index()] {
                Word(base) => Offset(base),
                _ => Unknown,
            },
            (_, Op::Set(r, v)) => {
                sets.push((*r, values[v.index()]));
                Unknown
            }
            _ => Unknown,
        };
        values.push(value);
    }
    regs.extend(sets);
    if let Next::Dynamic(v) = b.exit.next
        && let Target(base) = values[v.index()]
    {
        Some(base)
    } else {
        None
    }
}
type Facts = BTreeMap<relift_ir::Reg, Expr>;

/// A register carries an expression only if every incoming edge agrees.
/// Seed independent entries with no assumptions, including landing pads.
fn incoming(
    l: &mut Lifter<'_>,
    owner: &crate::Outline,
    entries: &BTreeSet<u64>,
    terminal_trap: &dyn Fn(u32) -> bool,
) -> Option<BTreeMap<u64, Facts>> {
    use std::collections::btree_map::Entry;
    let pcs = owner.pcs().collect::<BTreeSet<_>>();
    let mut todo = pcs
        .intersection(entries)
        .copied()
        .chain(owner.pads.iter().copied())
        .collect::<BTreeSet<_>>();
    let mut states = todo
        .iter()
        .map(|pc| (*pc, Facts::new()))
        .collect::<BTreeMap<_, _>>();
    while let Some(pc) = todo.pop_first() {
        let insn = l.get(pc);
        let Insn::Lifted(b) = &insn else {
            return None;
        };
        if matches!(b.exit.flow, Flow::Trap(code) if terminal_trap(code)) {
            continue;
        }
        let mut out = states[&pc].clone();
        if b.exit.flow == Flow::Jump {
            step(b, &mut out);
            out.retain(|_, x| !matches!(x, Expr::Unknown));
        } else {
            out.clear();
        }
        let mut next = crate::successors(l.module, entries, owner.entry, &insn);
        if let Some(table) = owner.tables.get(&pc) {
            next.extend(table);
            out.clear();
        }
        for target in next.into_iter().filter(|t| pcs.contains(t)) {
            match states.entry(target) {
                Entry::Vacant(v) => {
                    v.insert(out.clone());
                    todo.insert(target);
                }
                Entry::Occupied(mut v) => {
                    let before = v.get().len();
                    v.get_mut().retain(|r, x| out.get(r) == Some(x));
                    if before != v.get().len() {
                        todo.insert(target);
                    }
                }
            }
        }
    }
    Some(states)
}

/// Add only independent entries, never table edges. The caller supplies exact
/// function extents, unresolved sites, and a predicate excluding writable or
/// relocated bytes. Limits bound speculative coverage, not program behavior.
pub fn register_continuations(
    fe: &dyn Frontend,
    m: &Module,
    layout: &mut Layout,
    ranges: &[Range<u64>],
    unresolved: &BTreeSet<u64>,
    immutable: &dyn Fn(u64) -> bool,
) -> ContinuationStats {
    register_continuations_for(fe, m, layout, ranges, unresolved, immutable, &|_| false)
}

/// As [`register_continuations`], excluding fallthrough from traps the guest
/// runtime guarantees never resume. Independent entries remain reachable.
pub fn register_continuations_for(
    fe: &dyn Frontend,
    m: &Module,
    layout: &mut Layout,
    ranges: &[Range<u64>],
    unresolved: &BTreeSet<u64>,
    immutable: &dyn Fn(u64) -> bool,
    terminal_trap: &dyn Fn(u32) -> bool,
) -> ContinuationStats {
    let mut stats = ContinuationStats::default();
    let pads = module_pads(m);
    let entries = layout.functions.keys().copied().collect::<BTreeSet<_>>();
    let mut sorted = ranges.to_vec();
    sorted.sort_by_key(|r| r.start);
    let mut high = 0;
    for (i, r) in sorted.iter().enumerate() {
        let overlap = high > r.start || sorted.get(i + 1).is_some_and(|n| n.start < r.end);
        high = high.max(r.end);
        if overlap || r.start >= r.end || r.end - r.start > 65536 {
            continue;
        }
        let Some(owner) = layout.functions.get(&r.start) else {
            continue;
        };
        let mut l = Lifter::new(fe, m, &pads);
        let sites = owner.pcs().filter(|pc| {
            r.contains(pc) && unresolved.contains(pc) && !owner.tables.contains_key(pc)
                && matches!(l.get(*pc), Insn::Lifted(b) if matches!((b.exit.flow,b.exit.next),(Flow::Jump,Next::Dynamic(_))))
        }).collect::<Vec<_>>();
        if sites.is_empty() {
            continue;
        }
        let Some(mut states) = incoming(&mut l, owner, &entries, terminal_trap) else {
            continue;
        };
        let mut sources = BTreeMap::<u64, BTreeSet<u64>>::new();
        let bases = sites
            .into_iter()
            .filter_map(|site| {
                let Insn::Lifted(j) = l.get(site) else {
                    return None;
                };
                let base = step(&j, states.get_mut(&site)?)?;
                let section = m.sections.iter().find(|s| {
                    s.kind == SectionKind::ReadOnly && base >= s.addr && base - s.addr < s.size
                })?;
                sources.entry(base).or_default().insert(site);
                Some((base, section))
            })
            .collect::<BTreeMap<_, _>>();
        if bases.is_empty() {
            continue;
        }
        let Some(blocks) = decode(&mut l, r) else {
            stats.incomplete_sites += 1;
            continue;
        };
        if layout
            .functions
            .range(r.clone())
            .any(|(_, o)| super::conflicts(o, r, &blocks))
        {
            stats.ambiguous += 1;
            continue;
        }
        let name = owner.name.clone();
        let mut targets = BTreeMap::<u64, BTreeSet<u64>>::new();
        let refs = super::references(&blocks);
        for (base, section) in bases {
            let mut found = false;
            for index in 0..256u64 {
                let Some(at) = base.checked_add(index * 4) else {
                    break;
                };
                let Some(end) = at.checked_add(4) else { break };
                if refs.range(base + 1..end).next().is_some()
                    || section.size.saturating_sub(at - section.addr) < 4
                    || !immutable(at)
                {
                    break;
                }
                let Some(bytes) = m.bytes_at(at).and_then(|s| s.first_chunk::<4>()) else {
                    break;
                };
                let Some(t) = base.checked_add_signed(i64::from(i32::from_le_bytes(*bytes))) else {
                    break;
                };
                if !blocks.contains_key(&t) {
                    break;
                }
                targets.entry(t).or_default().extend(&sources[&base]);
                found = true;
            }
            stats.tables += usize::from(found);
        }
        for (t, sites) in targets {
            if layout.functions.contains_key(&t) || m.pads.iter().any(|p| p.addr == t) {
                continue;
            }
            let Some(mut o) = copy(&l, &blocks, &entries, t) else {
                continue;
            };
            o.name.clone_from(&name);
            layout.functions.insert(t, o);
            stats.owners.insert(t, r.start);
            for site in sites {
                stats.jumps.entry(site).or_default().insert(t);
            }
        }
    }
    stats
}
