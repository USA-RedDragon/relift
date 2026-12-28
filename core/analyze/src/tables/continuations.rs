//! Independent dispatch entries for relative tables without a proven extent.
mod register;
use super::{Answers, RUN_BACK, slice};
use crate::{EntryKind, Insn, Layout, Lifter, Outline, module_pads, successors};
pub use register::{register_continuations, register_continuations_for};
use relift_guest::{Frontend, Module, RootKind, SectionKind};
use relift_ir::interp::{self, Fault, GuestMemory, NoDevices, State};
use relift_ir::{Block, Flow, Next, Op};
use std::collections::{BTreeMap, BTreeSet};
use std::ops::Range;
use std::sync::Arc;

/// Coverage only. No candidate contributes a successor to a proof.
#[derive(Default, Debug)]
pub struct ContinuationStats {
    /// Unproved extents that supplied instruction starts.
    pub tables: usize,
    /// Functions with conflicting or incomplete instruction boundaries.
    pub ambiguous: usize,
    /// Unresolved jump sites skipped when a range could not be lifted in full.
    pub incomplete_sites: usize,
    /// New dispatch entries and their enclosing function addresses.
    pub owners: BTreeMap<u64, u64>,
    /// Source jumps and their private, unbounded register-table destinations.
    pub jumps: BTreeMap<u64, BTreeSet<u64>>,
}

struct Probe {
    tag: u8,
    loaded: bool,
    slot: Option<u64>,
    offset: i32,
}
impl GuestMemory for Probe {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        match buf.len() {
            1 if !self.loaded && self.slot.is_none() => {
                self.loaded = true;
                buf[0] = self.tag;
            }
            4 if self.slot.is_none() => {
                self.slot = Some(addr);
                buf.copy_from_slice(&self.offset.to_le_bytes());
            }
            _ => {
                return Err(Fault {
                    addr,
                    size: buf.len() as u32,
                    write: false,
                });
            }
        }
        Ok(())
    }
    fn write(&mut self, addr: u64, buf: &[u8]) -> Result<(), Fault> {
        Err(Fault {
            addr,
            size: buf.len() as u32,
            write: true,
        })
    }
}

fn relative(fe: &dyn Frontend, body: &[Arc<Block>]) -> Option<u64> {
    let blocks = slice(body);
    let run = |tag, offset| {
        let mut mem = Probe {
            tag,
            offset,
            loaded: false,
            slot: None,
        };
        let mut state = State::new(blocks.first()?.regs.len());
        let mut to = None;
        for b in &blocks {
            to = Some(
                interp::run_verified(b, &mut state, &mut mem, &mut Answers(fe), &mut NoDevices)
                    .ok()?
                    .next,
            );
        }
        Some((mem.slot?, to?, mem.loaded))
    };
    let (base, target, true) = run(0, 0)? else {
        return None;
    };
    if base != target
        || run(1, -4)? != (base.checked_add(4)?, base.checked_sub(4)?, true)
        || run(255, 7)? != (base.checked_add(1020)?, base.checked_add(7)?, true)
    {
        return None;
    }
    Some(base)
}

fn decode(l: &mut Lifter<'_>, range: &Range<u64>) -> Option<BTreeMap<u64, Arc<Block>>> {
    let mut pc = range.start;
    let mut blocks = BTreeMap::new();
    while pc < range.end {
        if !l.module.is_code(pc) {
            return None;
        }
        let Insn::Lifted(b) = l.get(pc) else {
            return None;
        };
        if b.len == 0 {
            return None;
        }
        blocks.insert(pc, b.clone());
        pc = pc.checked_add(u64::from(b.len))?;
    }
    (pc == range.end).then_some(blocks)
}
fn conflicts(o: &Outline, range: &Range<u64>, blocks: &BTreeMap<u64, Arc<Block>>) -> bool {
    if o.kind == EntryKind::AddressTaken
        && range.contains(&o.entry)
        && !blocks.contains_key(&o.entry)
    {
        return false;
    }
    o.pcs()
        .any(|pc| range.contains(&pc) && !blocks.contains_key(&pc))
}

fn table(fe: &dyn Frontend, blocks: &BTreeMap<u64, Arc<Block>>, site: u64) -> Option<u64> {
    let mut body = vec![blocks.get(&site)?.clone()];
    let mut next = site;
    for (&pc, b) in blocks.range(..site).rev().take(RUN_BACK) {
        if !matches!((b.exit.flow,b.exit.next),(Flow::Jump,Next::Const(n)) if n==next) {
            break;
        }
        next = pc;
        body.push(b.clone());
    }
    body.reverse();
    relative(fe, &body)
}
fn references(blocks: &BTreeMap<u64, Arc<Block>>) -> BTreeSet<u64> {
    blocks
        .values()
        .flat_map(|b| &b.insts)
        .filter_map(|i| match i.op {
            Op::Const(v) => u64::try_from(v.get()).ok(),
            _ => None,
        })
        .collect()
}

fn scan(
    m: &Module,
    base: u64,
    refs: &BTreeSet<u64>,
    blocks: &BTreeMap<u64, Arc<Block>>,
) -> BTreeSet<u64> {
    let mut out = BTreeSet::new();
    for k in 0..256u64 {
        let Some(at) = base.checked_add(k * 4) else {
            break;
        };
        let Some(end) = at.checked_add(4) else { break };
        if refs.range(base + 1..end).next().is_some()
            || !m.sections.iter().any(|s| {
                matches!(
                    s.kind,
                    SectionKind::ReadOnly | SectionKind::PackedReadOnly(_)
                ) && s.addr <= at
                    && s.addr.checked_add(s.size).is_some_and(|hi| end <= hi)
            })
        {
            break;
        }
        let Some(bytes) = m.bytes_at(at).and_then(|v| v.first_chunk::<4>()) else {
            break;
        };
        let Some(t) = base.checked_add_signed(i64::from(i32::from_le_bytes(*bytes))) else {
            break;
        };
        if !blocks.contains_key(&t) {
            break;
        }
        out.insert(t);
    }
    out
}
fn copy(
    l: &Lifter<'_>,
    blocks: &BTreeMap<u64, Arc<Block>>,
    entries: &BTreeSet<u64>,
    entry: u64,
) -> Option<Outline> {
    let mut insts = BTreeMap::new();
    let mut pads = BTreeSet::new();
    let mut stack = vec![entry];
    while let Some(pc) = stack.pop() {
        if insts.contains_key(&pc) {
            continue;
        }
        let i = Insn::Lifted(blocks.get(&pc)?.clone());
        stack.extend(successors(l.module, entries, entry, &i));
        for &pad in l.pads.get(&pc).into_iter().flatten() {
            if !entries.contains(&pad) {
                pads.insert(pad);
                stack.push(pad);
            }
        }
        insts.insert(pc, i);
    }
    Some(Outline::new(
        entry,
        EntryKind::Root(RootKind::Table),
        l.fe.granule(),
        &(insts, BTreeMap::new(), pads),
    ))
}

/// Register independent copies of code reached by unguarded byte-indexed
/// relative jumps. Supply exact, nonoverlapping function ranges. A copy has
/// no entry facts and follows only direct control flow and landing pads.
pub fn continuations(
    fe: &dyn Frontend,
    module: &Module,
    layout: &mut Layout,
    ranges: &[Range<u64>],
) -> ContinuationStats {
    continuations_for(fe, module, layout, ranges, &BTreeSet::new())
}

/// Also expose a known table's targets to the dispatcher when another root
/// reaches the same jump without a table. No root inherits another's edges.
pub fn continuations_for(
    fe: &dyn Frontend,
    module: &Module,
    layout: &mut Layout,
    ranges: &[Range<u64>],
    unresolved: &BTreeSet<u64>,
) -> ContinuationStats {
    let mut stats = ContinuationStats::default();
    let pads = module_pads(module);
    let entries = layout.functions.keys().copied().collect::<BTreeSet<_>>();
    let mut ranges = ranges.to_vec();
    ranges.sort_by_key(|r| r.start);
    let mut high = 0;
    for (n, range) in ranges.iter().enumerate() {
        let overlap = range.start < high || ranges.get(n + 1).is_some_and(|r| r.start < range.end);
        high = high.max(range.end);
        let Some(owner) = layout.functions.get(&range.start) else {
            continue;
        };
        let mut l = Lifter::new(fe, module, &pads);
        let mut sites = owner
            .pcs()
            .filter(|pc| {
                if !range.contains(pc)
                    || (owner.tables.contains_key(pc) && !unresolved.contains(pc))
                {
                    return false;
                }
                let Insn::Lifted(b) = l.get(*pc) else {
                    return false;
                };
                matches!((b.exit.flow, b.exit.next), (Flow::Jump, Next::Dynamic(_)))
            })
            .collect::<Vec<_>>();
        if sites.is_empty() {
            continue;
        }
        let Some(blocks) = decode(&mut l, range) else {
            stats.incomplete_sites += sites.len();
            stats.ambiguous += 1;
            continue;
        };
        if overlap
            || layout
                .functions
                .range(range.clone())
                .any(|(_, o)| conflicts(o, range, &blocks))
        {
            stats.ambiguous += 1;
            continue;
        }
        let name = owner.name.clone();
        let known = owner.tables.clone();
        let refs = references(&blocks);
        let mut seen = BTreeSet::new();
        while let Some(site) = sites.pop() {
            if !seen.insert(site) {
                continue;
            }
            let targets = if let Some(existing) = known.get(&site) {
                existing.iter().copied().collect()
            } else {
                let Some(base) = table(fe, &blocks, site) else {
                    continue;
                };
                let targets = scan(module, base, &refs, &blocks);
                if !targets.is_empty() {
                    stats.tables += 1;
                }
                targets
            };
            for t in targets {
                if layout.functions.contains_key(&t) || module.pads.iter().any(|p| p.addr == t) {
                    continue;
                }
                let Some(mut o) = copy(&l, &blocks, &entries, t) else {
                    continue;
                };
                o.name.clone_from(&name);
                sites.extend(o.pcs().filter(|pc| {
                    matches!(
                        (blocks[pc].exit.flow, blocks[pc].exit.next),
                        (Flow::Jump, Next::Dynamic(_))
                    )
                }));
                stats.owners.insert(t, range.start);
                layout.functions.insert(t, o);
            }
        }
    }
    stats
}
