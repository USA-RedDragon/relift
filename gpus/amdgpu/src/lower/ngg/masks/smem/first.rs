//! One Wave64 group, one 512-byte LDS allocation and one publication barrier.
//! `ngg::cull::publication` requires full LGKM drains (S_WAITCNT bits 13:8)
//! for DS, not VM drains. As in `ngg::cull::payload::simulate`, plain B32
//! uses ADDR plus the byte immediate, not the ADDTID M0 addressing mode.

use super::super::active;
use super::{
    Frozen, Inst, Memory, NggMaskInput, NggMaskProof, Proof, Queue, Reply, Request, Word, offen,
    walk,
};
use crate::Isa;
use crate::cfg::Graph;
use std::collections::BTreeMap;

/// Dense instruction index and issuing Wave64 lane within this group.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Site {
    pub node: usize,
    pub wave: u32,
    pub lane: usize,
}

/// A retired read and the unique issued store that supplies it. Waits are
/// dense nodes on the writer's and reader's respective paths.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Read {
    pub writer: Site,
    pub write_wait: usize,
    pub barrier: usize,
    pub reader: Site,
    pub read_wait: usize,
    pub byte: u32,
    pub value: u32,
    pub dst: u8,
}

/// Conditional endpoint facts. Reads are grouped by wave, then issue and lane.
pub struct Group {
    pub waves: Vec<NggMaskProof>,
    pub reads: Vec<Read>,
}

#[derive(Clone, Copy)]
struct Store {
    site: Site,
    value: u32,
    wait: usize,
}

struct Shared<'a, F> {
    barrier: usize,
    words: BTreeMap<u32, Store>,
    reads: Vec<Read>,
    memory: Memory<'a, F>,
}

#[derive(Default)]
struct Pending {
    writes: Vec<(u32, Site, u32)>,
    reads: Vec<(u32, Site, u8, Store)>,
}

impl Pending {
    fn finish(&self) -> Proof<()> {
        if !self.writes.is_empty() {
            return Err("NGG LDS unwaited write");
        }
        if !self.reads.is_empty() {
            return Err("NGG LDS unwaited read");
        }

        Ok(())
    }
}

impl<F: FnMut(&Request) -> Reply> Shared<'_, F> {
    fn issue(
        &self,
        state: &NggMaskProof,
        i: &Inst,
        node: usize,
        pending: &mut Pending,
    ) -> Proof<()> {
        let write = match i.name() {
            "DS_WRITE_B32" if node < self.barrier => true,
            "DS_READ_B32" if node > self.barrier => false,
            "DS_WRITE_B32" => return Err("NGG LDS write after barrier"),
            "DS_READ_B32" => return Err("NGG LDS read before barrier"),
            _ => return Err("NGG LDS operation"),
        };
        let [addr, data, extra, dst] = i.raw[1].to_le_bytes();
        if i.field("GDS") != Some(0)
            || i.raw[0] & 0x10000 != 0
            || extra != 0
            || (write && dst != 0)
            || (!write && data != 0)
        {
            return Err("NGG LDS controls");
        }
        for lane in active(state.exec()) {
            let site = Site {
                node,
                wave: state.wave_index,
                lane,
            };
            let bits = |r: u8| state.vector[usize::from(r)][lane].ready()?.bits();
            let byte = bits(addr)?
                .checked_add(i.raw[0] & 0xffff)
                .filter(|b| *b <= 508 && *b & 3 == 0)
                .ok_or("NGG LDS address")?;
            if write {
                pending.writes.push((byte, site, bits(data)?));
            } else {
                if state.vector[usize::from(dst)][lane] == Word::PendingVm {
                    return Err("NGG LDS pending VM destination");
                }
                let store = *self.words.get(&byte).ok_or("NGG LDS missing writer")?;
                pending.reads.push((byte, site, dst, store));
            }
        }
        Ok(())
    }

    fn retire(
        &mut self,
        state: &mut NggMaskProof,
        node: usize,
        pending: &mut Pending,
    ) -> Proof<()> {
        for (byte, site, value) in pending.writes.drain(..) {
            let store = Store {
                site,
                value,
                wait: node,
            };
            if self.words.insert(byte, store).is_some() {
                return Err("NGG LDS conflicting writers");
            }
        }
        for (byte, reader, dst, store) in pending.reads.drain(..) {
            state.vector[usize::from(dst)][reader.lane] = Word::Known(store.value);
            self.reads.push(Read {
                writer: store.site,
                write_wait: store.wait,
                barrier: self.barrier,
                reader,
                read_wait: node,
                byte,
                value: store.value,
                dst,
            });
        }

        Ok(())
    }

    fn phase(
        &mut self,
        words: &[u32],
        input: NggMaskInput<'_>,
        mut resume: Option<NggMaskProof>,
        queue: &mut Queue,
    ) -> Proof<NggMaskProof> {
        let mut pending = Pending::default();
        let result = walk(words, input, |state, i| {
            let node = *state.path.last().ok_or("NGG LDS issue path")?;
            if let Some(prefix) = resume.take() {
                if node != self.barrier
                    || i.name() != "S_BARRIER"
                    || prefix.path.last() != Some(&node)
                {
                    return Err("NGG LDS barrier mismatch");
                }
                *state = prefix;
                return Ok(());
            }
            if i.name() == "S_WAITCNT" {
                self.memory.step(state, i, queue)?;
                if i.raw[0] & 0x3f00 == 0 {
                    self.retire(state, node, &mut pending)?;
                }
                return Ok(());
            }
            if !pending.reads.is_empty() {
                return Err("NGG LDS unwaited read");
            }
            if i.encoding().name == "ENC_DS" {
                self.issue(state, i, node, &mut pending)
            } else {
                self.memory.step(state, i, queue)
            }
        })?;
        if resume.is_some() {
            return Err("NGG LDS barrier mismatch");
        }
        pending.finish()?;
        Ok(result)
    }
}

/// Optional answers for raw, indexed and formatted reads in the same frozen view as SMEM.
pub type VectorRead<'a> = dyn FnMut(&offen::Request) -> offen::Reply + 'a;

/// Same owner and entry obligations as `super::prove`. The owner also proves
/// that these are all waves of one group with one private 512-byte LDS block.
/// No initial contents are assumed. Each reached dword has a single writer.
/// Require a complete LGKM drain before the barrier and before the next data
/// operation after each read. VM and scalar loads remain pending across the
/// barrier until their own counter drains. No callback supplies LDS values.
pub fn prove<'a>(
    words: &[u32],
    waves: &[NggMaskInput<'_>],
    frozen: Frozen,
    vm: Option<&'a mut VectorRead<'a>>,
    answer: impl FnMut(&Request) -> Reply,
) -> Proof<Group> {
    if frozen.epoch == 0 || frozen.version == 0 {
        return Err("NGG SMEM missing snapshot");
    }
    if !(1..=2).contains(&waves.len())
        || waves.iter().enumerate().any(|(index, w)| {
            w.start != 0
                || w.end != waves[0].end
                || w.wave_index as usize != index
                || w.wave_count as usize != waves.len()
        })
    {
        return Err("NGG LDS wave set");
    }
    let graph = Graph::decode(Isa::Ps5, words).map_err(|_| "NGG mask graph")?;
    let mut barriers = graph
        .nodes
        .iter()
        .enumerate()
        .filter(|(_, n)| n.word < waves[0].end && n.inst.name() == "S_BARRIER");
    let (barrier, sync) = barriers.next().ok_or("NGG LDS missing barrier")?;
    if barriers.next().is_some() || sync.inst.raw[0] & 0xffff != 0 {
        return Err("NGG LDS barrier shape");
    }
    let mut shared = Shared {
        barrier,
        words: BTreeMap::new(),
        reads: Vec::new(),
        memory: Memory {
            frozen,
            answer,
            vm,
            extended: true,
            seen: BTreeMap::new(),
        },
    };
    let mut prefixes = Vec::new();
    for &wave in waves {
        let mut queue = Queue::default();
        let prefix = shared.phase(
            words,
            NggMaskInput {
                end: sync.word,
                ..wave
            },
            None,
            &mut queue,
        )?;
        prefixes.push((prefix, queue));
    }
    let mut proofs = Vec::new();
    for (&wave, (prefix, mut queue)) in waves.iter().zip(prefixes) {
        let proof = shared.phase(
            words,
            NggMaskInput {
                start: sync.word,
                ..wave
            },
            Some(prefix),
            &mut queue,
        )?;
        queue.finish()?;
        proofs.push(proof);
    }
    Ok(Group {
        waves: proofs,
        reads: shared.reads,
    })
}
