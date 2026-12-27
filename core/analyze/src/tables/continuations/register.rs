//! Dispatch coverage for a register-indexed signed relative load. No length is inferred.
use super::{ContinuationStats, copy, decode};
use crate::{Insn, Layout, Lifter, module_pads};
use relift_guest::{Frontend, Module, SectionKind};
use relift_ir::{BinOp, Block, Endian, ExtKind, Flow, Next, Op};
use std::collections::{BTreeMap, BTreeSet};
use std::ops::Range;

#[derive(Clone, Copy)]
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
fn base_of(l: &mut Lifter<'_>, start: u64, site: u64) -> Option<u64> {
    let mut pc = start;
    let mut regs = BTreeMap::new();
    while pc <= site {
        let Insn::Lifted(b) = l.get(pc) else {
            return None;
        };
        let base = step(&b, &mut regs);
        if pc == site {
            return base;
        }
        let next = pc.checked_add(u64::from(b.len))?;
        if next <= pc || b.exit.flow != Flow::Jump || b.exit.next != Next::Const(next) {
            return None;
        }
        pc = next;
    }
    None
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
        let Some(site) = owner.pcs().last() else {
            continue;
        };
        if !unresolved.contains(&site)
            || owner.tables.contains_key(&site)
            || !r.contains(&site)
            || owner.end >= r.end
        {
            continue;
        }
        let mut l = Lifter::new(fe, m, &pads);
        let Insn::Lifted(j) = l.get(site) else {
            continue;
        };
        if !matches!((j.exit.flow, j.exit.next), (Flow::Jump, Next::Dynamic(_))) {
            continue;
        }
        let Some(base) = base_of(&mut l, r.start, site) else {
            continue;
        };
        let Some(section) = m
            .sections
            .iter()
            .find(|s| s.kind == SectionKind::ReadOnly && base >= s.addr && base - s.addr < s.size)
        else {
            continue;
        };
        let Some(blocks) = decode(&mut l, r) else {
            stats.incomplete_sites += 1;
            continue;
        };
        if layout.functions.values().any(|o| {
            o.end > r.start
                && o.pcs().next().is_some_and(|p| p < r.end)
                && o.pcs()
                    .any(|pc| r.contains(&pc) && !blocks.contains_key(&pc))
        }) {
            stats.ambiguous += 1;
            continue;
        }
        let name = owner.name.clone();
        let mut targets = BTreeSet::new();
        for index in 0..256u64 {
            let Some(at) = base.checked_add(index * 4) else {
                break;
            };
            if section.size.saturating_sub(at - section.addr) < 4 || !immutable(at) {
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
            targets.insert(t);
        }
        if !targets.is_empty() {
            stats.tables += 1;
        }
        for t in targets {
            if layout.functions.contains_key(&t) || m.pads.iter().any(|p| p.addr == t) {
                continue;
            }
            let Some(mut o) = copy(&l, &blocks, &entries, t) else {
                continue;
            };
            o.name.clone_from(&name);
            layout.functions.insert(t, o);
            stats.owners.insert(t, r.start);
        }
    }
    stats
}
