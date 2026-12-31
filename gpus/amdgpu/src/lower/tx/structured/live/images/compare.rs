use super::super::{PixelAot, PixelImageUse};
use super::{Inst, Res, stop};

/// RDNA 2 §12.16. The ordinary decoder proves address tuple, controls,
/// masks and result width. Only LZ gathers require no helper coordinates.
const FORMS: &[(u32, &str, bool)] = &[
    (0, "IMAGE_LOAD", false),
    (1, "IMAGE_LOAD_MIP", false),
    (14, "IMAGE_GET_RESINFO", false),
    (36, "IMAGE_SAMPLE_L", false),
    (39, "IMAGE_SAMPLE_LZ", false),
    (44, "IMAGE_SAMPLE_C_L", true),
    (47, "IMAGE_SAMPLE_C_LZ", true),
    (71, "IMAGE_GATHER4_LZ", false),
    (79, "IMAGE_GATHER4_C_LZ", true),
];

pub(super) fn check(i: &Inst) -> Res<()> {
    let opcode = u32::from(i.op().opcode);
    if FORMS
        .iter()
        .any(|&(code, name, _)| code == opcode && name == i.name())
    {
        return Ok(());
    }
    Err(stop(match opcode {
        48..=63 | 80..=95 => "PIX1 image offset proof",
        68 | 76 => "PIX1 gather level proof",
        _ => "PIX1 image opcode or derivative proof",
    }))
}

pub(super) fn depth(opcode: u32) -> bool {
    FORMS
        .iter()
        .any(|&(code, _, shadow)| code == opcode && shadow)
}

impl PixelImageUse {
    /// True requires D32 and a comparison-enabled sampler even for NEVER.
    pub fn depth_compare(&self) -> bool {
        depth(self.opcode)
    }
}

impl PixelAot {
    /// Host preflight before packing rows. This is not authorization to bind.
    pub fn require_comparison(
        &self,
        depth_view: bool,
        comparison_sampler: bool,
    ) -> Result<(), &'static str> {
        if self.uses.iter().any(PixelImageUse::depth_compare)
            || self.slot_views.iter().any(|v| v & 256 != 0)
        {
            if !depth_view {
                return Err("PIX1 D32 depth view required");
            }
            if !comparison_sampler {
                return Err("PIX1 comparison sampler required");
            }
        }
        Ok(())
    }
}
