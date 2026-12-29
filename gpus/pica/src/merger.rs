//! The output merger: stencil and depth tests, blending or the logic op,
//! the write masks (3dbrew "GPU/Internal Registers", framebuffer
//! registers 0x100-0x11E, with libctru's `gpu/enums.h` names), as data
//! ([`Merger`]), as Vulkan pipeline state ([`vulkan`]) and as a reference
//! in Rust ([`merge`]) that the tests hold the arithmetic to.
//!
//! The alpha test is the fragment program's (`frag`). Like `gpus/r700`,
//! the merger is the host's fixed-function blend unit: the factor and
//! operation numbers of the PICA200 are Vulkan's (`VkBlendFactor`,
//! `VkBlendOp`, `VkStencilOp`); compare functions and logic ops are
//! renumbered. What fixed function cannot say is in README.md ("Output
//! merger").

use crate::frag::Unsupported;
use crate::framebuffer::{ColorFormat, DepthFormat};
use crate::regs::{Regs, id, rgba};

/// `GPUREG_BLEND_FUNC` for one channel group.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub struct BlendEq {
    /// 0 add, 1 subtract, 2 reverse subtract, 3 min, 4 max (5-7 add).
    pub op: u8,
    /// Factors 0-14 (`VkBlendFactor` numbers).
    pub src: u8,
    pub dst: u8,
}

/// `GPUREG_STENCIL_TEST` and `GPUREG_STENCIL_OP`.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub struct Stencil {
    pub enabled: bool,
    pub func: u8,
    /// "Buffer mask": the bits a stencil write changes.
    pub write_mask: u8,
    pub reference: u8,
    /// "Mask": the bits the test compares.
    pub mask: u8,
    pub fail: u8,
    pub zfail: u8,
    pub zpass: u8,
}

/// The decoded output merger state.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub struct Merger {
    /// `GPUREG_COLOR_OPERATION` bits 0-1: 0 default, 1 gas, 3 shadow.
    pub mode: u8,
    /// Bit 8: blending (else the logic op).
    pub blend: bool,
    pub rgb: BlendEq,
    pub alpha: BlendEq,
    pub logic_op: u8,
    pub blend_color: [u8; 4],
    pub stencil: Stencil,
    pub depth_test: bool,
    pub depth_func: u8,
    /// R, G, B, A write enables (`GPUREG_DEPTH_COLOR_MASK` bits 8-11).
    pub color_mask: [bool; 4],
    pub depth_write: bool,
    pub early_depth: bool,
    /// 0 >=, 1 >, 2 <=, 3 < (`GPUREG_EARLYDEPTH_FUNC`).
    pub early_func: u8,
    pub early_clear: u32,
    pub color_read: bool,
    pub color_write: bool,
    /// (stencil, depth) access (`GPUREG_DEPTHBUFFER_READ/WRITE`).
    pub depth_read: [bool; 2],
    pub depth_access: [bool; 2],
    pub color_format: Option<ColorFormat>,
    pub depth_format: Option<DepthFormat>,
    pub block32: bool,
    pub width: u32,
    pub height: u32,
    /// Physical addresses (bytes).
    pub color_addr: u32,
    pub depth_addr: u32,
}

fn f(v: u32, at: u32, bits: u32) -> u8 {
    (v >> at & ((1 << bits) - 1)) as u8
}

impl Merger {
    pub(crate) fn lower_unary_logic(&mut self) -> crate::frag::LogicSource {
        use crate::frag::LogicSource;
        if self.blend || self.mode != 0 || self.color_format != Some(ColorFormat::Rgba8) {
            return LogicSource::Color;
        }
        let source = match self.logic_op {
            4 => LogicSource::Ones,
            5 => LogicSource::Complement,
            7 => {
                self.blend = true;
                self.rgb = BlendEq {
                    op: 0,
                    src: 5,
                    dst: 0,
                };
                self.alpha = BlendEq {
                    op: 0,
                    src: 9,
                    dst: 0,
                };
                LogicSource::Ones
            }
            _ => return LogicSource::Color,
        };
        self.logic_op = 3;
        source
    }

    /// coverage: 3ds/gpu pica:0x0100 pica:0x0101 pica:0x0102 pica:0x0103 pica:0x0105 pica:0x0106 pica:0x0107 pica:0x0112
    /// coverage: 3ds/gpu pica:0x0113 pica:0x0114 pica:0x0115 pica:0x0116 pica:0x0117 pica:0x011B pica:0x011C pica:0x011D
    /// coverage: 3ds/gpu pica:0x011E
    pub fn of(r: &Regs) -> Merger {
        let co = r.get(id::COLOR_OPERATION);
        let bf = r.get(id::BLEND_FUNC);
        let st = r.get(id::STENCIL_TEST);
        let so = r.get(id::STENCIL_OP);
        let dm = r.get(id::DEPTH_COLOR_MASK);
        let dr = r.get(id::DEPTHBUFFER_READ);
        let dw = r.get(id::DEPTHBUFFER_WRITE);
        let dim = r.get(id::FRAMEBUFFER_DIM);
        Merger {
            mode: f(co, 0, 2),
            blend: co >> 8 & 1 != 0,
            rgb: BlendEq {
                op: f(bf, 0, 3),
                src: f(bf, 16, 4),
                dst: f(bf, 20, 4),
            },
            alpha: BlendEq {
                op: f(bf, 8, 3),
                src: f(bf, 24, 4),
                dst: f(bf, 28, 4),
            },
            logic_op: f(r.get(id::LOGIC_OP), 0, 4),
            blend_color: rgba(r.get(id::BLEND_COLOR)),
            stencil: Stencil {
                enabled: st & 1 != 0,
                func: f(st, 4, 3),
                write_mask: f(st, 8, 8),
                reference: f(st, 16, 8),
                mask: f(st, 24, 8),
                fail: f(so, 0, 3),
                zfail: f(so, 4, 3),
                zpass: f(so, 8, 3),
            },
            depth_test: dm & 1 != 0,
            depth_func: f(dm, 4, 3),
            color_mask: [8, 9, 10, 11].map(|b| dm >> b & 1 != 0),
            depth_write: dm >> 12 & 1 != 0,
            early_depth: r.get(id::EARLYDEPTH_TEST1) & 1 != 0,
            early_func: f(r.get(id::EARLYDEPTH_FUNC), 0, 2),
            early_clear: r.get(id::EARLYDEPTH_DATA) & 0xff_ffff,
            color_read: r.get(id::COLORBUFFER_READ) & 15 != 0,
            color_write: r.get(id::COLORBUFFER_WRITE) & 15 != 0,
            depth_read: [dr & 1 != 0, dr >> 1 & 1 != 0],
            depth_access: [dw & 1 != 0, dw >> 1 & 1 != 0],
            color_format: ColorFormat::from_raw(r.get(id::COLORBUFFER_FORMAT) >> 16 & 7),
            depth_format: DepthFormat::from_raw(r.get(id::DEPTHBUFFER_FORMAT) & 3),
            block32: r.get(id::FRAMEBUFFER_BLOCK32) & 1 != 0,
            width: dim & 0x7ff,
            height: (dim >> 12 & 0x3ff) + 1,
            color_addr: (r.get(id::COLORBUFFER_LOC) & 0x0fff_ffff) << 3,
            depth_addr: (r.get(id::DEPTHBUFFER_LOC) & 0x0fff_ffff) << 3,
        }
    }

    /// Whether colour writes reach the buffer at all.
    pub fn writes_color(&self) -> bool {
        self.color_write && self.color_mask.iter().any(|&m| m)
    }

    pub fn writes_depth(&self) -> bool {
        self.depth_write && self.depth_access[1]
    }

    pub fn writes_stencil(&self) -> bool {
        self.stencil.enabled && self.depth_access[0] && self.stencil.write_mask != 0
    }
}

/// A PICA200 compare function (0 never .. 7 ge) as a `VkCompareOp`.
pub fn vk_compare(func: u8) -> u32 {
    [0, 7, 2, 5, 1, 3, 4, 6][usize::from(func & 7)]
}

/// A PICA200 logic op as a `VkLogicOp`.
pub fn vk_logic_op(op: u8) -> u32 {
    [0, 1, 2, 3, 15, 12, 5, 10, 14, 7, 8, 6, 9, 4, 11, 13][usize::from(op & 15)]
}

/// A blend equation as a `VkBlendOp` (5-7 act as add, as 3dbrew reports).
pub fn vk_blend_op(op: u8) -> u32 {
    if op > 4 { 0 } else { u32::from(op) }
}

/// The early depth function as a `VkCompareOp` (fragment against the
/// stored value).
pub fn vk_early_compare(func: u8) -> u32 {
    [6, 4, 3, 1][usize::from(func & 3)]
}

/// `VkStencilOpState`'s fields.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct VkStencil {
    pub fail_op: u32,
    pub pass_op: u32,
    pub depth_fail_op: u32,
    pub compare_op: u32,
    pub compare_mask: u32,
    pub write_mask: u32,
    pub reference: u32,
}

/// The Vulkan state of a draw: `VkPipelineColorBlendAttachmentState`,
/// the logic op of `VkPipelineColorBlendStateCreateInfo`, blend constants,
/// and `VkPipelineDepthStencilStateCreateInfo`. Factor and op fields are
/// the Vulkan numbers.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct VkState {
    pub blend_enable: bool,
    pub src_color: u32,
    pub dst_color: u32,
    pub color_op: u32,
    pub src_alpha: u32,
    pub dst_alpha: u32,
    pub alpha_op: u32,
    /// `VkColorComponentFlags` (R 1, G 2, B 4, A 8).
    pub write_mask: u32,
    pub logic_op: Option<u32>,
    pub blend_constants: [f32; 4],
    pub depth_test: bool,
    pub depth_write: bool,
    pub depth_compare: u32,
    pub stencil_test: bool,
    /// Front and back faces alike.
    pub stencil: VkStencil,
    pub color_format: Option<ColorFormat>,
    pub depth_format: Option<DepthFormat>,
}

/// coverage: 3ds/gpu pica:0x0130
pub(crate) fn shadow_state(m: &Merger, attenuation: u32) -> Result<VkState, Unsupported> {
    if !matches!(attenuation, 0x8000_3c00 | 0x3c00) {
        return Err(Unsupported("shadow fragment operation penumbra".into()));
    }
    feedback_state(m, "shadow")
}

pub(crate) fn feedback_state(m: &Merger, kind: &str) -> Result<VkState, Unsupported> {
    if m.color_format != Some(ColorFormat::Rgba8)
        || !m.color_write
        || !m.color_read
        || !m.color_mask.iter().all(|&b| b)
        || m.block32
        || m.depth_test
        || m.writes_depth()
        || m.stencil.enabled
    {
        return Err(Unsupported(format!(
            "{kind} fragment operation target or tests"
        )));
    }
    vulkan(
        &Merger {
            mode: 0,
            blend: false,
            logic_op: 3,
            ..*m
        },
        false,
    )
}

/// The Vulkan state of `m`. A colour format without alpha masks alpha
/// writes (RGB8 renders in RGBA8, whose alpha must stay 255). With
/// `logic_op_feature` false (the device lacks
/// `logicOp`), the logic ops fixed function can express otherwise are used
/// (COPY as no blending, NOOP as a zero write mask, CLEAR as ZERO/ZERO
/// blending); the others are refused, as are gas, shadow and the separate
/// early depth buffer.
pub fn vulkan(m: &Merger, logic_op_feature: bool) -> Result<VkState, Unsupported> {
    match m.mode {
        0 => {}
        1 => return Err(Unsupported("gas fragment operation mode".into())),
        3 => return Err(Unsupported("shadow fragment operation mode".into())),
        n => return Err(Unsupported(format!("fragment operation mode {n}"))),
    }
    if m.block32 {
        let aligned = |n: u32| n != 0 && n.is_multiple_of(32);
        if !aligned(m.width) || !aligned(m.height) {
            return Err(Unsupported(
                "32x32 block framebuffer with unaligned dimensions".into(),
            ));
        }
        if m.color_format.is_none() {
            return Err(Unsupported("32x32 block framebuffer color format".into()));
        }
        if m.depth_format.is_none() {
            return Err(Unsupported("32x32 block framebuffer depth format".into()));
        }
    }
    if m.early_depth {
        return Err(Unsupported(format!(
            "early depth buffer (function {}, clear 0x{:06x})",
            m.early_func, m.early_clear
        )));
    }
    let mut write_mask = if m.color_write {
        m.color_mask
            .iter()
            .enumerate()
            .fold(0, |a, (k, &on)| a | u32::from(on) << k)
    } else {
        0
    };
    let mut s = VkState {
        write_mask,
        blend_constants: m.blend_color.map(|v| f32::from(v) / 255.0),
        depth_test: m.depth_test || m.writes_depth(),
        depth_write: m.writes_depth(),
        depth_compare: if m.depth_test {
            vk_compare(m.depth_func)
        } else {
            7
        },
        stencil_test: m.stencil.enabled,
        stencil: VkStencil {
            fail_op: u32::from(m.stencil.fail),
            pass_op: u32::from(m.stencil.zpass),
            depth_fail_op: u32::from(m.stencil.zfail),
            compare_op: vk_compare(m.stencil.func),
            compare_mask: u32::from(m.stencil.mask),
            write_mask: if m.depth_access[0] {
                u32::from(m.stencil.write_mask)
            } else {
                0
            },
            reference: u32::from(m.stencil.reference),
        },
        color_format: m.color_format,
        depth_format: m.depth_format,
        ..VkState::default()
    };
    if m.blend {
        s.blend_enable = true;
        s.src_color = u32::from(m.rgb.src);
        s.dst_color = u32::from(m.rgb.dst);
        s.color_op = vk_blend_op(m.rgb.op);
        s.src_alpha = u32::from(m.alpha.src);
        s.dst_alpha = u32::from(m.alpha.dst);
        s.alpha_op = vk_blend_op(m.alpha.op);
        for v in [m.rgb.src, m.rgb.dst, m.alpha.src, m.alpha.dst] {
            if v > 14 {
                return Err(Unsupported(format!("blend factor {v}")));
            }
        }
    } else if logic_op_feature {
        s.logic_op = Some(vk_logic_op(m.logic_op));
    } else {
        match m.logic_op {
            3 => {}
            6 => write_mask = 0,
            0 => {
                s.blend_enable = true;
                s.color_op = 0;
                s.alpha_op = 0;
            }
            n => {
                return Err(Unsupported(format!(
                    "logic op {n} without the logicOp feature"
                )));
            }
        }
        s.write_mask = write_mask;
    }
    if m.color_format.is_some_and(|f| !f.has_alpha()) {
        s.write_mask &= 7;
    }
    Ok(s)
}

/// A PICA200 compare: `a func b` (fragment value against the stored one).
pub fn compare(func: u8, a: u32, b: u32) -> bool {
    match func & 7 {
        0 => false,
        1 => true,
        2 => a == b,
        3 => a != b,
        4 => a < b,
        5 => a <= b,
        6 => a > b,
        _ => a >= b,
    }
}

/// A stencil operation on `v` (8 bits).
pub fn stencil_op(op: u8, v: u8, reference: u8) -> u8 {
    match op & 7 {
        0 => v,
        1 => 0,
        2 => reference,
        3 => v.saturating_add(1),
        4 => v.saturating_sub(1),
        5 => !v,
        6 => v.wrapping_add(1),
        _ => v.wrapping_sub(1),
    }
}

/// A factor's value (0..255) for channel `k` (3 is alpha).
fn factor(fct: u8, k: usize, s: [u8; 4], d: [u8; 4], c: [u8; 4]) -> u32 {
    let v = |x: u8| u32::from(x);
    let i = |x: u8| 255 - u32::from(x);
    match fct {
        0 => 0,
        1 => 255,
        2 => v(s[k]),
        3 => i(s[k]),
        4 => v(d[k]),
        5 => i(d[k]),
        6 => v(s[3]),
        7 => i(s[3]),
        8 => v(d[3]),
        9 => i(d[3]),
        10 => v(c[k]),
        11 => i(c[k]),
        12 => v(c[3]),
        13 => i(c[3]),
        14 if k == 3 => 255,
        14 => v(s[3]).min(i(d[3])),
        _ => 0,
    }
}

/// Blending of source `s` over destination `d` with constant `c`: per
/// channel `(s fs ± d fd + 127) / 255` clamped to 0..255, min and max
/// ignoring the factors (assumed rounding).
pub fn blend(m: &Merger, s: [u8; 4], d: [u8; 4]) -> [u8; 4] {
    let c = m.blend_color;
    core::array::from_fn(|k| {
        let e = if k == 3 { m.alpha } else { m.rgb };
        let a = i64::from(u32::from(s[k]) * factor(e.src, k, s, d, c));
        let b = i64::from(u32::from(d[k]) * factor(e.dst, k, s, d, c));
        let r = match e.op {
            1 => a - b,
            2 => b - a,
            3 => return s[k].min(d[k]),
            4 => return s[k].max(d[k]),
            _ => a + b,
        };
        if r <= 0 {
            0
        } else {
            ((r + 127) / 255).min(255) as u8
        }
    })
}

/// The logic op on 8-bit channels.
pub fn logic(op: u8, s: u8, d: u8) -> u8 {
    match op & 15 {
        0 => 0,
        1 => s & d,
        2 => s & !d,
        3 => s,
        4 => 255,
        5 => !s,
        6 => d,
        7 => !d,
        8 => !(s & d),
        9 => s | d,
        10 => !(s | d),
        11 => s ^ d,
        12 => !(s ^ d),
        13 => !s & d,
        14 => s | !d,
        _ => !s | d,
    }
}

/// One stored pixel: colour (8-bit channels), depth (in the buffer's
/// units) and stencil.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Pixel {
    pub color: [u8; 4],
    pub depth: u32,
    pub stencil: u8,
}

/// What [`merge`] did.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Merged {
    pub pixel: Pixel,
    pub stencil_pass: bool,
    pub depth_pass: bool,
}

/// The merger on one fragment that passed the alpha test: colour `src`
/// and depth `z` (buffer units) over `dst`. Order: stencil test, depth
/// test (disabled acts as always; the write bit still writes), the
/// stencil op, then blending or the logic op and the masks.
pub fn merge(m: &Merger, src: [u8; 4], z: u32, dst: Pixel) -> Merged {
    let mut out = dst;
    let st = &m.stencil;
    let stored_s = if m.depth_read[0] { dst.stencil } else { 0 };
    let stored_z = if m.depth_read[1] { dst.depth } else { 0 };
    let stored_c = if m.color_read { dst.color } else { [0; 4] };
    let stencil_pass = !st.enabled
        || compare(
            st.func,
            u32::from(st.reference & st.mask),
            u32::from(stored_s & st.mask),
        );
    let depth_pass = stencil_pass && (!m.depth_test || compare(m.depth_func, z, stored_z));
    if m.writes_stencil() {
        let op = if !stencil_pass {
            st.fail
        } else if !depth_pass {
            st.zfail
        } else {
            st.zpass
        };
        let v = stencil_op(op, stored_s, st.reference);
        out.stencil = dst.stencil & !st.write_mask | v & st.write_mask;
    }
    if depth_pass {
        if m.writes_depth() {
            out.depth = z;
        }
        if m.color_write {
            let c = if m.blend {
                blend(m, src, stored_c)
            } else {
                core::array::from_fn(|k| logic(m.logic_op, src[k], stored_c[k]))
            };
            for k in 0..4 {
                if m.color_mask[k] {
                    out.color[k] = c[k];
                }
            }
        }
    }
    Merged {
        pixel: out,
        stencil_pass,
        depth_pass,
    }
}
