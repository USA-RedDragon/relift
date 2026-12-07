//! Latte's colour blending as host (Vulkan) blend state, from AMD's R6xx/R7xx
//! 3D register reference (rev 1.0, 26 January 2009, CB_BLEND_CONTROL pp.
//! 151-154, CB_COLOR_CONTROL p. 164).
//!
//! The guide defines the factors and the combine functions but gives no
//! precision for the blend unit, so a blended target is drawn through its
//! normal UNORM/SNORM view and the host GPU blends it: the result is not
//! proven exact. Every factor and function the guide defines is mapped;
//! what Vulkan cannot say is an error naming the field.
//!
//! The numbers of [`Factor`] and [`Op`] are `VkBlendFactor` and
//! `VkBlendOp` values.

/// A Vulkan blend factor (`VkBlendFactor` numbers).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u32)]
pub enum Factor {
    Zero = 0,
    One = 1,
    SrcColor = 2,
    OneMinusSrcColor = 3,
    DstColor = 4,
    OneMinusDstColor = 5,
    SrcAlpha = 6,
    OneMinusSrcAlpha = 7,
    DstAlpha = 8,
    OneMinusDstAlpha = 9,
    ConstantColor = 10,
    OneMinusConstantColor = 11,
    ConstantAlpha = 12,
    OneMinusConstantAlpha = 13,
    SrcAlphaSaturate = 14,
}

/// A Vulkan blend operation (`VkBlendOp` numbers).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u32)]
pub enum Op {
    Add = 0,
    Subtract = 1,
    ReverseSubtract = 2,
    Min = 3,
    Max = 4,
}

/// The blend state of one channel group (colour or alpha).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Stage {
    pub src: Factor,
    pub dst: Factor,
    pub op: Op,
}

/// One target's blend state: what `VkPipelineColorBlendAttachmentState`
/// takes (the constant colour is CB_BLEND_RED..ALPHA, set per draw).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Blend {
    pub color: Stage,
    pub alpha: Stage,
}

/// Whether CB_COLOR_CONTROL `control` and CB_COLORn_INFO `info` blend
/// target `target` (TARGET_BLEND_ENABLE bit set and BLEND_BYPASS clear).
pub fn enabled(control: u32, info: u32, target: u32) -> bool {
    control >> (8 + target) & 1 != 0 && info >> 22 & 1 == 0
}

/// Which register of `control` (CB_COLOR_CONTROL) gives target `target`'s
/// blend function: CB_BLEND#_CONTROL with PER_MRT_BLEND, else CB_BLEND_CONTROL.
pub fn per_target(control: u32) -> bool {
    control & 0x80 != 0
}

/// A factor field (`dst` for the DESTBLEND fields) as the pair it stands
/// for: BLEND_BOTH_SRC_ALPHA and BLEND_BOTH_INV_SRC_ALPHA (dx9 modes) set
/// both factors from the source field.
fn factor(v: u32, field: &str, dst: bool) -> Result<(Factor, Option<Factor>), String> {
    use Factor::*;
    let f = match v {
        0 => Zero,
        1 => One,
        2 => SrcColor,
        3 => OneMinusSrcColor,
        4 => SrcAlpha,
        5 => OneMinusSrcAlpha,
        6 => DstAlpha,
        7 => OneMinusDstAlpha,
        8 => DstColor,
        9 => OneMinusDstColor,
        10 => SrcAlphaSaturate,
        13 => ConstantColor,
        14 => OneMinusConstantColor,
        19 => ConstantAlpha,
        20 => OneMinusConstantAlpha,
        11 | 12 => {
            if dst {
                return Err(format!(
                    "{field} {v}: BLEND_BOTH_SRC_ALPHA / BLEND_BOTH_INV_SRC_ALPHA (dx9 modes) \
                     set both factors from the source field; the guide gives no meaning in the \
                     destination field"
                ));
            }
            return Ok(if v == 11 {
                (SrcAlpha, Some(OneMinusSrcAlpha))
            } else {
                (OneMinusSrcAlpha, Some(SrcAlpha))
            });
        }
        15..=18 => {
            return Err(format!(
                "{field} {v}: dual-source blending (BLEND_SRC1_*) needs a second pixel export \
                 and the host's dualSrcBlend, which the GX2 layer does not have"
            ));
        }
        v => return Err(format!("{field} {v}: not a blend factor the guide defines")),
    };
    Ok((f, None))
}

fn op(v: u32, field: &str) -> Result<Op, String> {
    Ok(match v {
        0 => Op::Add,
        1 => Op::Subtract,
        2 => Op::Min,
        3 => Op::Max,
        4 => Op::ReverseSubtract,
        v => {
            return Err(format!(
                "{field} {v}: not a combine function the guide defines"
            ));
        }
    })
}

/// One group's stage from its source field, combine function and
/// destination field.
fn stage(src: u32, comb: u32, dst: u32, group: &str) -> Result<Stage, String> {
    let (s, both) = factor(src, &format!("{group}_SRCBLEND"), false)?;
    let (d, _) = factor(dst, &format!("{group}_DESTBLEND"), true)?;
    Ok(Stage {
        src: s,
        // The dx9 modes decide the destination factor too.
        dst: both.unwrap_or(d),
        op: op(comb, &format!("{group}_COMB_FCN"))?,
    })
}

/// The host blend state for target `target`, from CB_COLOR_CONTROL
/// `control`, CB_COLORn_INFO `info` and the blend control register that
/// applies (`blend`: CB_BLEND#_CONTROL with PER_MRT_BLEND, else
/// CB_BLEND_CONTROL). `Ok(None)`: the target does not blend (its enable bit
/// is clear, or BLEND_BYPASS is set). An error names what Vulkan cannot
/// express or the guide leaves undefined.
pub fn of(control: u32, info: u32, blend: u32, target: u32) -> Result<Option<Blend>, String> {
    if !enabled(control, info, target) {
        return Ok(None);
    }
    let field = |what: &str| format!("blending target {target}: {what}");
    let number = info >> 12 & 7;
    if number > 1 {
        return Err(field(&format!(
            "CB_COLOR{target}_INFO {info:#010x} NUMBER_TYPE {number} (host blending covers \
             UNORM and SNORM targets; the guide gives no blend arithmetic for the others)"
        )));
    }
    if control & 1 != 0 {
        return Err(field(&format!(
            "CB_COLOR_CONTROL {control:#010x}: FOG_ENABLE (fog blending, which the host cannot do)"
        )));
    }
    if control & 8 != 0 {
        return Err(field(&format!(
            "CB_COLOR_CONTROL {control:#010x}: DEGAMMA_ENABLE (blending in sRGB, whose curve the \
             guide does not give)"
        )));
    }
    if control & 4 != 0 && info >> 25 & 1 == 0 {
        return Err(field(&format!(
            "CB_COLOR_CONTROL {control:#010x}: DITHER_ENABLE (the dither pattern is not given)"
        )));
    }
    if blend >> 13 & 1 != 0 {
        return Err(field(&format!(
            "CB_BLEND_CONTROL {blend:#010x}: OPACITY_WEIGHT (source alpha times source RGB \
             before blending, which the host's blend unit cannot do)"
        )));
    }
    let color =
        stage(blend & 0x1f, blend >> 5 & 7, blend >> 8 & 0x1f, "COLOR").map_err(|e| field(&e))?;
    // SEPARATE_ALPHA_BLEND clear: "use color blend modes for blending the
    // alpha channel".
    let alpha = if blend >> 29 & 1 != 0 {
        stage(
            blend >> 16 & 0x1f,
            blend >> 21 & 7,
            blend >> 24 & 0x1f,
            "ALPHA",
        )
        .map_err(|e| field(&e))?
    } else {
        color
    };
    Ok(Some(Blend { color, alpha }))
}
