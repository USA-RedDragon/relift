use super::{Res, stop};
use crate::{Decode, Inst, Isa};
use std::ops::Range;

/// RDNA 2 §§4.4, 12.2: express a literal wait as a single SOPP without
/// changing branch offsets. Structured pixels have no stores or returning
/// GDS operations. Between survivor exports, a wait stays at its original
/// site. Neither VS nor EXP nor pipeline dependencies complete a load.
pub fn normalize_pixel_wait(i: &mut Inst) -> Result<bool, &'static str> {
    let imm = i.raw[0] & 0xffff;
    let value = match i.name() {
        "S_WAITCNT" if imm & 0x80 != 0 => return Err("reserved wait encoding"),
        "S_WAITCNT_DEPCTR" => 0xff7f,
        "S_WAITCNT_VMCNT" | "S_WAITCNT_EXPCNT" | "S_WAITCNT_LGKMCNT" | "S_WAITCNT_VSCNT" => {
            if i.field("SDST") != Some(125) {
                return Err("dynamic wait threshold");
            }
            match i.name() {
                "S_WAITCNT_VMCNT" => 0x3f70 | (imm & 15) | ((imm & 48) << 10),
                "S_WAITCNT_LGKMCNT" => 0xc07f | ((imm & 63) << 8),
                "S_WAITCNT_EXPCNT" => 0xff0f | ((imm & 7) << 4),
                _ => 0xff7f,
            }
        }
        _ => return Ok(false),
    };
    *i = Isa::Ps5
        .decode(&[0xbf8c_0000 | value])
        .map_err(|_| "pixel wait encoding")?;
    Ok(true)
}

/// RDNA 2 §4.4: VM counter retirement is ordered even when register
/// writeback is not. A word with k younger issues is ready at vmcnt(k).
/// Keep the least such k on any pending path. A drained path imposes no
/// obligation. Never count an instruction twice for a multiword result.
#[derive(Clone, Copy, PartialEq, Eq)]
pub(super) struct Vm([u8; 256]);

const READY: u8 = u8::MAX;

impl Vm {
    pub(super) const EMPTY: Self = Self([READY; 256]);

    pub(super) fn join(&mut self, other: Self) {
        for (a, b) in self.0.iter_mut().zip(other.0) {
            *a = (*a).min(b);
        }
    }

    pub(super) fn check(&self, reg: usize) -> Res<()> {
        if self.0.get(reg) != Some(&READY) {
            return Err(stop("image needs VM completion before read or overwrite"));
        }
        Ok(())
    }

    pub(super) fn issue(&mut self, dst: Range<u32>) {
        for age in &mut self.0 {
            if *age < 62 {
                *age += 1;
            }
        }
        self.0[dst.start as usize..dst.end as usize].fill(0);
    }

    pub(super) fn wait(&mut self, i: &Inst) {
        if let Some(limit) = crate::cfg::vmem_wait_count(i) {
            for age in &mut self.0 {
                if usize::from(*age) >= limit {
                    *age = READY;
                }
            }
        }
    }
}

pub(super) fn result(i: &Inst) -> Res<Range<u32>> {
    let dst = i
        .op()
        .operands
        .iter()
        .find(|o| o.output && o.field == Some("VDATA"))
        .and_then(|o| i.field(o.field?))
        .ok_or_else(|| stop("image result effect"))?;
    let end = dst + super::image_forms::result_words(i);
    if end > 256 {
        return Err(stop("image result span"));
    }
    Ok(dst..end)
}
