use super::{Arg, EXEC_LO, Inst, Res, SIGN, Subword, Tx, op, unsupported};
use crate::lower::valu::Src;

#[derive(Clone, Copy)]
pub(in crate::lower::valu) enum Binary {
    MaxLow,
    MaxHigh,
    SubHigh,
}

/// RDNA 2 Table 88. Match every SDWA control bit including the scalar
/// selectors and reserved bits. Both destinations require DST_U=PRESERVE.
const FORMS: [(&str, u32, Binary); 3] = [
    ("V_MAX_F16", 0x0005_8634, Binary::MaxLow),
    ("V_MAX_F16", 0x0005_8635, Binary::MaxHigh),
    ("V_SUB_F16", 0x0006_0615, Binary::SubHigh),
];

pub(in crate::lower::valu) fn binary(i: &Inst) -> Option<Binary> {
    FORMS
        .iter()
        .find_map(|&(name, bits, op)| (i.name() == name && i.raw[1] >> 8 == bits).then_some(op))
}

impl Tx {
    /// RDNA 2 §12.7 ops 51, 57. DWORD inputs contribute their low word.
    /// Subtraction as a * (+1) + (-b) is exact before the single FP16
    /// rounding. No arithmetic NaN payload can leave the checked group.
    pub(in crate::lower::valu) fn wave_preserve(&mut self, i: &Inst, kind: Binary) -> Res<()> {
        if !self.wave_result_mode(i) || self.dx10_clamp.is_none() && !self.observing_wave() {
            return unsupported(i, "wave SDWA half mode");
        }
        let dst = self.vfield(i, "VDST")?;
        let a = self.vfield(i, "VSRC0")?;
        let b = self.vfield(i, "VSRC1")?;
        let (src, second, target, fault) = match kind {
            Binary::MaxLow | Binary::MaxHigh => {
                if !(128..=208).contains(&a) {
                    return unsupported(i, "wave MAX inline integer");
                }
                (self.half_source(i, a)?, 5, self.vfield(i, "DST_SEL")?, None)
            }
            Binary::SubHigh => {
                let Some(stop) = self.mix_stop.take().filter(|stop| stop.select == 5) else {
                    return unsupported(i, "wave SUB half NaN payload unproved");
                };
                (Src::Vgpr(a), 4, 5, Some(stop.fault))
            }
        };
        let a = Arg {
            src,
            select: Subword::new(i, 4)?,
            sext: false,
            abs: false,
            neg: false,
        };
        let b = Arg {
            src: Src::Vgpr(b),
            select: Subword::new(i, second)?,
            ..a
        };
        let target = Subword::new(i, target)?;
        let exec = self.sreg(EXEC_LO);
        self.lanes(exec, |t, lane| {
            let x = t.arg(a, lane);
            let y = t.arg(b, lane);
            let x = t.half_parts(x);
            let result = if let Some(fault) = fault {
                let one = t.cu(0x3c00);
                let neg = t.opk(op::BITWISE_XOR, y, SIGN);
                let parts = [x, t.half_parts(one), t.half_parts(neg)];
                let bits = t.half_math(i.name(), parts);
                let nan = t.half_parts(bits).nan;
                t.arithmetic_fault(fault, nan);
                bits
            } else {
                let y = t.half_parts(y);
                let max = t.half_order(x, y, true);
                t.half_output(max.bits, 0, true)
            };
            target.store(t, dst, lane, result, 2);
            Ok(())
        })
    }
}
