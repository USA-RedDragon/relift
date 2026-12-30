use super::{Flow, Graph, Node, Shape, WaveSize, visit_loops};
use crate::{Inst, Isa};
use std::collections::BTreeMap;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ExitExec {
    Entry { saved_sgpr: u8, wave: WaveSize },
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Descriptor {
    pub key_vgpr: u8,
    pub table_sgpr: u8,
    pub record_bytes: u32,
    pub key_shift: u32,
}

impl Descriptor {
    pub fn index(self, key: u32, table_bytes: u64) -> Option<u32> {
        let stride = self.record_bytes;
        let key = u32::try_from(u64::from(key).checked_shl(self.key_shift)?).ok()?;
        (stride != 0
            && key.is_multiple_of(stride)
            && u64::from(key) + u64::from(stride) <= table_bytes)
            .then(|| key / stride)
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Split {
    pub header: usize,
    pub latch: usize,
    pub restore: usize,
    pub key_vgpr: u8,
    pub key_sgpr: u8,
    pub constant_key: Option<u8>,
    pub body: Vec<usize>,
    pub exit_exec: ExitExec,
    pub descriptor: Option<Descriptor>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Stop {
    Region,
    First,
    EntryMask,
    PendingEntry,
    Alias,
    Equality,
    KeyWrite,
    WaveRead,
    CrossLane,
    MaskWrite,
    Retirement,
    Remainder,
    Guard,
    Restore,
    Store,
    Atomic,
    Export,
    Derivative,
    ScalarBody,
    ScalarEscape,
    UnknownBody,
    UnknownContinuation,
    DescriptorSource,
    NonUniformDescriptor(Descriptor),
}

pub fn prove(graph: &Graph, wave: WaveSize) -> BTreeMap<usize, Result<Split, Stop>> {
    let mut results = BTreeMap::new();
    let nodes = &graph.nodes;
    if nodes.is_empty()
        || nodes.iter().any(|n| {
            n.inst.isa != Isa::Ps5
                || n.flow.successors().any(|t| t >= nodes.len())
                || matches!(n.flow, Flow::SwapPc | Flow::SetPc)
        })
    {
        return results;
    }
    let shape = visit_loops(nodes, |header, owners, pred| {
        let region: Vec<_> = owners
            .iter()
            .enumerate()
            .filter_map(|(n, &owner)| (owner == header).then_some(n))
            .collect();
        if region
            .iter()
            .any(|&n| nodes[n].inst.name() == "V_READFIRSTLANE_B32")
        {
            let r = Region { nodes, pred, wave };
            results.insert(header, r.split(header, &region));
        }
    });
    if shape == Shape::Irreducible {
        results.values_mut().for_each(|r| *r = Err(Stop::Region));
    }
    results
}

struct Region<'a> {
    nodes: &'a [Node],
    pred: &'a [Vec<usize>],
    wave: WaveSize,
}

impl Region<'_> {
    fn mov(&self, i: &Inst) -> Option<(u32, u32)> {
        let name = if self.wave == WaveSize::Wave32 {
            "S_MOV_B32"
        } else {
            "S_MOV_B64"
        };
        if i.name() != name {
            return None;
        }
        Some((i.field("SDST")?, i.field("SSRC0")?))
    }

    fn mask(&self, r: u32) -> Result<u128, Stop> {
        match self.wave {
            WaveSize::Wave32 if r < 106 => Ok(1 << r),
            WaveSize::Wave64 if r < 106 && r.is_multiple_of(2) => Ok(3 << r),
            _ => Err(Stop::Alias),
        }
    }

    fn ready(&self, start: usize) -> Result<(), Stop> {
        let mut todo = self.pred[start].clone();
        let mut seen = vec![false; self.nodes.len()];
        while let Some(n) = todo.pop() {
            if std::mem::replace(&mut seen[n], true) {
                continue;
            }
            let i = &self.nodes[n].inst;
            if i.name() == "S_WAITCNT" && i.raw[0] as u16 == 0 {
                continue;
            }
            let synchronous = matches!(
                i.name(),
                "S_NOP"
                    | "S_MOV_B32"
                    | "S_MOV_B64"
                    | "S_BRANCH"
                    | "S_CBRANCH_EXECZ"
                    | "S_CBRANCH_EXECNZ"
            ) || (lane_op(i) && local_source(i, 0));
            if !synchronous {
                return Err(Stop::PendingEntry);
            }
            todo.extend(&self.pred[n]);
        }
        Ok(())
    }

    fn paired(&self, p: usize, need: [u32; 2]) -> Result<(), Stop> {
        let &[q] = self.pred[p].as_slice() else {
            return Err(Stop::EntryMask);
        };
        if q >= p || self.wave != WaveSize::Wave32 {
            return Err(Stop::EntryMask);
        }
        let predicate = |i: &Inst| {
            if i.name() != "V_CMP_EQ_U32"
                || i.encoding().name != "VOPC_VOP_SDWA_SDST_ENC"
                || i.field("SD") != Some(1)
                || i.field("S0") != Some(1)
                || i.field("S1") != Some(0)
                || !matches!(i.field("VSRC0"), Some(128..=192))
                || i.field("SRC0_SEL")? > 6
                || i.field("SRC1_SEL")? > 6
                || i.raw[1] & 0x4040_0000 != 0
            {
                return None;
            }
            Some((i.field("SDST")?, (i.raw[0], i.raw[1] & !0x7f00)))
        };
        let (a, x) = predicate(&self.nodes[q].inst).ok_or(Stop::EntryMask)?;
        let (b, y) = predicate(&self.nodes[p].inst).ok_or(Stop::EntryMask)?;
        if x != y || ![a, b].contains(&126) || !need.iter().all(|r| [a, b].contains(r)) {
            return Err(Stop::EntryMask);
        }
        self.ready(q)
    }

    fn entry(&self, header: usize, latch: usize, rank: u32, saved: u32) -> Result<(), Stop> {
        let mut need = [rank, saved];
        let mut n = header;
        while need != [126; 2] {
            let mut incoming = self.pred[n]
                .iter()
                .copied()
                .filter(|&p| n != header || p != latch);
            let p = incoming.next().ok_or(Stop::EntryMask)?;
            if p >= n || incoming.next().is_some() {
                return Err(Stop::EntryMask);
            }
            let i = &self.nodes[p].inst;
            if i.name() == "V_CMP_EQ_U32" {
                return self.paired(p, need);
            }
            if i.name() != "S_NOP" {
                let (dst, src) = self.mov(i).ok_or(Stop::EntryMask)?;
                self.mask(dst).map_err(|_| Stop::EntryMask)?;
                if src != 126 {
                    self.mask(src).map_err(|_| Stop::EntryMask)?;
                }
                for r in &mut need {
                    if *r == dst {
                        *r = src;
                    }
                }
            }
            n = p;
        }
        self.ready(n)
    }

    fn constant_key(&self, header: usize, latch: usize, key: u8) -> Option<u8> {
        let mut n = header;
        while n != 0 {
            let mut incoming = self.pred[n]
                .iter()
                .copied()
                .filter(|&p| n != header || p != latch);
            let p = incoming.next()?;
            if p >= n || incoming.next().is_some() {
                return None;
            }
            let i = &self.nodes[p].inst;
            if i.name() == "V_MOV_B32"
                && i.encoding().name == "ENC_VOP1"
                && i.field("VDST") == Some(key.into())
            {
                let src = i.field("SRC0")?;
                return (128..=192).contains(&src).then(|| (src - 128) as u8);
            }
            if i.name() != "S_NOP" && !matches!(self.mov(i), Some((0..=105, _))) {
                return None;
            }
            n = p;
        }
        None
    }

    fn split(&self, header: usize, region: &[usize]) -> Result<Split, Stop> {
        let &[first, ref middle @ .., remove, remainder, latch] = region else {
            return Err(Stop::Region);
        };
        if first != header
            || region
                .windows(2)
                .any(|w| self.nodes[w[0]].flow != Flow::Next(w[1]))
        {
            return Err(Stop::Region);
        }
        let Flow::Branch {
            taken,
            fallthrough: restore,
        } = self.nodes[latch].flow
        else {
            return Err(Stop::Region);
        };
        if taken != header || self.pred[restore] != [latch] || region.contains(&restore) {
            return Err(Stop::Region);
        }
        if !matches!(
            self.nodes[latch].inst.name(),
            "S_CBRANCH_EXECNZ" | "S_CBRANCH_SCC1"
        ) {
            return Err(Stop::Guard);
        }
        let i = &self.nodes[first].inst;
        if i.name() != "V_READFIRSTLANE_B32"
            || i.encoding().name != "ENC_VOP1"
            || i.raw[0] & 256 == 0
        {
            return Err(Stop::First);
        }
        let key_vgpr = i.raw[0] as u8;
        let key_sgpr = (i.raw[0] >> 17) as u8;
        let direct = self.nodes[remainder].inst.field("SDST") == Some(126)
            && self.nodes[remainder].inst.name().starts_with("S_ANDN2_");
        let (i, middle) = if direct {
            (&self.nodes[remainder].inst, &region[1..region.len() - 2])
        } else {
            (&self.nodes[remove].inst, middle)
        };
        let remove_name = if self.wave == WaveSize::Wave32 {
            "S_ANDN2_B32"
        } else {
            "S_ANDN2_B64"
        };
        let rank = i.field("SSRC0").ok_or(Stop::Retirement)?;
        if i.name() != remove_name
            || i.field("SDST") != Some(if direct { 126 } else { rank })
            || i.field("SSRC1") != Some(126)
        {
            return Err(Stop::Retirement);
        }
        if !direct && self.mov(&self.nodes[remainder].inst) != Some((126, rank)) {
            return Err(Stop::Remainder);
        }
        let Some((126, saved)) = self.mov(&self.nodes[restore].inst) else {
            return Err(Stop::Restore);
        };
        let rank_mask = self.mask(rank)?;
        let saved_mask = self.mask(saved)?;
        if key_sgpr >= 106
            || rank_mask & saved_mask != 0
            || (rank_mask | saved_mask) & (1 << key_sgpr) != 0
        {
            return Err(Stop::Alias);
        }
        let prefix = middle
            .iter()
            .take_while(|&&n| {
                matches!(
                    self.nodes[n].inst.name(),
                    "S_NOP" | "S_MOV_B32" | "S_WAITCNT"
                )
            })
            .count();
        let mut instructions = middle[prefix..].iter();
        let &compare = instructions.next().ok_or(Stop::Equality)?;
        let i = &self.nodes[compare].inst;
        let equal = if direct {
            let save = &self.nodes[*instructions.next().ok_or(Stop::Equality)?].inst;
            let expected = if self.wave == WaveSize::Wave32 {
                "S_AND_SAVEEXEC_B32"
            } else {
                "S_AND_SAVEEXEC_B64"
            };
            save.name() == expected
                && save.field("SDST") == Some(rank)
                && save.field("SSRC0") == Some(106)
                && matches!(i.name(), "V_CMP_EQ_U32" | "V_CMP_EQ_I32")
        } else {
            matches!(i.name(), "V_CMPX_EQ_U32" | "V_CMPX_EQ_I32")
        };
        let body: Vec<_> = middle[..prefix]
            .iter()
            .chain(instructions)
            .copied()
            .collect();
        if !equal
            || i.encoding().name != "ENC_VOPC"
            || i.field("SRC0") != Some(key_sgpr.into())
            || i.field("VSRC1") != Some(key_vgpr.into())
        {
            return Err(Stop::Equality);
        }
        self.entry(header, latch, if direct { 126 } else { rank }, saved)?;
        let mut round = Round {
            key_vgpr,
            key_sgpr,
            masks: rank_mask | saved_mask,
            defined: 1 << key_sgpr,
            shifts: [None; 106],
        };
        round.shifts[usize::from(key_sgpr)] = Some(0);
        for &n in &body {
            round.check(&self.nodes[n].inst)?;
        }
        let vcc = if direct { 3 << 106 } else { 0 };
        self.continuation(restore, rank_mask | round.defined | vcc)?;
        Ok(Split {
            header,
            latch,
            restore,
            key_vgpr,
            key_sgpr,
            constant_key: self.constant_key(header, latch, key_vgpr),
            body,
            exit_exec: ExitExec::Entry {
                saved_sgpr: saved as u8,
                wave: self.wave,
            },
            descriptor: None,
        })
    }

    fn continuation(&self, restore: usize, changed: u128) -> Result<(), Stop> {
        let mut todo: Vec<_> = self.nodes[restore].flow.successors().collect();
        let mut seen = vec![false; self.nodes.len()];
        while let Some(n) = todo.pop() {
            if std::mem::replace(&mut seen[n], true) {
                continue;
            }
            let i = &self.nodes[n].inst;
            match i.name() {
                "EXP" | "S_ENDPGM" | "S_NOP" | "S_BRANCH" | "S_CBRANCH_EXECNZ"
                | "S_CBRANCH_EXECZ" | "S_WAITCNT" => (),
                "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" => return Err(Stop::ScalarEscape),
                "S_MOV_B32" | "S_MOV_B64" => {
                    let src = i.field("SSRC0").ok_or(Stop::UnknownContinuation)?;
                    let mask = if i.name() == "S_MOV_B64" { 3u128 } else { 1 };
                    if src == 253
                        || src == 251 && changed & (1 << 106) != 0
                        || src < 128 && changed & (mask << src) != 0
                    {
                        return Err(Stop::ScalarEscape);
                    }
                }
                _ if lane_op(i) => {
                    if !local_source(i, changed) {
                        return Err(Stop::ScalarEscape);
                    }
                }
                _ => return Err(Stop::UnknownContinuation),
            }
            todo.extend(self.nodes[n].flow.successors());
        }
        Ok(())
    }
}

fn lane_op(i: &Inst) -> bool {
    matches!(
        (i.encoding().name, i.name()),
        ("ENC_VOP1", "V_MOV_B32")
            | (
                "ENC_VOP2",
                "V_XOR_B32"
                    | "V_OR_B32"
                    | "V_AND_B32"
                    | "V_ADD_NC_U32"
                    | "V_SUB_NC_U32"
                    | "V_ADD_F32"
                    | "V_MUL_F32"
            )
    )
}

fn local_source(i: &Inst, forbidden: u128) -> bool {
    match i.field("SRC0") {
        Some(r @ 0..=105) => forbidden & (1 << r) == 0,
        Some(128..=208 | 240..=248 | 256..=511) => true,
        _ => false,
    }
}

struct Round {
    key_vgpr: u8,
    key_sgpr: u8,
    masks: u128,
    defined: u128,
    shifts: [Option<u32>; 106],
}

impl Round {
    fn define(&mut self, i: &Inst) -> Result<(), Stop> {
        let dst = i.field("SDST").ok_or(Stop::ScalarBody)?;
        let src = i.field("SSRC0").ok_or(Stop::ScalarBody)?;
        let rhs = i.field("SSRC1").ok_or(Stop::ScalarBody)?;
        if dst >= 106
            || src >= 106
            || dst == u32::from(self.key_sgpr)
            || self.masks & (1 << dst) != 0
            || self.defined & (1 << src) == 0
            || !(128..=192).contains(&rhs)
        {
            return Err(Stop::ScalarBody);
        }
        self.defined |= 1 << dst;
        self.shifts[dst as usize] =
            if i.name() == "S_LSHL_B32" && src == u32::from(self.key_sgpr) && rhs < 160 {
                Some(rhs - 128)
            } else {
                None
            };
        Ok(())
    }

    fn check(&mut self, i: &Inst) -> Result<(), Stop> {
        let name = i.name();
        if lane_op(i) {
            if i.field("VDST") == Some(self.key_vgpr.into()) {
                return Err(Stop::KeyWrite);
            }
            return local_source(i, !self.defined)
                .then_some(())
                .ok_or(Stop::WaveRead);
        }
        match name {
            "S_NOP" => Ok(()),
            "S_WAITCNT" if i.raw[0] as u16 == 0 => Ok(()),
            "S_MOV_B32" if i.encoding().name == "ENC_SOP1" && i.field("SDST") != Some(126) => {
                let dst = i.field("SDST").ok_or(Stop::ScalarBody)?;
                if !matches!(dst, 0..=105 | 124)
                    || i.field("SSRC0") != Some(self.key_sgpr.into())
                    || dst == u32::from(self.key_sgpr)
                    || self.masks & (1 << dst) != 0
                {
                    return Err(Stop::ScalarBody);
                }
                self.defined |= 1 << dst;
                if let Some(shift) = self.shifts.get_mut(dst as usize) {
                    *shift = Some(0);
                }
                Ok(())
            }
            "V_MOVRELS_B32" if i.encoding().name == "ENC_VOP1" => {
                if i.field("VDST") == Some(self.key_vgpr.into()) {
                    return Err(Stop::KeyWrite);
                }
                if self.defined & (1 << 124) == 0 || !matches!(i.field("SRC0"), Some(256..=511)) {
                    return Err(Stop::WaveRead);
                }
                Ok(())
            }
            "S_LSHL_B32" | "S_ADD_U32" | "S_AND_B32" | "S_XOR_B32"
                if i.encoding().name == "ENC_SOP2" =>
            {
                self.define(i)
            }
            "EXP" => Err(Stop::Export),
            n if n.contains("ATOMIC") => Err(Stop::Atomic),
            n if n.contains("STORE") || n.starts_with("DS_WRITE") => Err(Stop::Store),
            n if n.contains("LANE")
                || n.starts_with("DS_")
                || i.encoding().name.contains("DPP") =>
            {
                Err(Stop::CrossLane)
            }
            n if n.starts_with("V_CMPX")
                || n.contains("SAVEEXEC")
                || i.field("SDST") == Some(126) =>
            {
                Err(Stop::MaskWrite)
            }
            "IMAGE_SAMPLE" | "IMAGE_GET_LOD" => Err(Stop::Derivative),
            "S_LOAD_DWORDX4" | "S_LOAD_DWORDX8" if i.field("OFFSET") == Some(0) => {
                let offset = i.field("SOFFSET").ok_or(Stop::DescriptorSource)?;
                let key_shift = self
                    .shifts
                    .get(offset as usize)
                    .copied()
                    .flatten()
                    .ok_or(Stop::DescriptorSource)?;
                let table = 2 * i.field("SBASE").ok_or(Stop::DescriptorSource)?;
                if table >= 106 || (3u128 << table) & (self.masks | self.defined) != 0 {
                    return Err(Stop::DescriptorSource);
                }
                Err(Stop::NonUniformDescriptor(Descriptor {
                    key_vgpr: self.key_vgpr,
                    key_shift,
                    table_sgpr: table as u8,
                    record_bytes: if name == "S_LOAD_DWORDX4" { 16 } else { 32 },
                }))
            }
            n if n.starts_with("S_LOAD")
                || n.starts_with("S_BUFFER_LOAD")
                || n.starts_with("IMAGE_")
                || n.starts_with("BUFFER_") =>
            {
                Err(Stop::DescriptorSource)
            }
            n if n.starts_with("S_") => Err(Stop::ScalarBody),
            _ => Err(Stop::UnknownBody),
        }
    }
}
