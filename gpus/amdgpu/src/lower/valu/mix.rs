use super::{Arg, EXEC_LO, Inst, Res, Subword, Tx, op, unsupported};

/// RDNA 2 §12 VOP3P op 32. Return each operand code and the required
/// VGPR halves (1 low, 2 high, 3 full) for the checked pixel forms.
pub fn ps5_pixel_mix_sources(i: &Inst) -> Option<[(u32, u8); 3]> {
    if i.isa != crate::Isa::Ps5 || i.name() != "V_FMA_MIX_F32" || i.encoding().name != "ENC_VOP3P" {
        return None;
    }
    let [w, z, ..] = i.raw;
    let src = [z & 511, z >> 9 & 511, z >> 18 & 511];
    let sel = w >> 11 & 7;
    let half = (z >> 27 & 3) | (w >> 12 & 4);
    let abs = w >> 8 & 7;
    let neg = z >> 29;
    if w & 0x0380_8000 != 0 || sel & !half != 0 || src[0] < 256 || src[1] < 256 {
        return None;
    }
    match (src[2], half, abs, neg) {
        (128..=208 | 240..=248, 1..=3, 0, 4) => (),
        (256.., 2, 3 | 7, 0) | (256.., 3, 0, 2) => (),
        (256.., 3, 0, 0) if matches!(sel, 0 | 3) => (),
        _ => return None,
    }
    Some(mix_sources(src, sel, half))
}

pub(super) fn mix_sources(src: [u32; 3], sel: u32, half: u32) -> [(u32, u8); 3] {
    std::array::from_fn(|n| {
        let mask = if half & (1 << n) == 0 {
            3
        } else {
            1 << (sel >> n & 1)
        };
        (src[n], mask)
    })
}

impl Tx {
    /// gfx1036 graphics, IEEE clear: the first NaN keeps its modified
    /// bits. An invalid product takes priority over a NaN addend.
    pub(in crate::lower::valu) fn mix_special(
        &mut self,
        a: u32,
        b: u32,
        c: u32,
        finite: u32,
    ) -> u32 {
        let [x, y, z] = [a, b, c].map(|v| self.opk(op::BITWISE_AND, v, 0x7fff_ffff));
        let [ai, bi, ci] = [x, y, z].map(|v| self.testk(op::I_EQUAL, v, 0x7f80_0000));
        let prod_inf = self.or_b(ai, bi);
        let sign = self.op(op::BITWISE_XOR, a, b);
        let sign = self.opk(op::BITWISE_AND, sign, 0x8000_0000);
        let inf = self.opk(op::BITWISE_OR, sign, 0x7f80_0000);
        let opposite = self.test(op::I_NOT_EQUAL, inf, c);
        let opposite = self.and_b(ci, opposite);
        let prod = self.selk_keep(opposite, 0xffc0_0000, inf);
        let result = self.sel(ci, c, finite);
        let result = self.sel(prod_inf, prod, result);
        let cn = self.is_nan(c);
        let result = self.sel(cn, c, result);
        let az = self.testk(op::I_EQUAL, x, 0);
        let bz = self.testk(op::I_EQUAL, y, 0);
        let zero = self.or_b(az, bz);
        let invalid = self.and_b(prod_inf, zero);
        let result = self.selk_keep(invalid, 0xffc0_0000, result);
        let bn = self.is_nan(b);
        let result = self.sel(bn, b, result);
        let an = self.is_nan(a);
        self.sel(an, a, result)
    }

    pub(in crate::lower) fn pixel_mix(&mut self, i: &Inst) -> Res<()> {
        let Some(sources) = ps5_pixel_mix_sources(i) else {
            return unsupported(i, "pixel MIX sources or modifiers");
        };
        self.emit_mix(i, sources, 6, false)
    }

    pub(super) fn emit_mix(
        &mut self,
        i: &Inst,
        sources: [(u32, u8); 3],
        select: u32,
        clamp: bool,
    ) -> Res<()> {
        let stop = if select != 6 && !clamp {
            let Some(stop) = self.mix_stop.take().filter(|stop| stop.select == select) else {
                return unsupported(i, "MIX half NaN payload unproved");
            };
            Some(stop.fault)
        } else {
            None
        };
        let target = Subword::new(i, select)?;
        let dst = self.vfield(i, "VDST")?;
        let abs = self.vfield(i, "NEG_HI")?;
        let neg = self.vfield(i, "NEG")?;
        let mut args = Vec::with_capacity(3);
        for (code, mask) in sources {
            args.push(Arg {
                src: self.vsrc(i, code)?,
                select: Subword::new(i, 3 + u32::from(mask))?,
                sext: false,
                abs: false,
                neg: false,
            });
        }
        let exec = self.sreg(EXEC_LO);
        self.lanes(exec, |t, lane| {
            let [a, b, c] = std::array::from_fn(|n| {
                let mut x = t.arg(args[n], lane);
                if sources[n].1 != 3 {
                    x = t.expand_half(x);
                }
                if abs & (1 << n) != 0 {
                    x = t.opk(op::BITWISE_AND, x, 0x7fff_ffff);
                }
                if neg & (1 << n) != 0 {
                    x = t.opk(op::BITWISE_XOR, x, 0x8000_0000);
                }
                x
            });
            let half = select != 6;
            let result = t.interp_fma(a, b, c, half, true);
            let result = if clamp && half {
                let bits = t.expand_half(result);
                let saturated = t.unit_clamp(bits, true);
                t.half_rtz(saturated)
            } else if clamp {
                t.unit_clamp(result, true)
            } else {
                result
            };
            if let Some(fault) = stop {
                let mag = t.opk(op::BITWISE_AND, result, 0x7fff);
                let nan = t.testk(op::U_GREATER_THAN, mag, 0x7c00);
                let flag = t.selk(nan, 1 << 11, 0);
                let old = t.ld(fault);
                let next = t.op(op::BITWISE_OR, old, flag);
                t.st(fault, next);
            }
            target.store(t, dst, lane, result, 2);
            Ok(())
        })
    }
}
