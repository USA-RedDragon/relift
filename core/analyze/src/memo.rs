//! Reusable call proofs for one immutable module and frontend.
//!
//! A walk observes the group-local proof map, including negative lookups
//! and active recursive calls. Record that read set, not the whole map.
//! A nested walk temporarily binds its own target to the recursion marker;
//! the enclosing walk sees the lookup before that binding, not the marker.
//! A hit must pass its read set up just as an actual walk would. The step
//! budget is local to each walk, so even an exhausted walk replays exactly.

use std::collections::HashMap;
use std::sync::{Arc, Mutex, OnceLock};

use relift_ir::{Block, Op, Reg};

use super::keeps::Proof;
use super::{PcHash, SHARDS};

type Local = HashMap<u64, Proof, PcHash>;
type Reads = HashMap<u64, Option<Proof>, PcHash>;

/// Only caching stops at these bounds; the proof always runs to completion.
const READS: usize = 128;
const BYTES: usize = 4 * 1024 * 1024 / SHARDS;

#[derive(Default)]
pub(super) struct Trace(Option<Reads>);

impl Trace {
    pub(super) fn start() -> Self {
        Self(Some(Reads::default()))
    }

    pub(super) fn read(&mut self, target: u64, value: Option<&Proof>) {
        if let Some(reads) = &mut self.0 {
            if reads.len() >= READS {
                self.0 = None;
            } else {
                reads.entry(target).or_insert_with(|| value.cloned());
            }
        }
    }

    fn include(&mut self, reads: &Reads) {
        if self.0.is_some() {
            for (&target, value) in reads {
                self.read(target, value.as_ref());
            }
        }
    }
}

struct Saved {
    regs: Box<[Reg]>,
    reads: Reads,
    result: Proof,
}

impl Saved {
    fn bytes(&self) -> usize {
        let proof = |p: &Proof| (p.kept.capacity() + p.clobbered.capacity()) * size_of::<Reg>();
        size_of::<Self>()
            + size_of_val(&*self.regs)
            + proof(&self.result)
            + self.reads.capacity() * size_of::<(u64, Option<Proof>)>()
            + self.reads.values().flatten().map(proof).sum::<usize>()
    }
}

#[derive(Default)]
struct Shard {
    /// Keep the proof seeing only absent callees separate from one
    /// observing a local proof or recursion marker. Both still need
    /// their full read set checked on every hit.
    items: HashMap<(u64, u32, bool), Saved>,
    bytes: usize,
}

/// A collision evicts only the saved instruction. The direct map bounds
/// both the number of blocks and lookup work, independent of image size.
const SLOTS: usize = 32 * 1024;

/// The last field counts reuse. Halve it on a collision so that a
/// one-off visit leaves a hot block in place but a new working set
/// can replace even a saturated counter after eight such misses.
type Slot = Mutex<Option<(u64, Arc<Block>, u8)>>;

pub(super) struct Memo {
    proofs: [Mutex<Shard>; SHARDS],
    blocks: OnceLock<Vec<Slot>>,
}

impl Memo {
    pub(super) fn new() -> Self {
        Self {
            proofs: std::array::from_fn(|_| Mutex::default()),
            blocks: OnceLock::new(),
        }
    }

    fn shard(&self, target: u64) -> std::sync::MutexGuard<'_, Shard> {
        let i = target.wrapping_mul(0x9e37_79b9_7f4a_7c15) >> (64 - SHARDS.ilog2());
        self.proofs[i as usize]
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
    }

    /// Proof walks repeatedly lift the same callees across groups. Share
    /// successful lifts, not group-local facts. Never hold a lock over a
    /// lift or keep a block with unbounded auxiliary allocations.
    pub(super) fn block(&self, pc: u64, lift: impl FnOnce() -> super::Insn) -> super::Insn {
        let slots = self
            .blocks
            .get_or_init(|| (0..SLOTS).map(|_| Mutex::default()).collect());
        let index = pc.wrapping_mul(0x9e37_79b9_7f4a_7c15) >> (64 - SLOTS.ilog2());
        let lock = || {
            slots[index as usize]
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner)
        };
        {
            let mut slot = lock();
            if let Some((key, block, credit)) = &mut *slot {
                if *key == pc {
                    *credit = credit.saturating_add(1);
                    return super::Insn::Lifted(block.clone());
                }
                if *credit != 0 {
                    *credit >>= 1;
                    drop(slot);
                    return lift();
                }
            }
        }
        let insn = lift();
        if let super::Insn::Lifted(block) = &insn
            && block.insts.capacity() <= 64
            && !block
                .insts
                .iter()
                .any(|i| matches!(i.op, Op::Intrinsic(_) | Op::Permute(_)))
        {
            let old = lock().replace((pc, block.clone(), 0));
            drop(old);
        }
        insn
    }

    pub(super) fn replay(
        &self,
        key: (u64, u32),
        regs: &[Reg],
        local: &Local,
        parent: &mut Trace,
    ) -> Option<Proof> {
        let shard = self.shard(key.0);
        let saved = [false, true]
            .into_iter()
            .filter_map(|bound| shard.items.get(&(key.0, key.1, bound)))
            .find(|saved| {
                &*saved.regs == regs && saved.reads.iter().all(|(t, v)| local.get(t) == v.as_ref())
            })?;
        parent.include(&saved.reads);
        Some(saved.result.clone())
    }

    pub(super) fn record(
        &self,
        key: (u64, u32),
        regs: &[Reg],
        result: &Proof,
        trace: Trace,
        parent: &mut Trace,
    ) {
        let Some(mut reads) = trace.0 else {
            parent.0 = None;
            return;
        };
        reads.remove(&key.0);
        parent.include(&reads);
        let key = (key.0, key.1, reads.values().any(Option::is_some));
        let saved = Saved {
            regs: regs.into(),
            reads,
            result: result.clone(),
        };
        let bytes = saved.bytes();
        if bytes > BYTES {
            return;
        }
        let mut shard = self.shard(key.0);
        if let Some(old) = shard.items.remove(&key) {
            shard.bytes -= old.bytes();
        }
        if shard.bytes + bytes > BYTES {
            shard.items.clear();
            shard.bytes = 0;
        }
        shard.bytes += bytes;
        shard.items.insert(key, saved);
    }
}
