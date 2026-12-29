//! The GPU internal registers that drive texturing and the fragment
//! stage, as command lists write them, and their fields decoded.
//!
//! [`Regs`] keeps the 0x300 register words with 3dbrew's parameter mask
//! (bit n of the mask enables byte n) and the look-up table FIFOs (writes to
//! `GPUREG_FOG_LUT_DATAi`, `GPUREG_LIGHTING_LUT_DATAi` and
//! `GPUREG_PROCTEX_LUT_DATAi` fill the table at its index register and
//! advance it). [`FragState`] is the decoded state. Field layouts are those
//! of 3dbrew "GPU/Internal Registers", checked against libctru's
//! `gpu/enums.h` and citro3d's `texenv.h`, `light.h` and `fog.h` (zlib).

/// Register ids (`docs/coverage/3ds/gpu.tsv`).
pub mod id {
    pub const TEXUNIT_LOD_ENABLE: u16 = 0x064;
    pub const TEXUNIT_CONFIG: u16 = 0x080;
    /// Texture units 0, 1 and 2: border colour, dim, param, lod, addr1,
    /// type (unit 0 also has addr2..6 and shadow).
    pub const TEXUNIT_BASE: [u16; 3] = [0x081, 0x091, 0x099];
    pub const TEXUNIT_TYPE: [u16; 3] = [0x08E, 0x096, 0x09E];
    pub const TEXUNIT0_SHADOW: u16 = 0x08B;
    pub const LIGHTING_ENABLE0: u16 = 0x08F;
    pub const PROCTEX: u16 = 0x0A8;
    pub const PROCTEX_LUT: u16 = 0x0AF;
    pub const PROCTEX_LUT_DATA: u16 = 0x0B0;
    /// The SOURCE register of each combiner stage; OPERAND, COMBINER,
    /// COLOR and SCALE follow it.
    pub const TEXENV: [u16; 6] = [0x0C0, 0x0C8, 0x0D0, 0x0D8, 0x0F0, 0x0F8];
    pub const TEXENV_UPDATE_BUFFER: u16 = 0x0E0;
    pub const FOG_COLOR: u16 = 0x0E1;
    pub const FOG_LINEAR_SLOPE: u16 = 0x0E2;
    pub const FOG_LINEAR_OFFSET: u16 = 0x0E3;
    pub const GAS_ATTENUATION: u16 = 0x0E4;
    pub const GAS_ACCMAX: u16 = 0x0E5;
    pub const GAS_LIGHT_Z_COLOR: u16 = 0x122;
    pub const GAS_LUT_INDEX: u16 = 0x123;
    pub const GAS_LUT_DATA: u16 = 0x124;
    pub const GAS_DELTAZ_DEPTH: u16 = 0x126;
    pub const FOG_LUT_INDEX: u16 = 0x0E6;
    pub const FOG_LUT_DATA: u16 = 0x0E8;
    pub const TEXENV_BUFFER_COLOR: u16 = 0x0FD;
    pub const EARLYDEPTH_FUNC: u16 = 0x061;
    pub const EARLYDEPTH_TEST1: u16 = 0x062;
    pub const EARLYDEPTH_CLEAR: u16 = 0x063;
    pub const EARLYDEPTH_DATA: u16 = 0x06A;
    pub const COLOR_OPERATION: u16 = 0x100;
    pub const FRAGOP_SHADOW: u16 = 0x130;
    pub const BLEND_FUNC: u16 = 0x101;
    pub const LOGIC_OP: u16 = 0x102;
    pub const BLEND_COLOR: u16 = 0x103;
    pub const FRAGOP_ALPHA_TEST: u16 = 0x104;
    pub const STENCIL_TEST: u16 = 0x105;
    pub const STENCIL_OP: u16 = 0x106;
    pub const DEPTH_COLOR_MASK: u16 = 0x107;
    pub const COLORBUFFER_READ: u16 = 0x112;
    pub const COLORBUFFER_WRITE: u16 = 0x113;
    pub const DEPTHBUFFER_READ: u16 = 0x114;
    pub const DEPTHBUFFER_WRITE: u16 = 0x115;
    pub const DEPTHBUFFER_FORMAT: u16 = 0x116;
    pub const COLORBUFFER_FORMAT: u16 = 0x117;
    pub const EARLYDEPTH_TEST2: u16 = 0x118;
    pub const FRAMEBUFFER_BLOCK32: u16 = 0x11B;
    pub const DEPTHBUFFER_LOC: u16 = 0x11C;
    pub const COLORBUFFER_LOC: u16 = 0x11D;
    pub const FRAMEBUFFER_DIM: u16 = 0x11E;
    /// Light n's first register: 0x140 + 0x10 n.
    pub const LIGHT: u16 = 0x140;
    pub const LIGHTING_AMBIENT: u16 = 0x1C0;
    pub const LIGHTING_NUM_LIGHTS: u16 = 0x1C2;
    pub const LIGHTING_CONFIG0: u16 = 0x1C3;
    pub const LIGHTING_CONFIG1: u16 = 0x1C4;
    pub const LIGHTING_LUT_INDEX: u16 = 0x1C5;
    pub const LIGHTING_ENABLE1: u16 = 0x1C6;
    pub const LIGHTING_LUT_DATA: u16 = 0x1C8;
    pub const LIGHTING_LUTINPUT_ABS: u16 = 0x1D0;
    pub const LIGHTING_LUTINPUT_SELECT: u16 = 0x1D1;
    pub const LIGHTING_LUTINPUT_SCALE: u16 = 0x1D2;
    pub const LIGHTING_LIGHT_PERMUTATION: u16 = 0x1D9;
}

/// Register words and look-up tables.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Regs {
    pub words: Vec<u32>,
    /// 128 fog entries (24-bit).
    pub fog_lut: Vec<u32>,
    pub gas_lut: [u32; 16],
    /// 24 lighting tables of 256 entries (24-bit), numbered as
    /// `GPUREG_LIGHTING_LUT_INDEX` bits 8-12 (D0 0, D1 1, FR 3, RB 4, RG 5,
    /// RR 6, SP0-7 8-15, DA0-7 16-23).
    pub light_lut: Vec<u32>,
    /// The procedural texture tables, by `GPUREG_PROCTEX_LUT` bits 8-11,
    /// 256 words each (kept raw).
    pub proctex_lut: Vec<u32>,
}

impl Default for Regs {
    fn default() -> Regs {
        let mut words = vec![0; 0x300];
        words[usize::from(id::TEXUNIT_LOD_ENABLE)] = 1;
        Regs {
            words,
            fog_lut: vec![0; 128],
            gas_lut: [0; 16],
            light_lut: vec![0; 24 * 256],
            proctex_lut: vec![0; 8 * 256],
        }
    }
}

pub(crate) fn unidentified(id: u16) -> bool {
    matches!(
        id,
        0x0000..=0x000F
            | 0x0020..=0x003F
            | 0x0045..=0x0046
            | 0x0057
            | 0x0059..=0x005F
            | 0x0069
            | 0x006B..=0x006C
            | 0x0070..=0x007F
            | 0x008C..=0x008D
            | 0x0090
            | 0x0097..=0x0098
            | 0x009F..=0x00A7
            | 0x00AE
            | 0x00B8..=0x00BF
            | 0x00C5..=0x00C7
            | 0x00CD..=0x00CF
            | 0x00D5..=0x00D7
            | 0x00DD..=0x00DF
            | 0x00E7
            | 0x00F5..=0x00F7
            | 0x00FE..=0x00FF
            | 0x0108..=0x010F
            | 0x0119..=0x011A
            | 0x011F
            | 0x0127..=0x012F
            | 0x0131..=0x013F
            | 0x0148
            | 0x014C..=0x014F
            | 0x0158
            | 0x015C..=0x015F
            | 0x0168
            | 0x016C..=0x016F
            | 0x0178
            | 0x017C..=0x017F
            | 0x0188
            | 0x018C..=0x018F
            | 0x0198
            | 0x019C..=0x019F
            | 0x01A8
            | 0x01AC..=0x01AF
            | 0x01B8
            | 0x01BC..=0x01BF
            | 0x01C1
            | 0x01C7
            | 0x01D3..=0x01D8
            | 0x01DA..=0x01FF
            | 0x022B..=0x022C
            | 0x0230
            | 0x0236..=0x0237
            | 0x023E..=0x0241
            | 0x0243
            | 0x0246..=0x0249
            | 0x024B..=0x0250
            | 0x0255..=0x025D
            | 0x0260..=0x027F
            | 0x0285..=0x0288
            | 0x028E
            | 0x0299..=0x029A
            | 0x02A4
            | 0x02AE..=0x02AF
            | 0x02B5..=0x02B8
            | 0x02BE
            | 0x02C9..=0x02CA
            | 0x02D4
            | 0x02DE..=0x02FF
    )
}

fn byte_mask(mask: u32) -> u32 {
    (0..4)
        .filter(|b| mask >> b & 1 != 0)
        .fold(0, |m, b| m | 0xff << (8 * b))
}

impl Regs {
    pub fn get(&self, r: u16) -> u32 {
        self.words.get(usize::from(r)).copied().unwrap_or(0)
    }

    /// A write of `value` to register `r` with the command header's
    /// 4-bit byte mask.
    pub fn write(&mut self, r: u16, value: u32, mask: u32) {
        let Some(&old) = self.words.get(usize::from(r)) else {
            return;
        };
        let m = byte_mask(mask);
        let v = old & !m | value & m;
        self.words[usize::from(r)] = v;
        if (id::FOG_LUT_DATA..id::FOG_LUT_DATA + 8).contains(&r) {
            let i = self.get(id::FOG_LUT_INDEX);
            self.fog_lut[(i & 127) as usize] = v & 0xff_ffff;
            self.words[usize::from(id::FOG_LUT_INDEX)] = i.wrapping_add(1) & 0xffff;
        } else if r == id::GAS_LUT_DATA {
            let i = self.get(id::GAS_LUT_INDEX);
            self.gas_lut[(i & 15) as usize] = v & 0xff_ffff;
            self.words[usize::from(id::GAS_LUT_INDEX)] = i.wrapping_add(1) & 15;
        } else if (id::LIGHTING_LUT_DATA..id::LIGHTING_LUT_DATA + 8).contains(&r) {
            let i = self.get(id::LIGHTING_LUT_INDEX);
            let table = (i >> 8 & 31) as usize;
            if table < 24 {
                self.light_lut[table * 256 + (i & 255) as usize] = v & 0xff_ffff;
            }
            self.words[usize::from(id::LIGHTING_LUT_INDEX)] = i & !255 | (i + 1) & 255;
        } else if (id::PROCTEX_LUT_DATA..id::PROCTEX_LUT_DATA + 8).contains(&r) {
            let i = self.get(id::PROCTEX_LUT);
            let table = (i >> 8 & 15) as usize;
            if table < 8 {
                self.proctex_lut[table * 256 + (i & 255) as usize] = v;
            }
            self.words[usize::from(id::PROCTEX_LUT)] = i & !255 | (i + 1) & 255;
        }
    }

    /// Runs a command list (3dbrew "GPU/Internal Registers", "Command
    /// Header": parameter, header with id in bits 0-15, mask 16-19, extra
    /// parameter count 20-27 and consecutive writing in bit 31; each
    /// command padded to 8 bytes).
    pub fn run(&mut self, words: &[u32]) {
        let mut i = 0;
        while i + 1 < words.len() {
            let (p, h) = (words[i], words[i + 1]);
            let r = (h & 0xffff) as u16;
            let mask = h >> 16 & 15;
            let extra = (h >> 20 & 255) as usize;
            let seq = h >> 31 != 0;
            self.write(r, p, mask);
            for k in 0..extra {
                let Some(&v) = words.get(i + 2 + k) else {
                    break;
                };
                let rr = if seq { r + 1 + k as u16 } else { r };
                self.write(rr, v, mask);
            }
            i += 2 + extra + (extra & 1);
        }
    }

    pub fn frag(&self) -> FragState {
        FragState::of(self)
    }
}

fn field(v: u32, at: u32, bits: u32) -> u32 {
    v >> at & ((1 << bits) - 1)
}

/// An 8-bit RGBA colour (red in bits 0-7 of the register).
pub fn rgba(v: u32) -> [u8; 4] {
    v.to_le_bytes()
}

/// A lighting colour (blue bits 0-7, green 10-17, red 20-27) as RGB.
pub fn light_rgb(v: u32) -> [u8; 3] {
    [
        field(v, 20, 8) as u8,
        field(v, 10, 8) as u8,
        field(v, 0, 8) as u8,
    ]
}

/// One combiner stage (`GPUREG_TEXENVi_*`), fields as raw values.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub struct Combiner {
    pub rgb_src: [u8; 3],
    pub alpha_src: [u8; 3],
    pub rgb_op: [u8; 3],
    pub alpha_op: [u8; 3],
    pub rgb_func: u8,
    pub alpha_func: u8,
    pub color: [u8; 4],
    pub rgb_scale: u8,
    pub alpha_scale: u8,
}

impl Combiner {
    /// From the five registers SOURCE, OPERAND, COMBINER, COLOR, SCALE.
    pub fn of(w: [u32; 5]) -> Combiner {
        let [src, opnd, comb, color, scale] = w;
        let s = |i: u32| field(src, 4 * i, 4) as u8;
        Combiner {
            rgb_src: [s(0), s(1), s(2)],
            alpha_src: [s(4), s(5), s(6)],
            rgb_op: [0, 4, 8].map(|a| field(opnd, a, 4) as u8),
            alpha_op: [12, 16, 20].map(|a| field(opnd, a, 3) as u8),
            rgb_func: field(comb, 0, 4) as u8,
            alpha_func: field(comb, 16, 4) as u8,
            color: rgba(color),
            rgb_scale: field(scale, 0, 2) as u8,
            alpha_scale: field(scale, 16, 2) as u8,
        }
    }

    /// The register words (SOURCE, OPERAND, COMBINER, COLOR, SCALE).
    pub fn words(&self) -> [u32; 5] {
        let s = |v: [u8; 3]| {
            v.iter()
                .enumerate()
                .fold(0, |a, (i, &x)| a | u32::from(x) << (4 * i))
        };
        [
            s(self.rgb_src) | s(self.alpha_src) << 16,
            s(self.rgb_op)
                | u32::from(self.alpha_op[0]) << 12
                | u32::from(self.alpha_op[1]) << 16
                | u32::from(self.alpha_op[2]) << 20,
            u32::from(self.rgb_func) | u32::from(self.alpha_func) << 16,
            u32::from_le_bytes(self.color),
            u32::from(self.rgb_scale) | u32::from(self.alpha_scale) << 16,
        ]
    }
}

/// `GPUREG_TEXENV_UPDATE_BUFFER` and `GPUREG_TEXENV_BUFFER_COLOR`.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub struct CombinerBuffer {
    /// Bit i: after stage i (0..3) the RGB buffer takes that stage's
    /// output (else it keeps its value).
    pub rgb_update: u8,
    pub alpha_update: u8,
    pub color: [u8; 4],
}

/// The fog unit (`GPUREG_TEXENV_UPDATE_BUFFER` bits 0-3 and 16, the FOG
/// registers).
#[derive(Clone, Debug, Default, PartialEq, Eq, Hash)]
pub struct Fog {
    /// 0 off, 1 linear, 5 fog (LUT), 7 gas.
    pub mode: u8,
    pub density_source: bool,
    pub z_flip: bool,
    pub color: [u8; 3],
    /// fixed1.4.11 two's complement.
    pub linear_slope: u16,
    pub linear_offset: u16,
    /// float1.5.10.
    pub gas_attenuation: u16,
    pub gas_accmax: u16,
    pub gas_light: bool,
    pub gas_lut: [u32; 16],
    /// 128 entries: bits 0-12 the difference to the next entry
    /// (fixed1.1.11), 13-23 the value (fixed0.0.11).
    pub lut: Vec<u32>,
}

/// `GPUREG_FRAGOP_ALPHA_TEST`.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub struct AlphaTest {
    pub enabled: bool,
    /// 0 never, 1 always, 2 eq, 3 ne, 4 lt, 5 le, 6 gt, 7 ge.
    pub func: u8,
    pub reference: u8,
}

pub(crate) fn sampler_wrap(mode: u8) -> u8 {
    match mode {
        4 => 0,
        5 => 1,
        6 | 7 => 2,
        _ => mode,
    }
}

/// One of texture units 0-2.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub struct TexUnit {
    pub enabled: bool,
    pub border: [u8; 4],
    pub width: u16,
    pub height: u16,
    pub mag_linear: bool,
    pub min_linear: bool,
    pub etc1_param: u8,
    /// 0 clamp to edge, 1 clamp to border, 2 repeat, 3 mirrored repeat.
    pub wrap_t: u8,
    pub wrap_s: u8,
    pub mip_linear: bool,
    /// Unit 0 only: 0 2D, 1 cube, 2 shadow 2D, 3 projection, 4 shadow
    /// cube, 5 disabled.
    pub kind: u8,
    /// fixed1.4.8.
    pub lod_bias: u16,
    pub max_level: u8,
    pub min_level: u8,
    /// Physical address >> 3 (unit 0: six faces of a cube).
    pub addr: [u32; 6],
    /// Raw `GPUREG_TEXUNITi_TYPE` bits 0-3 (see [`crate::texture::Format`]).
    pub format: u8,
}

/// `GPUREG_TEXUNIT_CONFIG`.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub struct TexConfig {
    pub tex3_coords: u8,
    pub tex3_enabled: bool,
    /// Texture 2 reads texture coordinate 1 instead of 2.
    pub tex2_uses_coord1: bool,
}

/// The procedural texture unit (`GPUREG_TEXUNIT3_PROCTEX0..5`) and its
/// tables.
#[derive(Clone, Debug, Default, PartialEq, Eq, Hash)]
pub struct ProcTex {
    pub u_clamp: u8,
    pub v_clamp: u8,
    pub rgb_func: u8,
    pub alpha_func: u8,
    pub separate_alpha: bool,
    pub noise: bool,
    pub u_shift: u8,
    pub v_shift: u8,
    /// float1.5.10 (PROCTEX0 bits 20-27 low byte, PROCTEX4 bits 19-26
    /// high byte).
    pub lod_bias: u16,
    /// fixed1.3.12.
    pub u_amp: u16,
    pub v_amp: u16,
    /// float1.5.10.
    pub u_phase: u16,
    pub v_phase: u16,
    pub u_freq: u16,
    pub v_freq: u16,
    pub min_filter: u8,
    pub min_lod: u8,
    pub max_lod: u8,
    pub width: u8,
    /// The colour table offsets of levels 0-3.
    pub offset: [u8; 4],
    /// [`Regs::proctex_lut`]: table n (noise 0, RGB map 2, alpha map 3,
    /// colour 4, colour difference 5) at `n * 256`.
    pub luts: Vec<u32>,
}

impl ProcTex {
    pub fn of(r: &Regs) -> ProcTex {
        let p0 = r.get(id::PROCTEX);
        let [p1, p2, p3, p4, p5] = [1, 2, 3, 4, 5].map(|k| r.get(id::PROCTEX + k));
        ProcTex {
            u_clamp: field(p0, 0, 3) as u8,
            v_clamp: field(p0, 3, 3) as u8,
            rgb_func: field(p0, 6, 4) as u8,
            alpha_func: field(p0, 10, 4) as u8,
            separate_alpha: p0 >> 14 & 1 != 0,
            noise: p0 >> 15 & 1 != 0,
            u_shift: field(p0, 16, 2) as u8,
            v_shift: field(p0, 18, 2) as u8,
            lod_bias: (field(p0, 20, 8) | field(p4, 19, 8) << 8) as u16,
            u_amp: p1 as u16,
            u_phase: (p1 >> 16) as u16,
            v_amp: p2 as u16,
            v_phase: (p2 >> 16) as u16,
            u_freq: p3 as u16,
            v_freq: (p3 >> 16) as u16,
            min_filter: field(p4, 0, 3) as u8,
            min_lod: field(p4, 3, 4) as u8,
            max_lod: field(p4, 7, 4) as u8,
            width: field(p4, 11, 8) as u8,
            offset: p5.to_le_bytes(),
            luts: r.proctex_lut.clone(),
        }
    }
}

/// One light (`GPUREG_LIGHTi_*`).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub struct Light {
    pub specular0: [u8; 3],
    pub specular1: [u8; 3],
    pub diffuse: [u8; 3],
    pub ambient: [u8; 3],
    /// float1.5.10 x, y, z.
    pub position: [u16; 3],
    /// fixed1.1.11, negated.
    pub spot_direction: [u16; 3],
    pub directional: bool,
    pub two_sided: bool,
    pub geometric0: bool,
    pub geometric1: bool,
    /// float1.7.12.
    pub atten_bias: u32,
    pub atten_scale: u32,
}

/// The fragment lighting registers.
#[derive(Clone, Debug, Default, PartialEq, Eq, Hash)]
pub struct Lighting {
    /// `GPUREG_LIGHTING_ENABLE0` bit 0 (`ENABLE1` bit 0 is its inverse).
    pub enabled: bool,
    pub ambient: [u8; 3],
    pub num_lights: u8,
    pub config0: u32,
    pub config1: u32,
    pub lut_abs: u32,
    pub lut_select: u32,
    pub lut_scale: u32,
    /// Light ids in order of use.
    pub permutation: [u8; 8],
    pub lights: [Light; 8],
    pub luts: Vec<u32>,
}

impl Lighting {
    /// CONFIG0 bits 4-7.
    pub fn environment(&self) -> u8 {
        field(self.config0, 4, 4) as u8
    }

    /// CONFIG0 bits 2-3.
    pub fn fresnel(&self) -> u8 {
        field(self.config0, 2, 2) as u8
    }

    /// Whether table `n` (LUT index numbering, 0..6) is used: CONFIG1's
    /// "disabled" bit clear. SP and DA tables are per light.
    pub fn lut_enabled(&self, n: u32) -> bool {
        let bit = match n {
            0 => 16,
            1 => 17,
            3 => 19,
            4 => 20,
            5 => 21,
            6 => 22,
            _ => return false,
        };
        self.config1 >> bit & 1 == 0
    }

    /// The input selector of table slot `k` (D0, D1, SP, FR, RB, RG, RR).
    pub fn lut_input(&self, k: u32) -> u8 {
        field(self.lut_select, 4 * k, 3) as u8
    }

    /// Whether the input of slot `k` is used as is (bit set) rather than
    /// its absolute value.
    pub fn lut_input_raw(&self, k: u32) -> bool {
        self.lut_abs >> (4 * k + 1) & 1 != 0
    }

    pub fn lut_scale(&self, k: u32) -> u8 {
        field(self.lut_scale, 4 * k, 3) as u8
    }

    /// Entry `i` of table `t`: (value, difference), both in units of
    /// 1/4096 and 1/2048 (fixed0.0.12 and fixed1.0.11 magnitude).
    pub fn lut_entry(&self, t: usize, i: usize) -> (u32, u32) {
        let v = self.luts[t * 256 + i];
        (v & 0xfff, v >> 12 & 0xfff)
    }
}

/// The decoded state of texturing and the fragment stage.
#[derive(Clone, Debug, Default, PartialEq, Eq, Hash)]
pub struct FragState {
    pub combiners: [Combiner; 6],
    pub buffer: CombinerBuffer,
    pub fog: Fog,
    pub alpha_test: AlphaTest,
    pub tex_config: TexConfig,
    pub tex: [TexUnit; 3],
    pub tex0_shadow: u32,
    pub lighting: Lighting,
    pub proctex: ProcTex,
}

impl FragState {
    /// coverage: 3ds/gpu pica:0x0064 pica:0x0080 pica:0x0081 pica:0x0082 pica:0x0083 pica:0x0084 pica:0x0085 pica:0x008E pica:0x008F
    /// coverage: 3ds/gpu pica:0x0086 pica:0x0087 pica:0x0088 pica:0x0089 pica:0x008A
    /// coverage: 3ds/gpu pica:0x0091 pica:0x0092 pica:0x0093 pica:0x0094 pica:0x0095 pica:0x0096 pica:0x0099 pica:0x009A
    /// coverage: 3ds/gpu pica:0x009B pica:0x009C pica:0x009D pica:0x009E pica:0x00C0 pica:0x00C1 pica:0x00C2 pica:0x00C3
    /// coverage: 3ds/gpu pica:0x00C4 pica:0x00C8 pica:0x00C9 pica:0x00CA pica:0x00CB pica:0x00CC pica:0x00D0 pica:0x00D1
    /// coverage: 3ds/gpu pica:0x00D2 pica:0x00D3 pica:0x00D4 pica:0x00D8 pica:0x00D9 pica:0x00DA pica:0x00DB pica:0x00DC
    /// coverage: 3ds/gpu pica:0x00E0 pica:0x00E1 pica:0x00E2 pica:0x00E3 pica:0x00E6 pica:0x00E8 pica:0x00E9 pica:0x00EA
    /// coverage: 3ds/gpu pica:0x00EB pica:0x00EC pica:0x00ED pica:0x00EE pica:0x00EF pica:0x00F0 pica:0x00F1 pica:0x00F2
    /// coverage: 3ds/gpu pica:0x00F3 pica:0x00F4 pica:0x00F8 pica:0x00F9 pica:0x00FA pica:0x00FB pica:0x00FC pica:0x00FD
    /// coverage: 3ds/gpu pica:0x0104 pica:0x0140 pica:0x0141 pica:0x0142 pica:0x0143 pica:0x0144 pica:0x0145 pica:0x0146
    /// coverage: 3ds/gpu pica:0x0147 pica:0x0149 pica:0x014A pica:0x014B pica:0x0150 pica:0x0151 pica:0x0152 pica:0x0153
    /// coverage: 3ds/gpu pica:0x0154 pica:0x0155 pica:0x0156 pica:0x0157 pica:0x0159 pica:0x015A pica:0x015B pica:0x0160
    /// coverage: 3ds/gpu pica:0x0161 pica:0x0162 pica:0x0163 pica:0x0164 pica:0x0165 pica:0x0166 pica:0x0167 pica:0x0169
    /// coverage: 3ds/gpu pica:0x016A pica:0x016B pica:0x0170 pica:0x0171 pica:0x0172 pica:0x0173 pica:0x0174 pica:0x0175
    /// coverage: 3ds/gpu pica:0x0176 pica:0x0177 pica:0x0179 pica:0x017A pica:0x017B pica:0x0180 pica:0x0181 pica:0x0182
    /// coverage: 3ds/gpu pica:0x0183 pica:0x0184 pica:0x0185 pica:0x0186 pica:0x0187 pica:0x0189 pica:0x018A pica:0x018B
    /// coverage: 3ds/gpu pica:0x0190 pica:0x0191 pica:0x0192 pica:0x0193 pica:0x0194 pica:0x0195 pica:0x0196 pica:0x0197
    /// coverage: 3ds/gpu pica:0x0199 pica:0x019A pica:0x019B pica:0x01A0 pica:0x01A1 pica:0x01A2 pica:0x01A3 pica:0x01A4
    /// coverage: 3ds/gpu pica:0x01A5 pica:0x01A6 pica:0x01A7 pica:0x01A9 pica:0x01AA pica:0x01AB pica:0x01B0 pica:0x01B1
    /// coverage: 3ds/gpu pica:0x01B2 pica:0x01B3 pica:0x01B4 pica:0x01B5 pica:0x01B6 pica:0x01B7 pica:0x01B9 pica:0x01BA
    /// coverage: 3ds/gpu pica:0x01BB pica:0x01C0 pica:0x01C2 pica:0x01C3 pica:0x01C4 pica:0x01C5 pica:0x01C6 pica:0x01C8
    /// coverage: 3ds/gpu pica:0x01C9 pica:0x01CA pica:0x01CB pica:0x01CC pica:0x01CD pica:0x01CE pica:0x01CF pica:0x01D0
    /// coverage: 3ds/gpu pica:0x01D1 pica:0x01D2 pica:0x01D9
    /// coverage: 3ds/gpu pica:0x00A8 pica:0x00A9 pica:0x00AA pica:0x00AB pica:0x00AC pica:0x00AD pica:0x00AF pica:0x00B0
    /// coverage: 3ds/gpu pica:0x00B1 pica:0x00B2 pica:0x00B3 pica:0x00B4 pica:0x00B5 pica:0x00B6 pica:0x00B7
    pub fn of(r: &Regs) -> FragState {
        let combiners = id::TEXENV.map(|b| Combiner::of([0, 1, 2, 3, 4].map(|k| r.get(b + k))));
        let ub = r.get(id::TEXENV_UPDATE_BUFFER);
        let buffer = CombinerBuffer {
            rgb_update: field(ub, 8, 4) as u8,
            alpha_update: field(ub, 12, 4) as u8,
            color: rgba(r.get(id::TEXENV_BUFFER_COLOR)),
        };
        let fc = rgba(r.get(id::FOG_COLOR));
        let fog = Fog {
            mode: field(ub, 0, 3) as u8,
            density_source: ub >> 3 & 1 != 0,
            z_flip: ub >> 16 & 1 != 0,
            color: [fc[0], fc[1], fc[2]],
            linear_slope: r.get(id::FOG_LINEAR_SLOPE) as u16,
            linear_offset: r.get(id::FOG_LINEAR_OFFSET) as u16,
            gas_attenuation: r.get(id::GAS_ATTENUATION) as u16,
            gas_accmax: r.get(id::GAS_ACCMAX) as u16,
            gas_light: r.get(id::GAS_LIGHT_Z_COLOR) & 0x1ff != 0,
            gas_lut: r.gas_lut,
            lut: r.fog_lut.clone(),
        };
        let at = r.get(id::FRAGOP_ALPHA_TEST);
        let alpha_test = AlphaTest {
            enabled: at & 1 != 0,
            func: field(at, 4, 3) as u8,
            reference: field(at, 8, 8) as u8,
        };
        let cfg = r.get(id::TEXUNIT_CONFIG);
        let tex_config = TexConfig {
            tex3_coords: field(cfg, 8, 2) as u8,
            tex3_enabled: cfg >> 10 & 1 != 0,
            tex2_uses_coord1: cfg >> 13 & 1 != 0,
        };
        let tex = [0usize, 1, 2].map(|n| {
            let b = id::TEXUNIT_BASE[n];
            let dim = r.get(b + 1);
            let p = r.get(b + 2);
            let lod = r.get(b + 3);
            let mut addr = [0; 6];
            let faces = if n == 0 { 6 } else { 1 };
            for (k, a) in addr.iter_mut().enumerate().take(faces) {
                *a = r.get(b + 4 + k as u16) & 0x0fff_ffff;
            }
            TexUnit {
                enabled: cfg >> n & 1 != 0,
                border: rgba(r.get(b)),
                width: field(dim, 16, 11) as u16,
                height: field(dim, 0, 11) as u16,
                mag_linear: p >> 1 & 1 != 0,
                min_linear: p >> 2 & 1 != 0,
                etc1_param: field(p, 4, 2) as u8,
                wrap_t: field(p, 8, 3) as u8,
                wrap_s: field(p, 12, 3) as u8,
                mip_linear: p >> 24 & 1 != 0,
                kind: if n == 0 { field(p, 28, 3) as u8 } else { 0 },
                lod_bias: field(lod, 0, 13) as u16,
                max_level: field(lod, 16, 4) as u8,
                min_level: field(lod, 24, 4) as u8,
                addr,
                format: field(r.get(id::TEXUNIT_TYPE[n]), 0, 4) as u8,
            }
        });
        let lights = core::array::from_fn(|n| {
            let b = id::LIGHT + 0x10 * n as u16;
            let xy = r.get(b + 4);
            let sxy = r.get(b + 6);
            let c = r.get(b + 9);
            Light {
                specular0: light_rgb(r.get(b)),
                specular1: light_rgb(r.get(b + 1)),
                diffuse: light_rgb(r.get(b + 2)),
                ambient: light_rgb(r.get(b + 3)),
                position: [xy as u16, (xy >> 16) as u16, r.get(b + 5) as u16],
                spot_direction: [
                    field(sxy, 0, 13) as u16,
                    field(sxy, 16, 13) as u16,
                    field(r.get(b + 7), 0, 13) as u16,
                ],
                directional: c & 1 != 0,
                two_sided: c >> 1 & 1 != 0,
                geometric0: c >> 2 & 1 != 0,
                geometric1: c >> 3 & 1 != 0,
                atten_bias: field(r.get(b + 10), 0, 20),
                atten_scale: field(r.get(b + 11), 0, 20),
            }
        });
        let perm = r.get(id::LIGHTING_LIGHT_PERMUTATION);
        let lighting = Lighting {
            enabled: r.get(id::LIGHTING_ENABLE0) & 1 != 0,
            ambient: light_rgb(r.get(id::LIGHTING_AMBIENT)),
            num_lights: field(r.get(id::LIGHTING_NUM_LIGHTS), 0, 3) as u8 + 1,
            config0: r.get(id::LIGHTING_CONFIG0),
            config1: r.get(id::LIGHTING_CONFIG1),
            lut_abs: r.get(id::LIGHTING_LUTINPUT_ABS),
            lut_select: r.get(id::LIGHTING_LUTINPUT_SELECT),
            lut_scale: r.get(id::LIGHTING_LUTINPUT_SCALE),
            permutation: core::array::from_fn(|k| field(perm, 4 * k as u32, 3) as u8),
            lights,
            luts: r.light_lut.clone(),
        };
        FragState {
            combiners,
            buffer,
            fog,
            alpha_test,
            tex_config,
            tex,
            tex0_shadow: r.get(id::TEXUNIT0_SHADOW),
            lighting,
            proctex: ProcTex::of(r),
        }
    }
}
