//! Reached scalar reads in an explicitly supplied Wave64 group. No guest access.

use super::{Inst, NggMaskInput, NggMaskProof, Proof, Word, offen, walk};
use crate::lower::tx::NULL;
use std::collections::BTreeMap;

pub mod first;

/// The owner binds this pair to one immutable program, launch and memory view.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Frozen {
    pub epoch: u64,
    pub version: u64,
}

/// Path includes the issuing dense node. `source` contains the words at SGPR
/// `base` (pointer pair or complete V#); `offset` holds register and value,
/// or None for NULL. Address and size are in bytes.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Request {
    pub frozen: Frozen,
    pub wave_index: u32,
    pub wave_count: u32,
    pub path: Vec<usize>,
    pub node: usize,
    pub exec: u64,
    pub dst: usize,
    pub base: usize,
    pub source: Vec<u32>,
    pub offset: Option<(u32, u32)>,
    pub immediate: i32,
    pub address: u64,
    pub bytes: usize,
}

/// Echo the original key and copied little-endian dwords, never device view data.
pub enum Reply {
    Exact(Request, Vec<u32>),
    Missing,
    Refused(&'static str),
}

pub(super) const UNWAITED: &str = "NGG SMEM unwaited";
const OVERLAP: &str = "NGG SMEM destination overlap";
const WRAP: &str = "NGG SMEM address wrap";
const LIMIT: u64 = 1 << 48;

fn ready(word: Word) -> Proof<u32> {
    match word {
        Word::Pending => Err(UNWAITED),
        Word::Known(v) => Ok(v),
        _ => Err("NGG SMEM undefined source"),
    }
}

fn address(source: &[u32], offset: i64, bytes: usize) -> Proof<u64> {
    let offset = u64::try_from(offset).map_err(|_| "NGG SMEM negative offset")?;
    let lo = source[0];
    let hi = source[1];
    if lo & 3 != 0 || offset & 3 != 0 {
        return Err("NGG SMEM alignment");
    }
    let end = offset + bytes as u64;
    let base = u64::from(lo) | u64::from(hi) << 32;
    let base = if source.len() == 4 {
        if hi >> 30 != 0 || source[3] & 0xfff80000 != 0x30000000 {
            return Err("NGG SMEM descriptor controls");
        }
        let stride = (hi >> 16).max(1);
        let extent = u64::from(source[2]) * u64::from(stride);
        if end > extent {
            return Err("NGG SMEM buffer out of range");
        }
        let base = base & (LIMIT - 1);
        if base + extent > LIMIT {
            return Err(WRAP);
        }
        base
    } else {
        base
    };
    if base >= LIMIT || base + end > LIMIT {
        return Err(WRAP);
    }
    Ok(base + offset)
}

fn request(state: &NggMaskProof, i: &Inst, frozen: Frozen) -> Proof<Request> {
    let field = |name| i.field(name).ok_or("NGG SMEM encoding");
    let op = field("OP")?;
    if !matches!(op, 0..=4 | 8..=12) || i.raw[0] & 0x3e000 != 0 || i.raw[1] & 0x01e00000 != 0 {
        return Err("NGG SMEM controls");
    }
    let count = 1usize << (op & 7);
    let dst = field("SDATA")? as usize;
    if dst + count > 108 || !dst.is_multiple_of(count.min(4)) {
        return Err("NGG SMEM destination");
    }
    if state.scalar[dst..dst + count].contains(&Word::Pending) {
        return Err(OVERLAP);
    }
    let base = 2 * field("SBASE")? as usize;
    let width = if op < 8 { 2 } else { 4 };
    if base + width > 108 || !base.is_multiple_of(width) {
        return Err("NGG SMEM base");
    }
    let source = state.scalar[base..base + width]
        .iter()
        .copied()
        .map(ready)
        .collect::<Proof<Vec<_>>>()?;
    let offset = match field("SOFFSET")? {
        NULL => None,
        s @ 0..=107 => Some((s, ready(state.scalar[s as usize])?)),
        _ => return Err("NGG SMEM offset source"),
    };
    let immediate = (field("OFFSET")? << 11) as i32 >> 11;
    let delta = i64::from(immediate) + i64::from(offset.map_or(0, |(_, v)| v));
    let bytes = count * 4;
    let address = address(&source, delta, bytes)?;
    Ok(Request {
        frozen,
        wave_index: state.wave_index,
        wave_count: state.wave_count,
        node: *state.path.last().ok_or("NGG SMEM issue path")?,
        path: state.path.clone(),
        exec: state.exec(),
        dst,
        base,
        source,
        offset,
        immediate,
        address,
        bytes,
    })
}

fn validate(q: &Request, reply: Reply, seen: &mut BTreeMap<u64, u32>) -> Proof<Vec<u32>> {
    let (key, data) = match reply {
        Reply::Exact(key, data) => (key, data),
        Reply::Missing => return Err("NGG SMEM missing answer"),
        Reply::Refused(reason) => return Err(reason),
    };
    if key.frozen != q.frozen {
        return Err("NGG SMEM stale answer");
    }
    if key != *q {
        return Err("NGG SMEM answer mismatch");
    }
    if data.len() != q.bytes / 4 {
        return Err("NGG SMEM answer size");
    }
    for (at, &word) in data.iter().enumerate() {
        if seen
            .insert(q.address + 4 * at as u64, word)
            .is_some_and(|old| old != word)
        {
            return Err("NGG SMEM inconsistent snapshot");
        }
    }
    Ok(data)
}

/// Supply every wave in index order, from program entry to one unexecuted
/// endpoint. Caller proves actual launch and entry facts, no incoming pending
/// writes, and immutable ownership of all reached spans at `frozen` through
/// final use. On change discard the entire group. A request is not VM authority.
pub fn prove(
    words: &[u32],
    waves: &[NggMaskInput<'_>],
    frozen: Frozen,
    answer: impl FnMut(&Request) -> Reply,
) -> Proof<Vec<NggMaskProof>> {
    prove_with_vm(words, waves, frozen, answer, None, false)
}

pub(super) fn prove_with_vm<'a>(
    words: &[u32],
    waves: &[NggMaskInput<'_>],
    frozen: Frozen,
    answer: impl FnMut(&Request) -> Reply,
    vm: Option<&'a mut offen::OrderedRead<'a>>,
    extended: bool,
) -> Proof<Vec<NggMaskProof>> {
    if frozen.epoch == 0 || frozen.version == 0 {
        return Err("NGG SMEM missing snapshot");
    }
    if waves.is_empty()
        || waves.iter().enumerate().any(|(index, wave)| {
            wave.start != 0
                || wave.end != waves[0].end
                || wave.wave_index as usize != index
                || wave.wave_count as usize != waves.len()
        })
    {
        return Err("NGG SMEM wave set");
    }
    let mut memory = Memory {
        frozen,
        answer,
        vm,
        extended,
        seen: BTreeMap::new(),
    };
    let mut proofs = Vec::new();
    for &input in waves {
        let mut pending = Queue::default();
        let proof = walk(words, input, |state, i| memory.step(state, i, &mut pending))?;
        pending.finish()?;
        proofs.push(proof);
    }
    Ok(proofs)
}

#[derive(Default)]
struct Queue {
    scalar: Vec<(usize, u32)>,
    vector: offen::PendingVmem,
}

impl Queue {
    fn finish(&self) -> Proof<()> {
        if !self.scalar.is_empty() {
            return Err(UNWAITED);
        }
        self.vector.finish()
    }
}

struct Memory<'a, F> {
    frozen: Frozen,
    answer: F,
    vm: Option<&'a mut offen::OrderedRead<'a>>,
    extended: bool,
    seen: BTreeMap<u64, u32>,
}

impl<F: FnMut(&Request) -> Reply> Memory<'_, F> {
    fn step(&mut self, state: &mut NggMaskProof, i: &Inst, pending: &mut Queue) -> Proof<()> {
        if i.encoding().name == "ENC_SMEM" {
            let q = request(state, i, self.frozen)?;
            let data = validate(&q, (self.answer)(&q), &mut self.seen)?;
            for (at, word) in data.into_iter().enumerate() {
                state.scalar[q.dst + at] = Word::Pending;
                pending.scalar.push((q.dst + at, word));
            }
        } else if (i.encoding().name == "ENC_MUBUF"
            || self.extended && i.encoding().name == "ENC_MTBUF")
            && let Some(read) = self.vm.as_deref_mut()
        {
            pending
                .vector
                .issue(state, i, self.frozen, &mut self.seen, read, self.extended)?;
        } else if i.name() == "S_WAITCNT" {
            if crate::cfg::vmem_wait_count(i).ok_or("NGG SMEM invalid wait")? == 0 {
                pending.vector.retire(state);
            }
            if i.raw[0] & 0x3f00 == 0 {
                for (dst, word) in pending.scalar.drain(..) {
                    state.scalar[dst] = Word::Known(word);
                }
            }
        } else {
            state.step(i)?;
            pending.vector.check(state)?;
            if pending
                .scalar
                .iter()
                .any(|&(dst, _)| state.scalar[dst] != Word::Pending)
            {
                return Err(OVERLAP);
            }
        }
        Ok(())
    }
}
