use crate::{Decode, Inst, Isa};

/// RDNA2 §§12.11–12.12. The two encodings exchange the positions of the
/// attribute and VGPR fields. Only the packed forms have an ATTR_WORD.
const FORMS: [(&str, u32); 6] = [
    ("V_INTERP_P1_F32", 512),
    ("V_INTERP_P2_F32", 513),
    ("V_INTERP_MOV_F32", 514),
    ("V_INTERP_P1LL_F16", 834),
    ("V_INTERP_P1LV_F16", 835),
    ("V_INTERP_P2_F16", 858),
];

impl super::SampledInputs {
    pub(crate) fn parameter(i: &Inst) -> Result<Inst, &'static str> {
        let Some(&(_, op)) = FORMS.iter().find(|&&(name, _)| name == i.name()) else {
            return Err("parameter opcode");
        };
        if i.encoding().name == "ENC_VINTRP" && op <= 514 {
            return Ok(*i);
        }
        if i.encoding().name != "ENC_VOP3" || u32::from(i.op().opcode) != op {
            return Err("parameter VOP3 encoding");
        }
        let [w, z, ..] = i.raw;
        let src = z >> 9 & 511;
        let extra = z >> 18 & 511;
        let allowed = if op == 858 { 0x4000 } else { 0 };
        if w & 0xff00 & !allowed != 0 || z >> 27 != 0 {
            return Err("parameter modifiers");
        }
        if op >= 834 {
            if src < 256 || if op == 834 { extra != 0 } else { extra < 256 } {
                return Err("FP16 parameter operands");
            }
            return Ok(*i);
        }
        if z & 256 != 0 || extra != 0 || if op == 514 { src > 2 } else { src < 256 } {
            return Err("FP32 parameter operands");
        }
        let canonical = 0xc8000000
            | (w & 255) << 18
            | (op - 512) << 16
            | (z & 63) << 10
            | (z >> 6 & 3) << 8
            | (src & 255);
        Isa::Ps5
            .decode(&[canonical])
            .map_err(|_| "parameter projection")
    }
}
