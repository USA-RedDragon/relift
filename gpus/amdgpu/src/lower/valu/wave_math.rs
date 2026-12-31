use super::{EXEC_LO, Inst, Res, Tx, unsupported};

#[derive(Clone, Copy, PartialEq, Eq)]
enum Unary {
    Rsq,
    Sqrt,
    Trig,
}

const UNARY: [(&str, Unary); 4] = [
    ("V_RSQ_F32", Unary::Rsq),
    ("V_SQRT_F32", Unary::Sqrt),
    ("V_SIN_F32", Unary::Trig),
    ("V_COS_F32", Unary::Trig),
];

/// Some(true) requires an independently supplied ABI 3 graphics table.
pub(in crate::lower) fn table_requirement(i: &Inst) -> Option<bool> {
    let (_, kind) = UNARY.iter().find(|(name, _)| *name == i.name())?;
    (i.encoding().name == "ENC_VOP1" && matches!(i.field("SRC0"), Some(256..=511)))
        .then_some(*kind != Unary::Sqrt)
}

impl Tx {
    pub(in crate::lower) fn wave_float(&mut self, i: &Inst, bank: bool) -> Option<Res<()>> {
        if i.name() == "V_MUL_F32" && i.encoding().name == "VOP2_VOP_SDWA" {
            let reason = match (i.field("CLAMP")?, i.field("OMOD")?) {
                (0, 0) => return None,
                (0, 3) => "MUL half needs pre-round underflow proof",
                (0, 1) => "MUL double needs pre-round underflow proof",
                (1, 0) => "MUL clamp needs pre-round underflow proof",
                _ => "MUL modifier combination unproved",
            };
            return Some(unsupported(i, reason));
        }
        let (_, kind) = UNARY.iter().copied().find(|(name, _)| *name == i.name())?;
        let src = i.field("SRC0").unwrap_or(0);
        if table_requirement(i).is_none() {
            return Some(unsupported(i, "wave math requires plain VOP1 VGPR"));
        }
        if kind != Unary::Sqrt {
            if !bank {
                return Some(unsupported(i, "wave math requires graphics math ABI 3"));
            }
            self.gfx_trig = true;
            self.table_abi = 3;
        }
        if kind == Unary::Trig {
            return Some(self.trig_vop1(i, src));
        }
        let dst = i.field("VDST").unwrap();
        let exec = self.sreg(EXEC_LO);
        Some(self.lanes(exec, |t, lane| {
            let bits = t.vreg(src - 256, lane);
            let result = if kind == Unary::Rsq {
                t.rsq_bits(bits)
            } else {
                t.sampled_sqrt_bits(bits)
            };
            t.set_vreg(dst, lane, result);
            Ok(())
        }))
    }
}
