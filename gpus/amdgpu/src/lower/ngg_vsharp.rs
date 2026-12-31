//! Conditional provenance of one constructed Wave64 buffer descriptor.
//! No branch selection, guest reads, address authorization or lowering.

use crate::cfg::{Graph, WaveSize, scalar_writes};
use crate::{Inst, Isa};

type Proof<T> = Result<T, &'static str>;

/// Caller proves the actual Wave64 launch, path and readiness, no outstanding
/// writes on entry, and immutable program and inputs under this owner epoch
/// and version. `users` starts at s8. `path` starts at dense entry zero and
/// includes the unexecuted consumer. `ready` is its current scalar quad,
/// not entry values. A pending, symbolic or undefined word must be None.
pub struct IssuedWave<'a> {
    pub path: &'a [usize],
    pub wave: u32,
    pub waves: u32,
    pub epoch: u64,
    pub version: u64,
    pub users: &'a [u32],
    pub ready: [Option<u32>; 4],
}

/// One use only. Compare `words()` with the live ready quad after validation.
#[derive(Debug)]
pub struct ReadyVsharp<'g> {
    graph: &'g Graph,
    path: Vec<usize>,
    wave: u32,
    epoch: u64,
    version: u64,
    register: usize,
    writers: [(usize, u8); 4],
    words: [u32; 4],
}

impl ReadyVsharp<'_> {
    pub fn register(&self) -> usize {
        self.register
    }

    /// Dense node and output component for each final word.
    pub fn writers(&self) -> [(usize, u8); 4] {
        self.writers
    }

    pub fn words(&self) -> [u32; 4] {
        self.words
    }

    pub fn validate(
        &self,
        graph: &Graph,
        site: usize,
        path: &[usize],
        wave: u32,
        epoch: u64,
        version: u64,
    ) -> Proof<()> {
        if !std::ptr::eq(self.graph, graph)
            || self.path != path
            || path.last() != Some(&site)
            || (self.wave, self.epoch, self.version) != (wave, epoch, version)
        {
            return Err("V# stale issue");
        }
        Ok(())
    }
}

fn register(i: &Inst) -> Proof<usize> {
    let r = if i.name().starts_with("S_BUFFER_LOAD_DWORD") {
        i.field("SBASE").map(|r| r * 2)
    } else if i.name().starts_with("BUFFER_LOAD_") || i.name().starts_with("TBUFFER_LOAD_") {
        i.field("SRSRC").map(|r| r * 4)
    } else {
        None
    };
    r.filter(|r| *r <= 104 && r.is_multiple_of(4))
        .map(|r| r as usize)
        .ok_or("V# consumer")
}

struct History<'a> {
    graph: &'a Graph,
    path: &'a [usize],
    users: &'a [u32],
    writes: [Vec<usize>; 128],
}

impl<'a> History<'a> {
    fn new(graph: &'a Graph, path: &'a [usize], users: &'a [u32]) -> Proof<Self> {
        let mut writes = std::array::from_fn(|_| Vec::new());
        let mut seen = vec![false; graph.nodes.len()];
        let mut pending = 0u128;
        for (at, &node) in path.iter().enumerate() {
            let n = graph.nodes.get(node).ok_or("V# path node")?;
            if std::mem::replace(&mut seen[node], true) || n.inst.isa != Isa::Ps5 {
                return Err("V# path identity");
            }
            let Some(&next) = path.get(at + 1) else {
                break;
            };
            if !n.flow.successors().any(|s| s == next) {
                return Err("V# path edge");
            }
            let i = &n.inst;
            let op = i.name();
            if op == "S_WAITCNT" && i.raw[0] & 0x3f80 == 0 {
                pending = 0;
            }
            if op == "S_BARRIER" || op.starts_with("S_CMPK_") {
                continue;
            }
            let mut mask = scalar_writes(i, WaveSize::Wave64);
            if mask == u128::MAX {
                return Err("V# unknown writer");
            }
            if mask & pending != 0 {
                return Err("V# pending overwrite");
            }
            if op.starts_with("S_LOAD_DWORD") || op.starts_with("S_BUFFER_LOAD_DWORD") {
                pending |= mask;
            }
            while mask != 0 {
                writes[mask.trailing_zeros() as usize].push(at);
                mask &= mask - 1;
            }
        }
        Ok(Self {
            graph,
            path,
            users,
            writes,
        })
    }

    fn prior(&self, before: usize, r: usize) -> Option<usize> {
        let writes = self.writes.get(r)?;
        let end = writes.partition_point(|&at| at < before);
        writes[..end].last().copied()
    }

    fn writer(&self, before: usize, r: usize, op: &str) -> Proof<(usize, Inst)> {
        let at = self.prior(before, r).ok_or("V# missing writer")?;
        let i = self.graph.nodes[self.path[at]].inst;
        if i.name() != op || i.field("SDST") != Some(r as u32) {
            return Err("V# reaching writer");
        }
        Ok((at, i))
    }

    fn user(&self, mut before: usize, mut r: usize) -> Proof<(usize, u32)> {
        while let Some(at) = self.prior(before, r) {
            let i = self.graph.nodes[self.path[at]].inst;
            let src = (i.raw[0] & 255) as usize;
            r = match i.name() {
                "S_MOV_B32" if src <= 105 => src,
                "S_MOV_B64" if src <= 104 && src.is_multiple_of(2) => src + (r & 1),
                _ => return Err("V# user origin"),
            };
            before = at;
        }
        self.users
            .get(r.wrapping_sub(8))
            .map(|&word| (r, word))
            .ok_or("V# user word")
    }

    fn address(&self, q: usize) -> Proof<(usize, usize, u64)> {
        let end = self.path.len();
        let (lo, base) = self.writer(end, q, "S_LSHL_B64")?;
        let (hi, stride) = self.writer(end, q + 1, "S_OR_B32")?;
        let tmp = literal_source(stride, 65536)?;
        let (mask, and) = self.writer(hi, tmp, "S_AND_B32")?;
        if literal_source(and, 65535)? != q + 1
            || self.prior(mask, q + 1) != Some(lo)
            || self.prior(hi, q + 1) != Some(if tmp == q + 1 { mask } else { lo })
        {
            return Err("V# high word link");
        }
        let (src, shift) = pair_shift(base)?;
        let (a, low) = self.user(lo, src)?;
        let (b, high) = self.user(lo, src + 1)?;
        if b != a + 1 {
            return Err("V# user pair");
        }
        let address = ((u128::from(high) << 32) | u128::from(low)) << shift;
        if address >= 1 << 48 {
            return Err("V# base overflow");
        }
        Ok((lo, hi, address as u64))
    }

    fn bounds(&self, q: usize) -> Proof<(usize, usize, u32, u32)> {
        let end = self.path.len();
        let (count, size) = self.writer(end, q + 2, "S_LSHL_B64")?;
        let (policy, mov) = self.writer(end, q + 3, "S_MOV_B32")?;
        if self.prior(policy, q + 3) != Some(count)
            || mov.raw[0] & 255 != 255
            || mov.raw[1] & 0xfff80000 != 0x30000000
        {
            return Err("V# policy overwrite");
        }
        let (src, shift) = pair_shift(size)?;
        let (at, right) = self.writer(count, src, "S_LSHR_B32")?;
        let (_, zero) = self.writer(count, src + 1, "S_MOV_B32")?;
        let code = right.raw[0] >> 8 & 255;
        if zero.raw[0] & 255 != 128 || !(129..=159).contains(&code) {
            return Err("V# count pair");
        }
        let (_, value) = self.user(at, (right.raw[0] & 255) as usize)?;
        let bytes = u128::from(value >> (code - 128)) << shift;
        let bytes = u32::try_from(bytes).map_err(|_| "V# count overflow")?;
        Ok((count, policy, bytes, mov.raw[1]))
    }
}

fn pair_shift(i: Inst) -> Proof<(usize, u32)> {
    let src = (i.raw[0] & 255) as usize;
    let code = i.raw[0] >> 8 & 255;
    if src > 104 || !src.is_multiple_of(2) || !(129..=191).contains(&code) {
        return Err("V# shift pair");
    }
    Ok((src, code - 128))
}

fn literal_source(i: Inst, literal: u32) -> Proof<usize> {
    let w = i.raw[0];
    match (w & 255, w >> 8 & 255) {
        (255, r) | (r, 255) if r <= 107 && i.raw[1] == literal => Ok(r as usize),
        _ => Err("V# mask or stride"),
    }
}

/// Prove only the constructed form at the current issue, never a loaded quad.
pub fn prove_built_vsharp<'g>(
    graph: &'g Graph,
    site: usize,
    issue: Option<&IssuedWave<'_>>,
) -> Proof<ReadyVsharp<'g>> {
    let w = issue.ok_or("V# missing issue")?;
    if w.wave >= w.waves
        || w.epoch == 0
        || w.version == 0
        || w.users.len() > 32
        || w.path.first() != Some(&0)
        || w.path.last() != Some(&site)
    {
        return Err("V# issue identity");
    }
    let history = History::new(graph, w.path, w.users)?;
    let register = register(&graph.nodes[site].inst)?;
    let (lo, hi, address) = history.address(register)?;
    let (count, policy, bytes, flags) = history.bounds(register)?;
    if address + u64::from(bytes) > 1 << 48 {
        return Err("V# extent");
    }
    let words = [address as u32, (address >> 32) as u32 | 65536, bytes, flags];
    if words.map(Some) != w.ready {
        return Err("V# ready words");
    }
    Ok(ReadyVsharp {
        graph,
        path: w.path.to_vec(),
        wave: w.wave,
        epoch: w.epoch,
        version: w.version,
        register,
        writers: [lo, hi, count, policy].map(|at| (w.path[at], 0)),
        words,
    })
}
