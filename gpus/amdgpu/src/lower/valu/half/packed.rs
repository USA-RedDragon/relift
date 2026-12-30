use super::{Arg, EXEC_LO, Inst, Res, SIGN, Subword, Tx, op, unsupported};

pub(in crate::lower) fn accepts(i: &Inst) -> bool {
    i.isa == crate::Isa::Ps5
        && matches!(i.encoding().name, "ENC_VOP3P" | "VOP3P_INST_LITERAL")
        && matches!(i.op().opcode, 14..=18)
}

impl Tx {
    pub(in crate::lower::valu) fn packed_half(&mut self, i: &Inst) -> Res<()> {
        let clamp = self.vfield(i, "CLAMP")? != 0;
        if clamp && self.dx10_clamp.is_none() {
            return unsupported(i, "unknown DX10_CLAMP");
        }
        let dst = self.vfield(i, "VDST")?;
        let lo = self.vfield(i, "OP_SEL")?;
        let hi = self.vfield(i, "OP_SEL_HI")? | self.vfield(i, "OP_SEL_HI_2")? << 2;
        let neg = [self.vfield(i, "NEG")?, self.vfield(i, "NEG_HI")?];
        let count = if i.name() == "V_PK_FMA_F16" { 3 } else { 2 };
        let mut args = Vec::with_capacity(count);
        for field in ["SRC0", "SRC1", "SRC2"].into_iter().take(count) {
            let code = self.vfield(i, field)?;
            args.push(self.half_source(i, code)?);
        }
        let exec = self.sreg(EXEC_LO);
        self.lanes(exec, |t, lane| {
            let mut halves = [0; 2];
            for (k, sel) in [lo, hi].into_iter().enumerate() {
                let mut x = [t.cu(0); 3];
                for (n, &src) in args.iter().enumerate() {
                    let arg = Arg {
                        src,
                        select: Subword::new(i, 4 + (sel >> n & 1))?,
                        sext: false,
                        abs: false,
                        neg: false,
                    };
                    let bits = t.arg(arg, lane);
                    x[n] = if neg[k] & (1 << n) != 0 {
                        t.opk(op::BITWISE_XOR, bits, SIGN)
                    } else {
                        bits
                    };
                }
                if i.name() == "V_PK_ADD_F16" {
                    x[2] = x[1];
                    x[1] = t.cu(0x3c00);
                }
                let parts = x.map(|bits| t.half_parts(bits));
                let value = match i.name() {
                    "V_PK_MIN_F16" => t.half_order(parts[0], parts[1], false).bits,
                    "V_PK_MAX_F16" => t.half_order(parts[0], parts[1], true).bits,
                    "V_PK_MUL_F16" => t.half_math("V_MUL_F16", parts),
                    _ => t.half_math("V_FMA_F16", parts),
                };
                halves[k] = t.half_output(value, 0, clamp);
            }
            let high = t.opk(op::SHIFT_LEFT_LOGICAL, halves[1], 16);
            let result = t.op(op::BITWISE_OR, halves[0], high);
            t.set_vreg(dst, lane, result);
            Ok(())
        })
    }
}
