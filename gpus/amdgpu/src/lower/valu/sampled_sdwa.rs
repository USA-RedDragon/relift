use super::{Arg, EXEC_LO, Res, Subword, Tx, op, unsupported};
use crate::Inst;

/// RDNA 2 §§6.2.1, 6.8, 12.8 and table 88. FP32 to FP32, or
/// expansion of one binary16 word. No implicit second vector source.
pub(in crate::lower) fn unary(i: &Inst) -> bool {
    i.isa == crate::Isa::Ps5
        && i.encoding().name == "VOP1_VOP_SDWA"
        && matches!(i.op().opcode, 11 | 32..=37 | 39 | 42 | 46 | 51)
}

pub(in crate::lower) fn source(i: &Inst) -> Res<u32> {
    let z = i.raw[1];
    let sel = z >> 16 & 7;
    if z & 0xff40_0000 != 0 || sel == 7 {
        return unsupported(i, "SDWA reserved source");
    }
    if z & 0x0008_0000 != 0 {
        return unsupported(i, "SDWA float SEXT");
    }
    if sel < 4 {
        return unsupported(i, "SDWA float byte select");
    }
    if (i.op().opcode == 11) != (sel < 6) {
        return unsupported(i, "SDWA float source width");
    }
    if z & 0x1f00 != 0x0600 {
        return unsupported(i, "SDWA partial destination or DST_U");
    }
    if z & 0x2000 != 0 {
        return unsupported(i, "SDWA unary CLAMP");
    }
    if z & 0xc000 != 0 {
        return unsupported(i, "SDWA unary OMOD");
    }
    let code = z & 255;
    if z & 0x0080_0000 == 0 {
        Ok(256 + code)
    } else if code <= 105 || sel == 6 && matches!(code, 128..=208 | 240..=248) {
        Ok(code)
    } else {
        unsupported(i, "SDWA unary scalar source")
    }
}

impl Tx {
    pub(super) fn sampled_unary(&mut self, i: &Inst) -> Res<()> {
        let z = i.raw[1];
        let src = self.vsrc(i, source(i)?)?;
        let select = Subword::new(i, z >> 16 & 7)?;
        let input = Arg {
            src,
            select,
            sext: false,
            abs: false,
            neg: false,
        };
        let sign = 1u32 << (select.width - 1);
        let dst = i.raw[0] >> 17 & 255;
        let exec = self.sreg(EXEC_LO);
        self.lanes(exec, |t, lane| {
            let mut a = t.arg(input, lane);
            if z & 0x0020_0000 != 0 {
                a = t.opk(op::BITWISE_AND, a, !sign);
            }
            if z & 0x0010_0000 != 0 {
                a = t.opk(op::BITWISE_XOR, a, sign);
            }
            let value = match i.op().opcode {
                11 => t.expand_half(a),
                37 => t.ps5_exp(a),
                39 => t.ps5_log(a),
                46 if t.pixel_rsq => t.rsq_bits(a),
                51 if t.pixel_sqrt => t.sampled_sqrt_bits(a),
                32..=36 | 42 => t.vvalue(i, &[a], lane, a, a)?,
                _ => return unsupported(i, "SDWA unary math mode"),
            };
            t.set_vreg(dst, lane, value);
            Ok(())
        })
    }
}

/// RDNA 2 §12.7: VOP2 3 ADD, 4 SUB, 5 SUBREV, 8 MUL, 15 MIN, 16 MAX.
/// §§6.2.1–2, 6.8 and 13.3: full DWORDs, no SEXT; ABS then NEG on
/// floating operands only. OMOD applies to the rounded result before CLAMP.
pub(in crate::lower) fn modified(i: &Inst) -> bool {
    let z = i.raw[1];
    i.isa == crate::Isa::Ps5
        && i.encoding().name == "VOP2_VOP_SDWA"
        && matches!(i.op().opcode, 3..=5 | 8 | 15 | 16)
        && z & 0x4f4f_1f00 == 0x0606_0600
        && z & 0xe000 != 0
        && i.op()
            .operands
            .iter()
            .all(|o| o.bits == 32 && o.format == "NUM_F32")
}
