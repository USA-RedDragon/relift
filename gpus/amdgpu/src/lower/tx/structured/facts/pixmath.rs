//! PIX1 reuses the projected graphics ALU, never the sampled image path.
use super::super::Tx;
use super::{Facts, Inst, Options, Res, stop};
use crate::lower::valu::{half, sampled_sdwa};

#[derive(Clone, Copy, PartialEq, Eq)]
enum Math {
    LogExp,
    Trig,
    Rsq,
    Sqrt,
    Reciprocal,
}

const FUNCTIONS: [(&str, Math); 7] = [
    ("V_LOG_F32", Math::LogExp),
    ("V_EXP_F32", Math::LogExp),
    ("V_SIN_F32", Math::Trig),
    ("V_COS_F32", Math::Trig),
    ("V_RSQ_F32", Math::Rsq),
    ("V_SQRT_F32", Math::Sqrt),
    ("V_RCP_F32", Math::Reciprocal),
];

fn function(i: &Inst) -> Option<Math> {
    FUNCTIONS
        .iter()
        .find(|row| row.0 == i.name())
        .map(|row| row.1)
}

fn sdwa_narrow(i: &Inst) -> bool {
    i.encoding().name == "VOP1_VOP_SDWA" && i.name() == "V_CVT_F16_F32"
}

impl Facts {
    /// A preserving write neither reads the sibling as data nor defines it.
    /// With partial EXEC it also cannot establish a new fact on every lane.
    fn narrow(&mut self, i: &Inst, options: &Options) -> Res<()> {
        let [w, z, ..] = i.raw;
        let (src, dst, high) = if sdwa_narrow(i) {
            if !matches!(z >> 8, 0x0614 | 0x0615) {
                return Err(stop("PIX1 narrow SDWA controls"));
            }
            (256 + (z & 255), w >> 17 & 255, z >> 8 & 1)
        } else {
            if w & 0x3e00 != 0
                || z & 0xdfff_fe00 != 0
                || z & 511 == 255 && i.field("LITERAL").is_none()
            {
                return Err(stop("PIX1 narrow VOP3 controls"));
            }
            (z & 511, w & 255, w >> 14 & 1)
        };
        self.source(src)?;
        let v = dst as usize;
        let old = if self.vector[v] { 3 } else { self.halves[v] };
        self.write_vector(v, options)?;
        self.halves[v] = old | (u8::from(self.full) << high);
        self.vector[v] = self.halves[v] == 3;
        Ok(())
    }

    pub(super) fn arithmetic(&mut self, i: &Inst, options: &Options) -> Res<bool> {
        if sdwa_narrow(i) || i.name() == "V_CVT_F16_F32" && half::convert::accepts(i) {
            self.narrow(i, options)?;
            return Ok(true);
        }
        if sampled_sdwa::unary(i) {
            let src = sampled_sdwa::source(i)?;
            if src >= 256 && i.op().opcode == 11 {
                let v = (src - 256) as usize;
                self.vm.check(v)?;
                if !self.vector[v] && self.halves[v] & (1 << (i.raw[1] >> 16 & 1)) == 0 {
                    return Err(stop("PIX1 undefined SDWA half"));
                }
            } else {
                self.source(src)?;
            }
            self.write_vector((i.raw[0] >> 17 & 255) as usize, options)?;
            return Ok(true);
        }
        let Some(kind) = function(i) else {
            return Ok(false);
        };
        if kind == Math::Reciprocal {
            return Ok(false);
        }
        let src = i.raw[0] & 511;
        match i.encoding().name {
            "ENC_VOP1" if src >= 256 => (),
            "VOP1_INST_LITERAL" if kind == Math::LogExp && src == 255 => (),
            _ => return Err(stop(&format!("PIX1 math form {}", i.name()))),
        }
        self.source(src)?;
        self.write_vector((i.raw[0] >> 17 & 255) as usize, options)?;
        Ok(true)
    }
}

/// Select the exact same ALU paths as sampled pixels for the duration of a
/// vector instruction only. Even the first LOG must declare the entire ABI 3
/// bank: a later SIN may reference the suffix from a different region.
pub(in super::super) fn emit(t: &mut Tx, i: &Inst) -> Res<()> {
    if !i.encoding().name.contains("VOP") {
        return t.inst(i);
    }
    if sdwa_narrow(i) {
        return t.wave_half(i).ok_or_else(|| stop("PIX1 narrow emitter"))?;
    }
    let kind = function(i);
    if matches!(kind, Some(Math::LogExp | Math::Trig | Math::Rsq)) {
        t.gfx_trig = true;
    }
    t.pixel_rsq = kind == Some(Math::Rsq);
    t.pixel_sqrt = kind == Some(Math::Sqrt);
    t.combined_sampler = true;
    t.snapshot_rcp = true;
    let result = t.inst(i);
    t.snapshot_rcp = false;
    t.combined_sampler = false;
    t.pixel_sqrt = false;
    t.pixel_rsq = false;
    result
}

pub(in super::super) fn bank(t: &Tx) -> Res<bool> {
    if t.tables
        .keys()
        .any(|&name| !matches!(name, "ps5-logexp" | "ps5-rcp"))
    {
        return Err(stop("PIX1 undeclared resource"));
    }
    Ok(t.tables.contains_key("ps5-logexp"))
}
