use crate::Inst;
use crate::cfg::ngg;
use crate::lower::{
    Register,
    tx::{EXEC_LO, VCC_LO},
    valu::Subword,
};
use Register::{Scalar as S, Vector as V};

type Check = Result<(), &'static str>;
const UNKNOWN: &str = "unknownEffect";

#[derive(Default)]
struct Legacy {
    read: Vec<Register>,
    write: Vec<Register>,
}

pub(super) fn waits(i: &Inst) -> Option<(Vec<Register>, Vec<Register>)> {
    let mut e = Legacy::default();
    if observed_form(i) {
        let row = super::super::fast_aot::observe_form(i).ok()?;
        return Some((
            row.read.into_iter().collect(),
            row.write.into_iter().collect(),
        ));
    }
    if i.name().starts_with("V_") {
        e.valu(i)
    } else {
        e.salu(i)
    }
    .ok()?;
    Some((e.read, e.write))
}

fn observed_form(i: &Inst) -> bool {
    match i.name() {
        "IMAGE_GET_RESINFO" => i.encoding().name == "ENC_MIMG",
        "S_ANDN2_B64" => true,
        "V_RCP_F32" | "V_CVT_F32_UBYTE0" | "V_CVT_F32_UBYTE1" | "V_CVT_F32_UBYTE2"
        | "V_CVT_F32_UBYTE3" | "V_MAX_F32" | "V_MIN_F32" | "V_MAD_F32" | "V_CMP_NEQ_F32" => {
            !i.encoding().name.contains("DPP")
        }
        _ => false,
    }
}

pub(super) fn destination(i: &Inst) -> Result<u8, &'static str> {
    if crate::lower::valu::wave_half::handles(i) {
        return crate::lower::valu::wave_half::written_bytes(i).ok_or("effect");
    }
    let name = i.name();
    let enc = i.encoding().name;
    let local = match enc {
        _ if observed_form(i) => true,
        "ENC_DS" => matches!(name, "DS_READ_B32" | "DS_WRITE_B32"),
        "ENC_EXP" => true,
        "ENC_MTBUF" => crate::lower::tx::Tx::mtbuf_shape(i).is_ok(),
        "ENC_MUBUF" => {
            name == "BUFFER_LOAD_USHORT"
                || name.starts_with("BUFFER_LOAD_DWORD")
                || name.starts_with("BUFFER_LOAD_FORMAT_X")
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
    let (dst, unused) = Subword::sdwa_destination(i, true)?;
    Ok(dst.written_bytes(unused))
}

impl Legacy {
    fn source(&mut self, code: u32, width: u32) {
        match code {
            0..=127 => self.read.extend((code..code + width).map(S)),
            251 => self.source(VCC_LO, 2),
            256..=511 => self.read.push(V(code - 256)),
            _ => {}
        }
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
