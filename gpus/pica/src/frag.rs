//! The PICA200 fixed-function fragment stage as SPIR-V: fragment lighting
//! ([`crate::light`]), the procedural texture ([`crate::proctex`]), the
//! six texture combiners with the combiner buffer, fog and the alpha test.
//!
//! A program is made for a [`Config`], the part of [`FragState`] that
//! changes the code (sources, operands, operations, scales, buffer update
//! masks, fog mode, alpha function); [`Config::key`] hashes it. The values
//! (constant colours, buffer colour, fog colour and table, alpha
//! reference) are data the program reads ([`data`], laid out as
//! [`DATA_LEN`] `uvec4`s), as `gpus/flipper` keeps its TEV registers.
//!
//! Colours are 8-bit integers and the arithmetic is integer, with the
//! rounding rules of README.md ("Fragment stage"). [`eval`] is the same
//! arithmetic in Rust. Two forms are made: [`shader`], a Vulkan fragment
//! shader, and [`kat`], a compute entry point whose inputs and outputs are
//! one storage buffer ([`KAT_BINDING`]), which `relift-gpu-spvi` runs in
//! the tests.

use crate::light::{self, Ar, LightConfig};
use crate::proctex::{self, ProcTexConfig, Pt};
use crate::regs::{Combiner, FragState, sampler_wrap};
use relift_gpu_nv::spirv::{Module, inst, op, str_words};
use std::fmt;

/// A state the translation does not cover.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Unsupported(pub String);

impl fmt::Display for Unsupported {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "unsupported: {}", self.0)
    }
}

impl std::error::Error for Unsupported {}

/// The code-shaping fields of one combiner stage.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub struct Stage {
    pub rgb_src: [u8; 3],
    pub alpha_src: [u8; 3],
    pub rgb_op: [u8; 3],
    pub alpha_op: [u8; 3],
    pub rgb_func: u8,
    pub alpha_func: u8,
    pub rgb_scale: u8,
    pub alpha_scale: u8,
}

impl Stage {
    pub fn of(c: &Combiner) -> Stage {
        Stage {
            rgb_src: c.rgb_src,
            alpha_src: c.alpha_src,
            rgb_op: c.rgb_op,
            alpha_op: c.alpha_op,
            rgb_func: c.rgb_func,
            alpha_func: c.alpha_func,
            rgb_scale: c.rgb_scale,
            alpha_scale: c.alpha_scale,
        }
    }
}

/// Combiner sources (`GPUREG_TEXENVi_SOURCE`).
pub mod src {
    pub const PRIMARY: u8 = 0;
    pub const FRAG_PRIMARY: u8 = 1;
    pub const FRAG_SECONDARY: u8 = 2;
    pub const TEX0: u8 = 3;
    pub const TEX1: u8 = 4;
    pub const TEX2: u8 = 5;
    pub const TEX3: u8 = 6;
    pub const PREVIOUS_BUFFER: u8 = 13;
    pub const CONSTANT: u8 = 14;
    pub const PREVIOUS: u8 = 15;
}

/// Combiner operations (`GPUREG_TEXENVi_COMBINER`).
pub mod func {
    pub const REPLACE: u8 = 0;
    pub const MODULATE: u8 = 1;
    pub const ADD: u8 = 2;
    pub const ADD_SIGNED: u8 = 3;
    pub const INTERPOLATE: u8 = 4;
    pub const SUBTRACT: u8 = 5;
    pub const DOT3_RGB: u8 = 6;
    pub const DOT3_RGBA: u8 = 7;
    pub const MULTIPLY_ADD: u8 = 8;
    pub const ADD_MULTIPLY: u8 = 9;
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub enum LogicSource {
    #[default]
    Color,
    Ones,
    Complement,
}

/// What the fragment program's code depends on.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub struct Config {
    pub stages: [Stage; 6],
    pub rgb_update: u8,
    pub alpha_update: u8,
    /// 0 off, 1 linear, 5 table, 7 gas (other values: off).
    pub fog_mode: u8,
    pub z_flip: bool,
    pub gas_light: bool,
    pub flat_color: bool,
    /// The alpha function when the test is on.
    pub alpha_test: Option<u8>,
    /// Texture units 0-2 enabled, and texture 3 (procedural).
    pub tex_enabled: [bool; 4],
    pub tex_custom_border: [bool; 3],
    pub tex_repeat_negative: u8,
    pub tex_wide_lod: u8,
    /// Texture unit 0's type (0 2D, 1 cube, 3 projection).
    pub tex0_kind: u8,
    pub tex0_shadow_projected: bool,
    pub tex0_shadow_linear: bool,
    pub shadow_map: bool,
    pub gas_accumulate: Option<bool>,
    pub tex2_uses_coord1: bool,
    pub lighting: bool,
    /// The lighting code's state (default when lighting is off).
    pub light: LightConfig,
    /// The procedural texture's state (default when texture 3 is off).
    pub proctex: ProcTexConfig,
    /// Bits per channel (R, G, B, A) the Vulkan form truncates its output
    /// to, as the hardware writes an unblended colour into a narrower
    /// buffer (`framebuffer::narrow`), written as `v / (2^n - 1)` so the
    /// host's conversion to a target of those widths is exact; 0 (and 8)
    /// writes all 8 bits. Set by the command processor from the target.
    pub out_bits: [u8; 4],
    pub logic_source: LogicSource,
}

impl Config {
    pub fn of(s: &FragState) -> Config {
        Config {
            stages: s.combiners.each_ref().map(Stage::of),
            rgb_update: s.buffer.rgb_update,
            alpha_update: s.buffer.alpha_update,
            fog_mode: s.fog.mode,
            z_flip: s.fog.z_flip,
            gas_light: s.fog.mode == 7 && s.fog.gas_light,
            flat_color: false,
            alpha_test: s.alpha_test.enabled.then_some(s.alpha_test.func),
            tex_enabled: [
                s.tex[0].enabled,
                s.tex[1].enabled,
                s.tex[2].enabled,
                s.tex_config.tex3_enabled,
            ],
            tex_custom_border: s.tex.each_ref().map(|t| {
                t.enabled
                    && matches!(t.kind, 0 | 3)
                    && (sampler_wrap(t.wrap_s) == 1 || sampler_wrap(t.wrap_t) == 1)
                    && !matches!(t.border, [0, 0, 0, 0 | 255] | [255, 255, 255, 255])
            }),
            tex_repeat_negative: s.tex.iter().enumerate().fold(0, |bits, (i, t)| {
                let s = u8::from(t.enabled && t.kind == 0 && matches!(t.wrap_s, 4 | 5));
                let v = u8::from(t.enabled && t.kind == 0 && matches!(t.wrap_t, 4 | 5));
                bits | (s | v << 1) << (2 * i)
            }),
            tex_wide_lod: s.tex.iter().enumerate().fold(0, |a, (i, t)| {
                a | (u8::from(t.enabled && lod_bias(t.lod_bias).unsigned_abs() > 512) << i)
            }),
            shadow_map: false,
            gas_accumulate: None,
            tex0_kind: s.tex[0].kind,
            tex0_shadow_projected: s.tex[0].enabled && s.tex[0].kind == 2 && s.tex0_shadow & 1 == 0,
            tex0_shadow_linear: s.tex[0].enabled
                && s.tex[0].kind == 2
                && s.tex[0].mag_linear
                && s.tex[0].min_linear,
            tex2_uses_coord1: s.tex_config.tex2_uses_coord1,
            lighting: s.lighting.enabled,
            light: if s.lighting.enabled {
                LightConfig::of(&s.lighting)
            } else {
                LightConfig::default()
            },
            proctex: if s.tex_config.tex3_enabled {
                ProcTexConfig::of(&s.proctex, s.tex_config.tex3_coords)
            } else {
                ProcTexConfig::default()
            },
            out_bits: [0; 4],
            logic_source: LogicSource::Color,
        }
    }

    /// A canonical word encoding of the configuration.
    pub fn words(&self) -> Vec<u32> {
        let mut w = Vec::new();
        for s in &self.stages {
            let c = Combiner {
                rgb_src: s.rgb_src,
                alpha_src: s.alpha_src,
                rgb_op: s.rgb_op,
                alpha_op: s.alpha_op,
                rgb_func: s.rgb_func,
                alpha_func: s.alpha_func,
                color: [0; 4],
                rgb_scale: s.rgb_scale,
                alpha_scale: s.alpha_scale,
            };
            let [a, b, f, _, sc] = c.words();
            w.extend([a, b, f, sc]);
        }
        let tex = self
            .tex_enabled
            .iter()
            .enumerate()
            .fold(0, |a, (i, &e)| a | u32::from(e) << i);
        let custom_border = self
            .tex_custom_border
            .iter()
            .enumerate()
            .fold(0, |a, (i, &e)| a | u32::from(e) << i);
        w.extend([
            u32::from(self.rgb_update) | u32::from(self.alpha_update) << 4,
            u32::from(self.fog_mode)
                | u32::from(self.z_flip) << 8
                | u32::from(self.gas_light) << 9
                | u32::from(self.flat_color) << 10,
            self.alpha_test.map_or(0, |f| 0x100 | u32::from(f)),
            tex | u32::from(self.tex0_kind) << 4
                | u32::from(self.tex2_uses_coord1) << 8
                | custom_border << 9
                | u32::from(self.tex_wide_lod) << 12
                | u32::from(self.tex0_shadow_projected) << 15
                | u32::from(self.tex0_shadow_linear) << 16
                | u32::from(self.shadow_map) << 17
                | u32::from(self.tex_repeat_negative) << 18
                | self
                    .gas_accumulate
                    .map_or(0, |weighted| 1 + u32::from(weighted))
                    << 24,
            u32::from(self.lighting),
        ]);
        if self.lighting {
            w.extend(self.light.words());
        }
        if self.tex_enabled[3] {
            w.extend(self.proctex.words());
        }
        if self.logic_source != LogicSource::Color {
            w.push(0x4000_0000 | self.logic_source as u32);
        }
        if self.out_bits.iter().any(|&n| n % 8 != 0) {
            w.push(u32::from_le_bytes(self.out_bits) | 1 << 31);
        }
        w
    }

    /// The program key: 64-bit FNV-1a of [`Config::words`].
    pub fn key(&self) -> u64 {
        let mut h: u64 = 0xcbf2_9ce4_8422_2325;
        for w in self.words() {
            for b in w.to_le_bytes() {
                h ^= u64::from(b);
                h = h.wrapping_mul(0x0000_0100_0000_01b3);
            }
        }
        h
    }

    fn fog(&self) -> u8 {
        match self.fog_mode {
            1 | 5 | 7 => self.fog_mode,
            _ => 0,
        }
    }
}

/// Data elements (`uvec4`): constant colours of stages 0-5.
pub const DATA_CONST: u32 = 0;
/// The combiner buffer's initial colour.
pub const DATA_BUFFER: u32 = 6;
/// The fog colour (r, g, b, 0).
pub const DATA_FOG_COLOR: u32 = 7;
/// (alpha reference, linear fog slope, linear fog offset, 0) as register
/// values.
pub const DATA_PARAMS: u32 = 8;
/// The 128 fog table entries, four to an element.
pub const DATA_FOG_LUT: u32 = 9;
/// The lighting data ([`light::LIGHT_AMBIENT`], [`light::LIGHTS`]) ends
/// here; the procedural texture's parameters ([`proctex::P_U_AMP`] and
/// on, f32) take [`proctex::DATA_ELEMENTS`] elements.
pub const DATA_PROCTEX: u32 = light::LIGHT_DATA_END;
const DATA_BORDER: u32 = DATA_PROCTEX + proctex::DATA_ELEMENTS;
const DATA_LOD_BIAS: u32 = DATA_BORDER + 3;
const DATA_GAS: u32 = DATA_LOD_BIAS + 1;
const DATA_GAS_LUT: u32 = DATA_GAS + 1;
pub const DATA_LEN: u32 = DATA_GAS_LUT + 4;

pub(crate) fn lod_bias(raw: u16) -> i16 {
    (raw << 3) as i16 >> 3
}
/// The tables follow the data, and the fragment form reads them from
/// [`LUT_BINDING`]: the lighting tables ([`light::LUT_LEN`] elements),
/// then the procedural texture's ([`proctex::LUT_LEN`], from
/// [`DATA_PT_LUT`]).
pub const DATA_LUT: u32 = DATA_LEN;
pub const DATA_PT_LUT: u32 = DATA_LUT + light::LUT_LEN;
pub const LUT_TOTAL: u32 = light::LUT_LEN + proctex::LUT_LEN;
pub const DATA_TOTAL: u32 = DATA_LEN + LUT_TOTAL;

/// The data words of `s` ([`DATA_TOTAL`] × 4: the data, then the
/// tables).
pub fn data(s: &FragState) -> Vec<u32> {
    let mut d = vec![0u32; 4 * DATA_TOTAL as usize];
    light::put_data(&s.lighting, &mut d, DATA_LUT);
    proctex::put_data(&s.proctex, &mut d, DATA_PROCTEX, 4 * DATA_PT_LUT);
    let mut put = |e: u32, c: usize, v: u32| d[4 * e as usize + c] = v;
    for (i, c) in s.combiners.iter().enumerate() {
        for (k, &v) in c.color.iter().enumerate() {
            put(DATA_CONST + i as u32, k, u32::from(v));
        }
    }
    for (k, &v) in s.buffer.color.iter().enumerate() {
        put(DATA_BUFFER, k, u32::from(v));
    }
    for (k, &v) in s.fog.color.iter().enumerate() {
        put(DATA_FOG_COLOR, k, u32::from(v));
    }
    for (i, t) in s.tex.iter().enumerate() {
        for (k, &v) in t.border.iter().enumerate() {
            put(DATA_BORDER + i as u32, k, (f32::from(v) / 255.0).to_bits());
        }
        put(
            DATA_LOD_BIAS,
            i,
            (f32::from(lod_bias(t.lod_bias)) / 256.0).to_bits(),
        );
    }
    put(DATA_PARAMS, 0, u32::from(s.alpha_test.reference));
    put(DATA_PARAMS, 1, u32::from(s.fog.linear_slope));
    put(DATA_PARAMS, 2, u32::from(s.fog.linear_offset));
    put(DATA_PARAMS, 3, s.tex0_shadow & 0xFF_FFFE);
    put(
        DATA_GAS,
        0,
        u32::from(s.fog.gas_attenuation) | u32::from(s.fog.gas_accmax) << 16,
    );
    put(DATA_GAS, 1, u32::from(s.fog.density_source));
    for (i, &word) in s.fog.gas_lut.iter().enumerate() {
        put(DATA_GAS_LUT + i as u32 / 4, i % 4, word);
    }
    for (i, &e) in s.fog.lut.iter().enumerate().take(128) {
        put(DATA_FOG_LUT + i as u32 / 4, i % 4, e & 0xff_ffff);
    }
    d
}

/// The known-answer buffer: set 0, this binding, [`KAT_LEN`] × `uvec4`.
/// In: [`KAT_IN_PRIMARY`] the primary colour, then the fragment primary
/// and secondary colours (used without lighting) and textures 0-3 (8-bit
/// components), then [`KAT_IN_DEPTH`] (`.x` the f32 bits of the fog
/// depth), [`KAT_IN_QUAT`] and [`KAT_IN_VIEW`] (f32 bits), [`KAT_IN_UV`]
/// (texture 3's coordinate, f32 bits; with texture 3 enabled the form
/// computes the procedural texel from it instead of reading texture 3's
/// colour), and the data and tables ([`data`]) at [`KAT_DATA`]. Out: [`KAT_OUT_COLOR`],
/// [`KAT_OUT_STATE`] = (killed, fog factor in 0..255 or 255 without fog,
/// 0, 0), each stage's output at [`KAT_OUT_STAGES`], the buffer after
/// each stage at [`KAT_OUT_BUFFERS`] and the lighting's primary and
/// secondary colours at [`KAT_OUT_LIGHT`].
pub const KAT_BINDING: u32 = 15;
pub const KAT_IN_PRIMARY: u32 = 0;
pub const KAT_IN_DEPTH: u32 = 7;
pub const KAT_IN_QUAT: u32 = 8;
pub const KAT_IN_VIEW: u32 = 9;
pub const KAT_IN_UV: u32 = 10;
pub const KAT_DATA: u32 = 11;
pub const KAT_OUT_COLOR: u32 = KAT_DATA + DATA_TOTAL;
pub const KAT_OUT_STATE: u32 = KAT_OUT_COLOR + 1;
pub const KAT_OUT_STAGES: u32 = KAT_OUT_COLOR + 2;
pub const KAT_OUT_BUFFERS: u32 = KAT_OUT_COLOR + 8;
pub const KAT_OUT_LIGHT: u32 = KAT_OUT_COLOR + 14;
pub const KAT_LEN: u32 = KAT_OUT_COLOR + 16;

/// The fragment form's data: set 0, this binding, a uniform block of
/// [`DATA_LEN`] `uvec4`.
pub const DATA_BINDING: u32 = 0;
/// Texture unit n: set 0, binding `TEX_BINDING + n`, a combined image and
/// sampler.
pub const TEX_BINDING: u32 = 1;
pub const BORDER_BINDING: u32 = 10;
/// The tables: set 0, this binding, a read-only storage block of
/// [`LUT_TOTAL`] `uvec4`.
pub const LUT_BINDING: u32 = 5;
/// The fragment form's inputs: the vertex shader's output locations (the
/// output types of `crate::shbin::Semantic`).
pub const LOC_QUAT: u32 = 1;
pub const LOC_COLOR: u32 = 2;
pub const LOC_TEXCOORD: [u32; 3] = [3, 5, 6];
/// Texture coordinate 0's w (a cube texture's third coordinate).
pub const LOC_TEXCOORD0_W: u32 = 4;
pub const LOC_VIEW: u32 = 8;

const STORAGE_INPUT: u32 = 1;
const STORAGE_UNIFORM: u32 = 2;
const STORAGE_OUTPUT: u32 = 3;
const STORAGE_UNIFORM_CONSTANT: u32 = 0;
const STORAGE_BUFFER: u32 = 12;
const DECO_BLOCK: u32 = 2;
const DECO_NON_WRITABLE: u32 = 24;
const DECO_ARRAY_STRIDE: u32 = 6;
const DECO_BUILTIN: u32 = 11;
const DECO_LOCATION: u32 = 30;
const DECO_FLAT: u32 = 14;
const DECO_BINDING: u32 = 33;
const DECO_DESCRIPTOR_SET: u32 = 34;
const DECO_OFFSET: u32 = 35;
const DECO_NO_CONTRACTION: u32 = 42;
const BUILTIN_FRAG_COORD: u32 = 15;
const DIM_2D: u32 = 1;
const DIM_CUBE: u32 = 3;
const GLSL_FABS: u32 = 4;
const GLSL_FLOOR: u32 = 8;
const GLSL_CEIL: u32 = 9;
const OP_IMAGE: u16 = 100;
const GLSL_SQRT: u32 = 31;
const GLSL_FMIN: u32 = 37;
const GLSL_FMAX: u32 = 40;
const GLSL_UNPACK_HALF_2X16: u32 = 62;

type Rgba = [u32; 4];

struct Gen<'a> {
    c: &'a Config,
    kat: bool,
    m: Module,
    u32t: u32,
    f32t: u32,
    boolt: u32,
    glsl: u32,
    buf: u32,
    interface: Vec<u32>,
    srcs: [Option<Rgba>; 7],
    color_in: Option<u32>,
    texcoords: [Option<u32>; 3],
    frag_coord: Option<u32>,
    lut: u32,
    light: Option<[Rgba; 2]>,
}

impl<'a> Gen<'a> {
    fn new(c: &'a Config, kat: bool) -> Gen<'a> {
        let mut m = Module::new();
        let u32t = m.t_u32();
        let f32t = m.t_f32();
        let boolt = m.t_bool();
        let glsl = m.id();
        let mut g = Gen {
            c,
            kat,
            m,
            u32t,
            f32t,
            boolt,
            glsl,
            buf: 0,
            interface: Vec::new(),
            srcs: [None; 7],
            color_in: None,
            texcoords: [None; 3],
            frag_coord: None,
            lut: 0,
            light: None,
        };
        g.buf = g.buffer();
        g
    }

    fn buffer(&mut self) -> u32 {
        let v4 = self.m.t_vec(self.u32t, 4);
        let (len, class, binding) = if self.kat {
            (KAT_LEN, STORAGE_BUFFER, KAT_BINDING)
        } else {
            (DATA_LEN, STORAGE_UNIFORM, DATA_BINDING)
        };
        let lenc = self.m.c_u32(len);
        let arr = self.m.id();
        inst(&mut self.m.types, op::TYPE_ARRAY, &[arr, v4, lenc]);
        self.m.deco(arr, DECO_ARRAY_STRIDE, &[16]);
        let st = self.m.t_struct_unique(&[arr]);
        self.m.deco(st, DECO_BLOCK, &[]);
        self.m.member_deco(st, 0, DECO_OFFSET, &[0]);
        let pt = self.m.t_ptr(class, st);
        let v = self.m.global(pt, class);
        self.m.deco(v, DECO_DESCRIPTOR_SET, &[0]);
        self.m.deco(v, DECO_BINDING, &[binding]);
        self.interface.push(v);
        v
    }

    fn cu(&mut self, v: u32) -> u32 {
        self.m.c_u32(v)
    }

    fn cf(&mut self, v: f32) -> u32 {
        self.m.c_f32(v.to_bits())
    }

    fn ptr(&mut self, e: u32, c: u32) -> u32 {
        let class = if self.kat {
            STORAGE_BUFFER
        } else {
            STORAGE_UNIFORM
        };
        let pt = self.m.t_ptr(class, self.u32t);
        let z = self.cu(0);
        self.m.emit(op::ACCESS_CHAIN, pt, &[self.buf, z, e, c])
    }

    fn word(&mut self, e: u32, c: u32) -> u32 {
        let e = self.cu(e);
        let c = self.cu(c);
        let p = self.ptr(e, c);
        self.m.emit(op::LOAD, self.u32t, &[p])
    }

    fn data(&mut self, e: u32, c: u32) -> u32 {
        let base = if self.kat { KAT_DATA } else { 0 };
        self.word(base + e, c)
    }

    fn store(&mut self, e: u32, c: u32, v: u32) {
        let e = self.cu(e);
        let c = self.cu(c);
        let p = self.ptr(e, c);
        self.m.emit_void(op::STORE, &[p, v]);
    }

    fn store4(&mut self, e: u32, v: Rgba) {
        for (c, x) in v.into_iter().enumerate() {
            self.store(e, c as u32, x);
        }
    }

    fn u2(&mut self, o: u16, a: u32, b: u32) -> u32 {
        self.m.emit(o, self.u32t, &[a, b])
    }

    fn uk(&mut self, o: u16, a: u32, k: u32) -> u32 {
        let k = self.cu(k);
        self.u2(o, a, k)
    }

    fn b2(&mut self, o: u16, a: u32, b: u32) -> u32 {
        self.m.emit(o, self.boolt, &[a, b])
    }

    fn bk(&mut self, o: u16, a: u32, k: u32) -> u32 {
        let k = self.cu(k);
        self.b2(o, a, k)
    }

    fn sel(&mut self, c: u32, a: u32, b: u32) -> u32 {
        self.m.emit(op::SELECT, self.u32t, &[c, a, b])
    }

    fn f2(&mut self, o: u16, a: u32, b: u32) -> u32 {
        let r = self.m.emit(o, self.f32t, &[a, b]);
        self.m.deco(r, DECO_NO_CONTRACTION, &[]);
        r
    }

    fn ext(&mut self, ty: u32, i: u32, args: &[u32]) -> u32 {
        let mut a = vec![self.glsl, i];
        a.extend_from_slice(args);
        self.m.emit(op::EXT_INST, ty, &a)
    }

    fn fclamp01(&mut self, x: u32) -> u32 {
        let z = self.cf(0.0);
        let one = self.cf(1.0);
        let x = self.ext(self.f32t, GLSL_FMAX, &[x, z]);
        self.ext(self.f32t, GLSL_FMIN, &[x, one])
    }

    /// `round(clamp(x, 0, 1) * 255)` as an integer.
    fn unorm8(&mut self, x: u32) -> u32 {
        let x = self.fclamp01(x);
        let k = self.cf(255.0);
        let h = self.cf(0.5);
        let x = self.f2(op::F_MUL, x, k);
        let x = self.f2(op::F_ADD, x, h);
        self.m.emit(op::CONVERT_F_TO_U, self.u32t, &[x])
    }

    fn zero4(&mut self) -> Rgba {
        let z = self.cu(0);
        [z; 4]
    }

    fn input(&mut self, loc: u32) -> u32 {
        let v4 = self.m.t_vec(self.f32t, 4);
        let pt = self.m.t_ptr(STORAGE_INPUT, v4);
        let v = self.m.global(pt, STORAGE_INPUT);
        self.m.deco(v, DECO_LOCATION, &[loc]);
        self.interface.push(v);
        v
    }

    fn vec_comp(&mut self, var: u32, class: u32, c: u32) -> u32 {
        let pf = self.m.t_ptr(class, self.f32t);
        let cc = self.cu(c);
        let p = self.m.emit(op::ACCESS_CHAIN, pf, &[var, cc]);
        self.m.emit(op::LOAD, self.f32t, &[p])
    }

    fn unorm4(&mut self, v: [u32; 4]) -> Rgba {
        v.map(|x| self.unorm8(x))
    }

    fn sampled_image(&mut self, ty: u32, binding: u32) -> u32 {
        let ptr = self.m.t_ptr(STORAGE_UNIFORM_CONSTANT, ty);
        let var = self.m.global(ptr, STORAGE_UNIFORM_CONSTANT);
        self.m.deco(var, DECO_DESCRIPTOR_SET, &[0]);
        self.m.deco(var, DECO_BINDING, &[binding]);
        self.interface.push(var);
        self.m.emit(op::LOAD, ty, &[var])
    }

    fn sample_at(&mut self, ty: u32, image: u32, coord: u32, lod: Option<u32>) -> u32 {
        if let Some(lod) = lod {
            self.m
                .emit(op::IMAGE_SAMPLE_EXPLICIT_LOD, ty, &[image, coord, 2, lod])
        } else {
            self.m
                .emit(op::IMAGE_SAMPLE_IMPLICIT_LOD, ty, &[image, coord])
        }
    }

    fn repeat_negative(&mut self, uv: u32, axes: u8) -> u32 {
        let components = [0, 1].map(|i| {
            let c = self.m.emit(op::COMPOSITE_EXTRACT, self.f32t, &[uv, i]);
            if axes & (1 << i) == 0 {
                return c;
            }
            let zero = self.cf(0.0);
            let negative = self.b2(op::F_ORD_LESS_THAN, c, zero);
            let integral = self.ext(self.f32t, GLSL_FLOOR, &[c]);
            let frac = self.f2(op::F_SUB, c, integral);
            let last = self.cf(f32::from_bits(1.0f32.to_bits() - 1));
            let frac = self.min(frac, last);
            self.m.emit(op::SELECT, self.f32t, &[negative, frac, c])
        });
        let v2 = self.m.t_vec(self.f32t, 2);
        self.m.emit(op::COMPOSITE_CONSTRUCT, v2, &components)
    }

    fn shadow_threshold(&mut self, q: u32) -> u32 {
        let q = self.abs(q);
        let one = self.cf(1.0);
        let q = self.min(q, one);
        let scale = self.cf(16_777_215.0);
        let q = self.f2(op::F_MUL, q, scale);
        self.m.emit(op::CONVERT_F_TO_U, self.u32t, &[q])
    }

    fn shadow_tap(&mut self, q: u32, [r, g, b, a]: Rgba) -> u32 {
        let b = self.uk(op::SHIFT_LEFT_LOGICAL, b, 8);
        let a = self.uk(op::SHIFT_LEFT_LOGICAL, a, 16);
        let d = self.u2(op::BITWISE_OR, g, b);
        let d = self.u2(op::BITWISE_OR, d, a);
        let bias = self.data(DATA_PARAMS, 3);
        let biased = self.u2(op::I_ADD, d, bias);
        let pass = self.b2(op::U_GREATER_THAN_EQUAL, biased, q);
        let zero = self.m.c_u32(0);
        self.m.emit(op::SELECT, self.u32t, &[pass, r, zero])
    }

    fn shadow_linear(&mut self, image: u32, st: u32, threshold: u32) -> Rgba {
        let u2 = self.m.t_vec(self.u32t, 2);
        let v4 = self.m.t_vec(self.f32t, 4);
        let lod = self.cu(0);
        let dims = self.m.emit(op::IMAGE_QUERY_SIZE_LOD, u2, &[image, lod]);
        let axes = [0, 1].map(|i| {
            let dim = self.m.emit(op::COMPOSITE_EXTRACT, self.u32t, &[dims, i]);
            let last = self.uk(op::I_SUB, dim, 1);
            let dim = self.m.emit(op::CONVERT_U_TO_F, self.f32t, &[dim]);
            let last_f = self.m.emit(op::CONVERT_U_TO_F, self.f32t, &[last]);
            let coord = self.m.emit(op::COMPOSITE_EXTRACT, self.f32t, &[st, i]);
            let x = self.f2(op::F_MUL, coord, dim);
            let zero = self.cf(0.0);
            let x = self.max(x, zero);
            let x = self.min(x, last_f);
            let floored = self.ext(self.f32t, GLSL_FLOOR, &[x]);
            let frac = self.f2(op::F_SUB, x, floored);
            let lo = self.m.emit(op::CONVERT_F_TO_U, self.u32t, &[floored]);
            let hi = self.uk(op::I_ADD, lo, 1);
            let has_hi = self.b2(op::U_LESS_THAN, lo, last);
            ([lo, self.sel(has_hi, hi, last)], frac)
        });
        let [(xs, u), (ys, v)] = axes;
        let [a, b, c, d] = [(0, 0), (1, 0), (0, 1), (1, 1)].map(|(x, y)| {
            let coord = self.m.emit(op::COMPOSITE_CONSTRUCT, u2, &[xs[x], ys[y]]);
            let px = self.m.emit(op::IMAGE_FETCH, v4, &[image, coord, 2, lod]);
            let channels =
                [0, 1, 2, 3].map(|c| self.m.emit(op::COMPOSITE_EXTRACT, self.f32t, &[px, c]));
            let channels = self.unorm4(channels);
            let tap = self.shadow_tap(threshold, channels);
            self.m.emit(op::CONVERT_U_TO_F, self.f32t, &[tap])
        });
        let x = self.f2(op::F_SUB, b, a);
        let y = self.f2(op::F_SUB, c, a);
        let cross = self.f2(op::F_SUB, d, b);
        let cross = self.f2(op::F_SUB, cross, y);
        let x = self.f2(op::F_MUL, x, u);
        let y = self.f2(op::F_MUL, y, v);
        let cross = self.f2(op::F_MUL, cross, u);
        let cross = self.f2(op::F_MUL, cross, v);
        let x = self.ext(self.f32t, GLSL_FLOOR, &[x]);
        let y = self.ext(self.f32t, GLSL_CEIL, &[y]);
        let cross = self.ext(self.f32t, GLSL_FLOOR, &[cross]);
        let sum = self.f2(op::F_ADD, a, x);
        let sum = self.f2(op::F_ADD, sum, y);
        let sum = self.f2(op::F_ADD, sum, cross);
        let sum = self.m.emit(op::CONVERT_F_TO_S, self.u32t, &[sum]);
        [self.finish_channel(sum, 0); 4]
    }

    fn sample(&mut self, unit: u32) -> Result<Rgba, Unsupported> {
        let kind = if unit == 0 { self.c.tex0_kind } else { 0 };
        let cube = matches!(kind, 1 | 4);
        if kind > 4 {
            return Err(Unsupported(format!(
                "texture unit 0 type {}",
                self.c.tex0_kind
            )));
        }
        let coord = if unit == 2 && self.c.tex2_uses_coord1 {
            1
        } else {
            unit
        };
        let tc = match self.texcoords[coord as usize] {
            Some(v) => v,
            None => {
                let v = self.input(LOC_TEXCOORD[coord as usize]);
                self.texcoords[coord as usize] = Some(v);
                v
            }
        };
        let dim = if cube { DIM_CUBE } else { DIM_2D };
        let img = self.m.t_image([self.f32t, dim, 0, 0, 0, 1, 0]);
        let si = self.m.t_sampled_image(img);
        let s = self.sampled_image(si, TEX_BINDING + unit);
        let v4 = self.m.t_vec(self.f32t, 4);
        let v2 = self.m.t_vec(self.f32t, 2);
        let t = self.m.emit(op::LOAD, v4, &[tc]);
        let q = matches!(kind, 2 | 3).then(|| {
            let input = self.input(LOC_TEXCOORD0_W);
            self.vec_comp(input, STORAGE_INPUT, 0)
        });
        let mut depth = q;
        let st = if cube {
            let wv = self.input(LOC_TEXCOORD0_W);
            let w = self.m.emit(op::LOAD, v4, &[wv]);
            let v3 = self.m.t_vec(self.f32t, 3);
            if kind == 4 {
                let s = self.m.emit(op::COMPOSITE_EXTRACT, self.f32t, &[t, 0]);
                let t = self.m.emit(op::COMPOSITE_EXTRACT, self.f32t, &[t, 1]);
                let q = self.m.emit(op::COMPOSITE_EXTRACT, self.f32t, &[w, 0]);
                let s = self.abs(s);
                let t = self.abs(t);
                let q = self.abs(q);
                let st = self.max(s, t);
                depth = Some(self.max(st, q));
            }
            self.m.emit(op::VECTOR_SHUFFLE, v3, &[t, w, 0, 1, 4])
        } else {
            let uv = self.m.emit(op::VECTOR_SHUFFLE, v2, &[t, t, 0, 1]);
            if let Some(q) = q.filter(|_| kind == 3 || self.c.tex0_shadow_projected) {
                let qq = self.m.emit(op::COMPOSITE_CONSTRUCT, v2, &[q, q]);
                self.m.emit(op::F_DIV, v2, &[uv, qq])
            } else {
                uv
            }
        };
        let axes = self.c.tex_repeat_negative >> (unit * 2) & 3;
        let st = if kind == 0 && axes != 0 {
            self.repeat_negative(st, axes)
        } else {
            st
        };
        if let (2, true, Some(q)) = (kind, self.c.tex0_shadow_linear, depth) {
            let image = self.m.emit(OP_IMAGE, img, &[s]);
            let q = self.shadow_threshold(q);
            return Ok(self.shadow_linear(image, st, q));
        }
        let lod = if self.c.tex_wide_lod & (1 << unit) != 0 {
            let query = self.m.emit(op::IMAGE_QUERY_LOD, v2, &[s, st]);
            let lambda = self.m.emit(op::COMPOSITE_EXTRACT, self.f32t, &[query, 1]);
            let bits = self.data(DATA_LOD_BIAS, unit);
            let bias = self.m.emit(op::BITCAST, self.f32t, &[bits]);
            Some(self.f2(op::F_ADD, lambda, bias))
        } else {
            None
        };
        let texel = self.sample_at(v4, s, st, lod);
        let mut comps =
            [0, 1, 2, 3].map(|c| self.m.emit(op::COMPOSITE_EXTRACT, self.f32t, &[texel, c]));
        if self.c.tex_custom_border[unit as usize] {
            let white = self.sampled_image(si, BORDER_BINDING + unit);
            let sample = self.sample_at(v4, white, st, lod);
            let alpha = self.m.emit(op::COMPOSITE_EXTRACT, self.f32t, &[sample, 3]);
            let weight = self.f2(op::F_SUB, alpha, comps[3]);
            for (c, v) in comps.iter_mut().enumerate() {
                let bits = self.data(DATA_BORDER + unit, c as u32);
                let border = self.m.emit(op::BITCAST, self.f32t, &[bits]);
                let part = self.f2(op::F_MUL, border, weight);
                *v = self.f2(op::F_ADD, *v, part);
            }
        }
        let rgba = self.unorm4(comps);
        Ok(if let Some(q) = depth.filter(|_| matches!(kind, 2 | 4)) {
            let q = self.shadow_threshold(q);
            [self.shadow_tap(q, rgba); 4]
        } else {
            rgba
        })
    }

    fn lut_buffer(&mut self) -> u32 {
        if self.lut != 0 {
            return self.lut;
        }
        let v4 = self.m.t_vec(self.u32t, 4);
        let lenc = self.m.c_u32(LUT_TOTAL);
        let arr = self.m.id();
        inst(&mut self.m.types, op::TYPE_ARRAY, &[arr, v4, lenc]);
        self.m.deco(arr, DECO_ARRAY_STRIDE, &[16]);
        let st = self.m.t_struct_unique(&[arr]);
        self.m.deco(st, DECO_BLOCK, &[]);
        self.m.member_deco(st, 0, DECO_OFFSET, &[0]);
        self.m.member_deco(st, 0, DECO_NON_WRITABLE, &[]);
        let pt = self.m.t_ptr(STORAGE_BUFFER, st);
        let v = self.m.global(pt, STORAGE_BUFFER);
        self.m.deco(v, DECO_DESCRIPTOR_SET, &[0]);
        self.m.deco(v, DECO_BINDING, &[LUT_BINDING]);
        self.interface.push(v);
        self.lut = v;
        v
    }

    /// The lighting's fragment primary and secondary colours.
    fn lit(&mut self) -> Result<[Rgba; 2], Unsupported> {
        if let Some(l) = self.light {
            return Ok(l);
        }
        let c = self.c.light;
        let (p, s) = light::lighting(self, &c, DATA_LUT)?;
        let l = [p.map(|x| self.unorm8(x)), s.map(|x| self.unorm8(x))];
        self.light = Some(l);
        Ok(l)
    }

    /// The variable of texture coordinate `coord`.
    fn texcoord(&mut self, coord: usize) -> u32 {
        match self.texcoords[coord] {
            Some(v) => v,
            None => {
                let v = self.input(LOC_TEXCOORD[coord]);
                self.texcoords[coord] = Some(v);
                v
            }
        }
    }

    /// Word `w` (an id) of the tables, counted from [`DATA_LUT`].
    fn lut_load(&mut self, w: u32) -> u32 {
        let el = self.uk(op::SHIFT_RIGHT_LOGICAL, w, 2);
        let comp = self.uk(op::BITWISE_AND, w, 3);
        if self.kat {
            let el = self.uk(op::I_ADD, el, KAT_DATA + DATA_LUT);
            let p = self.ptr(el, comp);
            self.m.emit(op::LOAD, self.u32t, &[p])
        } else {
            let var = self.lut_buffer();
            let pt = self.m.t_ptr(STORAGE_BUFFER, self.u32t);
            let z = self.cu(0);
            let p = self.m.emit(op::ACCESS_CHAIN, pt, &[var, z, el, comp]);
            self.m.emit(op::LOAD, self.u32t, &[p])
        }
    }

    /// Word `t + index` of the procedural tables (`index` an f32 id).
    fn pt_word(&mut self, t: u32, index: u32) -> u32 {
        let i = self.m.emit(op::CONVERT_F_TO_U, self.u32t, &[index]);
        let w = self.uk(op::I_ADD, i, 4 * (DATA_PT_LUT - DATA_LUT) + t);
        self.lut_load(w)
    }

    fn sext_at(&mut self, v: u32, at: u32, bits: u32) -> u32 {
        let a = self.cu(at);
        let n = self.cu(bits);
        let x = self.m.emit(op::BIT_FIELD_S_EXTRACT, self.u32t, &[v, a, n]);
        self.m.emit(op::CONVERT_S_TO_F, self.f32t, &[x])
    }

    fn ubits_f(&mut self, v: u32, at: u32, bits: u32) -> u32 {
        let a = self.cu(at);
        let n = self.cu(bits);
        let x = self.m.emit(op::BIT_FIELD_U_EXTRACT, self.u32t, &[v, a, n]);
        self.m.emit(op::CONVERT_U_TO_F, self.f32t, &[x])
    }

    fn input_vec(&mut self, loc: u32, n: u32) -> Vec<u32> {
        let var = self.input(loc);
        (0..n)
            .map(|c| self.vec_comp(var, STORAGE_INPUT, c))
            .collect()
    }

    fn kat_floats(&mut self, e: u32, n: u32) -> Vec<u32> {
        (0..n)
            .map(|c| {
                let w = self.word(e, c);
                self.m.emit(op::BITCAST, self.f32t, &[w])
            })
            .collect()
    }

    /// The colour of input source `id` (0..6).
    fn input_src(&mut self, id: u8) -> Result<Rgba, Unsupported> {
        if let Some(v) = self.srcs[id as usize] {
            return Ok(v);
        }
        if id == src::TEX3 && self.c.tex_enabled[3] {
            let pc = self.c.proctex;
            let t = proctex::sample(self, &pc);
            let v = t.map(|x| self.m.emit(op::CONVERT_F_TO_U, self.u32t, &[x]));
            self.srcs[id as usize] = Some(v);
            return Ok(v);
        }
        if self.c.lighting && matches!(id, src::FRAG_PRIMARY | src::FRAG_SECONDARY) {
            let v = self.lit()?[usize::from(id - src::FRAG_PRIMARY)];
            self.srcs[id as usize] = Some(v);
            return Ok(v);
        }
        let v = if self.kat {
            let e = KAT_IN_PRIMARY + u32::from(id);
            [0, 1, 2, 3].map(|c| self.word(e, c))
        } else {
            match id {
                src::PRIMARY => {
                    let var = match self.color_in {
                        Some(v) => v,
                        None => {
                            let v = self.input(LOC_COLOR);
                            if self.c.flat_color {
                                self.m.deco(v, DECO_FLAT, &[]);
                            }
                            self.color_in = Some(v);
                            v
                        }
                    };
                    let comps = [0, 1, 2, 3].map(|c| self.vec_comp(var, STORAGE_INPUT, c));
                    self.unorm4(comps)
                }
                src::FRAG_PRIMARY | src::FRAG_SECONDARY => self.zero4(),
                _ => {
                    let unit = u32::from(id - src::TEX0);
                    if self.c.tex_enabled[unit as usize] {
                        self.sample(unit)?
                    } else {
                        self.zero4()
                    }
                }
            }
        };
        self.srcs[id as usize] = Some(v);
        Ok(v)
    }

    fn source(
        &mut self,
        stage: usize,
        id: u8,
        third: u8,
        prev: Rgba,
        buf: Rgba,
    ) -> Result<Rgba, Unsupported> {
        Ok(match id {
            0..=6 => self.input_src(id)?,
            src::PREVIOUS_BUFFER if stage == 0 => self.zero4(),
            src::PREVIOUS_BUFFER => buf,
            src::CONSTANT => [0, 1, 2, 3].map(|c| self.data(DATA_CONST + stage as u32, c)),
            src::PREVIOUS if stage == 0 => {
                if third == src::PREVIOUS {
                    self.zero4()
                } else {
                    return self.source(0, third, src::PREVIOUS, prev, buf);
                }
            }
            src::PREVIOUS => prev,
            _ => self.zero4(),
        })
    }

    fn inv(&mut self, x: u32) -> u32 {
        let k = self.cu(255);
        self.u2(op::I_SUB, k, x)
    }

    fn rgb_operand(&mut self, o: u8, v: Rgba) -> [u32; 3] {
        let base = if o >> 2 == 0 {
            match o & 2 {
                0 => [v[0], v[1], v[2]],
                _ => [v[3]; 3],
            }
        } else {
            [v[usize::from((o >> 2) - 1)]; 3]
        };
        if o & 1 != 0 {
            base.map(|x| self.inv(x))
        } else {
            base
        }
    }

    fn alpha_operand(&mut self, o: u8, v: Rgba) -> u32 {
        let ch = match o >> 1 {
            0 => 3,
            n => usize::from(n - 1),
        };
        if o & 1 != 0 { self.inv(v[ch]) } else { v[ch] }
    }

    fn mul255(&mut self, a: u32, b: u32) -> u32 {
        let p = self.u2(op::I_MUL, a, b);
        let p = self.uk(op::I_ADD, p, 127);
        self.uk(op::U_DIV, p, 255)
    }

    /// `x <= 0 ? 0 : (x + 127) / 255` for a signed `x`.
    fn div255_pos(&mut self, x: u32) -> u32 {
        let le = self.bk(op::S_LESS_THAN_EQUAL, x, 0);
        let p = self.uk(op::I_ADD, x, 127);
        let q = self.uk(op::U_DIV, p, 255);
        let z = self.cu(0);
        self.sel(le, z, q)
    }

    fn centered(&mut self, a: u32) -> u32 {
        let d = self.uk(op::SHIFT_LEFT_LOGICAL, a, 1);
        self.uk(op::I_SUB, d, 255)
    }

    fn dot3(&mut self, a: &[u32], b: &[u32]) -> u32 {
        let mut s = self.cu(0);
        for (&x, &y) in a.iter().zip(b) {
            let x = self.centered(x);
            let y = self.centered(y);
            let p = self.u2(op::I_MUL, x, y);
            s = self.u2(op::I_ADD, s, p);
        }
        self.div255_pos(s)
    }

    /// One channel of a non-dot operation, before scale and clamp.
    fn combine(&mut self, f: u8, a: u32, b: u32, c: u32) -> u32 {
        match f {
            func::MODULATE => self.mul255(a, b),
            func::ADD => self.u2(op::I_ADD, a, b),
            func::ADD_SIGNED => {
                let s = self.u2(op::I_ADD, a, b);
                self.uk(op::I_SUB, s, 128)
            }
            func::INTERPOLATE => {
                let ac = self.u2(op::I_MUL, a, c);
                let ic = self.inv(c);
                let bc = self.u2(op::I_MUL, b, ic);
                let s = self.u2(op::I_ADD, ac, bc);
                let s = self.uk(op::I_ADD, s, 127);
                self.uk(op::U_DIV, s, 255)
            }
            func::SUBTRACT => self.u2(op::I_SUB, a, b),
            func::MULTIPLY_ADD => {
                let p = self.mul255(a, b);
                self.u2(op::I_ADD, p, c)
            }
            func::ADD_MULTIPLY => {
                let s = self.u2(op::I_ADD, a, b);
                let k = self.cu(255);
                let lt = self.b2(op::U_LESS_THAN, s, k);
                let s = self.sel(lt, s, k);
                self.mul255(s, c)
            }
            _ => a,
        }
    }

    fn finish_channel(&mut self, x: u32, scale: u8) -> u32 {
        let x = match scale {
            1 | 2 => self.uk(op::SHIFT_LEFT_LOGICAL, x, u32::from(scale)),
            _ => x,
        };
        let neg = self.bk(op::S_LESS_THAN, x, 0);
        let z = self.cu(0);
        let x = self.sel(neg, z, x);
        let k = self.cu(255);
        let big = self.b2(op::S_GREATER_THAN, x, k);
        self.sel(big, k, x)
    }

    fn stage(&mut self, i: usize, prev: Rgba, buf: Rgba) -> Result<Rgba, Unsupported> {
        let s = self.c.stages[i];
        let mut rgb_in = [[0u32; 3]; 3];
        let mut a_in = [0u32; 3];
        for k in 0..3 {
            let v = self.source(i, s.rgb_src[k], s.rgb_src[2], prev, buf)?;
            rgb_in[k] = self.rgb_operand(s.rgb_op[k], v);
            let v = self.source(i, s.alpha_src[k], s.alpha_src[2], prev, buf)?;
            a_in[k] = self.alpha_operand(s.alpha_op[k], v);
        }
        let rgb = if matches!(s.rgb_func, func::DOT3_RGB | func::DOT3_RGBA) {
            let d = self.dot3(&rgb_in[0], &rgb_in[1]);
            [d; 3]
        } else {
            [0, 1, 2].map(|c| self.combine(s.rgb_func, rgb_in[0][c], rgb_in[1][c], rgb_in[2][c]))
        };
        let rgb = rgb.map(|x| self.finish_channel(x, s.rgb_scale));
        let a = if s.rgb_func == func::DOT3_RGBA {
            rgb[0]
        } else {
            let a = if matches!(s.alpha_func, func::DOT3_RGB | func::DOT3_RGBA) {
                self.dot3(&a_in[..1], &a_in[1..2])
            } else {
                self.combine(s.alpha_func, a_in[0], a_in[1], a_in[2])
            };
            self.finish_channel(a, s.alpha_scale)
        };
        Ok([rgb[0], rgb[1], rgb[2], a])
    }

    fn depth(&mut self) -> u32 {
        if self.kat {
            let b = self.word(KAT_IN_DEPTH, 0);
            return self.m.emit(op::BITCAST, self.f32t, &[b]);
        }
        self.window_component(2)
    }

    fn window_component(&mut self, component: u32) -> u32 {
        let var = match self.frag_coord {
            Some(v) => v,
            None => {
                let v4 = self.m.t_vec(self.f32t, 4);
                let pt = self.m.t_ptr(STORAGE_INPUT, v4);
                let v = self.m.global(pt, STORAGE_INPUT);
                self.m.deco(v, DECO_BUILTIN, &[BUILTIN_FRAG_COORD]);
                self.interface.push(v);
                self.frag_coord = Some(v);
                v
            }
        };
        self.vec_comp(var, STORAGE_INPUT, component)
    }

    fn target_pixel(&mut self) -> Rgba {
        let img = self.m.t_image([self.f32t, DIM_2D, 0, 0, 0, 1, 0]);
        let si = self.m.t_sampled_image(img);
        let s = self.sampled_image(si, TEX_BINDING + 2);
        let image = self.m.emit(OP_IMAGE, img, &[s]);
        let xy = [0, 1].map(|axis| {
            let v = self.window_component(axis);
            self.m.emit(op::CONVERT_F_TO_U, self.u32t, &[v])
        });
        let u2 = self.m.t_vec(self.u32t, 2);
        let coord = self.m.emit(op::COMPOSITE_CONSTRUCT, u2, &xy);
        let v4 = self.m.t_vec(self.f32t, 4);
        let zero = self.cu(0);
        let pixel = self.m.emit(op::IMAGE_FETCH, v4, &[image, coord, 2, zero]);
        let values =
            [0, 1, 2, 3].map(|i| self.m.emit(op::COMPOSITE_EXTRACT, self.f32t, &[pixel, i]));
        self.unorm4(values)
    }

    fn gas_output(&mut self, red: u32, weighted: bool) -> Rgba {
        let bytes = self.target_pixel();
        let packed = bytes
            .into_iter()
            .enumerate()
            .fold(self.cu(0), |acc, (i, x)| {
                let x = self.uk(op::SHIFT_LEFT_LOGICAL, x, 8 * i as u32);
                self.u2(op::BITWISE_OR, acc, x)
            });
        let old = self.half_pair(packed);
        let r = self.m.emit(op::CONVERT_U_TO_F, self.f32t, &[red]);
        let mut out = bytes;
        for (i, scale) in [65535.0 / 65536.0, 1.0].into_iter().enumerate() {
            if i == 0 && !weighted {
                continue;
            }
            let scale = self.cf(scale / 256.0);
            let amount = self.f2(op::F_MUL, r, scale);
            let sum = self.f2(op::F_ADD, old[i], amount);
            let bits = self.m.emit(op::BITCAST, self.u32t, &[sum]);
            let rebased = self.uk(op::I_SUB, bits, 0x3800_0000);
            let half = self.uk(op::SHIFT_RIGHT_LOGICAL, rebased, 13);
            let unchanged = self.bk(op::I_EQUAL, red, 0);
            for k in 0..2 {
                let part = self.uk(op::SHIFT_RIGHT_LOGICAL, half, 8 * k as u32);
                let byte = self.uk(op::BITWISE_AND, part, 255);
                out[2 * i + k] = self.sel(unchanged, bytes[2 * i + k], byte);
            }
        }
        out
    }

    fn shadow_output(&mut self, green: u32) -> Rgba {
        let [density, lo, mid, hi] = self.target_pixel();
        let high = self.uk(op::SHIFT_LEFT_LOGICAL, hi, 16);
        let middle = self.uk(op::SHIFT_LEFT_LOGICAL, mid, 8);
        let upper = self.u2(op::BITWISE_OR, high, middle);
        let stored = self.u2(op::BITWISE_OR, upper, lo);
        let z = self.depth();
        let scale = self.cf(16_777_216.0);
        let z = self.f2(op::F_MUL, z, scale);
        let incoming = self.m.emit(op::CONVERT_F_TO_U, self.u32t, &[z]);
        let front = self.b2(op::U_LESS_THAN, incoming, stored);
        let opaque = self.bk(op::I_EQUAL, green, 0);
        let depth = self.sel(opaque, incoming, stored);
        let depth = self.sel(front, depth, stored);
        let value = self.uk(op::I_SUB, green, 1);
        let lower = self.b2(op::U_LESS_THAN, value, density);
        let reduced = self.sel(lower, value, density);
        let intensity = self.sel(front, reduced, density);
        let [lo, mid, hi] = [0, 8, 16].map(|shift| {
            let part = self.uk(op::SHIFT_RIGHT_LOGICAL, depth, shift);
            self.uk(op::BITWISE_AND, part, 255)
        });
        [intensity, lo, mid, hi]
    }

    fn sext(&mut self, v: u32, bits: u32) -> u32 {
        let z = self.cu(0);
        let n = self.cu(bits);
        self.m.emit(op::BIT_FIELD_S_EXTRACT, self.u32t, &[v, z, n])
    }

    fn s2f(&mut self, v: u32) -> u32 {
        self.m.emit(op::CONVERT_S_TO_F, self.f32t, &[v])
    }

    /// The fog factor in 0..255.
    fn fog_factor(&mut self) -> u32 {
        let mut d = self.depth();
        if self.c.z_flip {
            let one = self.cf(1.0);
            d = self.f2(op::F_SUB, one, d);
        }
        let k = self.cf(1.0 / 2048.0);
        let f = if self.c.fog() == 1 {
            let s = self.data(DATA_PARAMS, 1);
            let s = self.sext(s, 16);
            let s = self.s2f(s);
            let s = self.f2(op::F_MUL, s, k);
            let o = self.data(DATA_PARAMS, 2);
            let o = self.sext(o, 16);
            let o = self.s2f(o);
            let o = self.f2(op::F_MUL, o, k);
            let p = self.f2(op::F_MUL, s, d);
            self.f2(op::F_ADD, p, o)
        } else {
            let d = self.fclamp01(d);
            let n = self.cf(128.0);
            let x = self.f2(op::F_MUL, d, n);
            let fl = self.ext(self.f32t, GLSL_FLOOR, &[x]);
            let i = self.m.emit(op::CONVERT_F_TO_U, self.u32t, &[fl]);
            let lim = self.cu(127);
            let big = self.b2(op::U_GREATER_THAN, i, lim);
            let i = self.sel(big, lim, i);
            let fi = self.m.emit(op::CONVERT_U_TO_F, self.f32t, &[i]);
            let frac = self.f2(op::F_SUB, x, fi);
            let el = self.uk(op::SHIFT_RIGHT_LOGICAL, i, 2);
            let base = if self.kat { KAT_DATA } else { 0 };
            let el = self.uk(op::I_ADD, el, base + DATA_FOG_LUT);
            let comp = self.uk(op::BITWISE_AND, i, 3);
            let p = self.ptr(el, comp);
            let e = self.m.emit(op::LOAD, self.u32t, &[p]);
            let v = self.uk(op::SHIFT_RIGHT_LOGICAL, e, 13);
            let v = self.uk(op::BITWISE_AND, v, 0x7ff);
            let v = self.m.emit(op::CONVERT_U_TO_F, self.f32t, &[v]);
            let diff = self.sext(e, 13);
            let diff = self.s2f(diff);
            let t = self.f2(op::F_MUL, diff, frac);
            let s = self.f2(op::F_ADD, v, t);
            self.f2(op::F_MUL, s, k)
        };
        self.unorm8(f)
    }

    fn table_word(&mut self, table: u32, i: u32) -> u32 {
        let base = if self.kat { KAT_DATA } else { 0 };
        let row = self.uk(op::SHIFT_RIGHT_LOGICAL, i, 2);
        let row = self.uk(op::I_ADD, row, base + table);
        let col = self.uk(op::BITWISE_AND, i, 3);
        let p = self.ptr(row, col);
        self.m.emit(op::LOAD, self.u32t, &[p])
    }

    fn half_pair(&mut self, bits: u32) -> [u32; 2] {
        let v2 = self.m.t_vec(self.f32t, 2);
        let v = self.ext(v2, GLSL_UNPACK_HALF_2X16, &[bits]);
        [0, 1].map(|i| self.m.emit(op::COMPOSITE_EXTRACT, self.f32t, &[v, i]))
    }

    fn gas_index(&mut self, density: u32, scale: u32, bins: f32) -> u32 {
        let x = self.f2(op::F_MUL, density, scale);
        let x = self.fclamp01(x);
        let bins = self.cf(bins);
        let x = self.f2(op::F_MUL, x, bins);
        self.m.emit(op::CONVERT_F_TO_U, self.u32t, &[x])
    }

    fn gas(&mut self, c: Rgba) -> Rgba {
        let packed = c.into_iter().enumerate().fold(self.cu(0), |acc, (i, x)| {
            let x = self.uk(op::SHIFT_LEFT_LOGICAL, x, 8 * i as u32);
            self.u2(op::BITWISE_OR, acc, x)
        });
        let [depth, plain] = self.half_pair(packed);
        let params = self.data(DATA_GAS, 0);
        let [atten, accmax] = self.half_pair(params);
        let src = self.data(DATA_GAS, 1);
        let depth_rgb = self.bk(op::I_NOT_EQUAL, src, 0);
        let density = self
            .m
            .emit(op::SELECT, self.f32t, &[depth_rgb, depth, plain]);
        let i = self.gas_index(density, accmax, 256.0);
        let in_range = self.bk(op::U_LESS_THAN, i, 256);
        let max = self.cu(255);
        let i = self.sel(in_range, i, max);
        let row = self.uk(op::SHIFT_RIGHT_LOGICAL, i, 5);
        let frac = self.uk(op::BITWISE_AND, i, 31);
        let slopes = self.table_word(DATA_GAS_LUT, row);
        let row = self.uk(op::I_ADD, row, 8);
        let bases = self.table_word(DATA_GAS_LUT, row);
        let rgb = [0, 8, 16].map(|shift| {
            let m = self.uk(op::SHIFT_RIGHT_LOGICAL, slopes, shift);
            let mag = self.uk(op::BITWISE_AND, m, 127);
            let sign = self.uk(op::BITWISE_AND, m, 128);
            let negative = self.bk(op::I_NOT_EQUAL, sign, 0);
            let dx = self.u2(op::I_MUL, mag, frac);
            let dx = self.uk(op::SHIFT_RIGHT_LOGICAL, dx, 5);
            let dx = self.uk(op::SHIFT_LEFT_LOGICAL, dx, 1);
            let b = self.uk(op::SHIFT_RIGHT_LOGICAL, bases, shift);
            let b = self.uk(op::BITWISE_AND, b, 255);
            let lo = self.u2(op::I_SUB, b, dx);
            let hi = self.u2(op::I_ADD, b, dx);
            let v = self.sel(negative, lo, hi);
            self.finish_channel(v, 0)
        });
        let i = self.gas_index(depth, atten, 2048.0);
        let row = self.uk(op::SHIFT_RIGHT_LOGICAL, i, 4);
        let in_range = self.bk(op::U_LESS_THAN, row, 128);
        let last = self.cu(127);
        let row = self.sel(in_range, row, last);
        let base_index = self.uk(op::SHIFT_LEFT_LOGICAL, row, 4);
        let frac = self.u2(op::I_SUB, i, base_index);
        let entry = self.table_word(DATA_FOG_LUT, row);
        let slope = self.sext(entry, 13);
        let a = self.uk(op::SHIFT_RIGHT_LOGICAL, entry, 13);
        let a = self.uk(op::SHIFT_LEFT_LOGICAL, a, 4);
        let d = self.u2(op::I_MUL, slope, frac);
        let a = self.u2(op::I_ADD, a, d);
        let a = self.uk(op::SHIFT_RIGHT_ARITHMETIC, a, 7);
        [rgb[0], rgb[1], rgb[2], self.finish_channel(a, 0)]
    }

    fn fog(&mut self, c: Rgba) -> (Rgba, u32) {
        let f = self.fog_factor();
        let inv = self.inv(f);
        let mut out = c;
        for k in 0..3 {
            let fc = self.data(DATA_FOG_COLOR, k as u32);
            let a = self.u2(op::I_MUL, f, c[k]);
            let b = self.u2(op::I_MUL, inv, fc);
            let s = self.u2(op::I_ADD, a, b);
            let s = self.uk(op::I_ADD, s, 127);
            out[k] = self.uk(op::U_DIV, s, 255);
        }
        (out, f)
    }

    fn alpha_pass(&mut self, f: u8, a: u32) -> u32 {
        let r = self.data(DATA_PARAMS, 0);
        let o = match f {
            0 => return self.m.c_bool(false),
            1 => return self.m.c_bool(true),
            2 => op::I_EQUAL,
            3 => op::I_NOT_EQUAL,
            4 => op::U_LESS_THAN,
            5 => op::U_LESS_THAN_EQUAL,
            6 => op::U_GREATER_THAN,
            _ => op::U_GREATER_THAN_EQUAL,
        };
        self.b2(o, a, r)
    }

    fn body(&mut self) -> Result<(Rgba, Option<u32>, u32), Unsupported> {
        if self.c.fog_mode == 3 {
            return Err(Unsupported("gas (fog mode 3)".into()));
        }
        if self.c.fog() == 7 && (self.c.gas_light || self.c.z_flip || self.c.alpha_test.is_some()) {
            return Err(Unsupported("gas lighting, flip or alpha test".into()));
        }
        if self.kat && self.c.lighting {
            let l = self.lit()?;
            self.store4(KAT_OUT_LIGHT, l[0]);
            self.store4(KAT_OUT_LIGHT + 1, l[1]);
        }
        let mut buf = [0, 1, 2, 3].map(|c| self.data(DATA_BUFFER, c));
        let mut prev = self.zero4();
        for i in 0..6 {
            let out = self.stage(i, prev, buf)?;
            if self.kat {
                self.store4(KAT_OUT_STAGES + i as u32, out);
            }
            if i < 4 {
                for c in 0..3 {
                    if self.c.rgb_update >> i & 1 != 0 {
                        buf[c] = out[c];
                    }
                }
                if self.c.alpha_update >> i & 1 != 0 {
                    buf[3] = out[3];
                }
            }
            if self.kat {
                self.store4(KAT_OUT_BUFFERS + i as u32, buf);
            }
            prev = out;
        }
        let (color, fogf) = match self.c.fog() {
            0 => (prev, self.cu(255)),
            7 => (self.gas(prev), self.cu(255)),
            _ => self.fog(prev),
        };
        let pass = self.c.alpha_test.map(|f| self.alpha_pass(f, color[3]));
        Ok((color, pass, fogf))
    }
}

impl Ar for Gen<'_> {
    type V = u32;
    fn k(&mut self, v: f32) -> u32 {
        self.cf(v)
    }
    fn add(&mut self, a: u32, b: u32) -> u32 {
        self.f2(op::F_ADD, a, b)
    }
    fn sub(&mut self, a: u32, b: u32) -> u32 {
        self.f2(op::F_SUB, a, b)
    }
    fn mul(&mut self, a: u32, b: u32) -> u32 {
        self.f2(op::F_MUL, a, b)
    }
    fn div(&mut self, a: u32, b: u32) -> u32 {
        self.f2(op::F_DIV, a, b)
    }
    fn sqrt(&mut self, a: u32) -> u32 {
        self.ext(self.f32t, GLSL_SQRT, &[a])
    }
    fn floor(&mut self, a: u32) -> u32 {
        self.ext(self.f32t, GLSL_FLOOR, &[a])
    }
    fn min(&mut self, a: u32, b: u32) -> u32 {
        self.ext(self.f32t, GLSL_FMIN, &[a, b])
    }
    fn max(&mut self, a: u32, b: u32) -> u32 {
        self.ext(self.f32t, GLSL_FMAX, &[a, b])
    }
    fn abs(&mut self, a: u32) -> u32 {
        self.ext(self.f32t, GLSL_FABS, &[a])
    }
    fn pos(&mut self, c: u32, a: u32, b: u32) -> u32 {
        let z = self.cf(0.0);
        let t = self.m.emit(op::F_ORD_GREATER_THAN, self.boolt, &[c, z]);
        self.m.emit(op::SELECT, self.f32t, &[t, a, b])
    }
    fn neg(&mut self, c: u32, a: u32, b: u32) -> u32 {
        let z = self.cf(0.0);
        let t = self.m.emit(op::F_ORD_LESS_THAN, self.boolt, &[c, z]);
        self.m.emit(op::SELECT, self.f32t, &[t, a, b])
    }
    fn color(&mut self, e: u32, c: u32) -> u32 {
        let w = self.data(e, c);
        let f = self.m.emit(op::CONVERT_U_TO_F, self.f32t, &[w]);
        let k = self.cf(1.0 / 255.0);
        self.f2(op::F_MUL, f, k)
    }
    fn float(&mut self, e: u32, c: u32) -> u32 {
        let w = self.data(e, c);
        self.m.emit(op::BITCAST, self.f32t, &[w])
    }
    fn lut(&mut self, t: u32, index: u32) -> (u32, u32) {
        let i = self.m.emit(op::CONVERT_F_TO_U, self.u32t, &[index]);
        let w = self.uk(op::I_ADD, i, t - 4 * DATA_LUT);
        let word = self.lut_load(w);
        let v = self.uk(op::BITWISE_AND, word, 0xfff);
        let v = self.m.emit(op::CONVERT_U_TO_F, self.f32t, &[v]);
        let k = self.cf(1.0 / 4096.0);
        let v = self.f2(op::F_MUL, v, k);
        let d = self.uk(op::SHIFT_RIGHT_LOGICAL, word, 12);
        let d = self.uk(op::BITWISE_AND, d, 0x7ff);
        let d = self.m.emit(op::CONVERT_U_TO_F, self.f32t, &[d]);
        let k = self.cf(1.0 / 2048.0);
        let d = self.f2(op::F_MUL, d, k);
        let nd = self.m.emit(op::F_NEGATE, self.f32t, &[d]);
        let s = self.uk(op::SHIFT_RIGHT_LOGICAL, word, 23);
        let s = self.uk(op::BITWISE_AND, s, 1);
        let s = self.bk(op::I_NOT_EQUAL, s, 0);
        let d = self.m.emit(op::SELECT, self.f32t, &[s, nd, d]);
        (v, d)
    }
    fn quat(&mut self) -> [u32; 4] {
        let v = if self.kat {
            self.kat_floats(KAT_IN_QUAT, 4)
        } else {
            self.input_vec(LOC_QUAT, 4)
        };
        [v[0], v[1], v[2], v[3]]
    }
    fn view(&mut self) -> [u32; 3] {
        let v = if self.kat {
            self.kat_floats(KAT_IN_VIEW, 3)
        } else {
            self.input_vec(LOC_VIEW, 3)
        };
        [v[0], v[1], v[2]]
    }
    fn tex(&mut self, u: u8) -> Result<[u32; 4], Unsupported> {
        let v = self.input_src(src::TEX0 + (u & 3))?;
        let k = self.cf(1.0 / 255.0);
        Ok(v.map(|x| {
            let f = self.m.emit(op::CONVERT_U_TO_F, self.f32t, &[x]);
            self.f2(op::F_MUL, f, k)
        }))
    }
}

impl Pt for Gen<'_> {
    fn pt_uv(&mut self) -> [u32; 2] {
        let v = if self.kat {
            self.kat_floats(KAT_IN_UV, 2)
        } else {
            let var = self.texcoord(usize::from(self.c.proctex.coord.min(2)));
            (0..2)
                .map(|c| self.vec_comp(var, STORAGE_INPUT, c))
                .collect()
        };
        [v[0], v[1]]
    }
    fn pt_param(&mut self, k: u32) -> u32 {
        self.float(DATA_PROCTEX + k / 4, k % 4)
    }
    fn pt_lut(&mut self, t: u32, index: u32) -> (u32, u32) {
        let w = self.pt_word(t, index);
        let k = self.cf(1.0 / 4096.0);
        let v = self.ubits_f(w, 0, 12);
        let v = self.f2(op::F_MUL, v, k);
        let d = self.sext_at(w, 12, 12);
        let d = self.f2(op::F_MUL, d, k);
        (v, d)
    }
    fn pt_color(&mut self, index: u32) -> ([u32; 4], [u32; 4]) {
        let c = self.pt_word(proctex::T_COLOR, index);
        let d = self.pt_word(proctex::T_DIFF, index);
        (
            [0, 8, 16, 24].map(|s| self.ubits_f(c, s, 8)),
            [0, 8, 16, 24].map(|s| self.sext_at(d, s, 8)),
        )
    }
    fn pt_hash(&mut self, x: u32, y: u32) -> u32 {
        let x = self.m.emit(op::CONVERT_F_TO_S, self.u32t, &[x]);
        let y = self.m.emit(op::CONVERT_F_TO_S, self.u32t, &[y]);
        let x = self.uk(op::I_MUL, x, 0x8da6_b343);
        let y = self.uk(op::I_MUL, y, 0xd816_3841);
        let a = self.u2(op::BITWISE_XOR, x, y);
        let s = self.uk(op::SHIFT_RIGHT_LOGICAL, a, 13);
        let a = self.u2(op::BITWISE_XOR, a, s);
        let a = self.uk(op::I_MUL, a, 0x85eb_ca6b);
        let s = self.uk(op::SHIFT_RIGHT_LOGICAL, a, 16);
        let a = self.u2(op::BITWISE_XOR, a, s);
        let a = self.uk(op::SHIFT_RIGHT_LOGICAL, a, 30);
        self.m.emit(op::CONVERT_U_TO_F, self.f32t, &[a])
    }
}

fn header(g: &mut Gen<'_>, model: u32, main: u32) {
    g.m.caps.extend([0x0002_0011, 1]);
    let mut imp = vec![g.glsl];
    imp.extend(str_words("GLSL.std.450"));
    inst(&mut g.m.head, op::EXT_INST_IMPORT, &imp);
    inst(&mut g.m.head, op::MEMORY_MODEL, &[0, 1]);
    let mut ep = vec![model, main];
    ep.extend(str_words("main"));
    ep.extend(&g.interface);
    inst(&mut g.m.head, op::ENTRY_POINT, &ep);
    if model == 5 {
        inst(&mut g.m.modes, op::EXECUTION_MODE, &[main, 17, 1, 1, 1]);
    } else {
        inst(&mut g.m.modes, op::EXECUTION_MODE, &[main, 7]);
    }
}

fn build(c: &Config, kat: bool) -> Result<Vec<u32>, Unsupported> {
    let mut g = Gen::new(c, kat);
    if !kat && (c.tex_wide_lod != 0 || c.tex0_shadow_linear) {
        inst(&mut g.m.caps, op::CAPABILITY, &[50]);
    }
    let void = g.m.t_void();
    let fnt = g.m.t_fn(void);
    let main = g.m.id();
    let entry = g.m.id();
    g.m.emit_void(op::FUNCTION, &[void, main, 0, fnt]);
    g.m.emit_void(op::LABEL, &[entry]);
    let (color, pass, fogf) = g.body()?;
    if kat {
        g.store4(KAT_OUT_COLOR, color);
        let killed = match pass {
            Some(p) => {
                let one = g.cu(1);
                let z = g.cu(0);
                g.sel(p, z, one)
            }
            None => g.cu(0),
        };
        let z = g.cu(0);
        g.store4(KAT_OUT_STATE, [killed, fogf, z, z]);
    } else {
        let v4 = g.m.t_vec(g.f32t, 4);
        let pt = g.m.t_ptr(STORAGE_OUTPUT, v4);
        let out = g.m.global(pt, STORAGE_OUTPUT);
        g.m.deco(out, DECO_LOCATION, &[0]);
        g.interface.push(out);
        let color = if g.c.shadow_map {
            g.shadow_output(color[1])
        } else if let Some(weighted) = g.c.gas_accumulate {
            g.gas_output(color[0], weighted)
        } else {
            color
        };
        let bits = g.c.out_bits;
        let mut comps = [0u32; 4];
        for (k, &x) in color.iter().enumerate() {
            let x = match g.c.logic_source {
                LogicSource::Color => x,
                LogicSource::Ones => g.cu(255),
                LogicSource::Complement => g.inv(x),
            };
            let n = u32::from(bits[k]);
            let x = if n % 8 != 0 {
                g.uk(op::SHIFT_RIGHT_LOGICAL, x, 8 - n)
            } else {
                x
            };
            let scale = g.cf(if n % 8 != 0 {
                1.0 / ((1u32 << n) - 1) as f32
            } else {
                1.0 / 255.0
            });
            let f = g.m.emit(op::CONVERT_U_TO_F, g.f32t, &[x]);
            comps[k] = g.f2(op::F_MUL, f, scale);
        }
        let v = g.m.emit(op::COMPOSITE_CONSTRUCT, v4, &comps);
        if let Some(p) = pass {
            let kill = g.m.id();
            let merge = g.m.id();
            g.m.emit_void(op::SELECTION_MERGE, &[merge, 0]);
            g.m.emit_void(op::BRANCH_CONDITIONAL, &[p, merge, kill]);
            g.m.emit_void(op::LABEL, &[kill]);
            g.m.emit_void(op::KILL, &[]);
            g.m.emit_void(op::LABEL, &[merge]);
        }
        g.m.emit_void(op::STORE, &[out, v]);
    }
    g.m.emit_void(op::RETURN, &[]);
    g.m.emit_void(op::FUNCTION_END, &[]);
    header(&mut g, if kat { 5 } else { 4 }, main);
    Ok(g.m.finish())
}

/// The fragment shader of `c` (SPIR-V 1.5 for Vulkan).
pub fn shader(c: &Config) -> Result<Vec<u32>, Unsupported> {
    build(c, false)
}

/// The known-answer form of `c` (see [`KAT_BINDING`]).
pub fn kat(c: &Config) -> Result<Vec<u32>, Unsupported> {
    build(c, true)
}

/// What one fragment starts from: the primary colour, the fragment primary
/// and secondary colours (read without lighting), textures 0-3 (texture 3
/// is computed from `uv` when it is enabled), the fog depth, the
/// interpolated normal quaternion (x, y, z, w) and view vector, and
/// texture 3's coordinate.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Inputs {
    pub colors: [[u8; 4]; 7],
    pub depth: f32,
    pub quat: [f32; 4],
    pub view: [f32; 3],
    pub uv: [f32; 2],
}

/// What [`eval`] gives.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Outputs {
    pub color: [u8; 4],
    pub killed: bool,
    pub fog: u8,
    pub stages: [[u8; 4]; 6],
    pub buffers: [[u8; 4]; 6],
    /// The lighting's fragment primary and secondary colours (zero without
    /// lighting).
    pub light: [[u8; 4]; 2],
}

fn rgb_operand(o: u8, v: [i32; 4]) -> [i32; 3] {
    let base = if o >> 2 == 0 {
        if o & 2 == 0 {
            [v[0], v[1], v[2]]
        } else {
            [v[3]; 3]
        }
    } else {
        [v[usize::from((o >> 2) - 1)]; 3]
    };
    if o & 1 != 0 {
        base.map(|x| 255 - x)
    } else {
        base
    }
}

fn alpha_operand(o: u8, v: [i32; 4]) -> i32 {
    let ch = match o >> 1 {
        0 => 3,
        n => usize::from(n - 1),
    };
    if o & 1 != 0 { 255 - v[ch] } else { v[ch] }
}

fn mul255(a: i32, b: i32) -> i32 {
    (a * b + 127) / 255
}

fn dot3(a: &[i32], b: &[i32]) -> i32 {
    let s: i32 = a
        .iter()
        .zip(b)
        .map(|(x, y)| (2 * x - 255) * (2 * y - 255))
        .sum();
    if s <= 0 { 0 } else { (s + 127) / 255 }
}

fn combine(f: u8, a: i32, b: i32, c: i32) -> i32 {
    match f {
        func::MODULATE => mul255(a, b),
        func::ADD => a + b,
        func::ADD_SIGNED => a + b - 128,
        func::INTERPOLATE => (a * c + b * (255 - c) + 127) / 255,
        func::SUBTRACT => a - b,
        func::MULTIPLY_ADD => mul255(a, b) + c,
        func::ADD_MULTIPLY => mul255((a + b).min(255), c),
        _ => a,
    }
}

fn finish(x: i32, scale: u8) -> i32 {
    let x = match scale {
        1 | 2 => x << scale,
        _ => x,
    };
    x.clamp(0, 255)
}

fn sext(v: u32, bits: u32) -> i32 {
    ((v << (32 - bits)) as i32) >> (32 - bits)
}

fn unorm8(f: f32) -> u32 {
    (f.clamp(0.0, 1.0) * 255.0 + 0.5) as u32
}

/// The fragment stage of `c` on `data` ([`data`]) and `inp`, in Rust,
/// with the arithmetic of the SPIR-V.
pub fn eval(c: &Config, data: &[u32], inp: &Inputs) -> Outputs {
    let d = |e: u32, k: u32| data[(4 * e + k) as usize] as i32;
    let to = |v: [u8; 4]| v.map(i32::from);
    let mut buf = [0, 1, 2, 3].map(|k| d(DATA_BUFFER, k));
    let mut prev = [0; 4];
    let mut o = Outputs::default();
    let mut inp = *inp;
    if c.tex_enabled[3] {
        inp.colors[6] = proctex::texel(&c.proctex, data, inp.uv);
    }
    if c.lighting {
        let mut h = light::Host {
            data,
            quat: inp.quat,
            view: inp.view,
            tex: [inp.colors[3], inp.colors[4], inp.colors[5], inp.colors[6]],
        };
        if let Ok((p, s)) = light::lighting(&mut h, &c.light, DATA_LUT) {
            o.light = [p.map(|x| unorm8(x) as u8), s.map(|x| unorm8(x) as u8)];
            inp.colors[1] = o.light[0];
            inp.colors[2] = o.light[1];
        }
    }
    let inp = &inp;
    for i in 0..6 {
        let s = c.stages[i];
        let source = |id: u8, third: u8| -> [i32; 4] {
            let get = |id: u8| match id {
                0..=6 => to(inp.colors[id as usize]),
                src::PREVIOUS_BUFFER if i == 0 => [0; 4],
                src::PREVIOUS_BUFFER => buf,
                src::CONSTANT => [0, 1, 2, 3].map(|k| d(DATA_CONST + i as u32, k)),
                src::PREVIOUS => prev,
                _ => [0; 4],
            };
            if id == src::PREVIOUS && i == 0 {
                if third == src::PREVIOUS {
                    [0; 4]
                } else {
                    get(third)
                }
            } else {
                get(id)
            }
        };
        let rgb_in: [[i32; 3]; 3] =
            core::array::from_fn(|k| rgb_operand(s.rgb_op[k], source(s.rgb_src[k], s.rgb_src[2])));
        let a_in: [i32; 3] = core::array::from_fn(|k| {
            alpha_operand(s.alpha_op[k], source(s.alpha_src[k], s.alpha_src[2]))
        });
        let rgb = if matches!(s.rgb_func, func::DOT3_RGB | func::DOT3_RGBA) {
            [dot3(&rgb_in[0], &rgb_in[1]); 3]
        } else {
            [0, 1, 2].map(|k| combine(s.rgb_func, rgb_in[0][k], rgb_in[1][k], rgb_in[2][k]))
        }
        .map(|x| finish(x, s.rgb_scale));
        let a = if s.rgb_func == func::DOT3_RGBA {
            rgb[0]
        } else if matches!(s.alpha_func, func::DOT3_RGB | func::DOT3_RGBA) {
            finish(dot3(&a_in[..1], &a_in[1..2]), s.alpha_scale)
        } else {
            finish(
                combine(s.alpha_func, a_in[0], a_in[1], a_in[2]),
                s.alpha_scale,
            )
        };
        let out = [rgb[0], rgb[1], rgb[2], a];
        o.stages[i] = out.map(|x| x as u8);
        if i < 4 {
            if c.rgb_update >> i & 1 != 0 {
                buf[..3].copy_from_slice(&out[..3]);
            }
            if c.alpha_update >> i & 1 != 0 {
                buf[3] = out[3];
            }
        }
        o.buffers[i] = buf.map(|x| x as u8);
        prev = out;
    }
    let mut color = prev;
    o.fog = 255;
    if c.fog() == 7 {
        let [r, g, b, a] = color.map(|x| x as u16);
        let params = d(DATA_GAS, 0) as u32;
        let depth = light::half(g << 8 | r);
        let plain = light::half(a << 8 | b);
        let density = if d(DATA_GAS, 1) != 0 { depth } else { plain };
        let scaled = |v: f32, k: u16, n: f32| ((v * light::half(k)).clamp(0.0, 1.0) * n) as usize;
        let i = scaled(density, (params >> 16) as u16, 256.0).min(255);
        let slope = data[4 * DATA_GAS_LUT as usize + (i >> 5)];
        let base = data[4 * DATA_GAS_LUT as usize + 8 + (i >> 5)];
        for (c, out) in color.iter_mut().enumerate().take(3) {
            let m = (slope >> (8 * c) & 255) as i32;
            let mag = (m & 127) * (i & 31) as i32 / 32;
            let step = if m & 128 == 0 { mag } else { -mag };
            *out = ((base >> (8 * c) & 255) as i32 + 2 * step).clamp(0, 255);
        }
        let a = scaled(depth, params as u16, 2048.0);
        let i = (a >> 4).min(127);
        let frac = (a - 16 * i) as i32;
        let e = data[4 * DATA_FOG_LUT as usize + i];
        color[3] = (((e >> 13) as i32 * 16 + sext(e, 13) * frac) >> 7).clamp(0, 255);
    } else if matches!(c.fog(), 1 | 5) {
        let mut z = inp.depth;
        if c.z_flip {
            z = 1.0 - z;
        }
        let k = 1.0f32 / 2048.0;
        let f = if c.fog() == 1 {
            let s = sext(data[(4 * DATA_PARAMS + 1) as usize], 16) as f32 * k;
            let off = sext(data[(4 * DATA_PARAMS + 2) as usize], 16) as f32 * k;
            s * z + off
        } else {
            let x = z.clamp(0.0, 1.0) * 128.0;
            let i = (x.floor() as u32).min(127);
            let frac = x - i as f32;
            let e = data[(4 * DATA_FOG_LUT + i) as usize];
            let v = (e >> 13 & 0x7ff) as f32;
            let diff = sext(e, 13) as f32;
            (v + diff * frac) * k
        };
        let f8 = unorm8(f) as i32;
        for (k, ch) in color.iter_mut().enumerate().take(3) {
            *ch = (f8 * *ch + (255 - f8) * d(DATA_FOG_COLOR, k as u32) + 127) / 255;
        }
        o.fog = f8 as u8;
    }
    if let Some(f) = c.alpha_test {
        let a = color[3];
        let r = d(DATA_PARAMS, 0);
        let pass = match f {
            0 => false,
            1 => true,
            2 => a == r,
            3 => a != r,
            4 => a < r,
            5 => a <= r,
            6 => a > r,
            _ => a >= r,
        };
        o.killed = !pass;
    }
    o.color = color.map(|x| x as u8);
    o
}
