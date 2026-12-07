//! Latte's colour export: how the colour block (CB) turns the float a
//! pixel program exports into a frame buffer component, as AMD's R6xx/R7xx
//! 3D register reference (rev 1.0, 26 January 2009, CB_COLOR[0-7]_INFO pp.
//! 158-162 and CB_COLOR_CONTROL p. 164) states it. Not confirmed on
//! hardware: no capture of a Wii U's colour buffer exists to check it
//! against (open: whether the "12-bit mantissa" has 12 or 11 explicit
//! bits, and how the hardware rounds where its scaling is inexact).
//!
//! For UNORM and SNORM components of `n` bits, with the export `x`:
//!
//! 1. SOURCE_FORMAT EXPORT_NORM flushes values with an exponent below 0x70
//!    (|x| < 2^-15) to zero.
//! 2. BLEND_FLOAT32 0 truncates `x` to a 12-bit mantissa ([`MANTISSA_BITS`]
//!    explicit bits; the low bits are cleared, a cut toward zero).
//! 3. The value is clamped to the target's range, [0, 1] or [-1, 1]
//!    (BLEND_CLAMP before the blender, and the post-blend clamp either way).
//! 4. It is scaled by `2^n - 1` (UNORM) or `2^(n-1) - 1` (SNORM)
//!    (NUMBER_TYPE), exactly.
//! 5. ROUND_MODE ROUND_BY_HALF adds 1/2 LSB and truncates; ROUND_TRUNCATE
//!    truncates. For these (non-float) types truncation is toward negative.
//!
//! NaN is not covered by the text; relift writes 0 (its choice).
//! Combinations the text does not define, or forbids, are errors naming the
//! field: the blender (its arithmetic precision is given nowhere), dither,
//! sRGB, integer and float targets, and the "must" rules of BLEND_FLOAT32,
//! BLEND_CLAMP and SOURCE_FORMAT.

/// Explicit mantissa bits BLEND_FLOAT32 0 keeps (the guide: "truncate to
/// 12-bit mantissa precision"; 11 is the other reading).
pub const MANTISSA_BITS: u32 = 12;

/// Values with a smaller biased exponent are flushed under EXPORT_NORM
/// ("exponent less than 0x70 (values less than 2^-15)").
pub const EXPORT_NORM_MIN_EXPONENT: u32 = 0x70;

/// How one colour target converts its export, per shader channel.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ColorExport {
    /// Bits of the component each channel (x, y, z, w) goes to; 0 where the
    /// format has no component for it.
    pub bits: [u32; 4],
    /// SNORM channels (a 1-bit component is UNORM whatever the type).
    pub signed: [bool; 4],
    /// BLEND_FLOAT32 0: cut to [`MANTISSA_BITS`].
    pub cut: bool,
    /// ROUND_MODE 0 (ROUND_BY_HALF); else truncate.
    pub round_half: bool,
    /// SOURCE_FORMAT 1 (EXPORT_NORM): the flush below 2^-15.
    pub flush: bool,
}

impl ColorExport {
    /// The scale of a channel: `2^n - 1`, or `2^(n-1) - 1` for SNORM.
    pub fn scale(&self, c: usize) -> u32 {
        let n = self.bits[c];
        if self.signed[c] {
            (1 << (n - 1)) - 1
        } else {
            (1 << n) - 1
        }
    }

    /// The conversion of colour target `target` from CB_COLORn_INFO `info`
    /// and CB_COLOR_CONTROL `control`, or what the guide leaves undefined.
    pub fn of(info: u32, control: u32, target: u32) -> Result<ColorExport, String> {
        let format = info >> 2 & 0x3f;
        let number = info >> 12 & 7;
        let swap = (info >> 16 & 3) as usize;
        let clamp = info >> 20 & 1 != 0;
        let bypass = info >> 22 & 1 != 0;
        let float32 = info >> 23 & 1 != 0;
        let round_half = info >> 25 & 1 == 0;
        let export_norm = info >> 27 & 1 != 0;
        let field = |what: &str| format!("CB_COLOR{target}_INFO {info:#010x}: {what}");
        let snorm = match number {
            0 => false,
            1 => true,
            6 => {
                return Err(field(
                    "NUMBER_SRGB: the guide gives no gamma curve or precision for it",
                ));
            }
            4 | 5 => {
                return Err(field(
                    "NUMBER_UINT/SINT: the guide gives no conversion of integer exports",
                ));
            }
            2 | 3 => return Err(field("NUMBER_USCALED/SSCALED: not a type GX2 binds")),
            _ => {
                return Err(field(
                    "NUMBER_FLOAT: the guide gives the float formats but no conversion \
                     into them (rounding, overflow, denormals)",
                ));
            }
        };
        // CB_COLOR_CONTROL DEGAMMA_ENABLE: "each UNORM format COLOR_8_8_8_8
        // render target is treated as an SRGB format instead".
        if control & 8 != 0 && format == 26 && !snorm {
            return Err(format!(
                "CB_COLOR_CONTROL {control:#010x}: DEGAMMA_ENABLE makes target {target} sRGB, \
                 whose conversion the guide does not give"
            ));
        }
        // Component widths from comp 0 (the lowest bits: COMP_SWAP's
        // "little-endian order") up, so a name lists them from the top:
        // COLOR_2_10_10_10's comp 0 has 10 bits. GX2's swaps agree
        // (10_10_10_2 and 5_5_5_1 take STD_REV, putting their narrow comp 0
        // in alpha).
        let comps: &[u32] = match format {
            1 => &[8],
            2 => &[4, 4],
            5 => &[16],
            7 => &[8, 8],
            8 => &[5, 6, 5],
            10 => &[5, 5, 5, 1],
            11 => &[4, 4, 4, 4],
            12 => &[1, 5, 5, 5],
            15 => &[16, 16],
            25 => &[10, 10, 10, 2],
            26 => &[8, 8, 8, 8],
            27 => &[2, 10, 10, 10],
            31 => &[16, 16, 16, 16],
            f => {
                return Err(field(&format!(
                    "FORMAT {f}: not a UNORM/SNORM colour format GX2 binds"
                )));
            }
        };
        // COMP_SWAP's table (p. 160): the channel (0 x/red .. 3 w/alpha) of
        // comp i, for STD, ALT, STD_REV, ALT_REV.
        let order: [usize; 4] = match comps.len() {
            1 => [[0, 0, 0, 0], [1, 0, 0, 0], [2, 0, 0, 0], [3, 0, 0, 0]][swap],
            2 => [[0, 1, 0, 0], [0, 3, 0, 0], [1, 0, 0, 0], [3, 0, 0, 0]][swap],
            3 => [[0, 1, 2, 0], [0, 1, 3, 0], [2, 1, 0, 0], [3, 1, 0, 0]][swap],
            _ => [[0, 1, 2, 3], [2, 1, 0, 3], [3, 2, 1, 0], [3, 0, 1, 2]][swap],
        };
        let mut bits = [0; 4];
        let mut signed = [false; 4];
        for (i, &n) in comps.iter().enumerate() {
            bits[order[i]] = n;
            // "1-bit component is uint for uint/sint number type, else it is
            // unorm" (FORMAT 10 and 12).
            signed[order[i]] = snorm && n > 1;
        }
        let widest = comps.iter().copied().max().unwrap_or(0);
        // BLEND_FLOAT32 "must be one for ... non-floating components larger
        // than 12-bits, otherwise it must be 0".
        if float32 != (widest > 12) {
            return Err(field(&format!(
                "BLEND_FLOAT32 {} with {widest}-bit components: the guide says it must be {}",
                u32::from(float32),
                u32::from(widest > 12)
            )));
        }
        // SOURCE_FORMAT: "may only be set to EXPORT_NORM if BLEND_CLAMP is
        // enabled, BLEND_FLOAT32 is disabled, and the render target has only
        // 11-bit or smaller UNORM or SNORM components".
        if export_norm && !(clamp && !float32 && widest <= 11) {
            return Err(field(
                "SOURCE_FORMAT EXPORT_NORM needs BLEND_CLAMP 1, BLEND_FLOAT32 0 and \
                 components of 11 bits or fewer",
            ));
        }
        // BLEND_CLAMP "must be zero ... when blend_bypass is set".
        if clamp && bypass {
            return Err(field(
                "BLEND_CLAMP with BLEND_BYPASS: the guide says it must be zero",
            ));
        }
        if control & 1 != 0 {
            return Err(format!(
                "CB_COLOR_CONTROL {control:#010x}: FOG_ENABLE (fog blending, whose precision \
                 the guide does not give)"
            ));
        }
        // BLEND_BYPASS: "blending (but not fog) is disabled".
        if control >> (8 + target) & 1 != 0 && !bypass {
            return Err(format!(
                "CB_COLOR_CONTROL {control:#010x}: blending on target {target}: the guide puts \
                 the blender between the export and the store but gives no precision for its \
                 arithmetic"
            ));
        }
        // DITHER_ENABLE dithers components of up to 16 bits whose ROUND_MODE
        // is ROUND_BY_HALF (p. 164); the pattern is not given.
        if control & 4 != 0 && round_half {
            return Err(format!(
                "CB_COLOR_CONTROL {control:#010x}: DITHER_ENABLE with ROUND_BY_HALF on target \
                 {target}: the dither pattern is not given"
            ));
        }
        Ok(ColorExport {
            bits,
            signed,
            cut: !float32,
            round_half,
            flush: export_norm,
        })
    }
}
