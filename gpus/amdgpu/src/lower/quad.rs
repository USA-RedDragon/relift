mod discard;
pub use discard::lower_guarded_discard;
mod join;
use super::tx::Tx;
use crate::Inst;
pub use join::{QuadTexture, lower_quad_snapshot, lower_quad_texture};
use relift_gpu_nv::spirv::op;

/// RDNA 2 §§6.2.2, 6.8, 13.3: VOP2 SDWA DWORD, DST_U=0, no SEXT.
#[derive(Clone, Copy)]
enum Sdwa {
    AddAbs,
    MulNeg,
    MulHalf,
    MulClamp,
}

impl Sdwa {
    fn decode(i: &Inst) -> Result<Self, String> {
        if i.encoding().name == "VOP2_VOP_SDWA" {
            match (i.name(), i.raw[1] >> 8) {
                ("V_ADD_F32", 0x262606) => return Ok(Self::AddAbs),
                ("V_MUL_F32", 0x061606) => return Ok(Self::MulNeg),
                ("V_MUL_F32", 0x0606c6) => return Ok(Self::MulHalf),
                ("V_MUL_F32", 0x060626) => return Ok(Self::MulClamp),
                _ => (),
            }
        }
        Err("pixel quad SDWA modifiers".into())
    }
}

impl Tx {
    pub(super) fn quad_sdwa(&mut self, i: &Inst, dx10: Option<bool>) {
        let kind = Sdwa::decode(i).expect("validated quad SDWA");
        let zero = self.cu(0);
        let a = self.vreg(i.raw[1] & 255, zero);
        let b = self.vreg(i.raw[0] >> 9 & 255, zero);
        let (opcode, a, b) = match kind {
            Sdwa::AddAbs => (
                op::F_ADD,
                self.opk(op::BITWISE_AND, a, 0x7fff_ffff),
                self.opk(op::BITWISE_AND, b, 0x7fff_ffff),
            ),
            Sdwa::MulNeg => (op::F_MUL, self.opk(op::BITWISE_XOR, a, 0x8000_0000), b),
            Sdwa::MulHalf | Sdwa::MulClamp => (op::F_MUL, a, b),
        };
        let a = self.flush_bits(a);
        let b = self.flush_bits(b);
        let result = self.farith(opcode, a, b);
        let result = self.flush_bits(result);
        let invalid = self.is_nan(result);
        let result = if matches!(kind, Sdwa::MulHalf) {
            let minus_zero = self.testk(op::I_EQUAL, result, 0x8000_0000);
            let result = self.sel(minus_zero, zero, result);
            let half = self.cu(0x3f00_0000);
            let scaled = self.farith(op::F_MUL, result, half);
            self.flush_bits(scaled)
        } else {
            result
        };
        let nan = self.cu(0xffc0_0000);
        let result = self.sel(invalid, nan, result);
        let b_nan = self.is_nan(b);
        let result = self.sel(b_nan, b, result);
        let a_nan = self.is_nan(a);
        let result = self.sel(a_nan, a, result);
        let result = if matches!(kind, Sdwa::MulClamp) {
            let nan = self.is_nan(result);
            let one = self.cu(0x3f80_0000);
            let negative = self.testk(op::U_GREATER_THAN, result, 0x7fff_ffff);
            let above = self.testk(op::U_GREATER_THAN, result, 0x3f80_0000);
            let upper = self.sel(above, one, result);
            let clamped = self.sel(negative, zero, upper);
            let on_nan = if dx10.expect("validated DX10_CLAMP") {
                zero
            } else {
                result
            };
            self.sel(nan, on_nan, clamped)
        } else {
            result
        };
        self.set_vreg(i.raw[0] >> 17 & 255, zero, result);
    }
}

#[derive(Clone, Copy)]
enum Value {
    Undefined,
    First(u32),
    Packed,
    Ready,
}

impl Value {
    fn require(self) -> Result<(), String> {
        match self {
            Self::Undefined => Err("pixel undefined VGPR on incoming edge".into()),
            Self::First(_) => Err("pixel incomplete interpolation".into()),
            Self::Packed => Err("pixel position quad reads packed data".into()),
            Self::Ready => Ok(()),
        }
    }
}

#[derive(Default)]
struct Masks {
    pairs: u128,
    compared: bool,
}

impl Masks {
    fn user(&self, s: u32) -> bool {
        s < 4 && self.pairs & (1 << (s & !1)) == 0
    }

    fn arithmetic(&self, i: &Inst, values: &mut [Value; 256], first: usize) -> Result<(), String> {
        let w = i.raw[0];
        let bits = i.raw[1];
        let vop3 = matches!(i.encoding().name, "ENC_VOP3" | "VOP3_INST_LITERAL");
        let d = if vop3 { w & 255 } else { w >> 17 & 255 } as usize;
        if d < first || vop3 && (w & 0xff00 != 0 || bits >> 27 != 0) {
            return Err("pixel arithmetic controls".into());
        }
        let a = if vop3 { bits } else { w } & 511;
        let b = if vop3 {
            bits >> 9 & 511
        } else {
            256 + (w >> 9 & 255)
        };
        let c = bits >> 18 & 511;
        let inline = matches!(a, 128..=208 | 240..=248);
        let read = |s: u32| -> Result<(), String> {
            if s < 256 {
                return Err("pixel needs VGPR".into());
            }
            values[(s & 255) as usize].require()
        };
        match (i.name(), i.encoding().name) {
            (
                "V_CVT_F32_UBYTE0" | "V_CVT_F32_UBYTE1" | "V_CVT_F32_UBYTE2" | "V_CVT_F32_UBYTE3",
                "ENC_VOP1",
            ) if self.user(a) => (),
            ("V_RCP_F32" | "V_EXP_F32" | "V_LOG_F32", "ENC_VOP1") => read(a)?,
            ("V_ADD_F32" | "V_MAC_F32", "ENC_VOP2") => {
                read(a)?;
                read(b)?;
                if i.name() == "V_MAC_F32" {
                    values[d].require()?;
                }
            }
            ("V_MUL_F32", "ENC_VOP2" | "VOP2_INST_LITERAL") => {
                if !inline && a != 255 {
                    read(a)?;
                }
                read(b)?;
            }
            ("V_MADAK_F32", "VOP2_INST_LITERAL" | "ENC_VOP2")
                if (inline || self.user(a)) && i.words() == 2 =>
            {
                read(b)?
            }
            ("V_MAD_F32", "ENC_VOP3") if inline && matches!(c, 128..=208 | 240..=248) => read(b)?,
            ("V_MAX3_F32", "ENC_VOP3") if inline => {
                read(b)?;
                read(c)?;
            }
            ("V_MED3_F32", "VOP3_INST_LITERAL") if inline && c == 255 => read(b)?,
            ("V_CNDMASK_B32", "ENC_VOP2" | "ENC_VOP3") => {
                let pair = if vop3 { c } else { 106 };
                if vop3 && pair >= 4 || pair > 106 || self.pairs & (1 << pair) == 0 {
                    return Err("pixel mask needs EXEC or zero".into());
                }
                read(a)?;
                read(b)?;
            }
            _ => {
                return Err(format!(
                    "pixel arithmetic form {} {}",
                    i.name(),
                    i.encoding().name
                ));
            }
        }
        values[d] = Value::Ready;
        Ok(())
    }
}

pub fn quad_permutation(i: &Inst) -> bool {
    i.encoding().name == "VOP1_VOP_DPP16"
        && i.name() == "V_MOV_B32"
        && i.raw[1] & 0xffff0000 == 0xff080000
        && i.raw[1] & 0xff00 != 0
}

/// RDNA 2 S_WQM_B64, DPP_QUAD_PERM and Vulkan fragment derivative groups.
pub fn prove_quad(program: &[Inst]) -> Result<bool, String> {
    prove(program, false)
}

pub fn prove_position_quad(program: &[Inst]) -> Result<bool, String> {
    prove(program, true)
}

fn prove(program: &[Inst], position: bool) -> Result<bool, String> {
    if program.iter().any(quad_permutation)
        && program.iter().any(|i| {
            !matches!(
                i.name(),
                "S_NOP"
                    | "S_MOV_B32"
                    | "S_MOV_B64"
                    | "S_WQM_B64"
                    | "V_INTERP_P1_F32"
                    | "V_INTERP_P2_F32"
                    | "V_MOV_B32"
                    | "EXP"
                    | "S_ENDPGM"
            )
        })
    {
        return Err("pixel quad permutation outside pure WQM".into());
    }
    let mut clamp = false;
    let mut values = [Value::Undefined; 256];
    if position {
        values[2..4].fill(Value::Ready);
    }
    let mut masks = Masks::default();
    let mut saved = None;
    let mut whole = false;
    let mut restored = false;
    let mut primitive = false;
    let mut broadcast = false;
    let mut exported = false;
    for (k, i) in program.iter().enumerate() {
        let w = i.raw[0];
        match i.name() {
            "S_ENDPGM" if exported && k + 1 == program.len() => return Ok(clamp),
            _ if exported => return Err("pixel quad instruction after export".into()),
            "S_NOP" if w == 0xbf800000 => (),
            "S_MOV_B32" if w == 0xbefc0304 => primitive = true,
            "S_MOV_B64" if saved.is_none() && w & 0xff80ffff == 0xbe80047e => {
                let pair = w >> 16 & 127;
                if !(6..=104).contains(&pair) || pair & 1 != 0 {
                    return Err("pixel quad EXEC save".into());
                }
                saved = Some(pair);
            }
            "S_WQM_B64" if saved.is_some() && !whole && !restored && w == 0xbefe0a7e => {
                whole = true
            }
            "S_MOV_B64" if whole && w & !255 == 0xbefe0400 && saved == Some(w & 255) => {
                whole = false;
                restored = true;
            }
            "S_MOV_B64" => return Err("pixel quad EXEC restore".into()),
            "V_INTERP_P1_F32" | "V_INTERP_P2_F32" if !position => {
                if !whole {
                    return Err("pixel inactive quad source".into());
                }
                let d = (w >> 18 & 255) as usize;
                let a = w >> 8 & 255;
                let first = i.name() == "V_INTERP_P1_F32";
                if !primitive || d < 2 || a > 1 || i.field("VSRC") != Some(u32::from(!first)) {
                    return Err("pixel quad center input".into());
                }
                values[d] = if first {
                    Value::First(a)
                } else if matches!(values[d],Value::First(b) if a==b) {
                    Value::Ready
                } else {
                    return Err("pixel quad interpolation provenance".into());
                };
            }
            "S_CMP_LE_U32" if whole && masks.user(w & 255) && matches!(w >> 8 & 255, 128..=192) => {
                masks.compared = true
            }
            "S_CSELECT_B64"
                if whole
                    && masks.compared
                    && w & 0xffff == 0x807e
                    && matches!(w >> 16 & 127, 0 | 2 | 106) =>
            {
                masks.pairs |= 1 << (w >> 16 & 127);
            }
            "V_ADD_F32" | "V_MUL_F32" if i.encoding().name == "VOP2_VOP_SDWA" => {
                if !whole {
                    return Err("pixel inactive quad source".into());
                }
                clamp |= matches!(Sdwa::decode(i)?, Sdwa::MulClamp);
                let d = (w >> 17 & 255) as usize;
                if d < 2 {
                    return Err("pixel quad center input".into());
                }
                values[(i.raw[1] & 255) as usize].require()?;
                values[(w >> 9 & 255) as usize].require()?;
                values[d] = Value::Ready;
            }
            "V_MOV_B32" | "V_SUB_F32" => {
                if !whole {
                    return Err("pixel inactive quad source".into());
                }
                let d = (w >> 17 & 255) as usize;
                let ctrl = i.raw[1] & !255;
                if d < 2
                    || !quad_permutation(i)
                        && !matches!(
                            (i.encoding().name, i.name(), ctrl),
                            ("VOP1_VOP_DPP16", "V_MOV_B32", 0xff080000)
                                | ("VOP2_VOP_DPP16", "V_SUB_F32", 0xff085500 | 0xff08aa00)
                        )
                {
                    return Err("pixel quad DPP modifiers".into());
                }
                values[(i.raw[1] & 255) as usize].require()?;
                if i.name() == "V_SUB_F32" {
                    values[(w >> 9 & 255) as usize].require()?;
                }
                values[d] = Value::Ready;
                broadcast = true;
            }
            "V_CVT_PKRTZ_F16_F32"
                if position && restored && i.encoding().name == "ENC_VOP2" && w & 256 != 0 =>
            {
                values[(w & 255) as usize].require()?;
                values[(w >> 9 & 255) as usize].require()?;
                values[(w >> 17 & 255) as usize] = Value::Packed;
            }
            "EXP" if position && w == 0xf8001c0f && restored && broadcast => {
                for v in &i.raw[1].to_le_bytes()[..2] {
                    if !matches!(values[usize::from(*v)], Value::Packed) {
                        return Err("pixel position quad requires packed pairs".into());
                    }
                }
                exported = true;
            }
            "EXP" if !position && w == 0xf800180f && broadcast => {
                if !restored {
                    return Err("pixel quad export without EXEC restore".into());
                }
                for v in i.raw[1].to_le_bytes() {
                    values[usize::from(v)].require()?;
                }
                exported = true;
            }
            name if whole && name.starts_with("V_") => masks.arithmetic(i, &mut values, 2)?,
            _ => return Err(format!("pixel quad unsupported {}", i.name())),
        }
    }
    Err("pixel quad missing end".into())
}
