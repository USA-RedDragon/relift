use super::{Arg, EXEC_LO, Inst, Res, Subword, Tx, half, mix, unsupported};

/// One definition in original instruction words. Half zero is low. Lanes
/// include every possibly active physical lane at the write on every path.
#[derive(Debug, PartialEq, Eq)]
pub(in crate::lower) struct HalfUse {
    pub(in crate::lower) word: usize,
    pub(in crate::lower) vgpr: u32,
    pub(in crate::lower) lanes: u64,
    pub(in crate::lower) half: u8,
}

/// The all-path tracker supplies possible reads of this half before its
/// next definite replacement. None means coverage could not be proved.
pub(in crate::lower) struct NarrowTracking {
    pub(in crate::lower) word: usize,
    pub(in crate::lower) may_exec: u64,
    pub(in crate::lower) later: Box<dyn FnOnce(HalfUse) -> Option<u64>>,
}

/// One instruction only. The caller supplies the sticky FAST fault variable
/// and must suppress every later effect of a failed group, including export.
pub(in crate::lower) struct MixStop {
    pub(in crate::lower) fault: u32,
    pub(in crate::lower) select: u32,
}

#[derive(Clone, Copy)]
enum Form {
    Expand,
    Narrow,
    Pack,
    Max,
    Preserve(half::wave::Binary),
    OtherSub,
    Mix(u32),
}

const FORMS: [(&str, Form); 7] = [
    ("V_CVT_F32_F16", Form::Expand),
    ("V_CVT_F16_F32", Form::Narrow),
    ("V_CVT_PKRTZ_F16_F32", Form::Pack),
    ("V_MAX_F16", Form::Max),
    ("V_FMA_MIX_F32", Form::Mix(6)),
    ("V_FMA_MIXLO_F16", Form::Mix(4)),
    ("V_FMA_MIXHI_F16", Form::Mix(5)),
];

fn form(i: &Inst) -> Option<Form> {
    if i.encoding().name == "VOP2_VOP_SDWA" {
        if let Some(binary) = half::wave::binary(i) {
            return Some(Form::Preserve(binary));
        }
        if i.name() == "V_SUB_F16" {
            return Some(Form::OtherSub);
        }
    }
    FORMS
        .iter()
        .find(|entry| entry.0 == i.name())
        .map(|entry| entry.1)
}

pub(in crate::lower) fn handles(i: &Inst) -> bool {
    form(i).is_some()
}

pub(in crate::lower) fn nan_select(i: &Inst) -> Option<u32> {
    match form(i)? {
        Form::Preserve(half::wave::Binary::SubHigh) => Some(5),
        Form::Mix(select @ (4 | 5)) if i.field("CLAMP") == Some(0) => Some(select),
        _ => None,
    }
}

/// RDNA 2 §§6.5, 6.8, 12.7–8, Table 88. DWORD destination selects the
/// whole word but the operation specifies only D.f16. Demand the same
/// dead-sibling proof as compact forms. MAX permits two uniform words.
fn dword_write(i: &Inst) -> bool {
    matches!(
        (form(i), i.encoding().name, i.raw[1] >> 8),
        (Some(Form::Narrow), "VOP1_VOP_SDWA", 0x0606)
            | (Some(Form::Max), "VOP2_VOP_SDWA", 0x0006_0626 | 0x0086_8626)
    )
}

pub(in crate::lower) fn tracked(i: &Inst) -> bool {
    matches!(
        (form(i), i.encoding().name),
        (Some(Form::Narrow), "ENC_VOP1" | "VOP1_INST_LITERAL")
            | (Some(Form::Max), "ENC_VOP2" | "VOP2_INST_LITERAL")
    ) || dword_write(i)
}

/// Full or partial writes for the accepted forms. The observer separately
/// checks emission; an unknown sibling cannot be made defined by this mask.
pub(in crate::lower) fn written_bytes(i: &Inst) -> Option<u8> {
    match form(i)? {
        _ if tracked(i) => Some(15),
        Form::Expand | Form::Pack | Form::Mix(6) => Some(15),
        Form::Mix(4) | Form::Preserve(half::wave::Binary::MaxLow) => Some(3),
        Form::Mix(5)
        | Form::Preserve(half::wave::Binary::SubHigh | half::wave::Binary::MaxHigh) => Some(12),
        Form::Narrow if i.encoding().name == "VOP1_VOP_SDWA" => {
            match (i.field("DST_SEL"), i.field("DST_UNUSED")) {
                (Some(4), Some(2)) => Some(3),
                (Some(5), Some(2)) => Some(12),
                _ => None,
            }
        }
        Form::Narrow if half::convert::accepts(i) => {
            Some(if i.field("OP_SEL")? & 8 == 0 { 3 } else { 12 })
        }
        Form::Max if half::accepts(i) => Some(3),
        _ => None,
    }
}

impl Tx {
    pub(in crate::lower) fn wave_half(&mut self, i: &Inst) -> Option<Res<()>> {
        let kind = form(i)?;
        let enc = i.encoding().name;
        Some(match kind {
            Form::Pack => match enc {
                "ENC_VOP2" | "VOP2_INST_LITERAL" => self.valu(i),
                "ENC_VOP3" | "VOP3_INST_LITERAL"
                    if i.raw[0] & 0xff00 == 0 && matches!(i.raw[1] >> 18, 0 | 128) =>
                {
                    self.valu(i)
                }
                _ => unsupported(i, "PKRTZ controls"),
            },
            Form::Mix(select) => self.wave_mix(i, select),
            Form::Preserve(op) => self.wave_preserve(i, op),
            Form::OtherSub => unsupported(i, "wave SUB controls"),
            Form::Max if half::accepts(i) => self.valu(i),
            Form::Max if tracked(i) => {
                let tracking = self.narrow_tracking.take();
                self.vfield(i, "VDST").and_then(|dst| {
                    let sdwa = dword_write(i);
                    let reason = if sdwa {
                        "DWORD MAX sibling unproved"
                    } else {
                        "compact MAX sibling unproved"
                    };
                    self.check_sibling(i, dst, reason, tracking)?;
                    if sdwa && !self.wave_result_mode(i) {
                        return unsupported(i, "DWORD MAX clamp mode");
                    }
                    self.compact_max(i, dst, sdwa)
                })
            }
            Form::Max => unsupported(i, "wave MAX controls"),
            Form::Expand | Form::Narrow
                if half::convert::accepts(i) || half::convert::compact_expand(i) =>
            {
                self.convert_half(i)
            }
            Form::Narrow if matches!(enc, "ENC_VOP1" | "VOP1_INST_LITERAL") => {
                self.tracked_narrow(i, false)
            }
            Form::Narrow if enc == "VOP1_VOP_SDWA" && i.field("DST_SEL") == Some(6) => {
                self.tracked_narrow(i, true)
            }
            Form::Narrow | Form::Expand => self.wave_sdwa_half(i, matches!(kind, Form::Expand)),
        })
    }

    fn check_sibling(
        &self,
        i: &Inst,
        dst: u32,
        reason: &str,
        tracking: Option<NarrowTracking>,
    ) -> Res<()> {
        let Some(tracking) = tracking else {
            if tracked(i) && self.observing_wave() {
                return Ok(());
            }
            return unsupported(i, reason);
        };
        let unknown = HalfUse {
            word: tracking.word,
            vgpr: dst,
            lanes: tracking.may_exec,
            half: 1,
        };
        let Some(reads) = (tracking.later)(unknown) else {
            return unsupported(i, "unknown high half reads");
        };
        if reads & tracking.may_exec != 0 {
            return unsupported(i, "live high half after narrow");
        }
        Ok(())
    }

    fn tracked_narrow(&mut self, i: &Inst, sdwa: bool) -> Res<()> {
        let tracking = self.narrow_tracking.take();
        let dst = self.vfield(i, "VDST")?;
        let src = if sdwa {
            if !dword_write(i) {
                return unsupported(i, "DWORD narrow controls");
            }
            super::Src::Vgpr(i.raw[1] & 255)
        } else {
            self.vsrc(i, self.vfield(i, "SRC0")?)?
        };
        let reason = if sdwa {
            "DWORD narrow sibling unproved"
        } else {
            "compact narrow sibling unproved"
        };
        self.check_sibling(i, dst, reason, tracking)?;
        let arg = Arg {
            src,
            select: Subword::new(i, 6)?,
            sext: false,
            abs: false,
            neg: false,
        };
        let exec = self.sreg(EXEC_LO);
        self.lanes(exec, |t, lane| {
            let bits = t.arg(arg, lane);
            let low = t.narrow_half(bits);
            t.set_vreg(dst, lane, low);
            Ok(())
        })
    }

    /// RDNA 2 §§6.2, 6.8 and Table 88: S0 switches the real operand
    /// to a scalar word before selection. ABS acts on the selected F32
    /// before narrowing. Neither form grants an unproved scalar read.
    fn wave_sdwa_half(&mut self, i: &Inst, expand: bool) -> Res<()> {
        let bits = i.raw[1];
        let controls = bits >> 8;
        let fast = self.wave_result_mode(i) && self.wave_forms;
        let code = bits & 255;
        let source = match (i.encoding().name, expand, controls) {
            ("VOP1_VOP_SDWA", true, 0x0406 | 0x0506)
            | ("VOP1_VOP_SDWA", false, 0x0614 | 0x0615) => super::Src::Vgpr(code),
            ("VOP1_VOP_SDWA", true, 0x8406 | 0x8506) if fast && code <= 107 => {
                self.vsrc(i, code)?
            }
            ("VOP1_VOP_SDWA", false, 0x2614 | 0x2615) if fast => super::Src::Vgpr(code),
            _ => return unsupported(i, "half SDWA controls"),
        };
        let src = Arg {
            src: source,
            select: Subword::new(i, controls >> 8 & 7)?,
            sext: false,
            abs: controls & 0x2000 != 0,
            neg: false,
        };
        let target = Subword::new(i, controls & 7)?;
        let dst = self.vfield(i, "VDST")?;
        let exec = self.sreg(EXEC_LO);
        self.lanes(exec, |t, lane| {
            let input = t.arg(src, lane);
            let result = if expand {
                t.expand_half(input)
            } else {
                t.narrow_half(input)
            };
            target.store(t, dst, lane, result, 2);
            Ok(())
        })
    }

    fn wave_mix(&mut self, i: &Inst, select: u32) -> Res<()> {
        let [w, z, ..] = i.raw;
        if !matches!(i.encoding().name, "ENC_VOP3P" | "VOP3P_INST_LITERAL") || w & 0x0380_0000 != 0
        {
            return unsupported(i, "MIX reserved fields");
        }
        let clamp = w & 0x8000 != 0;
        if clamp
            && (self.compute_sdwa_dx10_clamp.or(self.dx10_clamp) != Some(true)
                || self.dx10_clamp == Some(false))
        {
            return unsupported(i, "MIX requires DX10 clamp");
        }
        let src = [z & 511, z >> 9 & 511, z >> 18 & 511];
        let sources = mix::mix_sources(src, w >> 11 & 7, (z >> 27 & 3) | (w >> 12 & 4));
        if sources
            .iter()
            .any(|&(code, mask)| mask != 3 && (240..=248).contains(&code))
        {
            return unsupported(i, "MIX half inline float");
        }
        self.emit_mix(i, sources, select, clamp)
    }
}
