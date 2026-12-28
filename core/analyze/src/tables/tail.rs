//! An index guarded against negative values may have its upper check
//! on each incoming path. Subtract the checked register from the index
//! and prove the difference constant modulo the index width. A back edge
//! must reproduce the entire affine difference, not just its constant.

use super::{Known, MAX_ENTRIES, RUN_BACK};
use crate::ranges::{const_of, eq_of, flag_target, low_of};
use relift_ir::{BinOp, Block, Flow, Next, Op, Reg, Value};
use std::collections::BTreeMap;
use std::sync::Arc;

fn predecessors(k: &Known<'_>, at: u64) -> Option<Vec<(u64, Arc<Block>)>> {
    if (k.external)(at) {
        return None;
    }
    let ps = (k.preds)(at);
    (!ps.is_empty()
        && ps
            .iter()
            .all(|(_, b)| b.exit.flow == Flow::Jump && !matches!(b.exit.next, Next::Dynamic(_))))
    .then_some(ps)
}

fn comparison(k: &Known<'_>, branch: &Block) -> Option<Arc<Block>> {
    if !matches!(branch.exit.next, Next::Select { taken, not_taken, .. } if taken != not_taken)
        || branch.insts.iter().any(|i| matches!(i.op, Op::Set(..)))
    {
        return None;
    }
    let ps = predecessors(k, branch.pc)?;
    let [(_, cmp)] = ps.as_slice() else {
        return None;
    };
    if !matches!(cmp.exit.next, Next::Const(_)) {
        return None;
    }
    let mut seen = Vec::new();
    for i in &cmp.insts {
        if let Op::Set(r, _) = i.op {
            if cmp.regs.width(r).bits() != 1 || seen.contains(&r) {
                return None;
            }
            seen.push(r);
        }
    }
    Some(cmp.clone())
}

fn borrows(cmp: &Block) -> impl Iterator<Item = (Reg, Reg, u32, u128)> + '_ {
    cmp.insts.iter().filter_map(|i| {
        let Op::Set(f, v) = i.op else { return None };
        let Op::Extract(d, n) = cmp.insts[v.index()].op else {
            return None;
        };
        let Op::Bin(BinOp::Sub, x, y) = cmp.insts[d.index()].op else {
            return None;
        };
        let Op::Concat(z, a) = cmp.insts[x.index()].op else {
            return None;
        };
        let (r, w) = low_of(cmp, a)?;
        let c = const_of(cmp, y)?;
        if u32::from(n) != w
            || cmp.width_of(a)?.bits() != w
            || const_of(cmp, z) != Some(0)
            || c >= 1u128 << w
        {
            return None;
        }
        Some((f, r, w, c))
    })
}

pub(super) fn compares_index(cmp: &Block, index: Reg) -> bool {
    borrows(cmp).any(|(_, r, _, _)| r == index)
}

/// Borrow from zero-extended x minus a constant, with an optional
/// equality flag allowing the equal case on the same edge.
pub(super) fn upper(cmp: &Block, branch: &Block, to: u64, bits: u32) -> Option<(Reg, u32, u128)> {
    for (f, r, w, c) in borrows(cmp) {
        if w < bits {
            continue;
        }
        if flag_target(branch, f, None) == Some(to) {
            return Some((r, w, c.checked_sub(1)?));
        }
        for j in &cmp.insts {
            if let Op::Set(g, u) = j.op
                && f != g
                && eq_of(cmp, u) == Some((r, w, c))
                && flag_target(branch, f, Some(g)) == Some(to)
            {
                return Some((r, w, c));
            }
        }
    }
    None
}

/// The last branch can still read a comparison across another branch,
/// even if the two are not adjacent in memory. Require a unique path,
/// no intervening writes, and a comparison covering the entire index.
pub(super) fn shared(
    k: &Known<'_>,
    branch: &Block,
    enter: u64,
    index: Reg,
    range: u64,
) -> Option<u64> {
    if !matches!(predecessors(k, enter)?.as_slice(), [(p, _)] if *p == branch.pc)
        || !matches!(branch.exit.next, Next::Select { taken, not_taken, .. } if taken != not_taken)
        || branch.insts.iter().any(|i| matches!(i.op, Op::Set(..)))
    {
        return None;
    }
    let ps = predecessors(k, branch.pc)?;
    let [(_, first)] = ps.as_slice() else {
        return None;
    };
    let cmp = comparison(k, first)?;
    let bits = u64::BITS - (range - 1).leading_zeros();
    let (r, _, high) = upper(&cmp, branch, enter, bits)?;
    (r == index).then_some(u64::try_from(high).ok()?.checked_add(1)?)
}

#[derive(Clone, Default, PartialEq)]
struct Difference {
    terms: BTreeMap<Reg, u128>,
    offset: u128,
    mask: u128,
}

impl Difference {
    fn add(&mut self, r: Reg, c: u128) {
        let v = self.terms.entry(r).or_default();
        *v = v.wrapping_add(c) & self.mask;
        if *v == 0 {
            self.terms.remove(&r);
        }
    }

    fn expand(&mut self, b: &Block, v: Value, c: u128) -> Option<()> {
        if b.width_of(v)?.mask() < self.mask {
            return None;
        }
        match b.insts[v.index()].op {
            Op::Get(r) => self.add(r, c),
            Op::Const(n) => {
                self.offset = self.offset.wrapping_add(n.get().wrapping_mul(c)) & self.mask
            }
            Op::Ext(_, x) | Op::Extract(x, 0) => self.expand(b, x, c)?,
            Op::Bin(op @ (BinOp::Add | BinOp::Sub), x, y) => {
                self.expand(b, x, c)?;
                self.expand(
                    b,
                    y,
                    if op == BinOp::Sub {
                        c.wrapping_neg()
                    } else {
                        c
                    },
                )?;
            }
            Op::Bin(BinOp::Xor, x, y) if low_of(b, x).is_some() && low_of(b, x) == low_of(b, y) => {
            }
            _ => return None,
        }
        Some(())
    }

    fn before(&mut self, b: &Block) -> Option<()> {
        let mut writes = Vec::new();
        for i in &b.insts {
            match i.op {
                Op::Set(r, v) => {
                    if writes.iter().any(|&(s, _)| s == r) {
                        return None;
                    }
                    writes.push((r, v));
                }
                Op::Get(r) if writes.iter().any(|&(s, _)| s == r) => return None,
                _ => {}
            }
        }
        let mut pending = Vec::new();
        for (r, v) in writes {
            if let Some(c) = self.terms.remove(&r) {
                pending.push((v, c));
            }
        }
        for (v, c) in pending {
            self.expand(b, v, c)?;
        }
        Some(())
    }

    fn constant(self, k: &Known<'_>, at: u64) -> Option<u128> {
        let mut seen = BTreeMap::new();
        let mut work = vec![(at, self)];
        let mut result = None;
        while let Some((pc, d)) = work.pop() {
            if d.terms.is_empty() {
                if result.replace(d.offset).is_some_and(|old| old != d.offset) {
                    return None;
                }
                continue;
            }
            if let Some(old) = seen.get(&pc) {
                if old != &d {
                    return None;
                }
                continue;
            }
            if seen.len() >= RUN_BACK {
                return None;
            }
            for (a, b) in predecessors(k, pc)? {
                let mut prev = d.clone();
                prev.before(&b)?;
                work.push((a, prev));
            }
            seen.insert(pc, d);
        }
        result
    }
}

pub(super) fn count(
    k: &Known<'_>,
    branch: &Block,
    enter: u64,
    r: Reg,
    max: Option<u128>,
) -> Option<u64> {
    if !matches!(predecessors(k, enter)?.as_slice(), [(p, _)] if *p == branch.pc) {
        return None;
    }
    let test = comparison(k, branch)?;
    let bits = test.insts.iter().find_map(|i| {
        let Op::Set(f, v) = i.op else { return None };
        let Op::Extract(x, n) = test.insts[v.index()].op else {
            return None;
        };
        let Op::Bin(BinOp::And, a, b) = test.insts[x.index()].op else {
            return None;
        };
        let bits = u32::from(n) + 1;
        (bits > 1
            && bits <= 64
            && low_of(&test, a) == Some((r, bits))
            && low_of(&test, b) == Some((r, bits))
            && flag_target(branch, f, None)? != enter)
            .then_some(bits)
    })?;
    let mask = (1u128 << bits) - 1;
    if max.unwrap_or(branch.regs.width(r).mask()) > mask {
        return None;
    }
    let mut bound = 0;
    for (_, mut b) in predecessors(k, test.pc)? {
        let mut d = Difference {
            mask,
            ..Default::default()
        };
        d.add(r, 1);
        let mut to = test.pc;
        for _ in 0..RUN_BACK {
            if !matches!(b.exit.next, Next::Const(_)) {
                break;
            }
            d.before(&b)?;
            to = b.pc;
            let ps = predecessors(k, to)?;
            let [(_, p)] = ps.as_slice() else { return None };
            b = p.clone();
        }
        let cmp = comparison(k, &b)?;
        let (counter, _, upper) = upper(&cmp, &b, to, bits)?;
        d.add(counter, mask);
        let delta = d.constant(k, cmp.pc)?;
        if delta <= mask / 2 || upper > mask {
            return None;
        }
        let high = (upper + delta) & mask;
        if high > mask / 2 {
            return None;
        }
        bound = bound.max(high + 1);
    }
    u64::try_from(bound).ok().filter(|&n| n <= MAX_ENTRIES)
}
/// An intervening branch can hide an earlier unsigned check. The full
/// index must fit the compared width and remain unchanged on every path.
pub(super) fn guarded(k: &Known<'_>, at: u64, index: Reg) -> Option<u64> {
    let max = *(k.bounds)(at).get(&index)?;
    let bits = (u128::BITS - max.leading_zeros()).max(1);
    let mut pending = vec![at];
    let mut seen = std::collections::BTreeSet::new();
    let mut largest = 0;
    while let Some(to) = pending.pop() {
        if !seen.insert(to) {
            continue;
        }
        for (pc, b) in predecessors(k, to)? {
            if super::writes(&b, index) {
                return None;
            }
            if let Some(cmp) = comparison(k, &b)
                && let Some((source, _, high)) = upper(&cmp, &b, to, bits)
                && source == index
            {
                largest = largest.max(u64::try_from(high).ok()?.checked_add(1)?);
            } else {
                pending.push(pc);
            }
        }
    }
    (largest > 0 && largest <= MAX_ENTRIES).then_some(largest)
}

/// Prove that every path into the comparison sets the index to precisely
/// the compared low bits. A cycle preserves this obligation until a write
/// discharges it; changing either register invalidates the relation.
pub(super) fn copied(k: &Known<'_>, branch: &Block, to: u64, index: Reg) -> Option<u64> {
    let cmp = comparison(k, branch)?;
    let (source, bits, high) = upper(&cmp, branch, to, 1)?;
    if source == index || !matches!(bits, 8 | 16 | 32) || high >= u128::from(MAX_ENTRIES) {
        return None;
    }
    let mut work = vec![cmp.pc];
    let mut seen = std::collections::BTreeSet::new();
    let mut defined = false;
    while let Some(at) = work.pop() {
        if !seen.insert(at) {
            continue;
        }
        let preds = (k.preds)(at);
        if (k.external)(at) || preds.is_empty() {
            return None;
        }
        for (pc, b) in preds {
            if b.exit.flow != Flow::Jump || super::writes(&b, source) {
                return None;
            }
            let mut defs = b.insts.iter().filter_map(|i| match i.op {
                Op::Set(r, v) if r == index => Some(v),
                _ => None,
            });
            if let Some(v) = defs.next() {
                if defs.next().is_some() || low_of(&b, v) != Some((source, bits)) {
                    return None;
                }
                defined = true;
            } else {
                work.push(pc);
            }
        }
    }
    defined.then_some(high as u64 + 1)
}
/// Each incoming edge must independently bound the unchanged index. A
/// branch testing a different value need not be the guarding branch.
/// Stop at another join, an index definition, or a cycle without a proof.
pub(super) fn joined(k: &Known<'_>, at: u64, index: Reg, range: u64) -> Option<u64> {
    let paths = predecessors(k, at)?;
    if paths.len() < 2 {
        return None;
    }
    let mut largest = 0;
    for (_, mut b) in paths {
        let mut to = at;
        let mut left = RUN_BACK;
        loop {
            if left == 0 || super::writes(&b, index) {
                return None;
            }
            left -= 1;
            if matches!(b.exit.next, Next::Select { .. })
                && let Some(bound) =
                    copied(k, &b, to, index).or_else(|| shared(k, &b, to, index, range))
            {
                largest = largest.max(bound);
                break;
            }
            to = b.pc;
            let ps = predecessors(k, to)?;
            let [(_, prev)] = ps.as_slice() else {
                return None;
            };
            b = prev.clone();
        }
    }
    Some(largest)
}

/// Track one register through a unique chain of copies and constant offsets.
/// An opposing unsigned guard must exclude underflow before subtraction.
pub(super) fn shifted(k: &Known<'_>, mut at: u64, mut index: Reg) -> Option<std::ops::Range<u64>> {
    let mut seen = std::collections::BTreeSet::new();
    let mut width = None;
    let mut offsets = Vec::new();
    let mut high = None;
    let mut low = 0;
    while seen.insert(at) {
        let ps = predecessors(k, at)?;
        let [(pc, b)] = ps.as_slice() else {
            return None;
        };
        if let Some(cmp) = comparison(k, b)
            && let Some(bits) = width
        {
            let Next::Select {
                taken, not_taken, ..
            } = b.exit.next
            else {
                return None;
            };
            let other = if taken == at { not_taken } else { taken };
            if let Some((r, w, n)) = upper(&cmp, b, at, bits)
                && r == index
                && w == bits
            {
                high = Some(high.map_or(n, |h: u128| h.min(n)));
            }
            if let Some((r, w, n)) = upper(&cmp, b, other, bits)
                && r == index
                && w == bits
            {
                low = low.max(n.checked_add(1)?);
            }
            if let Some(mut hi) = high {
                let mut lo = low;
                let mut underflow = false;
                for &delta in offsets.iter().rev() {
                    hi = hi.checked_add_signed(delta)?;
                    if hi >= 1u128 << bits {
                        return None;
                    }
                    let Some(min) = lo.checked_add_signed(delta) else {
                        underflow = true;
                        break;
                    };
                    lo = min;
                }
                if !underflow {
                    return (lo <= hi && hi < u128::from(MAX_ENTRIES))
                        .then_some(lo as u64..hi as u64 + 1);
                }
            }
        }
        let mut defs = b.insts.iter().filter_map(|i| match i.op {
            Op::Set(r, v) if r == index => Some(v),
            _ => None,
        });
        if let Some(mut v) = defs.next() {
            if high.is_some()
                || low != 0
                || defs.next().is_some()
                || !matches!(b.exit.next, Next::Const(_))
            {
                return None;
            }
            while let Op::Ext(relift_ir::ExtKind::Zero, x) = b.insts[v.index()].op {
                v = x;
            }
            let bits = b.width_of(v)?.bits();
            if bits > 64 || width.is_some_and(|w| w != bits) {
                return None;
            }
            width = Some(bits);
            if let Op::Bin(op @ (BinOp::Add | BinOp::Sub), x, y) = b.insts[v.index()].op {
                let n = i128::try_from(const_of(b, y)?).ok()?;
                offsets.push(if op == BinOp::Add { n } else { -n });
                v = x;
            }
            let (r, w) = low_of(b, v)?;
            if w != bits
                || b.insts
                    .iter()
                    .any(|i| matches!(i.op,Op::Set(d,_) if d==r && d!=index))
            {
                return None;
            }
            index = r;
        }
        at = *pc;
    }
    None
}
