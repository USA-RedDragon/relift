//! Conditional invariance under ordered cuts of a logical triangle list.
//!
//! Compare only nonempty pieces with one Wave64 each, both counts 1..=64
//! within both budgets, s3[7:0] the local vertex count and s3[15:8] the
//! local triangle count. Require dense low lanes, original primitive order,
//! and v0 an ordered triple of ten-bit local indices with both flags clear.
//! Every index must name the same logical corner in every split, including
//! winding and the first provoking vertex. Reuse or duplicate only identical
//! keys. Require v5 to be the corresponding vertex key and v8 the instance
//! key wherever read; each named physical scalar input must be a stable draw
//! constant. These are premises, not a console ABI or permission to seed lanes.
//!
//! Require identical deterministic arithmetic, immutable authorized total
//! reads with identical bounds and nonfetch behavior for each key (including
//! v5-indexed loads), no lane addressing, derivatives or observable fetch counts,
//! and no writers through aliases. Every SMEM load additionally requires
//! DrawWideScalarSnapshot across all waves and splits, even for dead data.
//! Require no faults, no observers of multiplicity, and all existing
//! contract obligations. No draw, profile, placement or publication follows.
//! This certificate rests on those named premises. No production path calls it,
//! no obligation is cleared, and it translates no shader.

use super::Contract;
use crate::Inst;
use crate::cfg::Flow;
use crate::lower::Register::{Scalar, Scc, Vector};
use crate::lower::{Register, RegisterAccess, fast_ready, fast_wait};
use std::collections::BTreeSet;

/// Additional open evidence for the exact draw, not a verified property.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum ScalarReadObligation {
    /// All waves in every split see one synchronized, immutable snapshot
    /// through completion. Each reached SMEM site resolves the same mapping,
    /// bounds, descriptor policy, fetch decision and defined result bits.
    /// Exclude writers through aliases and observers of read multiplicity.
    DrawWideScalarSnapshot,
}

/// For this exact borrowed contract, each ordered corner has the same
/// enabled POS and PARAM bits under the module premises. Local slot indices
/// themselves need not agree. Re-establish the premises for every delivery.
#[derive(Debug)]
#[must_use]
pub struct Certificate<'a> {
    contract: &'a Contract<'a>,
    uniform: Vec<u8>,
    vertex: bool,
    instance: bool,
    scalar_reads: Option<ScalarReadObligation>,
}

impl<'a> Certificate<'a> {
    /// Still open for every reached SMEM load, even with no live result.
    #[must_use]
    pub fn scalar_read_obligation(&self) -> Option<ScalarReadObligation> {
        self.scalar_reads
    }
    pub fn contract(&self) -> &'a Contract<'a> {
        self.contract
    }
    pub fn uniform_words(&self) -> &[u8] {
        &self.uniform
    }
    pub fn vertex_key(&self) -> bool {
        self.vertex
    }
    pub fn instance_key(&self) -> bool {
        self.instance
    }
}

type Check<T = ()> = Result<T, &'static str>;

#[derive(Clone, Copy, Eq, PartialEq)]
enum Word {
    Constant,
    Merged,
    Vertices,
    Primitives,
    Shifted,
    Request,
    VertexShift,
    PrimitiveShift,
    VertexLow,
    VertexHigh,
    PrimitiveLow,
    PrimitiveHigh,
    Ballot,
    Compare(u16),
    MaybeBallot,
    Other,
}
use Word::*;

#[derive(Clone)]
struct State {
    words: [Word; 128],
    scc: Word,
    allocated: bool,
    primitive: bool,
}

impl State {
    /// Constant is a demand, never an initialization. The later readiness
    /// pass collects every required entry SGPR and rejects more distinct
    /// words than declared. Their indices are physical, not offsets into a
    /// user bank. The caller still owes actual placement and written values.
    fn new() -> Self {
        let mut words = [Other; 128];
        words[..106].fill(Constant);
        words[3] = Merged;
        Self {
            words,
            scc: Other,
            allocated: false,
            primitive: false,
        }
    }

    /// Agreement is on properties, not values across different arms.
    /// For a fixed draw every wave followed the same predecessor. Never
    /// forget a possible M0 write by degrading Request back to Other.
    fn meet(&mut self, incoming: &Self) -> Check {
        if self.allocated != incoming.allocated
            || self.primitive != incoming.primitive
            || self.words[124] != incoming.words[124]
        {
            return Err("protocolJoin");
        }
        for (here, &there) in self.words.iter_mut().zip(&incoming.words) {
            if *here != there {
                *here = if matches!(*here, Ballot | Compare(_) | MaybeBallot)
                    || matches!(there, Ballot | Compare(_) | MaybeBallot)
                {
                    MaybeBallot
                } else {
                    Other
                };
            }
        }
        if self.scc != incoming.scc {
            self.scc = Other;
        }
        Ok(())
    }

    fn branch(&self, name: &str, row: &RegisterAccess) -> Check {
        if !matches!(name, "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1") {
            return Err("foreignBranch");
        }
        if row.read != [Scc].into() || !row.write.is_empty() {
            return Err("branchEffect");
        }
        if self.scc != Constant {
            return Err("branchScc");
        }
        Ok(())
    }

    fn word(&self, n: u32) -> Word {
        self.words.get(n as usize).copied().unwrap_or(Other)
    }

    fn uniform(&self, r: Register) -> bool {
        match r {
            Scalar(n) => self.word(n) == Constant,
            Scc => self.scc == Constant,
            Vector(_) => false,
        }
    }

    /// Do not mix the halves of a copy. In particular an unrelated sibling
    /// of s3 is not a merged count. Every other unrecognized operation on a
    /// varying word remains varying even if one sample happened to be zero.
    fn expression(&self, i: &Inst, dst: u32, default: Word) -> Word {
        let a = i.raw[0] & 255;
        let b = (i.raw[0] >> 8) & 255;
        let d = (i.raw[0] >> 16) & 127;
        let x = self.word(a);
        let y = self.word(b);
        match i.name() {
            "S_MOV_B32" if a < 128 => x,
            "S_MOV_B64" if matches!(a, 0..=123 | 126) && (dst == d || dst == d + 1) => {
                self.word(a + (dst - d))
            }
            "S_AND_B32" if x == Merged && b == 255 && i.raw[1] == 255 => Vertices,
            "S_BFE_U32" if x == Merged && b == 255 && i.raw[1] == 0x80000 => Vertices,
            "S_BFE_U32" if x == Merged && b == 255 && i.raw[1] == 0x80008 => Primitives,
            "S_LSHL_B32" if x == Primitives && b == 140 => Shifted,
            "S_OR_B32" if matches!((x, y), (Vertices, Shifted) | (Shifted, Vertices)) => Request,
            "S_SUB_I32" | "S_SUB_U32" if a == 192 && y == Vertices => VertexShift,
            "S_SUB_I32" | "S_SUB_U32" if a == 192 && y == Primitives => PrimitiveShift,
            "S_LSHR_B64" if a == 193 && y == VertexShift => {
                if dst == d {
                    VertexLow
                } else {
                    VertexHigh
                }
            }
            "S_LSHR_B64" if a == 193 && y == PrimitiveShift => {
                if dst == d {
                    PrimitiveLow
                } else {
                    PrimitiveHigh
                }
            }
            _ => default,
        }
    }

    fn vertex_bits(&self, src: u32) -> bool {
        self.word(src) == VertexLow && self.word(src + 1) == VertexHigh
    }

    /// Only the bit at the executing vertex is invariant. Do not tag the
    /// selected words as uniform. A later scalar use must still refuse.
    fn choose(&mut self, i: &Inst, row: &RegisterAccess) -> Check {
        if self.scc != Constant || !row.read.contains(&Scc) {
            return Err("choiceScc");
        }
        let a = i.raw[0] & 255;
        let b = (i.raw[0] >> 8) & 255;
        let active = |src| self.vertex_bits(src) || matches!(src, 128 | 193);
        let dst = (i.raw[0] >> 16) & 127;
        if !active(a)
            || !active(b)
            || dst > 106
            || !dst.is_multiple_of(2)
            || row.write != [Scalar(dst), Scalar(dst + 1)].into()
        {
            return Err("choiceMask");
        }
        self.words[dst as usize..=dst as usize + 1].fill(Ballot);
        Ok(())
    }

    fn scalar(&mut self, i: &Inst, row: &RegisterAccess) -> Check {
        if row
            .read
            .iter()
            .any(|r| matches!(r, Scalar(n) if matches!(self.word(*n), Ballot | Compare(_))))
        {
            return Err("vote");
        }
        if i.name() == "S_CSELECT_B64"
            && ((i.raw[0] >> 16) & 127 == 106
                || self.vertex_bits(i.raw[0] & 255)
                || self.vertex_bits((i.raw[0] >> 8) & 255))
        {
            return self.choose(i, row);
        }
        let uniform = row.read.iter().all(|&r| self.uniform(r));
        if i.encoding().name == "ENC_SMEM" && !uniform {
            return Err("scalarAddress");
        }
        let default = if uniform { Constant } else { Other };
        let mut next = self.words;
        for &r in &row.write {
            match r {
                Scalar(n) => {
                    let w = self.expression(i, n, default);
                    if n == 124
                        && (w != Request
                            || i.name() != "S_OR_B32"
                            || self.allocated
                            || self.word(124) != Other)
                    {
                        return Err("allocation");
                    }
                    next[n as usize] = w;
                }
                Scc => self.scc = default,
                Vector(_) => return Err("scalarEffect"),
            }
        }
        self.words = next;
        Ok(())
    }

    fn vertex_mask(&self) -> Check {
        if !self.primitive || self.words[126..] != [VertexLow, VertexHigh] {
            return Err("vertexMask");
        }
        Ok(())
    }

    fn export(&mut self, i: &Inst) -> Check {
        if !self.allocated {
            return Err("allocation");
        }
        if i.field("TGT") != Some(20) {
            return self.vertex_mask();
        }
        if self.words[126..] != [PrimitiveLow, PrimitiveHigh] {
            return Err("primitiveMask");
        }
        if i.raw[1] & 255 != 0 {
            return Err("connectivity");
        }
        self.primitive = true;
        Ok(())
    }

    fn predicate(&self, mask: u32) -> bool {
        matches!(self.word(mask), Ballot | Compare(_)) && self.word(mask) == self.word(mask + 1)
    }

    /// Ordinary pairs carry the defining site. An arm-only overwrite must
    /// not agree at a join with an earlier predicate in the same words.
    fn comparison(&mut self, i: &Inst, row: &RegisterAccess, site: usize) -> Check {
        let dst = crate::lower::projection::compare_destination(i).ok_or("vote")?;
        if dst > 106 || dst == 2 || !dst.is_multiple_of(2) {
            return Err("maskDestination");
        }
        if row.write != [Scalar(dst), Scalar(dst + 1)].into() {
            return Err("maskEffect");
        }
        let tag = if dst == 106 {
            Ballot
        } else {
            if !row.read.is_disjoint(&row.write) {
                return Err("maskOverlap");
            }
            Compare(u16::try_from(site).map_err(|_| "maskSite")?)
        };
        self.words[dst as usize..=dst as usize + 1].fill(tag);
        Ok(())
    }

    /// Inactive lanes are never promoted into the vertex domain. Only the
    /// implicit per-lane EXEC read is harmless. A mask consumed as a word
    /// or selected by a lane number is not a uniform draw constant.
    fn vertex(&mut self, i: &Inst, row: &RegisterAccess, site: usize) -> Check {
        self.vertex_mask()?;
        let name = i.name();
        let enc = i.encoding().name;
        let vector = enc.contains("VOP");
        let select = name == "V_CNDMASK_B32";
        let mask = i.field("SRC2").unwrap_or(106);
        let mask_word = |n| select && (n == mask || n == mask + 1);
        if vector {
            if [
                "LANE", "MBCNT", "MOVREL", "SWAP", "PERM", "WAVE", "DIV_", "CMPX",
            ]
            .iter()
            .any(|s| name.contains(s))
                || enc.contains("DPP")
            {
                return Err("crossLane");
            }
            if name.contains("_CI_") || name.contains("_CO_") {
                return Err("carry");
            }
            for op in i.op().operands.iter().filter(|o| o.input) {
                let Some(field) = op.field else { continue };
                let code = i.field(field).ok_or("operand")?;
                let explicit = match field {
                    "SRC0" | "SRC1" | "SRC2" => true,
                    "VSRC0" | "VSRC1" if enc.contains("SDWA") => {
                        let bit = if field == "VSRC0" { 23 } else { 31 };
                        i.raw[1] & (1 << bit) != 0
                    }
                    _ => false,
                };
                if explicit && (matches!(code, 126 | 127 | 252) || (code == 125 && op.bits > 32)) {
                    return Err("explicitExec");
                }
                if op.format == "NUM_M64" {
                    if !select || field != "SRC2" || code != mask {
                        return Err("vote");
                    }
                } else if explicit
                    && (code == 251
                        || mask_word(code)
                        || (matches!(code, 106 | 107)
                            && (op.bits != 32
                                || self.word(code) != Constant
                                || !row.read.contains(&Scalar(code)))))
                {
                    return Err("vote");
                }
            }
            if select
                && (mask > 106
                    || !mask.is_multiple_of(2)
                    || (mask != 106 && !enc.contains("VOP3"))
                    || !row.read.contains(&Scalar(mask))
                    || !row.read.contains(&Scalar(mask + 1))
                    || (!self.predicate(mask) && !self.vertex_bits(mask)))
            {
                return Err("vote");
            }
        } else {
            if i.field("SRSRC").is_some_and(|n| n >= 30)
                || i.field("SSAMP").is_some_and(|n| n >= 31)
            {
                return Err("descriptorRange");
            }
            match enc {
                "ENC_MUBUF" | "ENC_MTBUF"
                    if i.field("SOFFSET")
                        .is_some_and(|n| matches!(n, 126 | 127 | 252)) =>
                {
                    return Err("explicitExec");
                }
                "ENC_FLAT_GLBL" if i.field("SADDR").is_some_and(|n| n > 125) => {
                    return Err("explicitExec");
                }
                "ENC_MUBUF" | "ENC_MTBUF" | "ENC_FLAT_GLBL" => (),
                _ if super::image(i) => (),
                _ => return Err("effect"),
            }
        }
        for &r in &row.read {
            match r {
                Vector(_) | Scalar(126 | 127) => (),
                Scalar(n) if mask_word(n) => (),
                _ if self.uniform(r) => (),
                _ if vector => return Err("splitScalar"),
                _ => return Err("vectorAddress"),
            }
        }
        if row.write.iter().any(|r| !matches!(r, Vector(_))) {
            self.comparison(i, row, site)?;
        }
        Ok(())
    }

    fn step(&mut self, i: &Inst, row: &RegisterAccess, site: usize) -> Check {
        match i.name() {
            "S_SENDMSG" => {
                if self.allocated || self.word(124) != Request {
                    return Err("allocation");
                }
                self.allocated = true;
                Ok(())
            }
            "EXP" => self.export(i),
            "S_WAITCNT" | "S_NOP" | "S_ENDPGM" => Ok(()),
            _ if i.encoding().name == "ENC_SMEM" || i.encoding().name.contains("SOP") => {
                self.scalar(i, row)
            }
            _ => self.vertex(i, row, site),
        }
    }
}

/// Forward edges only. A node below the furthest destination already
/// encountered can be bypassed, so cannot issue a mandatory effect.
/// With a unique final exit this covers nested arms and crossing edges.
fn paths(c: &Contract<'_>) -> Check<Option<ScalarReadObligation>> {
    let nodes = &c.graph().graph().nodes;
    if c.graph().cyclic() {
        return Err("cycle");
    }
    let mut pending = vec![None; nodes.len()];
    pending[0] = Some(State::new());
    let mut frontier = 0;
    let mut scalar_reads = None;
    for (k, (node, row)) in nodes.iter().zip(c.access()).enumerate() {
        let mut state = pending[k].take().ok_or("predecessor")?;
        let i = &node.inst;
        if row
            .read
            .iter()
            .any(|r| matches!(r, Scalar(n) if state.word(*n) == MaybeBallot))
        {
            return Err("maskJoin");
        }
        if k < frontier {
            match i.name() {
                "EXP" => return Err("armExport"),
                "S_SENDMSG" => return Err("armMessage"),
                _ => (),
            }
            if ["SSRC0", "SSRC1"]
                .iter()
                .any(|field| matches!(i.field(field), Some(251 | 252)))
            {
                return Err("armVote");
            }
        }
        match node.flow {
            Flow::Branch { .. } => state.branch(i.name(), row)?,
            Flow::Jump(_) if i.name() == "S_BRANCH" => (),
            Flow::End if k + 1 != nodes.len() => return Err("earlyEnd"),
            Flow::Next(_) | Flow::End => state.step(i, row, k)?,
            _ => return Err("control"),
        }
        if i.encoding().name == "ENC_SMEM" {
            scalar_reads = Some(ScalarReadObligation::DrawWideScalarSnapshot);
        }
        for to in node.flow.successors() {
            if to <= k {
                return Err("backEdge");
            }
            frontier = frontier.max(to);
            if let Some(previous) = &mut pending[to] {
                previous.meet(&state)?;
            } else {
                pending[to] = Some(state.clone());
            }
        }
    }
    Ok(scalar_reads)
}

/// On every path the protocol issues one request and forwards v0 before
/// any vector write. All later vector work runs under exactly the low vertex
/// mask. Inductively each active word depends only on the same key's earlier
/// words and invariant scalars; selects use a same-key compare or the bit
/// of an exact low-vertex mask, zero or ones chosen by a draw-invariant SCC.
/// Every branch reads a draw-invariant SCC, subject to the certificate's
/// scalar read obligation even when the load reaches control indirectly.
/// Following each forwarded local index therefore recovers the same vertex
/// bits for each occurrence in order, even across reuse or duplication.
pub fn prove<'a>(c: &'a Contract<'a>) -> Check<Certificate<'a>> {
    let graph = c.graph();
    if !c.controls().single_phase()
        || graph.store_capacity.is_some()
        || (c.open().exports.len() > 2 && c.open().exports.iter().all(|e| e.target < 32))
    {
        return Err("domain");
    }
    let scalar_reads = paths(c)?;
    fast_wait::prove(graph)?;
    let mut uniform = BTreeSet::new();
    let mut vertex = false;
    let mut instance = false;
    let prim = graph.graph().nodes[c.open().exports[0].node].word;
    for site in fast_ready::analyze(graph, c.controls().users())? {
        match site.verdict {
            fast_ready::Verdict::Unknown(_) => return Err("readiness"),
            fast_ready::Verdict::Proven => continue,
            fast_ready::Verdict::Entry(_) => (),
        }
        match site.register {
            Scalar(3) => (),
            Scalar(n @ 0..=105) => {
                uniform.insert(n as u8);
            }
            Vector(0) if site.word == prim => (),
            Vector(0) => return Err("connectivityAsData"),
            Vector(5) => vertex = true,
            Vector(8) => instance = true,
            Vector(_) => return Err("unknownVector"),
            _ => return Err("entryFlag"),
        }
    }
    if uniform.len() > c.controls().users() as usize {
        return Err("userCount");
    }
    Ok(Certificate {
        contract: c,
        uniform: uniform.into_iter().collect(),
        vertex,
        instance,
        scalar_reads,
    })
}
