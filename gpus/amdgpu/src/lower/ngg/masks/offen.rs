//! Raw and formatted buffer reads on a supplied Wave64 path. No guest access.

mod index;

use super::{Inst, NggMaskInput, NggMaskProof, Proof, Word, active, smem};
use index::{Access, Window};
use smem::Frozen;
use std::collections::BTreeMap;
use std::sync::Arc;

/// One aligned little-endian dword. Path ends at the dense issuing node.
/// `base` is the SGPR number of the actual four-word `source`. `dst` and
/// `vaddr` are VGPR numbers. `index` and `offset` are the unmodified operands
/// (offset zero if absent). `component` counts aligned source words, not
/// converted channels. The caller must authorize the entire aligned word.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Request {
    pub frozen: Frozen,
    pub wave_index: u32,
    pub wave_count: u32,
    pub path: Arc<[usize]>,
    pub exec: u64,
    pub base: usize,
    pub source: [u32; 4],
    pub dst: usize,
    pub width: usize,
    pub vaddr: usize,
    pub immediate: u32,
    pub lane: usize,
    pub index: Option<u32>,
    pub offset: u32,
    pub component: usize,
    pub address: u64,
}

/// Echo the exact request with the immutable copied word, or refuse.
pub enum Reply {
    Exact(Request, u32),
    Missing,
    Refused(&'static str),
}

pub(super) type OrderedRead<'a> = dyn FnMut(&Request) -> Reply + 'a;

pub(super) const UNWAITED: &str = "NGG OFFEN unwaited";
const OVERLAP: &str = "NGG OFFEN destination overlap";

/// Same entry, owner and lifetime requirements as [`smem::prove`]. Both
/// callbacks answer from one frozen snapshot, including overlapping words in
/// different waves. Failure discards the whole group. The caller separately
/// proves descriptor provenance. This proof neither pins nor reads memory.
pub fn prove(
    words: &[u32],
    waves: &[NggMaskInput<'_>],
    frozen: Frozen,
    scalar: impl FnMut(&smem::Request) -> smem::Reply,
    mut vector: impl FnMut(&Request) -> Reply,
) -> Proof<Vec<NggMaskProof>> {
    smem::prove_with_vm(words, waves, frozen, scalar, Some(&mut vector), false)
}

/// As [`prove`], additionally admitting indexed raw and formatted reads.
/// Refuse an answer unless the full aligned word belongs to the snapshot.
pub fn prove_indexed(
    words: &[u32],
    waves: &[NggMaskInput<'_>],
    frozen: Frozen,
    scalar: impl FnMut(&smem::Request) -> smem::Reply,
    mut vector: impl FnMut(&Request) -> Reply,
) -> Proof<Vec<NggMaskProof>> {
    smem::prove_with_vm(words, waves, frozen, scalar, Some(&mut vector), true)
}

fn validate(q: &Request, reply: Reply, seen: &mut BTreeMap<u64, u32>) -> Proof<u32> {
    let (key, word) = match reply {
        Reply::Missing => return Err("NGG OFFEN missing answer"),
        Reply::Refused(reason) => return Err(reason),
        Reply::Exact(key, word) => (key, word),
    };
    if key.frozen != q.frozen {
        return Err("NGG OFFEN stale answer");
    }
    if key != *q {
        return Err("NGG OFFEN answer mismatch");
    }
    if seen.insert(q.address, word).is_some_and(|old| old != word) {
        return Err("NGG OFFEN inconsistent snapshot");
    }
    Ok(word)
}

#[derive(Default)]
pub(super) struct PendingVmem {
    writes: Vec<(usize, usize, u32)>,
}

impl PendingVmem {
    pub(super) fn issue(
        &mut self,
        state: &mut NggMaskProof,
        i: &Inst,
        frozen: Frozen,
        seen: &mut BTreeMap<u64, u32>,
        read: &mut OrderedRead<'_>,
        extended: bool,
    ) -> Proof<()> {
        let access = Access::decode(i, extended)?;
        let width = access.width;
        let x = i.raw[0];
        let y = i.raw[1];
        let dst = (y >> 8 & 255) as usize;
        let base = (y >> 16 & 31) as usize * 4;
        if dst + width > 256 || base + 4 > 108 {
            return Err("NGG OFFEN registers");
        }
        let exec = state.exec();
        if exec == 0 {
            return Ok(());
        }
        let mut source = [0; 4];
        for (k, word) in source.iter_mut().enumerate() {
            *word = state.scalar[base + k].ready()?.bits()?;
        }
        let window = Window::linear(source, &access, extended)?;
        let immediate = x & 4095;
        let vaddr = (y & 255) as usize;
        let mut lanes = Vec::new();
        for lane in active(exec) {
            let operand = |r: usize| state.vector[r][lane].ready()?.bits();
            let index = access.indexed.then(|| operand(vaddr)).transpose()?;
            let offset = if access.offset {
                operand(vaddr + usize::from(access.indexed))?
            } else {
                0
            };
            let plan = window.plan(index.unwrap_or(0), offset, immediate, width)?;
            if state.vector[dst..dst + width]
                .iter()
                .any(|v| v[lane] == Word::PendingVm)
            {
                return Err(OVERLAP);
            }
            lanes.push((lane, index, offset, plan));
        }
        let path: Arc<[usize]> = state.path().into();
        let first = self.writes.len();
        for (lane, index, offset, plan) in lanes {
            let mut words = [0; 4];
            for (component, slot) in plan.addresses.into_iter().enumerate() {
                if let Some(address) = slot {
                    let q = Request {
                        frozen,
                        wave_index: state.wave_index,
                        wave_count: state.wave_count,
                        path: Arc::clone(&path),
                        exec,
                        base,
                        source,
                        dst,
                        width,
                        vaddr,
                        immediate,
                        lane,
                        index,
                        offset,
                        component,
                        address,
                    };
                    words[component] = validate(&q, read(&q), seen)?;
                }
            }
            for (component, value) in window
                .values(&plan, words)
                .into_iter()
                .take(width)
                .enumerate()
            {
                self.writes.push((dst + component, lane, value));
            }
        }
        for &(dst, lane, _) in &self.writes[first..] {
            state.vector[dst][lane] = Word::PendingVm;
        }
        Ok(())
    }

    pub(super) fn check(&self, state: &NggMaskProof) -> Proof<()> {
        if self
            .writes
            .iter()
            .any(|&(r, lane, _)| state.vector[r][lane] != Word::PendingVm)
        {
            return Err(OVERLAP);
        }
        Ok(())
    }

    pub(super) fn retire(&mut self, state: &mut NggMaskProof) {
        for (r, lane, word) in self.writes.drain(..) {
            state.vector[r][lane] = Word::Known(word);
        }
    }

    pub(super) fn finish(&self) -> Proof<()> {
        self.writes.is_empty().then_some(()).ok_or(UNWAITED)
    }
}
