//! Wave64 retirement only. This does not establish instruction support,
//! defined operands, immutable input ownership, LDS phases or allocation
//! visibility. Check those independently before synchronous emission.

use super::fast_graph::OrdinaryGraph;
use crate::Inst;
use crate::cfg::ngg;
use crate::lower::normalize_pixel_wait;
use crate::lower::tx::{EXEC_LO, VCC_LO};
use std::collections::{BTreeMap, BTreeSet};

type Check<T = ()> = Result<T, &'static str>;

#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
enum Word {
    S(u32),
    V(u32),
    Store,
    Message,
}

use Word::{Message, S, Store, V};

/// RDNA 2 §§2.1, 3.3, 4.4, 11.4. Store the minimum number of younger
/// same-type issues for each dependency, not the total queue length.
/// Absent on a predecessor means no obligation there. An issue contributes
/// once even with multiple destinations, empty EXEC or two Wave64 passes.
#[derive(Clone, Default)]
struct Ordered(BTreeMap<Word, u8>);

impl Ordered {
    fn merge(&mut self, other: &Self) {
        for (&word, &age) in &other.0 {
            self.0
                .entry(word)
                .and_modify(|here| *here = age.min(*here))
                .or_insert(age);
        }
    }

    fn issue(&mut self, words: &[Word]) {
        for age in self.0.values_mut() {
            *age = age.saturating_add(1);
        }
        self.0.extend(words.iter().map(|&word| (word, 0)));
    }

    fn wait(&mut self, limit: u8) {
        self.0.retain(|_, age| *age < limit);
    }
}

#[derive(Clone, Default)]
struct Pending {
    vm: Ordered,
    lds: Ordered,
    messages: Ordered,
    scalar: BTreeSet<Word>,
    exports: [Ordered; 3],
}

impl Pending {
    fn merge(&mut self, other: &Self) {
        self.vm.merge(&other.vm);
        self.lds.merge(&other.lds);
        self.messages.merge(&other.messages);
        self.scalar.extend(&other.scalar);
        for (here, incoming) in self.exports.iter_mut().zip(&other.exports) {
            here.merge(incoming);
        }
    }

    /// A bound on the sum also bounds each constituent. Different types
    /// never advance one another. SMEM can even return parts of one load
    /// separately (§7.3). All-ones fields give no new evidence.
    fn wait(&mut self, i: &Inst) {
        let vm = crate::cfg::vmem_wait_count(i).unwrap() as u8;
        let lgkm = ((i.raw[0] >> 8) & 63) as u8;
        let exp = ((i.raw[0] >> 4) & 7) as u8;
        if vm != 63 {
            self.vm.wait(vm);
        }
        if lgkm != 63 {
            self.lds.wait(lgkm);
            self.messages.wait(lgkm);
            if lgkm == 0 {
                self.scalar.clear();
            }
        }
        if exp != 7 {
            for queue in &mut self.exports {
                queue.wait(exp);
            }
        }
    }

    fn memory(&self, effect: &Effect) -> Check {
        for word in &effect.read {
            if self.vm.0.contains_key(word) {
                return Err("vmRead");
            }
            if self.lds.0.contains_key(word) {
                return Err("ldsRead");
            }
            if self.scalar.contains(word) {
                return Err("scalarRead");
            }
        }
        for word in &effect.write {
            if self.vm.0.contains_key(word) {
                return Err("vmOverwrite");
            }
            if self.lds.0.contains_key(word) {
                return Err("ldsOverwrite");
            }
            if self.scalar.contains(word) {
                return Err("scalarOverwrite");
            }
        }
        match effect.issue {
            Issue::Barrier if self.lds.0.contains_key(&Store) => Err("ldsStoreBarrier"),
            Issue::Send if self.messages.0.contains_key(&Message) => Err("messageOverlap"),
            _ => Ok(()),
        }
    }

    fn export(&self, effect: &Effect) -> Check {
        for word in &effect.write {
            if self.exports.iter().any(|q| q.0.contains_key(word)) {
                return Err(match word {
                    S(_) => "exportExec",
                    _ => "exportVector",
                });
            }
        }
        Ok(())
    }

    fn step(&mut self, effect: &Effect) {
        match effect.issue {
            Issue::Vm => self.vm.issue(&effect.write),
            Issue::Scalar => self.scalar.extend(&effect.write),
            Issue::Read => self.lds.issue(&effect.write),
            Issue::Write => self.lds.issue(&[Store]),
            Issue::Send => self.messages.issue(&[Message]),
            Issue::Export(class) => self.exports[class].issue(&effect.read),
            Issue::Wait(i) => self.wait(&i),
            Issue::None | Issue::Barrier | Issue::End => {}
        }
    }
}

/// Check every edge, including paths whose predicates may be correlated.
/// No register read or clobber may precede guaranteed completion. END
/// has no subsequent overwrite of export inputs or message result, but
/// even an otherwise dead outstanding load is outside this contract.
pub fn prove(graph: &OrdinaryGraph<'_>) -> Check {
    let (memory, export) = inspect(graph);
    memory.and(export)
}

fn inspect(graph: &OrdinaryGraph<'_>) -> (Check, Check) {
    let nodes = &graph.graph().nodes;
    let mut incoming = vec![Pending::default(); nodes.len()];
    let mut memory = Ok(());
    let mut export = Ok(());
    let mut terminal = Ok(());
    for (index, node) in nodes.iter().enumerate() {
        let mut state = std::mem::take(&mut incoming[index]);
        let effect = match Effect::decode(node.inst) {
            Ok(effect) => effect,
            Err(reason) => return (memory.and(Err(reason)), export.and(Err(reason))),
        };
        memory = memory.and_then(|()| state.memory(&effect));
        export = export.and_then(|()| state.export(&effect));
        state.step(&effect);
        if matches!(effect.issue, Issue::End) {
            if state.lds.0.contains_key(&Store) {
                memory = memory.and(Err("ldsStoreEnd"));
            }
            if !state.vm.0.is_empty()
                || !state.scalar.is_empty()
                || state.lds.0.keys().any(|w| matches!(w, V(_)))
            {
                terminal = Err("unreadEnd");
            }
        }
        for next in node.flow.successors() {
            incoming[next].merge(&state);
        }
    }
    (memory.and(terminal), export)
}

#[derive(Default)]
enum Issue {
    #[default]
    None,
    Vm,
    Scalar,
    Read,
    Write,
    Send,
    Export(usize),
    Wait(Inst),
    Barrier,
    End,
}

#[derive(Default)]
struct Effect {
    read: Vec<Word>,
    write: Vec<Word>,
    issue: Issue,
}

const UNKNOWN: &str = "unknownEffect";

impl Effect {
    fn decode(mut i: Inst) -> Check<Self> {
        let mut e = Self::default();
        normalize_pixel_wait(&mut i).map_err(|_| "waitEncoding")?;
        if i.name() == "S_WAITCNT" {
            e.issue = Issue::Wait(i);
            return Ok(e);
        }
        if super::fast_aot::observed_form(&i) {
            use crate::lower::Register;
            let row = super::fast_aot::observe_form(&i).ok_or(UNKNOWN)?;
            let word = |reg| match reg {
                Register::Scalar(s) => Some(S(s)),
                Register::Vector(v) => Some(V(v)),
                Register::Scc => None,
            };
            e.read.extend(row.read.into_iter().filter_map(word));
            e.write.extend(row.write.into_iter().filter_map(word));
            if i.encoding().name.contains("MIMG") {
                e.issue = Issue::Vm;
            }
            return Ok(e);
        }
        match i.name() {
            "S_ENDPGM" => e.issue = Issue::End,
            "S_BARRIER" => e.issue = Issue::Barrier,
            "S_SENDMSG" if i.raw[0] & 0xffff == 9 => {
                e.read.push(S(124));
                e.issue = Issue::Send;
            }
            "S_CBRANCH_VCCZ" | "S_CBRANCH_VCCNZ" => e.source(VCC_LO, 2),
            "S_NOP" | "S_BRANCH" | "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" | "S_CBRANCH_EXECZ"
            | "S_CBRANCH_EXECNZ" => {}
            "EXP" => e.export(&i)?,
            "DS_READ_B32" | "DS_WRITE_B32" if i.field("GDS") == Some(0) => {
                e.read.push(V(i.raw[1] & 255));
                if i.name() == "DS_READ_B32" {
                    e.write.push(V(i.raw[1] >> 24));
                    e.issue = Issue::Read;
                } else {
                    e.read.push(V((i.raw[1] >> 8) & 255));
                    e.issue = Issue::Write;
                }
            }
            _ if i.encoding().name == "ENC_SMEM" => e.smem(&i)?,
            _ if matches!(i.encoding().name, "ENC_MUBUF" | "ENC_MTBUF") => e.buffer(&i)?,
            name if name.starts_with("S_") => e.salu(&i)?,
            name if name.starts_with("V_") => e.valu(&i)?,
            _ => return Err(UNKNOWN),
        }
        Ok(e)
    }

    fn source(&mut self, code: u32, width: u32) {
        match code {
            0..=127 => self.read.extend((code..code + width).map(S)),
            251 => self.source(VCC_LO, 2),
            256..=511 => self.read.push(V(code - 256)),
            _ => {}
        }
    }

    fn smem(&mut self, i: &Inst) -> Check {
        let (base, suffix) = if let Some(s) = i.name().strip_prefix("S_BUFFER_LOAD_") {
            (4, s)
        } else {
            (2, i.name().strip_prefix("S_LOAD_").ok_or(UNKNOWN)?)
        };
        let width = match suffix {
            "DWORD" => 1,
            "DWORDX2" => 2,
            "DWORDX4" => 4,
            "DWORDX8" => 8,
            "DWORDX16" => 16,
            _ => return Err(UNKNOWN),
        };
        let dst = i.field("SDATA").ok_or(UNKNOWN)?;
        if dst + width > VCC_LO + 2 {
            return Err("scalarSpan");
        }
        self.source(2 * i.field("SBASE").ok_or(UNKNOWN)?, base);
        self.source(i.field("SOFFSET").ok_or(UNKNOWN)?, 1);
        self.write.extend((dst..dst + width).map(S));
        self.issue = Issue::Scalar;
        Ok(())
    }

    /// RDNA 2 ISA §§3.3, 11.1–11.4: VM_CNT orders both MUBUF and MTBUF loads.
    fn buffer(&mut self, i: &Inst) -> Check {
        if i.field("TFE") != Some(0) || i.field("LDS") == Some(1) {
            return Err("bufferControls");
        }
        let width = match i.name() {
            "BUFFER_LOAD_DWORD" | "BUFFER_LOAD_FORMAT_X" | "TBUFFER_LOAD_FORMAT_X" => 1,
            "BUFFER_LOAD_DWORDX2" | "BUFFER_LOAD_FORMAT_XY" | "TBUFFER_LOAD_FORMAT_XY" => 2,
            "BUFFER_LOAD_DWORDX3" | "BUFFER_LOAD_FORMAT_XYZ" | "TBUFFER_LOAD_FORMAT_XYZ" => 3,
            "BUFFER_LOAD_DWORDX4" | "BUFFER_LOAD_FORMAT_XYZW" | "TBUFFER_LOAD_FORMAT_XYZW" => 4,
            _ => return Err(UNKNOWN),
        };
        let addr = i.field("VADDR").ok_or(UNKNOWN)?;
        let count = i.field("OFFEN").ok_or(UNKNOWN)? + i.field("IDXEN").ok_or(UNKNOWN)?;
        let dst = i.field("VDATA").ok_or(UNKNOWN)?;
        if addr + count > 256 || dst + width > 256 {
            return Err("vectorSpan");
        }
        self.source(4 * i.field("SRSRC").ok_or(UNKNOWN)?, 4);
        self.source(i.field("SOFFSET").ok_or(UNKNOWN)?, 1);
        self.read.extend((addr..addr + count).map(V));
        self.write.extend((dst..dst + width).map(V));
        self.issue = Issue::Vm;
        Ok(())
    }

    fn export(&mut self, i: &Inst) -> Check {
        let class = match i.raw[0] >> 4 & 63 {
            12..=16 => 0,
            20 => 1,
            32..=63 => 2,
            _ => return Err("exportType"),
        };
        if i.raw[0] & 0x400 != 0 {
            return Err("exportCompressed");
        }
        self.source(EXEC_LO, 2);
        for (channel, reg) in i.raw[1].to_le_bytes().into_iter().enumerate() {
            if i.raw[0] & (1 << channel) != 0 {
                self.read.push(V(reg.into()));
            }
        }
        self.issue = Issue::Export(class);
        Ok(())
    }

    fn salu(&mut self, i: &Inst) -> Check {
        let name = i.name();
        match name {
            "S_ADD_I32" | "S_SUB_I32" | "S_SUB_U32" | "S_AND_B32" | "S_OR_B32" | "S_BFE_U32"
            | "S_BITCMP1_B32" | "S_CSELECT_B32" | "S_LSHL_B32" | "S_LSHR_B32"
            | "S_LSHL2_ADD_U32" | "S_LSHL4_ADD_U32" | "S_MOV_B32" | "S_MUL_HI_U32"
            | "S_MIN_U32" | "S_MAX_U32" | "S_AND_B64" | "S_MOV_B64" | "S_CSELECT_B64"
            | "S_LSHL_B64" | "S_AND_SAVEEXEC_B64" | "S_CMP_EQ_U32" | "S_CMP_LG_U32"
            | "S_CMP_LT_U32" | "S_CMP_LT_I32" | "S_CMP_GE_I32" | "S_CMP_GE_U32"
            | "S_CMP_GT_U32" => {}
            "S_CMPK_LG_U32" => {
                self.source(i.field("SDST").ok_or(UNKNOWN)?, 1);
                return Ok(());
            }
            _ if ngg::scalar(name).is_some() => {}
            _ => return Err(UNKNOWN),
        }
        let width = if name.ends_with("_B64") { 2 } else { 1 };
        if let Some(a) = i.field("SSRC0") {
            self.source(a, width);
        }
        if let Some(b) = i.field("SSRC1") {
            self.source(b, if name == "S_LSHL_B64" { 1 } else { width });
        }
        if let Some(d) = i.field("SDST") {
            if name == "S_MULK_I32" {
                self.source(d, 1);
            }
            self.write.extend((d..d + width).map(S));
        }
        if name == "S_AND_SAVEEXEC_B64" {
            self.write.extend([S(EXEC_LO), S(EXEC_LO + 1)]);
        }
        Ok(())
    }

    fn valu(&mut self, i: &Inst) -> Check {
        let name = i.name();
        let enc = i.encoding().name;
        let sdwa = enc.contains("SDWA");
        let compare = name.starts_with("V_CMP");
        let carry = name == "V_ADD_CO_CI_U32";
        let mask = carry || name == "V_CNDMASK_B32";
        let half = crate::lower::valu::wave_half::handles(i);
        let partial = half && crate::lower::valu::wave_half::written_bytes(i).ok_or(UNKNOWN)? != 15;
        if enc.contains("DPP")
            || enc.contains("VOP3P") && !half
            || carry && sdwa && i.field("SD") != Some(0)
        {
            return Err(UNKNOWN);
        }
        match name {
            "V_ADD3_U32"
            | "V_BFE_U32"
            | "V_MOV_B32"
            | "V_MBCNT_HI_U32_B32"
            | "V_MBCNT_LO_U32_B32"
            | "V_READFIRSTLANE_B32"
            | "V_MAC_F32"
            | "V_MUL_LO_U32"
            | "V_RCP_IFLAG_F32" => {}
            _ if crate::lower::valu::wave_math::table_requirement(i).is_some() => {}
            _ if half || mask || ngg::integer(name) || ngg::float(name) => {}
            _ if compare && matches!(name.rsplit('_').next(), Some("U32" | "I32" | "F32")) => {}
            _ => return Err(UNKNOWN),
        }
        for op in i.op().operands.iter().filter(|o| o.input) {
            let Some(field) = op.field else { continue };
            let code = i.field(field).ok_or(UNKNOWN)?;
            match field {
                "LITERAL" => {}
                "VSRC0" | "VSRC1" if sdwa => {
                    let bit = if field == "VSRC0" { 23 } else { 31 };
                    self.source(
                        if i.raw[1] & (1 << bit) == 0 {
                            code + 256
                        } else {
                            code
                        },
                        1,
                    );
                }
                "VSRC1" => self.read.push(V(code)),
                "SRC2" if mask => self.source(code, 2),
                "SRC0" | "SRC1" | "SRC2" => self.source(code, 1),
                _ => return Err(UNKNOWN),
            }
        }
        if mask && !enc.contains("VOP3") {
            self.source(VCC_LO, 2);
        }
        if compare || carry {
            let d = if name.starts_with("V_CMPX") {
                EXEC_LO
            } else if carry && enc.contains("VOP3") || sdwa && i.field("SD") == Some(1) {
                i.field("SDST").ok_or(UNKNOWN)?
            } else if compare && enc.contains("VOP3") {
                i.field("VDST").ok_or(UNKNOWN)?
            } else {
                VCC_LO
            };
            self.write.extend([S(d), S(d + 1)]);
        }
        if !compare {
            let d = i.field("VDST").ok_or(UNKNOWN)?;
            if name == "V_READFIRSTLANE_B32" {
                self.write.push(S(d));
            } else {
                let preserve = if sdwa && carry {
                    let (dst, unused) = crate::lower::valu::Subword::sdwa_destination(i, true)
                        .map_err(|_| UNKNOWN)?;
                    dst.written_bytes(unused) != 15
                } else {
                    sdwa && i.field("DST_UNUSED") == Some(2)
                };
                if partial || name == "V_MAC_F32" || preserve {
                    self.read.push(V(d));
                }
                self.write.push(V(d));
            }
        }
        Ok(())
    }
}
