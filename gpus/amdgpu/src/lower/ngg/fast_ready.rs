//! Conditional Wave64 register proof, not a launch, scheduling or memory proof.

use super::fast_graph::OrdinaryGraph;
use crate::Inst;
use crate::lower::Register::{Scalar, Scc, Vector};
use crate::lower::{Register, RegisterAccess, fast_aot, salu, valu::Subword};
use std::collections::BTreeMap;

/// Scalar requirements use bit zero. Vector bits are physical wave lanes.
/// Entry is sufficient, not necessarily minimal. Proven is conditional on
/// every earlier entry obligation and on externally proved load retirement.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Verdict {
    Proven,
    Entry(u64),
    Unknown(&'static str),
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Access {
    pub word: usize,
    pub register: Register,
    pub verdict: Verdict,
    /// Additional RDNA 2 section 12.8 lane-zero obligation, independent of active coverage.
    pub empty_first: Option<Verdict>,
}

#[derive(Clone, Copy)]
struct Exec {
    must: u64,
    may: u64,
    nonempty: bool,
}

impl Default for Exec {
    fn default() -> Self {
        Self {
            must: 0,
            may: u64::MAX,
            nonempty: false,
        }
    }
}

impl Exec {
    fn exact(mask: u64) -> Self {
        Self {
            must: mask,
            may: mask,
            nonempty: mask != 0,
        }
    }

    fn first(self) -> u64 {
        self.may & (self.must ^ self.must.wrapping_sub(1))
    }
}

/// For each byte, lanes known independently of EXEC, plus a relational
/// fact: every lane of this path's current EXEC has that byte. This fact
/// survives subset transitions even when no fixed lane is known.
#[derive(Clone, Default)]
struct Coverage {
    fixed: [u64; 4],
    active: u8,
}

impl Coverage {
    fn write(&mut self, exec: Exec, bytes: u8) {
        self.active |= bytes;
        for (index, lanes) in self.fixed.iter_mut().enumerate() {
            if bytes & (1 << index) != 0 {
                *lanes |= exec.must;
            }
        }
    }

    fn missing(&self, lanes: u64, local: bool) -> u64 {
        self.fixed
            .iter()
            .enumerate()
            .fold(0, |result, (index, known)| {
                if local && self.active & (1 << index) != 0 {
                    result
                } else {
                    result | (lanes & !known)
                }
            })
    }
}

#[derive(Clone, Default)]
struct State {
    exec: Exec,
    scalar: u128,
    scc: bool,
    vector: BTreeMap<u32, Coverage>,
    refused: bool,
}

fn requirement(bits: u64) -> Verdict {
    if bits == 0 {
        Verdict::Proven
    } else {
        Verdict::Entry(bits)
    }
}

impl State {
    fn meet(&mut self, other: &Self) {
        self.scalar &= other.scalar;
        self.scc &= other.scc;
        self.refused |= other.refused;
        let empty = self.exec.may == 0;
        let incoming_empty = other.exec.may == 0;
        if empty {
            for key in other.vector.keys() {
                self.vector.entry(*key).or_default().active = 15;
            }
        }
        self.exec.must &= other.exec.must;
        self.exec.may |= other.exec.may;
        self.exec.nonempty &= other.exec.nonempty;
        self.vector.retain(|key, here| {
            let Some(there) = other.vector.get(key) else {
                here.fixed = [0; 4];
                return incoming_empty;
            };
            if !incoming_empty {
                here.active &= there.active;
            }
            for (left, right) in here.fixed.iter_mut().zip(there.fixed) {
                *left &= right;
            }
            true
        });
    }

    fn read(&self, i: &Inst, reg: Register, word: usize) -> Access {
        let mut empty_first = None;
        let verdict = if self.refused {
            Verdict::Unknown("prior")
        } else {
            match reg {
                Scalar(n) if !matches!(n,0..=107 | 124 | 126..=127) => Verdict::Unknown("register"),
                Scalar(n) => requirement(u64::from(self.scalar & (1 << n) == 0)),
                Scc => requirement(u64::from(!self.scc)),
                Vector(n) => {
                    let missing = |lanes, local| {
                        self.vector
                            .get(&n)
                            .map_or(lanes, |v| v.missing(lanes, local))
                    };
                    let bits = match i.name() {
                        "V_READFIRSTLANE_B32" => {
                            let zero = if self.exec.nonempty {
                                0
                            } else {
                                let need = missing(1, false);
                                empty_first = Some(requirement(need));
                                need
                            };
                            missing(self.exec.first(), true) | zero
                        }
                        "V_READLANE_B32" => missing(u64::MAX, false),
                        _ => missing(self.exec.may, true),
                    };
                    requirement(bits)
                }
            }
        };
        Access {
            word,
            register: reg,
            verdict,
            empty_first,
        }
    }

    fn write(&mut self, i: &Inst, access: &RegisterAccess, bytes: u8) {
        for &reg in &access.write {
            match reg {
                Scalar(n) => self.scalar |= 1 << n,
                Scc => self.scc = true,
                Vector(n) => self.vector.entry(n).or_default().write(self.exec, bytes),
            }
        }
        let low = access.write.contains(&Scalar(126));
        let high = access.write.contains(&Scalar(127));
        if !low && !high {
            return;
        }
        let name = i.name();
        let subset = name.starts_with("V_CMPX_")
            || name == "S_AND_SAVEEXEC_B64"
            || (name == "S_AND_B64"
                && ["SSRC0", "SSRC1"]
                    .iter()
                    .any(|key| i.field(key) == Some(126)));
        if subset {
            self.exec.must = 0;
            self.exec.nonempty = false;
            return;
        }
        let old = self.exec;
        self.exec = match (name, i.field("SSRC0").and_then(salu::inline_int)) {
            ("S_MOV_B64", Some(value)) => Exec::exact(value as u64),
            ("S_MOV_B32", Some(value)) => {
                let shift = if low { 0 } else { 32 };
                let mask = u64::from(u32::MAX) << shift;
                let written = u64::from(value as u32) << shift;
                let must = (old.must & !mask) | written;
                Exec {
                    must,
                    may: (old.may & !mask) | written,
                    nonempty: must != 0,
                }
            }
            _ => {
                let half = u64::from(u32::MAX);
                let changed = match (low, high) {
                    (true, true) => u64::MAX,
                    (true, false) => half,
                    _ => !half,
                };
                let must = old.must & !changed;
                Exec {
                    must,
                    may: old.may | changed,
                    nonempty: must != 0,
                }
            }
        };
        if self.exec.may & !old.must != 0 {
            for value in self.vector.values_mut() {
                value.active = 0;
            }
        }
    }
}

/// Masked vector writes are limited to the lane-local family. In particular
/// an accessor trace cannot distinguish DPP, write-lane or a relative bank.
fn destination(i: &Inst) -> Result<u8, &'static str> {
    if crate::lower::valu::wave_half::handles(i) {
        return crate::lower::valu::wave_half::written_bytes(i).ok_or("effect");
    }
    let name = i.name();
    let enc = i.encoding().name;
    let local = match enc {
        _ if fast_aot::observed_form(i) => true,
        "ENC_DS" => matches!(name, "DS_READ_B32" | "DS_WRITE_B32"),
        "ENC_EXP" => true,
        "ENC_MTBUF" => crate::lower::tx::Tx::mtbuf_shape(i).is_ok(),
        "ENC_MUBUF" => {
            name.starts_with("BUFFER_LOAD_DWORD") || name.starts_with("BUFFER_LOAD_FORMAT_X")
        }
        "ENC_SMEM" => name.starts_with("S_LOAD_DWORD") || name.starts_with("S_BUFFER_LOAD_DWORD"),
        "ENC_SOPP" | "ENC_SOPK" | "ENC_SOP1" | "ENC_SOP2" | "ENC_SOPC" | "SOP1_INST_LITERAL"
        | "SOP2_INST_LITERAL" | "SOPC_INST_LITERAL" => true,
        "ENC_VOP1"
        | "ENC_VOP2"
        | "ENC_VOP3"
        | "ENC_VOPC"
        | "VOP1_INST_LITERAL"
        | "VOP2_INST_LITERAL"
        | "VOP3_INST_LITERAL"
        | "VOPC_INST_LITERAL"
        | "VOP1_VOP_SDWA"
        | "VOP2_VOP_SDWA"
        | "VOP2_VOP_SDWA_SDST_ENC"
        | "VOPC_VOP_SDWA_SDST_ENC"
        | "VOP3_SDST_ENC" => {
            crate::lower::valu::wave_math::table_requirement(i).is_some()
                || crate::cfg::ngg::integer(name)
                || matches!(
                    name,
                    "V_ADD3_U32"
                        | "V_ADD_CO_CI_U32"
                        | "V_BFE_U32"
                        | "V_CNDMASK_B32"
                        | "V_MOV_B32"
                        | "V_LSHL_OR_B32"
                        | "V_MUL_LO_U32"
                        | "V_MBCNT_HI_U32_B32"
                        | "V_MBCNT_LO_U32_B32"
                        | "V_READFIRSTLANE_B32"
                        | "V_READLANE_B32"
                        | "V_CVT_F32_U32"
                        | "V_CVT_F32_I32"
                        | "V_CVT_U32_F32"
                        | "V_MUL_F32"
                        | "V_MAC_F32"
                        | "V_MADMK_F32"
                        | "V_MADAK_F32"
                        | "V_ADD_F32"
                        | "V_SUB_F32"
                        | "V_SUBREV_F32"
                        | "V_TRUNC_F32"
                        | "V_RCP_IFLAG_F32"
                )
                || (name.starts_with("V_CMP")
                    && ["_U32", "_I32", "_F32"]
                        .iter()
                        .any(|suffix| name.ends_with(suffix)))
        }
        _ => false,
    };
    if !local || crate::lower::ps5_zero_ballot(i).is_some() || name.starts_with("S_WAITCNT_") {
        return Err("effect");
    }
    if (name.contains("SAVEEXEC") || name.contains("WREXEC"))
        && i.field("SDST").is_some_and(|d| d >= 126)
    {
        return Err("overlap");
    }
    if !enc.contains("SDWA") || name.starts_with("V_CMP") {
        return Ok(15);
    }
    if enc == "VOP2_VOP_SDWA_SDST_ENC" && !matches!((i.raw[1] >> 8) & 255, 6 | 14 | 22) {
        return Err("subword");
    }
    let dst = Subword::new(i, (i.raw[1] >> 8) & 7).map_err(|_| "subword")?;
    match (i.raw[1] >> 11) & 3 {
        3 => Err("subword"),
        2 => Ok(((1 << (dst.width / 8)) - 1) << (dst.shift / 8)),
        _ => Ok(15),
    }
}

fn check(i: &Inst, access: &RegisterAccess) -> Result<(), &'static str> {
    if matches!(i.name(), "V_READFIRSTLANE_B32" | "V_READLANE_B32")
        && !access.read.iter().any(|r| matches!(r, Vector(_)))
    {
        return Err("effect");
    }
    let vector = access
        .read
        .union(&access.write)
        .any(|r| matches!(r, Vector(_)));
    if vector
        && i.name() != "V_READLANE_B32"
        && !(access.read.contains(&Scalar(126)) && access.read.contains(&Scalar(127)))
    {
        return Err("effect");
    }
    for register in &access.write {
        match register {
            Scalar(0..=107 | 124 | 126..=127) | Vector(0..=255) | Scc => {}
            _ => return Err("register"),
        }
    }
    Ok(())
}

/// Inspect every reached word on both sides of branches. Unknown effects
/// invalidate the entire report. Repeated uses of one word at a site share
/// one conservative requirement. A consumer must reject any Unknown.
/// No field of the ordinary launch, including EXEC, is assumed initialized.
pub fn analyze(graph: &OrdinaryGraph<'_>, users: u32) -> Result<Vec<Access>, &'static str> {
    let nodes = &graph.graph().nodes;
    let widths = nodes
        .iter()
        .map(|n| destination(&n.inst))
        .collect::<Result<Vec<_>, _>>()?;
    let observations = fast_aot::access(graph, users).map_err(|_| "observer")?;
    if observations.len() != nodes.len() || nodes.is_empty() {
        return Err("effect");
    }
    let mut pending = vec![None; nodes.len()];
    pending[0] = Some(State::default());
    let mut report = Vec::new();
    for (at, node) in nodes.iter().enumerate() {
        let i = &node.inst;
        let mut state = pending[at].take().ok_or("effect")?;
        let access = &observations[at];
        check(i, access)?;
        let mut refused = false;
        for &register in &access.read {
            let use_site = state.read(i, register, node.word);
            refused |= matches!(use_site.verdict, Verdict::Unknown(_));
            report.push(use_site);
        }
        state.refused |= refused;
        state.write(i, access, widths[at]);
        for (edge, to) in node.flow.successors().enumerate() {
            let mut out = state.clone();
            if matches!(i.name(), "S_CBRANCH_EXECZ" | "S_CBRANCH_EXECNZ") {
                if (edge == 0) == (i.name() == "S_CBRANCH_EXECZ") {
                    out.exec = Exec::exact(0);
                } else {
                    out.exec.nonempty = true;
                }
            }
            if let Some(previous) = &mut pending[to] {
                previous.meet(&out)
            } else {
                pending[to] = Some(out)
            }
        }
    }
    Ok(report)
}
