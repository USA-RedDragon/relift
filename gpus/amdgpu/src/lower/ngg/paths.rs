use super::{Inst, Isa, ops, raw::Reads};
use crate::cfg::{Definition, Definitions, Flow, Graph, Slot};
use crate::table::Kind;

const VM: &str = "NGG VM wait unproved";
const LGKM: &str = "NGG LGKM wait unproved";
const EXEC: &str = "NGG EXEC join unproved";
const VCC: &str = "NGG VCC join unproved";
const SCALAR: &str = "NGG scalar join unproved";
const DESCRIPTOR: &str = "NGG descriptor join unproved";
const VECTOR: &str = "NGG VGPR join unproved";
const EFFECTS: &str = "register effects unproved";

type Proof = Result<(), &'static str>;

pub fn analyze_ngg_paths(graph: &Graph, users: u32) -> String {
    match prove(graph, users) {
        Err(stop) => stop,
        Ok(_) => "NGG guarded descriptor snapshot unproved".into(),
    }
}

pub(super) fn store(i: &Inst) -> bool {
    let name = i.name();
    i.field("GDS") == Some(1) || name.contains("_STORE") || name.contains("_ATOMIC")
}

fn prove(graph: &Graph, users: u32) -> Result<Definitions, String> {
    let mut lds = false;
    for node in &graph.nodes {
        let i = &node.inst;
        if store(i) {
            return Err("NGG guest-visible store".into());
        }
        lds |= i.encoding().name == "ENC_DS" || i.field("LDS") == Some(1);
    }
    if lds {
        return Err(super::cull::refusal(graph).into());
    }
    if users > 32
        || graph.nodes.iter().enumerate().any(|(at, node)| {
            node.inst.isa != Isa::Ps5
                || matches!(node.flow, Flow::SetPc | Flow::SwapPc)
                || node.flow.successors().any(|to| to <= at)
        })
    {
        return Err("NGG forward graph unproved".into());
    }
    let mut pending = vec![Reads::default(); graph.nodes.len()];
    Definitions::analyze_ngg(graph, |defs, at| {
        let mut reads = Reads::default();
        if let Some((&first, rest)) = defs.predecessors(at).split_first() {
            reads = pending[first].clone();
            for &other in rest {
                reads.join_pending(&pending[other]);
            }
        }
        let i = &graph.nodes[at].inst;
        let mut step = Step {
            defs,
            at,
            users,
            reads,
        };
        step.check(i).map_err(|reason| {
            if matches!(reason, EFFECTS | "controls unproved") {
                format!("NGG {} {reason}", i.name())
            } else {
                reason.to_owned()
            }
        })?;
        pending[at] = step.reads;
        Ok(())
    })
}

struct Step<'a> {
    defs: &'a Definitions,
    at: usize,
    users: u32,
    reads: Reads,
}

impl Step<'_> {
    fn scalar(&self, base: u32, words: u32, reason: &'static str) -> Proof {
        for r in base..base + words {
            if r >= 128 {
                return Err(reason);
            }
            if self.reads.scalar_pending(r as u8) {
                return Err(LGKM);
            }
            match self.defs.before(self.at, Slot::Scalar(r as u8)) {
                Definition::Entry if r == 3 || (8..8 + self.users).contains(&r) || r >= 126 => (),
                Definition::Write { .. } => (),
                _ => return Err(reason),
            }
        }
        Ok(())
    }

    fn vector(&self, reg: u8) -> Proof {
        if self.reads.vector_pending(usize::from(reg)) {
            return Err(VM);
        }
        let exec = |at| [126, 127].map(|r| self.defs.before(at, Slot::Scalar(r)));
        let mut at = self.at;
        loop {
            match self.defs.before(at, Slot::Vector(reg)) {
                Definition::Entry if matches!(reg, 0 | 5 | 8) => return Ok(()),
                Definition::Write { node, .. } if exec(node) == exec(self.at) => return Ok(()),
                Definition::Write { node, .. } => at = node,
                _ => return Err(VECTOR),
            }
        }
    }

    fn scc(&self) -> Proof {
        match self.defs.before(self.at, Slot::Scc) {
            Definition::Write { .. } => Ok(()),
            _ => Err("NGG SCC join unproved"),
        }
    }

    fn source(&self, src: u32, words: u32) -> Proof {
        match src {
            0..=107 | 126..=127 => self.scalar(src, words, SCALAR),
            128..=208 | 240..=248 | 255 => Ok(()),
            251 => self.scalar(106, 2, VCC),
            252 => self.scalar(126, 2, EXEC),
            253 => self.scc(),
            256..=511 if src + words <= 512 => {
                (src..src + words).try_for_each(|r| self.vector((r - 256) as u8))
            }
            _ => Err("NGG special operand unproved"),
        }
    }

    fn check(&mut self, i: &Inst) -> Proof {
        let name = i.name();
        if name.starts_with("V_")
            || name.starts_with("BUFFER_")
            || name.starts_with("TBUFFER_")
            || name == "EXP"
            || name.contains("_SAVEEXEC_")
        {
            self.scalar(126, 2, EXEC)?;
        }
        match name {
            "S_WAITCNT" => {
                return self
                    .reads
                    .wait_packed(i)
                    .map_err(|_| "NGG wait encoding unproved");
            }
            "S_CBRANCH_EXECZ" | "S_CBRANCH_EXECNZ" => return self.scalar(126, 2, EXEC),
            "S_CBRANCH_VCCZ" | "S_CBRANCH_VCCNZ" => return self.scalar(106, 2, VCC),
            "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" => return self.scc(),
            "S_CSELECT_B32" | "S_CSELECT_B64" => self.scc()?,
            "S_BRANCH" | "S_ENDPGM" | "S_NOP" | "S_INST_PREFETCH" | "S_SENDMSG" => return Ok(()),
            "EXP" => {
                if i.field("COMPR") == Some(1) {
                    return Err("NGG compressed export unproved");
                }
                for (n, reg) in i.raw[1].to_le_bytes().into_iter().enumerate() {
                    if i.raw[0] & (1 << n) != 0 {
                        self.vector(reg)?;
                    }
                }
                return Ok(());
            }
            _ if (ops::integer(name)
                || ops::float(name)
                || ops::scalar(name).is_some()
                || name.starts_with("V_CMP_")
                || matches!(name, "V_CNDMASK_B32" | "V_MOV_B32"))
                && !ops::plain(i) =>
            {
                return Err("controls unproved");
            }
            "V_CNDMASK_B32"
                if i.field("SRC2")
                    .is_some_and(|s| s > 106 || !s.is_multiple_of(2)) =>
            {
                return Err(EFFECTS);
            }
            "S_MULK_I32" => self.scalar(i.field("SDST").ok_or(EFFECTS)?, 1, SCALAR)?,
            _ if ops::partial(name) => self.vector(i.field("VDST").ok_or(VECTOR)? as u8)?,
            "V_FMAC_F32" | "V_MAC_F32" => self.vector(i.field("VDST").ok_or(VECTOR)? as u8)?,
            _ if name.starts_with("S_CBRANCH_") => return Err("NGG branch predicate unproved"),
            _ if name.starts_with("IMAGE_")
                || name.starts_with("TBUFFER_") && ops::typed_end(i).is_none() =>
            {
                return Err(EFFECTS);
            }
            _ => (),
        }
        if i.encoding().name.contains("SDWA") || i.encoding().name.contains("DPP") {
            return Err(EFFECTS);
        }
        let mut load = None;
        for op in i.op().operands {
            let words = u32::from(op.bits).div_ceil(32);
            let field = op.field.and_then(|f| i.field(f));
            if op.input {
                match (op.field, op.kind, field) {
                    (Some("SBASE"), _, Some(b)) => self.scalar(
                        2 * b,
                        words,
                        if words == 2 {
                            "NGG pointer join unproved"
                        } else {
                            DESCRIPTOR
                        },
                    )?,
                    (Some("SRSRC"), _, Some(b)) => self.scalar(4 * b, 4, DESCRIPTOR)?,
                    (Some("VADDR"), _, Some(v)) => self.source(
                        256 + v,
                        i.field("OFFEN").unwrap_or(0) + i.field("IDXEN").unwrap_or(0),
                    )?,
                    (_, Kind::SmemOffset, Some(125)) | (_, Kind::Simm16 | Kind::Simm32, _) => (),
                    (_, Kind::Vcc, None) => self.scalar(106, 2, VCC)?,
                    (_, Kind::Vgpr, Some(v)) => self.source(256 + v, words)?,
                    (
                        _,
                        Kind::Sreg
                        | Kind::Sdst
                        | Kind::SsrcNolds
                        | Kind::Src
                        | Kind::SrcNolds
                        | Kind::SregM0Inl
                        | Kind::SmemOffset,
                        Some(s),
                    ) => self.source(s, words)?,
                    _ => return Err(EFFECTS),
                }
            }
            if op.output {
                let (vector, base) = match (op.kind, field) {
                    (Kind::Vgpr, Some(v)) => (true, v),
                    (Kind::Exec, _) => (false, 126),
                    (Kind::Vcc, None) => (false, 106),
                    (Kind::Sdst | Kind::Sreg, Some(s)) => (false, s),
                    _ => return Err(EFFECTS),
                };
                let end = base + words;
                if words == 0 || end > if vector { 256 } else { 128 } {
                    return Err("NGG register extent unproved");
                }
                for r in base..end {
                    if vector && self.reads.vector_pending(r as usize) {
                        return Err(VM);
                    }
                    if !vector && self.reads.scalar_pending(r as u8) {
                        return Err(LGKM);
                    }
                }
                if matches!(op.field, Some("VDATA" | "SDATA")) {
                    if !vector && end > 108 {
                        return Err("NGG scalar load destination unproved");
                    }
                    load = Some((vector, base, end));
                }
            }
        }
        if let Some((vector, start, end)) = load {
            if vector {
                self.reads.push_vector(start as usize..end as usize);
            } else {
                self.reads.push_scalar(start as u8..end as u8);
            }
        }
        Ok(())
    }
}
