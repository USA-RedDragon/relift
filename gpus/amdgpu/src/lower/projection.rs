use super::tx::{EXEC_LO, NULL, VCC_LO};
use crate::Inst;

/// AMD RDNA 2 ISA, Vector Condition Code and Table 61: a comparison
/// overwrites D[n] with EXEC[n] & predicate[n]. For F the result is zero
/// even for inactive lanes, independent of the wave's shape or ordering.
/// Return the first scalar destination word, including explicit SDWA SDST.
pub fn ps5_zero_ballot(i: &Inst) -> Option<u32> {
    if i.isa != crate::Isa::Ps5 {
        return None;
    }
    if matches!(
        i.name(),
        "V_CMPX_F_F16"
            | "V_CMPX_F_F32"
            | "V_CMPX_F_F64"
            | "V_CMPX_F_I32"
            | "V_CMPX_F_U32"
            | "V_CMPX_F_I64"
            | "V_CMPX_F_U64"
    ) {
        return Some(EXEC_LO);
    }
    if !matches!(
        i.name(),
        "V_CMP_F_F16"
            | "V_CMP_F_F32"
            | "V_CMP_F_F64"
            | "V_CMP_F_I32"
            | "V_CMP_F_U32"
            | "V_CMP_F_I64"
            | "V_CMP_F_U64"
    ) {
        return None;
    }
    match i.encoding().name {
        "ENC_VOP3" | "VOP3_INST_LITERAL" => i.field("VDST"),
        "VOPC_VOP_SDWA_SDST_ENC" if i.field("SD") == Some(1) => i.field("SDST"),
        "ENC_VOPC" | "VOPC_INST_LITERAL" | "VOPC_VOP_SDWA_SDST_ENC" => Some(VCC_LO),
        _ => None,
    }
}

/// Whether replacing the resident wave by its current vertex at bit zero
/// preserves all observed values. The caller must still validate the vertex
/// ABI, read-only resources, exports and instruction support. A negative
/// answer requires the packed path, not necessarily a different result.
pub fn vertex_lane_local(p: &[Inst], wave64: bool) -> bool {
    prove(p, wave64, false).is_some()
}

/// Each fact must hold for every reaching definition. A splat satisfies both:
/// the scalar word agrees and bit zero represents any guest lane. Mask facts
/// for wave64 refer to aligned pairs; only a proven uniform high word may be read.
#[derive(Clone, Copy, PartialEq, Eq)]
struct State {
    uniform: u128,
    masks: u128,
    scc: bool,
    wide: bool,
}

pub(super) fn prove(p: &[Inst], wide: bool, pixel: bool) -> Option<()> {
    let isa = p.first()?.isa;
    let mut pc = 0;
    let mut starts = Vec::with_capacity(p.len());
    for i in p {
        (i.isa == isa).then_some(())?;
        starts.push(pc);
        pc += i.words();
    }
    let mut incoming = vec![None; p.len()];
    incoming[0] = Some(State {
        uniform: (1 << VCC_LO) - 1,
        masks: 1 << EXEC_LO,
        scc: false,
        wide,
    });
    let mut pending = vec![0];
    while let Some(k) = pending.pop() {
        let mut state = incoming[k]?;
        let mut edge = |to: usize, s: State| {
            let slot = incoming.get_mut(to)?;
            let mut next = s;
            if let Some(prev) = *slot {
                next.uniform &= prev.uniform;
                next.masks &= prev.masks;
                next.scc &= prev.scc;
                if next == prev {
                    return Some(());
                }
            }
            *slot = Some(next);
            pending.push(to);
            Some(())
        };
        let i = &p[k];
        match i.name() {
            "S_ENDPGM" => continue,
            "S_BRANCH" | "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" => {
                let offset = i.field("SIMM16")? as i16;
                let target = (starts[k] + i.words()).checked_add_signed(offset.into())?;
                edge(starts.binary_search(&target).ok()?, state)?;
                if i.name() == "S_BRANCH" {
                    continue;
                }
                state.scc.then_some(())?;
            }
            "S_CBRANCH_EXECZ" => {
                let offset = i.field("SIMM16")? as i16;
                let target = (starts[k] + i.words()).checked_add_signed(offset.into())?;
                let join = starts.binary_search(&target).ok()?;
                let body = p.get(k + 1..join)?;
                if body.is_empty()
                    || !body.iter().all(|i| {
                        matches!(i.name(), "V_MOV_B32" | "S_NOP")
                            && matches!(
                                i.encoding().name,
                                "ENC_VOP1" | "VOP1_INST_LITERAL" | "ENC_SOPP"
                            )
                    })
                    || !matches!(p[join].name(), "S_MOV_B32" | "S_MOV_B64")
                    || p[join].field("SDST") != Some(EXEC_LO)
                    || state.masks & (1 << EXEC_LO) == 0
                {
                    return None;
                }
                edge(join, state)?;
            }
            "EXP" if pixel && i.field("TGT")? <= 7 => (),
            _ => state.step(i)?,
        }
        edge(k + 1, state)?;
    }
    Some(())
}

#[derive(Clone, Copy)]
struct Value {
    uniform: bool,
    mask: bool,
}

const MASK: Value = Value {
    uniform: false,
    mask: true,
};
const SCALAR: Value = Value {
    uniform: true,
    mask: false,
};

fn registers(c: u32, wide: bool) -> Option<u128> {
    if !matches!(c, 0..=VCC_LO | EXEC_LO) || wide && !c.is_multiple_of(2) {
        return None;
    }
    Some((if wide { 3 } else { 1 }) << c)
}

impl State {
    fn read(&self, i: &Inst, c: u32, wide: bool) -> Option<Value> {
        let splat = match c {
            107 if !wide && self.wide && self.uniform & (1 << 107) != 0 => return Some(SCALAR),
            NULL | 128 | 193 => true,
            129..=192 | 194..=208 | 240..=248 => false,
            253 if self.scc => false,
            255 => match i.field("LITERAL")? {
                0 => true,
                u32::MAX => !wide,
                _ => false,
            },
            _ => {
                let bits = registers(c, wide)?;
                return Some(Value {
                    uniform: self.uniform & bits == bits,
                    mask: wide == self.wide && self.masks & (1 << c) != 0,
                });
            }
        };
        Some(Value {
            uniform: true,
            mask: splat,
        })
    }

    fn write(&mut self, d: u32, wide: bool, v: Value) -> Option<()> {
        if d == NULL {
            return Some(());
        }
        let bits = registers(d, wide)?;
        let mask = v.mask && wide == self.wide;
        if d == EXEC_LO || d == VCC_LO {
            mask.then_some(())?;
        } else if self.wide && !wide {
            (self.uniform & bits != 0).then_some(())?;
        }
        (mask || v.uniform).then_some(())?;
        self.uniform &= !bits;
        self.masks &= !bits;
        if self.wide {
            self.masks &= !(1 << (d & !1));
        }
        if v.uniform && d < VCC_LO {
            self.uniform |= bits;
        }
        if mask {
            self.masks |= 1 << d;
        }
        Some(())
    }

    fn step(&mut self, i: &Inst) -> Option<()> {
        if let Some(dst) = ps5_zero_ballot(i) {
            self.write(dst, self.wide, MASK)?;
            if dst != NULL {
                self.uniform |= registers(dst, self.wide)?;
            }
            return Some(());
        }
        match i.encoding().name {
            "ENC_VOP1"
            | "VOP1_INST_LITERAL"
            | "ENC_VOP2"
            | "VOP2_INST_LITERAL"
            | "ENC_VOPC"
            | "VOPC_INST_LITERAL"
            | "VOPC_VOP_SDWA_SDST_ENC"
            | "ENC_VOP3"
            | "VOP3_INST_LITERAL"
            | "VOP3_SDST_ENC"
            | "VOP3_SDST_ENC_INST_LITERAL" => self.vector(i),
            "ENC_SOP1" | "SOP1_INST_LITERAL" | "ENC_SOP2" | "SOP2_INST_LITERAL" | "ENC_SOPC"
            | "SOPC_INST_LITERAL" => self.scalar(i),
            "ENC_SOPP" => matches!(
                i.name(),
                "S_NOP" | "S_WAITCNT" | "S_CLAUSE" | "S_WAITCNT_DEPCTR"
            )
            .then_some(()),
            "ENC_EXP" => matches!(i.field("TGT")?, 12 | 32..=63).then_some(()),
            "ENC_SMEM" | "ENC_FLAT_GLBL" | "ENC_MUBUF" => self.load(i),
            _ => None,
        }
    }

    fn scalar(&mut self, i: &Inst) -> Option<()> {
        let name = i.name();
        let wide = name.ends_with("64");
        let a = self.read(i, i.field("SSRC0")?, wide)?;
        if i.encoding().name.contains("SOPC") {
            let b = self.read(i, i.field("SSRC1")?, wide)?;
            self.scc = a.uniform && b.uniform;
            return self.scc.then_some(());
        }
        let d = i.field("SDST")?;
        if name.contains("_SAVEEXEC_") || name.contains("_WREXEC_") {
            (wide == self.wide && a.mask && d != EXEC_LO).then_some(())?;
            self.scc = false;
            self.uniform &= !registers(EXEC_LO, wide)?;
            return self.write(d, wide, MASK);
        }
        let op = name
            .strip_suffix("_B32")
            .or_else(|| name.strip_suffix("_B64"));
        let value = match op {
            Some("S_MOV") => a,
            Some("S_NOT") => {
                self.scc = a.uniform;
                a
            }
            Some(
                "S_AND" | "S_OR" | "S_XOR" | "S_ANDN2" | "S_ORN2" | "S_NAND" | "S_NOR" | "S_XNOR",
            ) => {
                let b = self.read(i, i.field("SSRC1")?, wide)?;
                self.scc = a.uniform && b.uniform;
                Value {
                    uniform: self.scc,
                    mask: a.mask && b.mask,
                }
            }
            _ => {
                let b = self.read(i, i.field("SSRC1")?, wide)?;
                (a.uniform && b.uniform).then_some(())?;
                match name {
                    "S_ADD_U32" | "S_SUB_U32" | "S_ADD_I32" | "S_SUB_I32" | "S_LSHL_B32"
                    | "S_LSHR_B32" | "S_ASHR_I32" => self.scc = true,
                    "S_ADDC_U32" | "S_SUBB_U32" | "S_CSELECT_B32" if self.scc => (),
                    "S_MUL_I32" => (),
                    _ => return None,
                }
                SCALAR
            }
        };
        self.write(d, wide, value)
    }

    fn vector(&mut self, i: &Inst) -> Option<()> {
        let name = i.name();
        let cmp = name.starts_with("V_CMP");
        let carry = name.contains("_CO_");
        let encoding = i.encoding().name;
        let extended = encoding.contains("VOP3");
        let sdwa = encoding == "VOPC_VOP_SDWA_SDST_ENC";
        let dest = if name.starts_with("V_CMPX_") {
            Some(EXEC_LO)
        } else if cmp || carry {
            Some(if sdwa && i.field("SD")? == 1 {
                i.field("SDST")?
            } else if !extended {
                VCC_LO
            } else if cmp {
                i.field("VDST")?
            } else {
                i.field("SDST")?
            })
        } else {
            None
        };
        if [
            "LANE", "MOVREL", "MBCNT", "PERM", "WAVE", "DIV_", "_DPP", "SWAPREL",
        ]
        .iter()
        .any(|part| name.contains(part))
        {
            return None;
        }
        let mut mask = VCC_LO;
        for operand in i.op().operands.iter().filter(|o| o.input) {
            let Some(field) = operand.field else { continue };
            let c = i.field(field)?;
            if operand.format == "NUM_M64" {
                mask = c;
            } else if if sdwa {
                match field {
                    "VSRC0" => i.field("S0")? == 1,
                    "VSRC1" => i.field("S1")? == 1,
                    _ => return None,
                }
            } else {
                !matches!(field, "VSRC1" | "LITERAL") && c < 256
            } {
                let wide = operand.bits == 64;
                self.read(i, c, wide)?.uniform.then_some(())?;
                if self.wide
                    && let Some(d) = dest
                    && d != NULL
                    && c < 128
                    && c != NULL
                {
                    (registers(d, true)? & registers(c, wide)? == 0).then_some(())?;
                }
            }
        }
        if name == "V_CNDMASK_B32" || name.contains("_CO_CI_") {
            self.read(i, mask, self.wide)?.mask.then_some(())?;
        }
        if let Some(d) = dest {
            self.write(d, self.wide, MASK)?;
        }
        Some(())
    }

    fn load(&mut self, i: &Inst) -> Option<()> {
        let range = |start: u32, count: u32| {
            (start + count <= VCC_LO
                && (start..start + count).all(|r| self.uniform & (1 << r) != 0))
            .then_some(())
        };
        let name = i.name();
        if name.starts_with("GLOBAL_LOAD_") {
            let addr = i.field("SADDR")?;
            if addr != NULL {
                range(addr, 2)?;
            }
            return (i.field("LDS")? == 0).then_some(());
        }
        self.read(i, i.field("SOFFSET")?, false)?
            .uniform
            .then_some(())?;
        if name.starts_with("BUFFER_LOAD_") {
            (i.field("LDS")? == 0).then_some(())?;
            return range(4 * i.field("SRSRC")?, 4);
        }
        let (ty, words) = if let Some(ty) = name.strip_prefix("S_BUFFER_LOAD_") {
            (ty, 4)
        } else {
            (name.strip_prefix("S_LOAD_")?, 2)
        };
        range(2 * i.field("SBASE")?, words)?;
        let n = match ty {
            "DWORD" => 1,
            "DWORDX2" => 2,
            "DWORDX4" => 4,
            "DWORDX8" => 8,
            "DWORDX16" => 16,
            _ => return None,
        };
        let d = i.field("SDATA")?;
        (d + n <= VCC_LO).then_some(())?;
        for r in d..d + n {
            self.write(r, false, SCALAR)?;
        }
        Some(())
    }
}
