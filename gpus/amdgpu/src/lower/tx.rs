//! The module both forms share: the register file (the known-answer
//! storage buffer, or function variables in the graphics form), the
//! memory window, the helpers every instruction class uses, the lane loop
//! and the program counter's dispatch loop over basic blocks.

pub(super) mod access;
use access::{Register, RegisterAccess};
pub(crate) mod ci;
mod pixel_store;
pub use pixel_store::lower_pixel_store;
mod structured;
pub use structured::{
    CheckedBuffer, CheckedDescriptor, CheckedPixel, CheckedRead, CheckedSite, CheckedSlice,
    lower_pixel_checked, lower_pixel_checked_buffers, lower_pixel_checked_descriptors,
    lower_pixel_checked_images,
};
pub use structured::{
    FrozenLoad, lower_pixel_frozen, lower_pixel_images, lower_pixel_images_with_discard,
    lower_pixel_loop, lower_pixel_material, lower_pixel_sdwa,
};
pub use structured::{PixelAot, PixelImageUse, PixelLimits, PixelSite, lower_pixel_aot};
pub use structured::{
    PixelMaskStep, normalize_pixel_wait, pixel_empty_exec_alu, pixel_mask_flow, project_pixel_lanes,
};
pub use structured::{SamplerRecipe, SamplerValue};
pub use structured::{compute_image, fast};

use super::{
    ABI_BINDING, ABI_FAULT, ABI_MEMORY_BASE, ABI_USER_SGPR, KAT_BINDING, KAT_FAULT, KAT_MEMORY,
    KAT_MEMORY_BYTES, KAT_SCC, KAT_SGPR, KAT_VGPR, KAT_WORDS, LowerError, MEMORY_BINDING, Options,
    Stage, fault,
};
use crate::Inst;
use relift_gpu_nv::spirv::{Module, inst, op, str_words};
use std::collections::BTreeMap;

/// Worker bit 10 belongs to RESINFO descriptor or mip rejection. Register
/// readiness is checked statically and never writes worker fault bits.
pub(super) const FAST_IMAGE_FAULT: u32 = 1 << 10;
/// Worker bit 11 covers arithmetic results without an exact publication proof.
const FAST_ARITHMETIC_FAULT: u32 = 1 << 11;

const STORAGE_FUNCTION: u32 = 7;
const STORAGE_BUFFER: u32 = 12;
const DECO_BLOCK: u32 = 2;
const DECO_ALIASED: u32 = 20;
const DECO_ARRAY_STRIDE: u32 = 6;
const DECO_BINDING: u32 = 33;
const DECO_DESCRIPTOR_SET: u32 = 34;
const DECO_OFFSET: u32 = 35;
pub(super) const DECO_NO_CONTRACTION: u32 = 42;
const DECO_BUILTIN: u32 = 11;
const DECO_LOCATION: u32 = 30;
pub(super) const DECO_CENTROID: u32 = 16;
pub(super) const DECO_SAMPLE: u32 = 17;
pub(super) const DECO_PER_VERTEX: u32 = 5285;
pub(super) const STORAGE_INPUT: u32 = 1;
pub(super) const STORAGE_OUTPUT: u32 = 3;
const BUILTIN_VERTEX_INDEX: u32 = 42;
const BUILTIN_INSTANCE_INDEX: u32 = 43;
const CAP_SHADER: u32 = 1;
const CAP_INT64: u32 = 11;
const CAP_SAMPLE_RATE_SHADING: u32 = 35;
const CAP_BARYCENTRIC: u32 = 5284;
const MODE_ORIGIN_UPPER_LEFT: u32 = 7;
const MODE_DEPTH_REPLACING: u32 = 12;
const MODEL_VERTEX: u32 = 0;
const MODEL_FRAGMENT: u32 = 4;
const CAP_DENORM_PRESERVE: u32 = 4464;
const CAP_DENORM_FLUSH: u32 = 4465;
const MODE_DENORM_FLUSH: u32 = 4460;
const CAP_SZINP: u32 = 4466;
const CAP_RTE: u32 = 4467;
const MODE_LOCAL_SIZE: u32 = 17;
const MODE_DENORM_PRESERVE: u32 = 4459;
const MODE_SZINP: u32 = 4461;
const MODE_RTE: u32 = 4462;
const MODEL_GL_COMPUTE: u32 = 5;

/// The `NULL` scalar operand: reads zero, writes are dropped.
pub(super) const NULL: u32 = 125;
pub(super) const VCC_LO: u32 = 106;
pub(super) const EXEC_LO: u32 = 126;

pub(super) type Res<T> = Result<T, LowerError>;

/// [`LowerError::Unsupported`] naming `i` and why.
pub(super) fn unsupported<T>(i: &Inst, why: &str) -> Res<T> {
    Err(LowerError::Unsupported(format!("{} ({why})", i.name())))
}

pub(super) struct Tx {
    access: Option<RegisterAccess>,
    fast_slots: Option<fast_slots::Layout>,
    range_table: bool,
    pub m: Module,
    pub glsl: u32,
    pub u32t: u32,
    pub i32t: u32,
    pub u64t: u32,
    pub boolt: u32,
    /// The known-answer form, else the graphics form.
    pub kat: bool,
    kat_stride: u32,
    pub live_view: bool,
    pub(super) guarded: bool,
    image_target: bool,
    pub stage: Stage,
    pub color_format: u32,
    /// The known-answer buffer, or the graphics form's ABI buffer.
    buf: u32,
    pword: u32,
    /// The graphics form's memory window.
    mem: u32,
    wide_mem: Option<u32>,
    prologue: Vec<u32>,
    inits: Vec<(u32, u32)>,
    lane_var: Option<u32>,
    pub ieee: bool,
    pub half_mode: u8,
    pub dx10_clamp: Option<bool>,
    pub compute_sdwa_dx10_clamp: Option<bool>,
    pub input_denorm: bool,
    pub output_denorm: bool,
    pub point: bool,
    pub flush: bool,
    native_flush: bool,
    pub(super) combined_sampler: bool,
    pub(super) implicit_sampler: bool,
    pub(super) wide_param1: bool,
    indexed_pair: bool,
    pub(super) planes: bool,
    plane_image: u32,
    shadow_words: u32,
    sampler_var: Option<u32>,
    image_table: fast_images::Table,
    pub waves: Option<u32>,
    pub lds: Option<(u32, u32)>,
    lds_marks: Option<[u32; 3]>,
    pub(super) wave64: bool,
    pub(super) wide_ballot: bool,
    pub(super) projected_masks: bool,
    pub(super) discard_ballots: bool,
    projection: Option<projected::Projection>,
    position_discard: bool,
    lane_array: Option<u32>,
    indexed_bank: Option<u32>,
    /// The graphics form's registers: scalar by operand code (SCC at
    /// [`KAT_SCC`]'s code), vector by number.
    sregs: BTreeMap<u32, u32>,
    vregs: BTreeMap<u32, u32>,
    /// Global variables the entry point lists.
    pub interface: Vec<u32>,
    /// Graphics form: output variables by export target, and the
    /// interpolation inputs by attribute.
    pub outputs: BTreeMap<u32, u32>,
    pub(super) param1_xy: bool,
    pub attrs: BTreeMap<u32, u32>,
    /// Graphics form, pixel stage: the valid mask's variable (bit 0).
    pub valid: Option<u32>,
    pub barycentric: bool,
    pub(super) quad: bool,
    frag_coord: Option<u32>,
    helper_invocation: Option<u32>,
    checked_real: Option<u32>,
    pub(super) discard: bool,
    pub flat_param0: bool,
    pub flat_params: u32,
    pub distance: Option<Distance>,
    /// Graphics form: an input is read per sample.
    pub sample_rate: bool,
    pub(super) wave_forms: bool,
    pub(super) fast_compare_alias: bool,
    pub(super) ngg_arithmetic: bool,
    pub(super) wide_snapshot: Option<u32>,
    pub(super) depth_center: bool,
    pub(super) pixel_sqrt: bool,
    pub(super) snapshot_rcp: bool,
    pub(super) mixed_rcp: bool,
    pub(super) sqrt_fn: Option<u32>,
    pub tables: BTreeMap<&'static str, u32>,
    pub(super) pixel_rsq: bool,
    pub(super) gfx_trig: bool,
    pub(super) wave_math: Option<bool>,
    pub(super) mix_stop: Option<super::valu::wave_half::MixStop>,
    pub(super) narrow_tracking: Option<super::valu::wave_half::NarrowTracking>,
    pub(super) trig_fn: [u32; 2],
    pub(super) ps5_cos: bool,
    pub(super) table_abi: u32,
}

/// How a basic block ends.
enum End {
    Next,
    Stop,
    RanOff,
    Jump(usize),
    Cond(u32, usize),
}

impl Tx {
    fn new(o: &Options) -> Tx {
        Self::with_window(o, MEMORY_BINDING)
    }

    fn with_window(o: &Options, binding: u32) -> Tx {
        Self::buffers(o, binding, false)
    }

    fn buffers(o: &Options, binding: u32, dynamic_abi: bool) -> Tx {
        let mut m = Module::new();
        let glsl = m.id();
        let u32t = m.t_u32();
        let i32t = m.t_i32();
        let u64t = m.t_u64();
        let boolt = m.t_bool();
        let arr = if dynamic_abi {
            let arr = m.id();
            inst(&mut m.types, op::TYPE_RUNTIME_ARRAY, &[arr, u32t]);
            arr
        } else {
            let len = m.c_u32(KAT_WORDS);
            let arr = m.id();
            inst(&mut m.types, op::TYPE_ARRAY, &[arr, u32t, len]);
            arr
        };
        m.deco(arr, DECO_ARRAY_STRIDE, &[4]);
        let st = m.t_struct_unique(&[arr]);
        m.deco(st, DECO_BLOCK, &[]);
        m.member_deco(st, 0, DECO_OFFSET, &[0]);
        let pt = m.t_ptr(STORAGE_BUFFER, st);
        let buf = m.global(pt, STORAGE_BUFFER);
        let set = u32::from(!o.known_answer && o.stage == Stage::Pixel);
        m.deco(buf, DECO_DESCRIPTOR_SET, &[set]);
        m.deco(
            buf,
            DECO_BINDING,
            &[if o.known_answer {
                KAT_BINDING
            } else {
                ABI_BINDING
            }],
        );
        let pword = m.t_ptr(STORAGE_BUFFER, u32t);
        let mut interface = vec![buf];
        let mem = if o.known_answer {
            0
        } else {
            let arr = m.id();
            inst(&mut m.types, op::TYPE_RUNTIME_ARRAY, &[arr, u32t]);
            m.deco(arr, DECO_ARRAY_STRIDE, &[4]);
            let st = m.t_struct_unique(&[arr]);
            m.deco(st, DECO_BLOCK, &[]);
            m.member_deco(st, 0, DECO_OFFSET, &[0]);
            let pt = m.t_ptr(STORAGE_BUFFER, st);
            let v = m.global(pt, STORAGE_BUFFER);
            m.deco(v, DECO_DESCRIPTOR_SET, &[set]);
            m.deco(v, DECO_BINDING, &[binding]);
            if binding != MEMORY_BINDING {
                m.deco(v, 24, &[]);
            }
            interface.push(v);
            v
        };
        Tx {
            access: None,
            fast_slots: None,
            range_table: false,
            m,
            glsl,
            u32t,
            i32t,
            u64t,
            boolt,
            kat: o.known_answer,
            kat_stride: 32,
            live_view: false,
            guarded: false,
            image_target: false,
            stage: o.stage,
            color_format: o.color_format,
            buf,
            pword,
            mem,
            wide_mem: None,
            prologue: Vec::new(),
            inits: Vec::new(),
            lane_var: None,
            ieee: o.ieee,
            half_mode: o.float_mode,
            dx10_clamp: o.dx10_clamp,
            compute_sdwa_dx10_clamp: o.compute_sdwa_dx10_clamp,
            input_denorm: o.float_mode & 0x10 != 0,
            output_denorm: o.float_mode & 0x20 != 0,
            point: false,
            flush: false,
            native_flush: false,
            combined_sampler: false,
            implicit_sampler: false,
            wide_param1: false,
            indexed_pair: false,
            planes: false,
            plane_image: 0,
            shadow_words: 128,
            sampler_var: None,
            image_table: fast_images::Table::default(),
            waves: None,
            lds: None,
            lds_marks: None,
            wave64: o.wave64 && o.workgroup.is_some(),
            wide_ballot: o.wave64,
            projected_masks: false,
            discard_ballots: false,
            projection: None,
            position_discard: false,
            lane_array: None,
            indexed_bank: None,
            sregs: BTreeMap::new(),
            vregs: BTreeMap::new(),
            interface,
            outputs: BTreeMap::new(),
            param1_xy: false,
            attrs: BTreeMap::new(),
            valid: None,
            barycentric: false,
            quad: false,
            frag_coord: None,
            helper_invocation: None,
            checked_real: None,
            discard: false,
            flat_param0: o.flat_param0,
            flat_params: 0,
            distance: None,
            sample_rate: false,
            wave_forms: false,
            fast_compare_alias: false,
            ngg_arithmetic: false,
            wide_snapshot: None,
            depth_center: false,
            pixel_sqrt: false,
            snapshot_rcp: false,
            mixed_rcp: false,
            sqrt_fn: None,
            tables: BTreeMap::new(),
            pixel_rsq: false,
            gfx_trig: false,
            wave_math: None,
            mix_stop: None,
            narrow_tracking: None,
            trig_fn: [0; 2],
            ps5_cos: false,
            table_abi: 0,
        }
    }

    /// The `u32` function variable of graphics-form register `k` in
    /// `which`.
    fn reg_var(&mut self, scalar: bool, k: u32) -> u32 {
        let map = if scalar { &self.sregs } else { &self.vregs };
        if let Some(&v) = map.get(&k) {
            return v;
        }
        let v = self.var(0);
        if scalar {
            self.sregs.insert(k, v);
        } else {
            self.vregs.insert(k, v);
        }
        v
    }

    fn helper_invocation(&mut self) -> u32 {
        if let Some(var) = self.helper_invocation {
            return var;
        }
        let var = self.io_var(STORAGE_INPUT, self.boolt, None, Some(23));
        self.helper_invocation = Some(var);
        var
    }

    /// A global variable of `ty` in `class` the entry point lists.
    pub fn io_var(&mut self, class: u32, ty: u32, loc: Option<u32>, builtin: Option<u32>) -> u32 {
        let frag_coord = class == STORAGE_INPUT && builtin == Some(15);
        if frag_coord && let Some(var) = self.frag_coord {
            return var;
        }
        let pt = self.m.t_ptr(class, ty);
        let v = self.m.global(pt, class);
        if frag_coord {
            self.frag_coord = Some(v);
        }
        if let Some(l) = loc {
            self.m.deco(v, DECO_LOCATION, &[l]);
        }
        if let Some(b) = builtin {
            self.m.deco(v, DECO_BUILTIN, &[b]);
        }
        self.interface.push(v);
        v
    }

    pub fn cu(&mut self, v: u32) -> u32 {
        self.m.c_u32(v)
    }

    pub fn cu64(&mut self, v: u64) -> u32 {
        self.m.c_u64(v)
    }

    /// A `u32` function variable starting at the constant `init`.
    pub fn var(&mut self, init: u32) -> u32 {
        let pt = self.m.t_ptr(STORAGE_FUNCTION, self.u32t);
        let v = self.m.id();
        inst(&mut self.prologue, op::VARIABLE, &[pt, v, STORAGE_FUNCTION]);
        let c = self.cu(init);
        self.inits.push((v, c));
        v
    }

    pub fn ld(&mut self, var: u32) -> u32 {
        self.m.emit(op::LOAD, self.u32t, &[var])
    }

    pub fn st(&mut self, var: u32, val: u32) {
        self.m.emit_void(op::STORE, &[var, val]);
    }

    fn ptr(&mut self, index: u32) -> u32 {
        let z = self.cu(0);
        self.m
            .emit(op::ACCESS_CHAIN, self.pword, &[self.buf, z, index])
    }

    /// The buffer word at the `u32` value `index`.
    pub fn load_at(&mut self, index: u32) -> u32 {
        let p = self.ptr(index);
        self.m.emit(op::LOAD, self.u32t, &[p])
    }

    pub fn store_at(&mut self, index: u32, val: u32) {
        let p = self.ptr(index);
        self.m.emit_void(op::STORE, &[p, val]);
    }

    pub fn load_word(&mut self, k: u32) -> u32 {
        let i = self.cu(k);
        self.load_at(i)
    }

    pub fn store_word(&mut self, k: u32, val: u32) {
        let i = self.cu(k);
        self.store_at(i, val);
    }

    pub fn op(&mut self, o: u16, a: u32, b: u32) -> u32 {
        self.m.emit(o, self.u32t, &[a, b])
    }

    pub fn opk(&mut self, o: u16, a: u32, k: u32) -> u32 {
        let k = self.cu(k);
        self.op(o, a, k)
    }

    pub fn op64(&mut self, o: u16, a: u32, b: u32) -> u32 {
        self.m.emit(o, self.u64t, &[a, b])
    }

    pub fn opk64(&mut self, o: u16, a: u32, k: u64) -> u32 {
        let k = self.cu64(k);
        self.op64(o, a, k)
    }

    pub fn not(&mut self, a: u32) -> u32 {
        self.m.emit(op::NOT, self.u32t, &[a])
    }

    pub fn not64(&mut self, a: u32) -> u32 {
        self.m.emit(op::NOT, self.u64t, &[a])
    }

    pub fn un(&mut self, o: u16, a: u32) -> u32 {
        self.m.emit(o, self.u32t, &[a])
    }

    /// A comparison or logical operation (a `bool`).
    pub fn test(&mut self, o: u16, a: u32, b: u32) -> u32 {
        self.m.emit(o, self.boolt, &[a, b])
    }

    pub fn testk(&mut self, o: u16, a: u32, k: u32) -> u32 {
        let k = self.cu(k);
        self.test(o, a, k)
    }

    pub fn testk64(&mut self, o: u16, a: u32, k: u64) -> u32 {
        let k = self.cu64(k);
        self.test(o, a, k)
    }

    pub fn and_b(&mut self, a: u32, b: u32) -> u32 {
        self.test(op::LOGICAL_AND, a, b)
    }

    pub fn or_b(&mut self, a: u32, b: u32) -> u32 {
        self.test(op::LOGICAL_OR, a, b)
    }

    pub fn not_b(&mut self, a: u32) -> u32 {
        self.m.emit(op::LOGICAL_NOT, self.boolt, &[a])
    }

    pub fn sel(&mut self, c: u32, a: u32, b: u32) -> u32 {
        self.m.select(self.u32t, c, a, b)
    }

    pub fn selk(&mut self, c: u32, a: u32, b: u32) -> u32 {
        let a = self.cu(a);
        let b = self.cu(b);
        self.sel(c, a, b)
    }

    /// The bool `a` where `c` holds, else `b`.
    pub fn sel_b(&mut self, c: u32, a: u32, b: u32) -> u32 {
        self.m.select(self.boolt, c, a, b)
    }

    pub fn sel64(&mut self, c: u32, a: u32, b: u32) -> u32 {
        self.m.emit(op::SELECT, self.u64t, &[c, a, b])
    }

    /// 1 where `c` holds, else 0.
    pub fn bit(&mut self, c: u32) -> u32 {
        self.selk(c, 1, 0)
    }

    pub fn nz(&mut self, a: u32) -> u32 {
        self.testk(op::I_NOT_EQUAL, a, 0)
    }

    pub fn nz64(&mut self, a: u32) -> u32 {
        self.testk64(op::I_NOT_EQUAL, a, 0)
    }

    pub fn zext(&mut self, a: u32) -> u32 {
        self.m.emit(op::U_CONVERT, self.u64t, &[a])
    }

    pub fn sext(&mut self, a: u32) -> u32 {
        self.m.emit(op::S_CONVERT, self.u64t, &[a])
    }

    pub fn lo(&mut self, a: u32) -> u32 {
        self.m.emit(op::U_CONVERT, self.u32t, &[a])
    }

    pub fn hi(&mut self, a: u32) -> u32 {
        let h = self.opk64(op::SHIFT_RIGHT_LOGICAL, a, 32);
        self.lo(h)
    }

    pub fn pair(&mut self, lo: u32, hi: u32) -> u32 {
        let l = self.zext(lo);
        let h = self.zext(hi);
        let h = self.opk64(op::SHIFT_LEFT_LOGICAL, h, 32);
        self.op64(op::BITWISE_OR, l, h)
    }

    /// RDNA2 §6.4. Only numeric inputs and results cross this boundary.
    /// Integer selects, moves, raw loads and V_CMP_CLASS inspect the bits.
    pub fn f(&mut self, bits: u32) -> u32 {
        let bits = if self.flush && !self.native_flush {
            self.flush_bits(bits)
        } else {
            bits
        };
        let f32t = self.m.t_f32();
        self.m.bitcast(f32t, bits)
    }

    pub fn u(&mut self, f: u32) -> u32 {
        let bits = self.m.bitcast(self.u32t, f);
        if self.flush && !self.native_flush {
            self.flush_bits(bits)
        } else {
            bits
        }
    }

    pub fn ext(&mut self, ty: u32, e: u32, args: &[u32]) -> u32 {
        self.m.glsl_op(self.glsl, ty, e, args)
    }

    /// A float operation on bits with one rounding and no contraction
    /// into a fused one.
    pub fn farith(&mut self, o: u16, a: u32, b: u32) -> u32 {
        let fa = self.f(a);
        let fb = self.f(b);
        let f32t = self.m.t_f32();
        let r = self.m.emit(o, f32t, &[fa, fb]);
        self.m.deco(r, DECO_NO_CONTRACTION, &[]);
        self.u(r)
    }

    /// GLSL.std.450 `e` of one float on bits.
    pub fn fext(&mut self, e: u32, a: u32) -> u32 {
        let fa = self.f(a);
        let f32t = self.m.t_f32();
        let r = self.ext(f32t, e, &[fa]);
        self.u(r)
    }

    /// The fused `a * b + c` on bits.
    pub fn fma(&mut self, a: u32, b: u32, c: u32) -> u32 {
        let fa = self.f(a);
        let fb = self.f(b);
        let fc = self.f(c);
        let f32t = self.m.t_f32();
        let r = self.ext(f32t, relift_gpu_nv::spirv::glsl::FMA, &[fa, fb, fc]);
        self.m.deco(r, DECO_NO_CONTRACTION, &[]);
        self.u(r)
    }

    /// A float comparison on bits.
    pub fn ftest(&mut self, o: u16, a: u32, b: u32) -> u32 {
        let fa = self.f(a);
        let fb = self.f(b);
        self.test(o, fa, fb)
    }

    /// Whether the bits are a NaN, by their exponent and fraction.
    pub fn is_nan(&mut self, a: u32) -> u32 {
        let m = self.opk(op::BITWISE_AND, a, 0x7fff_ffff);
        self.testk(op::U_GREATER_THAN, m, 0x7f80_0000)
    }

    /// Scalar register `c` (an operand code below 128).
    pub fn sreg(&mut self, c: u32) -> u32 {
        if c == NULL {
            return self.cu(0);
        }
        self.observe(Register::Scalar(c), false);
        if self.kat {
            self.load_word(KAT_SGPR + c)
        } else {
            let v = self.reg_var(true, c);
            self.ld(v)
        }
    }

    pub fn set_sreg(&mut self, c: u32, v: u32) {
        if c == NULL {
            return;
        }
        self.observe(Register::Scalar(c), true);
        if self.kat {
            self.store_word(KAT_SGPR + c, v);
        } else {
            let r = self.reg_var(true, c);
            self.st(r, v);
        }
    }

    pub fn scc(&mut self) -> u32 {
        self.observe(Register::Scc, false);
        if self.kat {
            self.load_word(KAT_SCC)
        } else {
            let v = self.reg_var(true, KAT_SCC - KAT_SGPR);
            self.ld(v)
        }
    }

    pub fn set_scc(&mut self, c: u32) {
        self.observe(Register::Scc, true);
        let v = self.bit(c);
        if self.kat {
            self.store_word(KAT_SCC, v);
        } else {
            let r = self.reg_var(true, KAT_SCC - KAT_SGPR);
            self.st(r, v);
        }
    }

    /// ORs the `u32` value `bits` into the fault word: the known-answer
    /// buffer's, or atomically the ABI buffer's.
    pub fn fault(&mut self, bits: u32) {
        if self.kat {
            let f = self.load_word(KAT_FAULT);
            let f = self.op(op::BITWISE_OR, f, bits);
            self.store_word(KAT_FAULT, f);
        } else if let Some(real) = self.checked_real {
            let failed = self.testk(op::I_NOT_EQUAL, bits, 0);
            let publish = self.and_b(real, failed);
            self.guarded(publish, |t| t.write_fault(bits));
        } else {
            self.write_fault(bits);
        }
    }

    fn write_fault(&mut self, bits: u32) {
        let i = self.cu(ABI_FAULT);
        let p = self.ptr(i);
        self.atomic(op::ATOMIC_OR, p, bits);
    }

    fn guarded(&mut self, condition: u32, emit: impl FnOnce(&mut Tx)) -> u32 {
        let [run, done] = [(); 2].map(|_| self.m.id());
        self.m.emit_void(op::SELECTION_MERGE, &[done, 0]);
        self.m
            .emit_void(op::BRANCH_CONDITIONAL, &[condition, run, done]);
        self.m.emit_void(op::LABEL, &[run]);
        emit(self);
        self.m.emit_void(op::BRANCH, &[done]);
        self.m.emit_void(op::LABEL, &[done]);
        done
    }

    /// RDNA §§3.3 and 12 (SOPP): scalar even with EXEC zero; TrapID is
    /// SIMM16[7:0]. Only the wave that first sets TRAP publishes its ID.
    /// The host reads both after the whole dispatch has completed.
    fn trap(&mut self, i: &Inst) -> Res<()> {
        let index = self.cu(ABI_FAULT);
        let p = self.ptr(index);
        let bit = self.cu(fault::TRAP);
        let old = self.atomic(op::ATOMIC_OR, p, bit);
        let seen = self.op(op::BITWISE_AND, old, bit);
        let winner = self.testk(op::I_EQUAL, seen, 0);
        self.when(winner, |t| {
            let id = t.cu((i.raw[0] & 255) << 8);
            t.atomic(op::ATOMIC_OR, p, id);
            Ok(())
        })
    }

    /// An atomic read-modify-write of `p` with `v` at device scope.
    pub(super) fn atomic(&mut self, o: u16, p: u32, v: u32) -> u32 {
        let scope = self.cu(1);
        let sem = self.cu(0);
        self.m.emit(o, self.u32t, &[p, scope, sem, v])
    }

    /// The buffer index of `v[n]` at the `u32` value `lane`.
    pub fn vindex(&mut self, n: u32, lane: u32) -> u32 {
        self.opk(op::I_ADD, lane, KAT_VGPR + self.kat_stride * n)
    }

    pub(super) fn indexed_ptr(&mut self, reg: u32, lane: u32) -> u32 {
        self.access = None;
        let base = self.opk(op::SHIFT_LEFT_LOGICAL, reg, if self.wave64 { 6 } else { 5 });
        let index = self.op(op::I_ADD, base, lane);
        if self.kat {
            let word = self.opk(op::I_ADD, index, KAT_VGPR);
            return self.ptr(word);
        }
        let pt = self.m.t_ptr(STORAGE_FUNCTION, self.u32t);
        self.m.emit(
            op::ACCESS_CHAIN,
            pt,
            &[self.indexed_bank.expect("indexed register file"), index],
        )
    }

    /// RDNA §6.6: a relative VGPR and a statically addressed one share storage.
    pub(super) fn relative_move(&mut self, i: &Inst) -> Res<()> {
        if !self.kat && self.indexed_bank.is_none() {
            return unsupported(i, "relative move outside wave compute");
        }
        let src = if i.encoding().name == "VOP1_VOP_SDWA" {
            256 + (i.raw[1] & 255)
        } else {
            i.field("SRC0").unwrap_or(0)
        };
        let dst = i.field("VDST").unwrap_or(0);
        let read = i.name() != "V_MOVRELD_B32";
        let write = i.name() != "V_MOVRELS_B32";
        if read && src < 256 {
            return unsupported(i, "relative source requires a VGPR");
        }
        let m = self.sreg(124);
        let exec = self.sreg(EXEC_LO);
        let from = self.opk(op::I_ADD, m, src & 255);
        let to = self.opk(op::I_ADD, m, dst);
        let uniform = if src < 256 {
            Some(self.scode32(i, src)?)
        } else {
            None
        };
        let ok_src = self.testk(op::U_LESS_THAN, m, 256 - (src & 255));
        let ok_dst = self.testk(op::U_LESS_THAN, m, 256 - dst);
        let valid = if !read {
            ok_dst
        } else if !write {
            ok_src
        } else {
            self.and_b(ok_src, ok_dst)
        };
        self.lanes(exec, |t, lane| {
            let bits = t.selk(valid, 0, fault::VGPR);
            t.fault(bits);
            t.when(valid, |t| {
                let value = if read {
                    let p = t.indexed_ptr(from, lane);
                    t.ld(p)
                } else if let Some(v) = uniform {
                    v
                } else {
                    t.vreg(src & 255, lane)
                };
                if write {
                    let p = t.indexed_ptr(to, lane);
                    t.st(p, value);
                } else {
                    t.set_vreg(dst, lane, value);
                }
                Ok(())
            })
        })
    }
    fn lane_ptr(&mut self, n: u32, lane: u32) -> u32 {
        if self.indexed_bank.is_some() {
            let reg = self.cu(n);
            return self.indexed_ptr(reg, lane);
        }
        self.array_ptr(n, lane)
    }

    /// One persistent initialized bit per LDS dword and one write bit per
    /// dword reset on each dynamic store instruction. A single invocation
    /// serializes the wave; no other invocation may touch these words.
    pub(super) fn begin_lds(&mut self, words: u32, store: bool) {
        let [_, written, zero] = if let Some(marks) = self.lds_marks {
            marks
        } else {
            let ty = self.m.t_array(self.u32t, words.div_ceil(32));
            let pt = self.m.t_ptr(STORAGE_FUNCTION, ty);
            let zero = self.m.c_null(ty);
            let mut bits = || {
                let var = self.m.id();
                inst(
                    &mut self.prologue,
                    op::VARIABLE,
                    &[pt, var, STORAGE_FUNCTION],
                );
                var
            };
            let marks = [bits(), bits(), zero];
            self.inits.push((marks[0], zero));
            self.lds_marks = Some(marks);
            marks
        };
        if store {
            self.st(written, zero);
        }
    }

    pub(super) fn check_lds(&mut self, index: u32, store: bool) -> u32 {
        let [init, written, _] = self.lds_marks.expect("begin_lds before access");
        let pt = self.m.t_ptr(STORAGE_FUNCTION, self.u32t);
        let word = self.opk(op::SHIFT_RIGHT_LOGICAL, index, 5);
        let shift = self.opk(op::BITWISE_AND, index, 31);
        let one = self.cu(1);
        let mask = self.op(op::SHIFT_LEFT_LOGICAL, one, shift);
        let p = self.m.emit(op::ACCESS_CHAIN, pt, &[init, word]);
        let old = self.ld(p);
        if store {
            let q = self.m.emit(op::ACCESS_CHAIN, pt, &[written, word]);
            let seen = self.ld(q);
            let conflict = self.op(op::BITWISE_AND, seen, mask);
            let bad = self.nz(conflict);
            self.fault_if(bad, fault::LDS_CONFLICT);
            let marked = self.op(op::BITWISE_OR, seen, mask);
            self.st(q, marked);
            let valid = self.op(op::BITWISE_OR, old, mask);
            self.st(p, valid);
            self.not_b(bad)
        } else {
            let ready = self.op(op::BITWISE_AND, old, mask);
            let bad = self.testk(op::I_EQUAL, ready, 0);
            self.fault_if(bad, fault::LDS_UNINITIALIZED);
            self.not_b(bad)
        }
    }

    /// One private staging array outside the VGPR file for simultaneous wave writes.
    pub(super) fn staged_lane(&mut self, lane: u32) -> u32 {
        self.array_ptr(256, lane)
    }

    fn array_ptr(&mut self, n: u32, lane: u32) -> u32 {
        let (n, lane) = if self.wave64 {
            let base = self.opk(op::SHIFT_LEFT_LOGICAL, lane, 2);
            (n / 4, self.opk(op::BITWISE_OR, base, n % 4))
        } else {
            (n, lane)
        };
        let var = if let Some(&v) = self.vregs.get(&n) {
            v
        } else {
            let ty = if let Some(a) = self.lane_array {
                a
            } else {
                let a = self.m.id();
                let len = self.cu(if self.wave64 { 256 } else { 32 });
                inst(&mut self.m.types, op::TYPE_ARRAY, &[a, self.u32t, len]);
                self.lane_array = Some(a);
                a
            };
            let pt = self.m.t_ptr(STORAGE_FUNCTION, ty);
            let v = self.m.id();
            inst(&mut self.prologue, op::VARIABLE, &[pt, v, STORAGE_FUNCTION]);
            let zero = self.m.c_null(ty);
            self.inits.push((v, zero));
            self.vregs.insert(n, v);
            v
        };
        let pt = self.m.t_ptr(STORAGE_FUNCTION, self.u32t);
        self.m.emit(op::ACCESS_CHAIN, pt, &[var, lane])
    }

    /// `v[n]` of `lane`; in the graphics form `lane` is the invocation's.
    pub fn vreg(&mut self, n: u32, lane: u32) -> u32 {
        self.observe(Register::Vector(n), false);
        if self.kat {
            let i = self.vindex(n, lane);
            self.load_at(i)
        } else if self.waves.is_some() && self.projection.is_none() {
            let p = self.lane_ptr(n, lane);
            self.ld(p)
        } else {
            let v = self.reg_var(false, n);
            self.ld(v)
        }
    }

    pub fn set_vreg(&mut self, n: u32, lane: u32, v: u32) {
        self.observe(Register::Vector(n), true);
        if self.kat {
            let i = self.vindex(n, lane);
            self.store_at(i, v);
        } else if self.waves.is_some() && self.projection.is_none() {
            let p = self.lane_ptr(n, lane);
            self.st(p, v);
        } else {
            let r = self.reg_var(false, n);
            self.st(r, v);
        }
    }

    /// Runs `body` when `c` holds.
    pub fn when<F: FnOnce(&mut Tx) -> Res<()>>(&mut self, c: u32, body: F) -> Res<()> {
        let [run, skip] = [(); 2].map(|_| self.m.id());
        self.m.emit_void(op::SELECTION_MERGE, &[skip, 0]);
        self.m.emit_void(op::BRANCH_CONDITIONAL, &[c, run, skip]);
        self.m.emit_void(op::LABEL, &[run]);
        body(self)?;
        self.m.emit_void(op::BRANCH, &[skip]);
        self.m.emit_void(op::LABEL, &[skip]);
        Ok(())
    }

    fn width(&self) -> u32 {
        if self.wave64 { 64 } else { 32 }
    }

    pub(super) fn image_active(&mut self, exec: u32) -> u32 {
        if let Some(lane) = self.projection.as_ref().map(|p| p.lane) {
            return self.source_active(exec, lane);
        }
        let active = if self.wave64 {
            self.mask_union(EXEC_LO)
        } else {
            exec
        };
        self.nz(active)
    }

    pub(super) fn mask_union(&mut self, reg: u32) -> u32 {
        let lo = self.sreg(reg);
        if !self.wave64 {
            return lo;
        }
        let hi = self.sreg(reg + 1);
        self.op(op::BITWISE_OR, lo, hi)
    }

    pub(super) fn accumulate_bit(
        &mut self,
        acc: u32,
        high: Option<u32>,
        zero: u32,
        lane: u32,
        b: u32,
    ) {
        let b = self.bit(b);
        let index = self.bit_index(lane);
        let b = self.op(op::SHIFT_LEFT_LOGICAL, b, index);
        let b = if let Some(h) = high {
            let old = self.ld(h);
            let hi = self.lane_word(zero, b, lane);
            let new = self.op(op::BITWISE_OR, old, hi);
            self.st(h, new);
            self.lane_word(b, zero, lane)
        } else {
            b
        };
        let m = self.ld(acc);
        let m = self.op(op::BITWISE_OR, m, b);
        self.st(acc, m);
    }

    pub(super) fn bit_index(&mut self, lane: u32) -> u32 {
        if self.wave64 {
            self.opk(op::BITWISE_AND, lane, 31)
        } else {
            lane
        }
    }

    pub(super) fn lane_word(&mut self, lo: u32, hi: u32, lane: u32) -> u32 {
        if !self.wave64 {
            return lo;
        }
        let first = self.testk(op::U_LESS_THAN, lane, 32);
        self.sel(first, lo, hi)
    }

    /// Runs `body` for each lane set in EXEC, lane 0
    /// first, giving it the lane number. In the graphics form the
    /// invocation is lane 0 of a one-lane wave.
    pub fn lanes<F: FnOnce(&mut Tx, u32) -> Res<()>>(&mut self, exec: u32, body: F) -> Res<()> {
        self.masked_lanes(exec, None, body)
    }

    pub(super) fn source_active(&mut self, exec: u32, src: u32) -> u32 {
        let word = if self.wave64 {
            let hi = self.sreg(EXEC_LO + 1);
            self.lane_word(exec, hi, src)
        } else {
            exec
        };
        let bit = self.bit_index(src);
        let active = self.op(op::SHIFT_RIGHT_LOGICAL, word, bit);
        let active = self.opk(op::BITWISE_AND, active, 1);
        self.nz(active)
    }

    pub(super) fn masked_lanes<F: FnOnce(&mut Tx, u32) -> Res<()>>(
        &mut self,
        exec: u32,
        upper: Option<u32>,
        body: F,
    ) -> Res<()> {
        if let Some(p) = &self.projection {
            let lane = p.lane;
            if p.in_run && upper.is_none() {
                return body(self, lane);
            }
            let hi = upper.unwrap_or_else(|| self.sreg(EXEC_LO + 1));
            let bit = self.lane_bit(exec, hi, lane);
            let active = self.nz(bit);
            return self.when(active, |t| body(t, lane));
        }
        if !self.kat && self.waves.is_none() {
            let b = self.opk(op::BITWISE_AND, exec, 1);
            let on = self.nz(b);
            let zero = self.cu(0);
            return self.when(on, |t| body(t, zero));
        }
        let lv = match self.lane_var {
            Some(v) => v,
            None => {
                let v = self.var(0);
                self.lane_var = Some(v);
                v
            }
        };
        let zero = self.cu(0);
        self.st(lv, zero);
        let [header, inner, run, skip, cont, merge] = [(); 6].map(|_| self.m.id());
        self.m.emit_void(op::BRANCH, &[header]);
        self.m.emit_void(op::LABEL, &[header]);
        let l = self.ld(lv);
        let go = self.testk(op::U_LESS_THAN, l, self.width());
        self.m.emit_void(op::LOOP_MERGE, &[merge, cont, 0]);
        self.m
            .emit_void(op::BRANCH_CONDITIONAL, &[go, inner, merge]);
        self.m.emit_void(op::LABEL, &[inner]);
        let word = if self.wave64 {
            let hi = upper.unwrap_or_else(|| self.sreg(EXEC_LO + 1));
            self.lane_word(exec, hi, l)
        } else {
            exec
        };
        let bit = self.bit_index(l);
        let sh = self.op(op::SHIFT_RIGHT_LOGICAL, word, bit);
        let b = self.opk(op::BITWISE_AND, sh, 1);
        let on = self.nz(b);
        self.m.emit_void(op::SELECTION_MERGE, &[skip, 0]);
        self.m.emit_void(op::BRANCH_CONDITIONAL, &[on, run, skip]);
        self.m.emit_void(op::LABEL, &[run]);
        body(self, l)?;
        self.m.emit_void(op::BRANCH, &[skip]);
        self.m.emit_void(op::LABEL, &[skip]);
        self.m.emit_void(op::BRANCH, &[cont]);
        self.m.emit_void(op::LABEL, &[cont]);
        let n = self.opk(op::I_ADD, l, 1);
        self.st(lv, n);
        self.m.emit_void(op::BRANCH, &[header]);
        self.m.emit_void(op::LABEL, &[merge]);
        Ok(())
    }

    pub(super) fn qword_ptr(&mut self, word: u32) -> u32 {
        let mem = *self.wide_mem.get_or_insert_with(|| {
            let m = &mut self.m;
            let arr = m.id();
            inst(&mut m.types, op::TYPE_RUNTIME_ARRAY, &[arr, self.u64t]);
            m.deco(arr, DECO_ARRAY_STRIDE, &[8]);
            let st = m.t_struct_unique(&[arr]);
            m.deco(st, DECO_BLOCK, &[]);
            m.member_deco(st, 0, DECO_OFFSET, &[0]);
            let pt = m.t_ptr(STORAGE_BUFFER, st);
            let v = m.global(pt, STORAGE_BUFFER);
            m.deco(v, DECO_DESCRIPTOR_SET, &[0]);
            m.deco(v, DECO_BINDING, &[MEMORY_BINDING]);
            m.deco(v, DECO_ALIASED, &[]);
            m.deco(self.mem, DECO_ALIASED, &[]);
            self.interface.push(v);
            v
        });
        let pt = self.m.t_ptr(STORAGE_BUFFER, self.u64t);
        let zero = self.cu(0);
        let index = self.opk(op::SHIFT_RIGHT_LOGICAL, word, 1);
        self.m.emit(op::ACCESS_CHAIN, pt, &[mem, zero, index])
    }

    /// The pointer to word `k` (a `u32` value) of the memory window.
    pub(super) fn window_ptr(&mut self, k: u32) -> u32 {
        if self.kat {
            let i = self.opk(op::I_ADD, k, KAT_MEMORY);
            self.ptr(i)
        } else {
            let z = self.cu(0);
            self.m.emit(op::ACCESS_CHAIN, self.pword, &[self.mem, z, k])
        }
    }

    /// Memory word `k` (a `u32` value) of the window, or 0 where `ok` does
    /// not hold, without touching memory then.
    pub fn window_load(&mut self, k: u32, ok: u32) -> u32 {
        let ok = if self.image_target {
            let right = self.window_page_right(k, ok);
            let target = self.testk(op::I_EQUAL, right, 2);
            let stop = self.and_b(ok, target);
            self.fault_if(stop, fault::IMAGE_TARGET_ACCESS);
            let readable = self.not_b(target);
            self.and_b(ok, readable)
        } else {
            ok
        };
        let v = self.var(0);
        let zero = self.cu(0);
        self.st(v, zero);
        let _ = self.when(ok, |t| {
            let p = t.window_ptr(k);
            let w = t.m.emit(op::LOAD, t.u32t, &[p]);
            t.st(v, w);
            Ok(())
        });
        self.ld(v)
    }

    /// An aligned scalar store or atomic fits in one 16 KiB page. Vector
    /// stores check each component. A miss must not index the page table.
    pub(super) fn writable(&mut self, word: u32, ok: u32) -> u32 {
        if !self.guarded {
            return ok;
        }
        let right = self.window_page_right(word, ok);
        let allowed = self.testk(op::I_EQUAL, right, 1);
        let denied = self.not_b(allowed);
        let stop = self.and_b(ok, denied);
        let bit = self.selk(stop, fault::INPUT_STORE, 0);
        self.fault(bit);
        self.and_b(ok, allowed)
    }

    fn window_page_right(&mut self, word: u32, ok: u32) -> u32 {
        let page = self.opk(op::SHIFT_RIGHT_LOGICAL, word, 12);
        let zero = self.cu(0);
        let page = self.sel(ok, page, zero);
        let index = self.opk(op::I_ADD, page, super::ABI_LIVE_WORDS);
        self.load_at(index)
    }

    pub(super) fn image_store_pair(&mut self, word: u32, value: [u32; 2], ok: u32) -> Res<()> {
        let right = self.window_page_right(word, ok);
        let target = self.testk(op::I_EQUAL, right, 2);
        let denied = self.not_b(target);
        let stop = self.and_b(ok, denied);
        self.fault_if(stop, fault::IMAGE_TARGET_ACCESS);
        let ok = self.and_b(ok, target);
        self.when(ok, |t| {
            let second = t.opk(op::I_ADD, word, 1);
            let lo = t.window_ptr(word);
            let hi = t.window_ptr(second);
            t.m.emit_void(op::STORE, &[lo, value[0]]);
            t.m.emit_void(op::STORE, &[hi, value[1]]);
            Ok(())
        })
    }

    pub(super) fn image_store_dword(&mut self, word: u32, value: u32, ok: u32) -> Res<()> {
        let right = self.window_page_right(word, ok);
        let target = self.testk(op::I_EQUAL, right, 2);
        let denied = self.not_b(target);
        let stop = self.and_b(ok, denied);
        self.fault_if(stop, fault::IMAGE_TARGET_ACCESS);
        let ok = self.and_b(ok, target);
        self.when(ok, |t| {
            let ptr = t.window_ptr(word);
            t.m.emit_void(op::STORE, &[ptr, value]);
            Ok(())
        })
    }

    /// Writes the bits `mask` selects of `val` into memory word `k` where
    /// `ok` holds; in the graphics form a partial word is written with
    /// atomics, so other invocations' bytes of the word stay.
    pub fn window_store(&mut self, k: u32, val: u32, mask: Option<u32>, ok: u32) {
        let ok = self.writable(k, ok);
        let _ = self.when(ok, |t| {
            let p = t.window_ptr(k);
            match mask {
                None => t.m.emit_void(op::STORE, &[p, val]),
                Some(m) if t.kat => {
                    let old = t.m.emit(op::LOAD, t.u32t, &[p]);
                    let keep = t.not(m);
                    let kept = t.op(op::BITWISE_AND, old, keep);
                    let v = t.op(op::BITWISE_AND, val, m);
                    let w = t.op(op::BITWISE_OR, kept, v);
                    t.m.emit_void(op::STORE, &[p, w]);
                }
                Some(m) => {
                    let keep = t.not(m);
                    t.atomic(op::ATOMIC_AND, p, keep);
                    let v = t.op(op::BITWISE_AND, val, m);
                    t.atomic(op::ATOMIC_OR, p, v);
                }
            }
            Ok(())
        });
    }

    /// The memory window's first guest address and its length in bytes
    /// (`u64` values).
    fn window(&mut self) -> (u32, u32) {
        if self.kat {
            let b = self.cu64(0);
            let l = self.cu64(u64::from(KAT_MEMORY_BYTES));
            return (b, l);
        }
        let word = if self.live_view { 36 } else { ABI_MEMORY_BASE };
        let lo = self.load_word(word);
        let hi = self.load_word(word + 1);
        let base = self.pair(lo, hi);
        let n = self.m.emit(op::ARRAY_LENGTH, self.u32t, &[self.mem, 0]);
        let n = self.zext(n);
        let len = self.opk64(op::SHIFT_LEFT_LOGICAL, n, 2);
        (base, len)
    }

    pub(super) fn window_words(&mut self) -> u32 {
        self.m.emit(op::ARRAY_LENGTH, self.u32t, &[self.mem, 0])
    }

    fn record_miss(&mut self, miss: u32, addr: u32, size: u32) {
        if self.projection.is_some() {
            self.projected_miss(miss, addr, size)
                .expect("projected miss");
        } else {
            self.claim_miss(miss, addr, size);
        }
    }

    fn claim_miss(&mut self, miss: u32, addr: u32, size: u32) {
        let _ = self.when(miss, |t| {
            let index = t.cu(38);
            let p = t.ptr(index);
            let one = t.cu(1);
            let z = t.cu(0);
            let old =
                t.m.emit(op::ATOMIC_COMPARE_EXCHANGE, t.u32t, &[p, one, z, z, one, z]);
            let won = t.testk(op::I_EQUAL, old, 0);
            t.when(won, |t| {
                let lo = t.lo(addr);
                let hi = t.hi(addr);
                let len = t.lo(size);
                t.store_word(39, lo);
                t.store_word(40, hi);
                t.store_word(41, len);
                Ok(())
            })
        });
    }

    pub(super) fn live_address(&mut self, addr: u32, valid: u32) -> u32 {
        let wrapped = self.testk64(op::U_GREATER_THAN_EQUAL, addr, 1 << 48);
        let wrap = self.and_b(valid, wrapped);
        let bit = self.selk(wrap, fault::WRAP, 0);
        self.fault(bit);
        let clean = self.not_b(wrapped);
        self.and_b(valid, clean)
    }

    /// Whether `size` bytes (a `u64` value) at the `u64` address `addr`
    /// are aligned to `align` (a power of two, a `u32` value) and inside
    /// the window, and the window word of `addr`; where `valid` holds and
    /// they are not, the fault word gets the reason.
    pub fn checked_range(&mut self, addr: u32, align: u32, size: u32, valid: u32) -> (u32, u32) {
        let (base, len) = self.window();
        let a = self.lo(addr);
        let m = self.opk(op::I_SUB, align, 1);
        let low = self.op(op::BITWISE_AND, a, m);
        let aligned = self.testk(op::I_EQUAL, low, 0);
        let rel = self.op64(op::I_SUB, addr, base);
        let above = self.test(op::U_GREATER_THAN_EQUAL, addr, base);
        let fits = self.test(op::U_GREATER_THAN_EQUAL, len, size);
        let room = self.op64(op::I_SUB, len, size);
        let under = self.test(op::U_LESS_THAN_EQUAL, rel, room);
        let inside = self.and_b(above, fits);
        let inside = self.and_b(inside, under);
        let valid = if self.live_view {
            let max = self.cu64(1 << 48);
            let room = self.op64(op::I_SUB, max, size);
            let overflow = self.test(op::U_GREATER_THAN, addr, room);
            let wrap = self.and_b(valid, overflow);
            let bit = self.selk(wrap, fault::WRAP, 0);
            self.fault(bit);
            let clean = self.not_b(overflow);
            let valid = self.and_b(valid, clean);
            let outside = self.not_b(inside);
            let miss = self.and_b(valid, outside);
            self.record_miss(miss, addr, size);
            valid
        } else {
            valid
        };
        let mis = self.selk(aligned, 0, fault::MISALIGNED);
        let out = self.selk(inside, 0, fault::OUTSIDE);
        let bits = self.op(op::BITWISE_OR, mis, out);
        let z = self.cu(0);
        let bits = self.sel(valid, bits, z);
        self.fault(bits);
        let ok = self.and_b(aligned, inside);
        let ok = self.and_b(ok, valid);
        let w = self.opk64(op::SHIFT_RIGHT_LOGICAL, rel, 2);
        let w = self.lo(w);
        (ok, w)
    }

    pub(super) fn checked(&mut self, addr: u32, size: u32, valid: u32) -> (u32, u32) {
        let al = self.cu(size);
        let sz = self.cu64(u64::from(size));
        self.checked_range(addr, al, sz, valid)
    }

    /// The `size`-byte value at `addr` zero-extended, or 0 where `valid`
    /// does not hold or the access faults.
    pub fn mem_load(&mut self, addr: u32, size: u32, valid: u32) -> u32 {
        let (ok, word) = self.checked(addr, size, valid);
        let w = self.window_load(word, ok);
        if size == 4 {
            return w;
        }
        let a = self.lo(addr);
        let byte = self.opk(op::BITWISE_AND, a, 3);
        let sh = self.opk(op::SHIFT_LEFT_LOGICAL, byte, 3);
        let v = self.op(op::SHIFT_RIGHT_LOGICAL, w, sh);
        self.opk(op::BITWISE_AND, v, (1u32 << (8 * size)) - 1)
    }

    /// Writes the low `size` bytes of `val` at `addr` where `valid` holds
    /// and the access does not fault.
    pub fn mem_store(&mut self, addr: u32, size: u32, val: u32, valid: u32) {
        let (ok, word) = self.checked(addr, size, valid);
        if size == 4 {
            self.window_store(word, val, None, ok);
            return;
        }
        let a = self.lo(addr);
        let byte = self.opk(op::BITWISE_AND, a, 3);
        let sh = self.opk(op::SHIFT_LEFT_LOGICAL, byte, 3);
        let k = self.cu((1u32 << (8 * size)) - 1);
        let m = self.op(op::SHIFT_LEFT_LOGICAL, k, sh);
        let v = self.op(op::SHIFT_LEFT_LOGICAL, val, sh);
        self.window_store(word, v, Some(m), ok);
    }

    fn quad_broadcast(&mut self, source: u32, lane: u32) -> u32 {
        const QUAD_BROADCAST: u16 = 365;
        let scope = self.cu(3);
        let index = self.cu(lane);
        self.m
            .emit(QUAD_BROADCAST, self.u32t, &[scope, source, index])
    }

    /// Vulkan Quad Scope and FragCoord, RDNA 2 DPP_QUAD_PERM.
    fn check_quad_layout(&mut self, permutation: bool, position: bool) -> u32 {
        let mut lane = self.cu(0);
        let f = self.m.t_f32();
        let xyzw = self.m.t_vec(f, 4);
        let coord = self.io_var(STORAGE_INPUT, xyzw, None, Some(15));
        let ptr = self.m.t_ptr(STORAGE_INPUT, f);
        let mut mismatch = self.cu(0);
        for axis in 0..2 {
            let idx = self.cu(axis);
            let component = self.m.emit(op::ACCESS_CHAIN, ptr, &[coord, idx]);
            let pos = self.m.emit(op::LOAD, f, &[component]);
            if position {
                let bits = self.u(pos);
                let zero = self.cu(0);
                self.set_vreg(2 + axis, zero, bits);
            }
            let floor = self.ext(f, relift_gpu_nv::spirv::glsl::FLOOR, &[pos]);
            let pixel = self.m.emit(op::CONVERT_F_TO_S, self.i32t, &[floor]);
            let pixel = self.m.bitcast(self.u32t, pixel);
            if permutation {
                let bit = self.opk(op::BITWISE_AND, pixel, 1);
                let offset = self.opk(op::SHIFT_LEFT_LOGICAL, bit, axis);
                lane = self.op(op::BITWISE_OR, lane, offset);
            }
            let origin = self.opk(op::BITWISE_AND, pixel, !1);
            for lane in 0..4 {
                let actual = self.quad_broadcast(pixel, lane);
                let expected = self.opk(op::BITWISE_OR, origin, (lane >> axis) & 1);
                let difference = self.op(op::BITWISE_XOR, actual, expected);
                mismatch = self.op(op::BITWISE_OR, mismatch, difference);
            }
        }
        let valid = self.testk(op::I_EQUAL, mismatch, 0);
        let zero = self.cu(0);
        let fault = self.cu(fault::QUAD_LAYOUT);
        let bits = self.sel(valid, zero, fault);
        self.fault(bits);
        lane
    }

    fn quad_permute(&mut self, source: u32, lane: u32, control: u32) -> u32 {
        let peers = [0, 1, 2, 3].map(|n| self.quad_broadcast(source, n));
        let mut value = peers[(control & 3) as usize];
        for n in 1..4 {
            let selected = self.testk(op::I_EQUAL, lane, n);
            value = self.sel(selected, peers[(control >> (2 * n) & 3) as usize], value);
        }
        value
    }

    fn rendezvous(&mut self) {
        let wg = self.cu(2);
        let sem = self.cu(0x148);
        self.m.emit_void(op::CONTROL_BARRIER, &[wg, wg, sem]);
    }

    /// One instruction that does not end its block.
    fn inst(&mut self, i: &Inst) -> Res<()> {
        if self.access.is_some()
            && self.wave_math.is_some()
            && super::valu::wave_math::modified_mul(i)
        {
            return self.measured_mul(i);
        }
        if let Some(bank) = self
            .wave_math
            .or(self.fast_slots.is_some().then_some(false))
            && let Some(result) = self.wave_half(i).or_else(|| self.wave_float(i, bank))
        {
            return result;
        }
        let enc = i.encoding().name;
        match enc {
            "ENC_DS" => self.ds(i),
            "VOP1_VOP_DPP8" | "VOP2_VOP_DPP8" | "VOP1_VOP_DPP16" | "VOP2_VOP_DPP16" => self.dpp(i),
            "ENC_SOPP" if i.name() == "S_BARRIER" && self.waves.is_some() => {
                self.rendezvous();
                Ok(())
            }
            "ENC_SOP1" | "SOP1_INST_LITERAL" | "ENC_SOP2" | "SOP2_INST_LITERAL" | "ENC_SOPK"
            | "SOPK_INST_LITERAL" | "ENC_SOPC" | "SOPC_INST_LITERAL" | "ENC_SOPP" => self.salu(i),
            "ENC_VOP1"
            | "VOP1_INST_LITERAL"
            | "ENC_VOP2"
            | "VOP2_INST_LITERAL"
            | "ENC_VOPC"
            | "VOPC_INST_LITERAL"
            | "ENC_VOP3"
            | "ENC_VOP3P"
            | "VOP3P_INST_LITERAL"
            | "VOP3_INST_LITERAL"
            | "VOP3_SDST_ENC"
            | "VOP1_VOP_SDWA"
            | "VOP2_VOP_SDWA"
            | "VOPC_VOP_SDWA_SDST_ENC"
            | "VOP2_VOP_SDWA_SDST_ENC"
            | "VOP3_SDST_ENC_INST_LITERAL" => self.valu(i),
            "ENC_MTBUF" if self.ngg_arithmetic && crate::cfg::ngg::typed_end(i).is_some() => {
                self.mubuf_format(i, u32::from(i.op().opcode) + 1)
            }
            "ENC_MTBUF"
                if i.isa == crate::Isa::Ps5
                    && self.stage == Stage::Compute
                    && self.wave64
                    && self.waves.is_some()
                    && !self.live_view =>
            {
                self.wave_mtbuf(i)
            }
            "ENC_MUBUF" | "ENC_FLAT_GLBL" => self.vmem(i),
            "ENC_SMEM" if self.wide_snapshot.is_some() => {
                let (offset, width) = match i.name() {
                    "S_LOAD_DWORDX8" => (0, 8),
                    "S_LOAD_DWORDX2" => (8, 2),
                    "S_BUFFER_LOAD_DWORDX4" => (10, 4),
                    "S_LOAD_DWORD" => (14, 1),
                    _ => return unsupported(i, "NGG X8 snapshot instruction"),
                };
                let first = ABI_USER_SGPR + self.wide_snapshot.expect("checked snapshot") + offset;
                for j in 0..width {
                    let value = self.load_word(first + j);
                    self.set_sreg((i.raw[0] >> 6 & 127) + j, value);
                }
                Ok(())
            }
            "ENC_SMEM" => self.smem(i),
            "ENC_EXP" => self.export(i),
            "ENC_VINTRP" => self.vintrp(i),
            "ENC_MIMG" | "MIMG_NSA1" if i.op().opcode == 165 && i.name() == "IMAGE_SAMPLE_B" => {
                if !self.combined_sampler || !self.point {
                    return unsupported(
                        i,
                        "MIMG opcode 165 requires proven pixel whole-quad sampling",
                    );
                }
                self.sample_single_level(i)
            }
            enc if enc.contains("MIMG")
                && self.wave_forms
                && self.access.is_some()
                && i.name() != "IMAGE_GET_RESINFO" =>
            {
                fast_images::observe(self, i)
            }
            "ENC_MIMG" | "MIMG_NSA1" if self.combined_sampler => self.sample_single_level(i),
            "ENC_MIMG" | "MIMG_NSA1" | "MIMG_NSA2" | "MIMG_NSA3" => self.mimg(i),
            _ => unsupported(i, &format!("encoding {enc}")),
        }
    }

    /// The condition of a conditional branch.
    fn branch_cond(&mut self, i: &Inst) -> Res<u32> {
        let name = i.name();
        let (v, zero) = match name {
            "S_CBRANCH_VCCZ" | "S_CBRANCH_VCCNZ" if self.projection.is_some() => {
                (self.projected_mask_union(VCC_LO), name == "S_CBRANCH_VCCZ")
            }
            "S_CBRANCH_EXECZ" | "S_CBRANCH_EXECNZ" if self.projection.is_some() => (
                self.projected_mask_union(EXEC_LO),
                name == "S_CBRANCH_EXECZ",
            ),
            "S_CBRANCH_SCC0" => (self.scc(), true),
            "S_CBRANCH_SCC1" => (self.scc(), false),
            "S_CBRANCH_VCCZ" => (self.mask_union(VCC_LO), true),
            "S_CBRANCH_VCCNZ" => (self.mask_union(VCC_LO), false),
            "S_CBRANCH_EXECZ" => (self.mask_union(EXEC_LO), true),
            "S_CBRANCH_EXECNZ" => (self.mask_union(EXEC_LO), false),
            _ => return unsupported(i, "branch"),
        };
        let o = if zero { op::I_EQUAL } else { op::I_NOT_EQUAL };
        Ok(self.testk(o, v, 0))
    }

    fn image_binding(&self) -> u32 {
        Self::image_slot(self.plane_image)
    }

    fn image_slot(slot: u32) -> u32 {
        3 + slot + u32::from(slot >= 4)
    }

    pub(super) fn pixel_snapshot_data(&mut self) -> u32 {
        let data = self.readonly_words(1, 7, self.shadow_words);
        self.interface.push(data);
        data
    }

    pub(super) fn readonly_words(&mut self, set: u32, binding: u32, words: u32) -> u32 {
        let len = self.m.c_u32(words);
        let arr = self.m.id();
        inst(&mut self.m.types, op::TYPE_ARRAY, &[arr, self.u32t, len]);
        self.m.deco(arr, DECO_ARRAY_STRIDE, &[4]);
        let block = self.m.t_struct_unique(&[arr]);
        self.m.deco(block, DECO_BLOCK, &[]);
        self.m.member_deco(block, 0, DECO_OFFSET, &[0]);
        let ptr = self.m.t_ptr(STORAGE_BUFFER, block);
        let data = self.m.global(ptr, STORAGE_BUFFER);
        self.m.deco(data, DECO_DESCRIPTOR_SET, &[set]);
        self.m.deco(data, DECO_BINDING, &[binding]);
        self.m.deco(data, 24, &[]);
        data
    }

    pub(super) fn pixel_snapshot_span(i: &Inst) -> Res<(u32, u32)> {
        let n = match i.name() {
            "S_LOAD_DWORD" | "S_BUFFER_LOAD_DWORD" => 1,
            "S_LOAD_DWORDX2" | "S_BUFFER_LOAD_DWORDX2" => 2,
            "S_LOAD_DWORDX4" | "S_BUFFER_LOAD_DWORDX4" => 4,
            "S_LOAD_DWORDX8" | "S_BUFFER_LOAD_DWORDX8" => 8,
            "S_LOAD_DWORDX16" | "S_BUFFER_LOAD_DWORDX16" => 16,
            _ => return unsupported(i, "pixel snapshot load"),
        };
        let dst = (i.raw[0] >> 6) & 127;
        if dst + n > 108 || !dst.is_multiple_of(n.min(4)) {
            return unsupported(i, "pixel snapshot span");
        }
        Ok((dst, n))
    }

    pub(super) fn pixel_snapshot_load(&mut self, i: &Inst, data: u32, offset: &mut u32) -> Res<()> {
        let (dst, n) = Self::pixel_snapshot_span(i)?;
        if *offset + n > self.shadow_words {
            return unsupported(i, "pixel snapshot span");
        }
        let zero = self.cu(0);
        for j in 0..n {
            let index = self.cu(*offset + j);
            let ptr = self
                .m
                .emit(op::ACCESS_CHAIN, self.pword, &[data, zero, index]);
            let val = self.m.emit(op::LOAD, self.u32t, &[ptr]);
            self.set_sreg(dst + j, val);
        }
        *offset += n;
        Ok(())
    }

    /// RDNA 2 §8.2.7: proved fragment IMAGE_SAMPLE preserves implicit LOD; explicit zero stays explicit.
    fn sample_single_level(&mut self, i: &Inst) -> Res<()> {
        self.sample_single_level_with_array(i, false)
    }

    fn sample_single_level_with_array(&mut self, i: &Inst, discard_array: bool) -> Res<()> {
        self.sample_with_gradients(i, discard_array, None)
    }

    fn sample_with_gradients(
        &mut self,
        i: &Inst,
        discard_array: bool,
        gradients: Option<&[u32]>,
    ) -> Res<()> {
        const UNIFORM_CONSTANT: u32 = 0;
        const LOD: u32 = 2;
        let packed = crate::ps5::sample_160_a16(&i.raw);
        if packed && !self.point {
            return unsupported(
                i,
                "MIMG opcode 160 A16 needs proven packed point coordinates",
            );
        }
        let (dim, array) = match i.field("DIM") {
            Some(d @ (1 | 2)) => (d, 0),
            Some(5) if i.name() == "IMAGE_SAMPLE" || discard_array => (1, 1),
            Some(5) if self.pixel_sqrt && i.name() == "IMAGE_LOAD" => (1, 1),
            _ => return unsupported(i, "sampled image dimension"),
        };
        let addr = i.raw[1] & 255;
        let dst = i.raw[1] >> 8 & 255;
        let float = self.m.t_f32();
        let image = self.m.t_image([float, dim, 0, array, 0, 1, 0]);
        let sampled = self.m.t_sampled_image(image);
        let sampler = if let Some(var) = self.sampler_var {
            var
        } else {
            let var = self.io_var(UNIFORM_CONSTANT, sampled, None, None);
            self.m.deco(var, DECO_DESCRIPTOR_SET, &[1]);
            self.m.deco(var, DECO_BINDING, &[self.image_binding()]);
            if self.planes || self.pixel_sqrt || self.indexed_pair {
                self.plane_image += 1;
            }
            if i.name() == "IMAGE_GET_RESINFO" {
                self.sampler_var = Some(var);
            }
            var
        };
        let resource = self.m.emit(op::LOAD, sampled, &[sampler]);
        let lane = self.cu(0);
        if i.name() == "IMAGE_GET_RESINFO" {
            const OP_IMAGE: u16 = 100;
            const CAP_IMAGE_QUERY: u32 = 50;
            inst(&mut self.m.caps, op::CAPABILITY, &[CAP_IMAGE_QUERY]);
            let view = self.m.emit(OP_IMAGE, image, &[resource]);
            let pair = self.m.t_vec(self.u32t, 2);
            let size = self.m.emit(op::IMAGE_QUERY_SIZE_LOD, pair, &[view, lane]);
            for c in 0..2 {
                let n = self.m.emit(op::COMPOSITE_EXTRACT, self.u32t, &[size, c]);
                self.set_vreg(dst + c, lane, n);
            }
            return Ok(());
        }
        if self.pixel_sqrt && i.name() == "IMAGE_LOAD" {
            const IMAGE: u16 = 100;
            const IMAGE_FETCH: u16 = 95;
            let view = self.m.emit(IMAGE, image, &[resource]);
            let xy_layer = self.m.t_vec(self.u32t, 3);
            let indices: [u32; 3] = std::array::from_fn(|k| self.vreg(addr + k as u32, lane));
            let pos = self.m.emit(op::COMPOSITE_CONSTRUCT, xy_layer, &indices);
            let rgba = self.m.t_vec(float, 4);
            let texel = self.m.emit(IMAGE_FETCH, rgba, &[view, pos, LOD, lane]);
            let red = self.m.emit(op::COMPOSITE_EXTRACT, float, &[texel, 0]);
            let bits = self.u(red);
            self.set_vreg(dst, lane, bits);
            return Ok(());
        }
        let bias = if i.name() == "IMAGE_SAMPLE_B" {
            let bits = self.vreg(addr, lane);
            Some(self.f(bits))
        } else {
            None
        };
        if let Some(regs) = gradients {
            let values: Vec<_> = regs
                .iter()
                .map(|&r| {
                    let bits = self.vreg(r, lane);
                    self.f(bits)
                })
                .collect();
            let pair = self.m.t_vec(float, 2);
            let dx = self.m.emit(op::COMPOSITE_CONSTRUCT, pair, &values[..2]);
            let dy = self.m.emit(op::COMPOSITE_CONSTRUCT, pair, &values[2..4]);
            let vec = self.m.t_vec(float, 2 + array);
            let coord = self.m.emit(op::COMPOSITE_CONSTRUCT, vec, &values[4..]);
            let rgba = self.m.t_vec(float, 4);
            const GRAD: u32 = 4;
            let color = self.m.emit(
                op::IMAGE_SAMPLE_EXPLICIT_LOD,
                rgba,
                &[resource, coord, GRAD, dx, dy],
            );
            self.write_sample(i, dst, lane, float, color);
            return Ok(());
        }
        let coord = if packed {
            let bits = self.vreg(addr, lane);
            let vec = self.m.t_vec(float, 2);
            let unpack = relift_gpu_nv::spirv::glsl::UNPACK_HALF_2X16;
            let uv = self.ext(vec, unpack, &[bits]);
            if array == 0 {
                uv
            } else {
                let bits = self.vreg(i.field("VADDRA").unwrap_or(addr + 1), lane);
                let pair = self.ext(vec, unpack, &[bits]);
                let layer = self.m.emit(op::COMPOSITE_EXTRACT, float, &[pair, 0]);
                let triple = self.m.t_vec(float, 3);
                self.m.emit(op::COMPOSITE_CONSTRUCT, triple, &[uv, layer])
            }
        } else {
            let mut components = Vec::new();
            let coordinate_offset = u32::from(bias.is_some());
            for n in coordinate_offset..=dim + array + coordinate_offset {
                let reg = match n {
                    1 => i.field("VADDRA").unwrap_or(addr + n),
                    2 => i.field("VADDRB").unwrap_or(addr + n),
                    _ => addr,
                };
                let bits = self.vreg(reg, lane);
                components.push(self.f(bits));
            }
            let vec = self.m.t_vec(float, dim + array + 1);
            self.m.emit(op::COMPOSITE_CONSTRUCT, vec, &components)
        };
        let level = if i.name() == "IMAGE_SAMPLE_L" {
            let reg = i.field("VADDRB").unwrap_or(addr + 2);
            let bits = self.vreg(reg, lane);
            self.f(bits)
        } else {
            self.m.c_f32(0)
        };
        let rgba = self.m.t_vec(float, 4);
        let color = if let Some(bias) = bias {
            const BIAS: u32 = 1;
            self.m.emit(
                op::IMAGE_SAMPLE_IMPLICIT_LOD,
                rgba,
                &[resource, coord, BIAS, bias],
            )
        } else if i.name() == "IMAGE_SAMPLE" {
            self.m
                .emit(op::IMAGE_SAMPLE_IMPLICIT_LOD, rgba, &[resource, coord])
        } else {
            self.m.emit(
                op::IMAGE_SAMPLE_EXPLICIT_LOD,
                rgba,
                &[resource, coord, LOD, level],
            )
        };
        self.write_sample(i, dst, lane, float, color);
        Ok(())
    }

    fn write_sample(&mut self, i: &Inst, dst: u32, lane: u32, float: u32, color: u32) {
        let mut next = dst;
        for c in 0..4 {
            if i.raw[0] & (0x100 << c) != 0 {
                let value = self.m.emit(op::COMPOSITE_EXTRACT, float, &[color, c]);
                let bits = self.u(value);
                self.set_vreg(next, lane, bits);
                next += 1;
            }
        }
    }

    fn finish(mut self, main: u32, splice_at: usize, bitwise_exports: bool) -> Vec<u32> {
        self.emit_exact_functions();
        self.emit_trig_functions();
        let mut pro = std::mem::take(&mut self.prologue);
        for (v, z) in std::mem::take(&mut self.inits) {
            inst(&mut pro, op::STORE, &[v, z]);
        }
        self.m.body.splice(splice_at..splice_at, pro);
        if let Some(id) = self.sqrt_fn {
            self.emit_sqrt(id);
        }
        let mut caps = vec![CAP_SHADER, CAP_INT64];
        if self.wide_mem.is_some() {
            caps.push(12);
        }
        let float = self.m.has_f32() && !bitwise_exports;
        let denorm = if !self.flush {
            Some((CAP_DENORM_PRESERVE, MODE_DENORM_PRESERVE))
        } else if self.native_flush {
            Some((CAP_DENORM_FLUSH, MODE_DENORM_FLUSH))
        } else {
            None
        };
        if float {
            if let Some((cap, _)) = denorm {
                caps.push(cap);
            }
            caps.extend([CAP_SZINP, CAP_RTE]);
        }
        if self.sample_rate {
            caps.push(CAP_SAMPLE_RATE_SHADING);
        }
        if self.quad {
            caps.extend([68, 5087]);
            for e in ["SPV_KHR_quad_control", "SPV_KHR_maximal_reconvergence"] {
                inst(&mut self.m.ext, op::EXTENSION, &str_words(e));
            }
            for mode in [5088, 5089, 6023] {
                inst(&mut self.m.modes, op::EXECUTION_MODE, &[main, mode]);
            }
        }
        if let Some(distance) = self.distance {
            caps.push(if distance.cull { 33 } else { 32 });
        }
        if self.barycentric {
            caps.push(CAP_BARYCENTRIC);
            let mut e = Vec::new();
            e.extend(str_words("SPV_KHR_fragment_shader_barycentric"));
            inst(&mut self.m.ext, op::EXTENSION, &e);
        }
        for c in caps {
            inst(&mut self.m.caps, op::CAPABILITY, &[c]);
        }
        let mut imp = vec![self.glsl];
        imp.extend(str_words("GLSL.std.450"));
        inst(&mut self.m.head, op::EXT_INST_IMPORT, &imp);
        inst(&mut self.m.head, op::MEMORY_MODEL, &[0, 1]);
        let model = match (self.kat, self.stage) {
            (false, Stage::Vertex) => MODEL_VERTEX,
            (false, Stage::Pixel) => MODEL_FRAGMENT,
            _ => MODEL_GL_COMPUTE,
        };
        let mut ep = vec![model, main];
        ep.extend(str_words("main"));
        ep.extend(self.interface.iter().copied());
        ep.extend(self.tables.values().copied());
        inst(&mut self.m.head, op::ENTRY_POINT, &ep);
        match model {
            MODEL_GL_COMPUTE => inst(
                &mut self.m.modes,
                op::EXECUTION_MODE,
                &[
                    main,
                    MODE_LOCAL_SIZE,
                    if self.projection.is_some() {
                        64
                    } else {
                        self.waves.unwrap_or(1)
                    },
                    1,
                    1,
                ],
            ),
            MODEL_FRAGMENT => {
                inst(
                    &mut self.m.modes,
                    op::EXECUTION_MODE,
                    &[main, MODE_ORIGIN_UPPER_LEFT],
                );
                if self.outputs.contains_key(&8) {
                    inst(
                        &mut self.m.modes,
                        op::EXECUTION_MODE,
                        &[main, MODE_DEPTH_REPLACING],
                    );
                }
            }
            _ => {}
        }
        if float {
            for mode in denorm
                .map(|(_, mode)| mode)
                .into_iter()
                .chain([MODE_SZINP, MODE_RTE])
            {
                inst(&mut self.m.modes, op::EXECUTION_MODE, &[main, mode, 32]);
            }
        }
        self.m.finish()
    }

    /// WorkgroupId and LocalInvocationIndex address a group and a wave,
    /// respectively. RDNA local IDs increment X first, then Y and Z.
    fn wave_inputs(&mut self, g: super::Workgroup, users: u32) -> Res<()> {
        let bad = || LowerError::Unsupported("gfx10_3: invalid wave workgroup state".into());
        let count = g
            .threads
            .into_iter()
            .try_fold(1u32, u32::checked_mul)
            .ok_or_else(bad)?;
        if count == 0 || count > 1024 || g.group_ids > 7 || g.thread_components > 2 || users > 16 {
            return Err(bad());
        }
        let width = self.width();
        self.waves = Some(count.div_ceil(width));
        if g.group_ids != 0 {
            let ty = self.m.t_vec(self.u32t, 3);
            let var = self.io_var(STORAGE_INPUT, ty, None, Some(26));
            let id = self.m.emit(op::LOAD, ty, &[var]);
            let mut dst = users;
            for axis in 0..3 {
                if g.group_ids & (1 << axis) != 0 {
                    let x = self.m.emit(op::COMPOSITE_EXTRACT, self.u32t, &[id, axis]);
                    self.set_sreg(dst, x);
                    dst += 1;
                }
            }
        }
        let index = self.io_var(STORAGE_INPUT, self.u32t, None, Some(29));
        let wave = self.ld(index);
        if self.projection.is_some() {
            self.projected_inputs(wave, g.threads, g.thread_components);
            return Ok(());
        }
        let base = self.opk(op::I_MUL, wave, width);
        let last = self.testk(op::I_EQUAL, wave, (count - 1) / width);
        let tail = u64::MAX >> (63 - (count - 1) % width);
        let mask = self.selk(last, tail as u32, u32::MAX);
        if self.wave64 {
            let hi = self.selk(last, (tail >> 32) as u32, u32::MAX);
            self.set_sreg(EXEC_LO + 1, hi);
        }
        self.set_sreg(EXEC_LO, mask);
        self.lanes(mask, |t, lane| {
            let mut linear = t.op(op::I_ADD, base, lane);
            for axis in 0..=g.thread_components {
                let dim = g.threads[axis as usize];
                let id = t.opk(op::U_MOD, linear, dim);
                t.set_vreg(axis, lane, id);
                linear = t.opk(op::U_DIV, linear, dim);
            }
            Ok(())
        })
    }

    /// The graphics form's starting state: user SGPRs from the ABI
    /// buffer, EXEC holding this invocation, and the stage's VGPR inputs.
    fn graphics_inputs(&mut self, o: &Options) -> Res<()> {
        let form = |why: String| Err(LowerError::Unsupported(why));
        if o.user_sgprs > 32 {
            return form(format!("gfx10_3: {} user SGPRs", o.user_sgprs));
        }
        for k in 0..o.user_sgprs {
            let v = self.load_word(ABI_USER_SGPR + k);
            self.set_sreg(k, v);
        }
        let one = self.cu(1);
        self.set_sreg(EXEC_LO, one);
        match o.stage {
            Stage::Vertex => {
                let it = self.i32t;
                let vi = self.io_var(STORAGE_INPUT, it, None, Some(BUILTIN_VERTEX_INDEX));
                let ii = self.io_var(STORAGE_INPUT, it, None, Some(BUILTIN_INSTANCE_INDEX));
                let v = self.m.emit(op::LOAD, it, &[vi]);
                let v = self.m.bitcast(self.u32t, v);
                let zero = self.cu(0);
                self.set_vreg(0, zero, v);
                let i = self.m.emit(op::LOAD, it, &[ii]);
                let i = self.m.bitcast(self.u32t, i);
                let base = self.load_word(super::ABI_BASE_INSTANCE);
                let i = self.op(op::I_SUB, i, base);
                self.set_vreg(3, zero, i);
                Ok(())
            }
            Stage::Pixel if o.ps_live_inputs.is_some() => {
                self.pixel_inputs(o.ps_input_addr, o.ps_live_inputs)
            }
            Stage::Pixel
                if self.point || matches!(o.ps_input_addr, 0x302 | 0x402) && !self.quad =>
            {
                if !self.point {
                    self.pixel_inputs(2, None)?;
                }
                let f = self.m.t_f32();
                let xyzw = self.m.t_vec(f, 4);
                let coord = self.io_var(STORAGE_INPUT, xyzw, None, Some(15));
                let ptr = self.m.t_ptr(STORAGE_INPUT, f);
                let zero = self.cu(0);
                let components = if o.ps_input_addr == 0x402 { 2..3 } else { 0..2 };
                for c in components.clone() {
                    let idx = self.cu(c);
                    let component = self.m.emit(op::ACCESS_CHAIN, ptr, &[coord, idx]);
                    let val = self.m.emit(op::LOAD, f, &[component]);
                    let bits = self.u(val);
                    self.set_vreg(c + 2 - components.start, zero, bits);
                }
                Ok(())
            }
            Stage::Pixel if self.position_discard => {
                let f = self.m.t_f32();
                let ty = self.m.t_vec(f, 4);
                let var = self.io_var(STORAGE_INPUT, ty, None, Some(15));
                let pt = self.m.t_ptr(STORAGE_INPUT, f);
                let zero = self.cu(0);
                let x = self.m.emit(op::ACCESS_CHAIN, pt, &[var, zero]);
                let x = self.m.emit(op::LOAD, f, &[x]);
                let x = self.u(x);
                self.set_vreg(0, zero, x);
                Ok(())
            }
            Stage::Pixel if self.quad && o.ps_input_addr == 0x302 && !self.combined_sampler => {
                Ok(())
            }
            Stage::Pixel => self.pixel_inputs(o.ps_input_addr, o.ps_live_inputs),
            Stage::Compute => {
                if let Some(g) = o.workgroup {
                    return self.wave_inputs(g, o.user_sgprs);
                }
                let zero = self.cu(0);
                self.set_vreg(0, zero, zero);
                Ok(())
            }
            _ => form("gfx10_3: the graphics form runs vertex and pixel programs".into()),
        }
    }
}

use crate::cfg::{Layout, is_branch};

fn ends_block(name: &str) -> bool {
    is_branch(name) || name == "S_ENDPGM" || name == "S_CODE_END"
}

fn layout(p: &[Inst]) -> Res<Layout<'_>> {
    Layout::new(p).ok_or_else(|| LowerError::Unsupported("instruction layout overflow".into()))
}

/// The instruction index a branch at `k` goes to; `p.len()` is the end.
fn target(p: &[Inst], layout: &Layout<'_>, k: usize) -> Res<usize> {
    match layout.target(k) {
        Some(t) => Ok(t),
        None => unsupported(
            &p[k],
            "branch target outside the program or inside an instruction",
        ),
    }
}

/// Propagate the next barrier backwards, stopping at barriers. A conditional
/// joins only after both successors prove the same next rendezvous. A missing
/// arm can exit, trap, or cycle without arriving. Tails with no future barrier
/// impose no constraint on one another.
fn common_barriers(
    p: &[Inst],
    live: &[bool],
    layout: &Layout<'_>,
    fixed: bool,
) -> Res<Option<u32>> {
    let mut pred = vec![Vec::new(); p.len()];
    let mut ready = Vec::new();
    for (k, i) in p.iter().enumerate() {
        if !live[k] {
            continue;
        }
        match i.name() {
            "S_BARRIER" => ready.push((k, k)),
            "S_ENDPGM" | "S_TRAP" => {}
            n => {
                if is_branch(n) {
                    pred[target(p, layout, k)?].push(k);
                }
                if n != "S_BRANCH" {
                    pred[k + 1].push(k);
                }
            }
        }
    }
    if fixed {
        if ready.len() != 1 {
            return Err(LowerError::Unsupported(
                "FAST entry requires one barrier".into(),
            ));
        }
        return static_barriers(p, live, &pred).map(Some);
    }
    let mut waiting = vec![None; p.len()];
    while let Some((at, barrier)) = ready.pop() {
        for &prev in &pred[at] {
            if p[prev].name().starts_with("S_CBRANCH_") {
                match waiting[prev].take() {
                    None => {
                        waiting[prev] = Some(barrier);
                        continue;
                    }
                    Some(other) if other != barrier => {
                        return unsupported(&p[barrier], "different barriers on branch arms");
                    }
                    _ => {}
                }
            }
            ready.push((prev, barrier));
        }
    }
    if let Some(barrier) = waiting.into_iter().flatten().next() {
        if p[barrier].isa != crate::Isa::Ps5 {
            return unsupported(&p[barrier], "branch can bypass workgroup barrier");
        }
        return static_barriers(p, live, &pred).map(Some);
    }
    Ok(None)
}

/// RDNA §4.3: only surviving waves must reach the same instruction. Propagate
/// each next barrier through its predecessors, including entire barrier-free
/// cycles, stopping at the preceding barrier. Two labels at any node would
/// allow live waves to meet at different PCs. S_ENDPGM retires a wave; a trap
/// still faults the dispatch, but its invocation must finish the rendezvous.
fn static_barriers(p: &[Inst], live: &[bool], pred: &[Vec<usize>]) -> Res<u32> {
    let mut next = vec![None; p.len()];
    let mut todo = Vec::new();
    for (k, i) in p.iter().enumerate() {
        if !live[k] || i.name() != "S_BARRIER" {
            continue;
        }
        todo.push(k);
        while let Some(at) = todo.pop() {
            if let Some(other) = next[at] {
                if other != k {
                    return unsupported(i, "different barriers in one phase");
                }
                continue;
            }
            next[at] = Some(k);
            todo.extend_from_slice(&pred[at]);
        }
    }
    let mut seen = vec![false; p.len()];
    let mut at = 0;
    let mut count = 0u32;
    while let Some(k) = next[at] {
        if std::mem::replace(&mut seen[k], true) {
            return unsupported(&p[k], "cycle through a workgroup barrier");
        }
        count = count
            .checked_add(1)
            .ok_or_else(|| LowerError::Unsupported("S_BARRIER phase counter overflow".into()))?;
        at = k + 1;
    }
    Ok(count)
}

pub(super) mod discard;
mod fast_alu;
pub mod fast_body;
pub(super) mod fast_buffer;
mod fast_commit;
pub(super) mod fast_emit;
mod fast_entry;
pub(super) mod fast_global;
pub(super) mod fast_images;
mod fast_lds;
mod fast_links;
mod fast_ranges;
mod fast_sample;
mod fast_scalar;
mod fast_slots;
pub(super) mod fast_store;
mod layered;
pub(super) mod projected;
mod projected_proof;
pub use layered::lower_layered_sample;
pub(super) mod ngg_compute;
mod vertex_batch;
mod wave_launch;
pub use vertex_batch::{
    check_exports as check_vertex_exports, lower_ps5_recorded_vertex_batch, vertex_reader,
};
pub use wave_launch::{WAVE_LAUNCH_BINDING, WAVE_LAUNCH_HEADER_WORDS};

pub(super) use discard::{
    candidate as pixel_discard_candidate, load_2d_form as discard_load_2d_form,
    lower as lower_pixel_discard,
};

pub(super) fn lower(p: &[Inst], o: &Options) -> Res<Vec<u32>> {
    if o.stage == Stage::Pixel
        && !o.known_answer
        && p.first().is_some_and(|i| i.isa == crate::Isa::Ps5)
        && discard::candidate(p)
    {
        return translate(p, o, Variant::Default).or_else(|_| discard::lower(p, o));
    }
    if let (Stage::Vertex, Some(group)) = (o.stage, o.workgroup) {
        return vertex_batch::lower(p, o, group);
    }
    translate(p, o, Variant::Default)
}

/// Ordinary compute ABI for individually checked PS5 Wave64 forms. Callers
/// must prove operand readiness and launch state; this is not a draw path.
pub fn lower_ps5_wave_forms(p: &[Inst], o: &Options) -> Res<Vec<u32>> {
    if o.stage != Stage::Compute
        || o.workgroup.is_none()
        || !o.wave64
        || o.known_answer
        || o.float_mode != 0xc0
        || o.ieee
        || o.native_f32_flush
        || o.compute_sdwa_dx10_clamp != Some(true)
    {
        return Err(LowerError::Unsupported(
            "PS5 forms require ordinary compute Wave64 c0 IEEE off DX10 on".into(),
        ));
    }
    super::validate_target(crate::Isa::Ps5, p, o.stage)?;
    translate(p, o, Variant::WaveForms)
}

#[test]
fn narrow_requires_a_fresh_high_half_read_proof() {
    use super::valu::wave_half::{HalfUse, NarrowTracking};
    use crate::{Decode, Isa};
    let mut o = Options::compute_wave(6, [64, 1, 1], 0, 0);
    o.wave64 = true;
    o.float_mode = 0xc0;
    o.ieee = false;
    let mut bad = Tx::new(&o);
    bad.wave_math = Some(false);
    bad.narrow_tracking = Some(NarrowTracking {
        word: 17,
        may_exec: u64::MAX,
        later: Box::new(|use_site| panic!("unexpected obligation {use_site:?}")),
    });
    let modified = Isa::Ps5.decode(&[0x7e0614f9, 0x00062602]).unwrap();
    assert!(
        bad.inst(&modified)
            .unwrap_err()
            .to_string()
            .contains("DWORD narrow controls")
    );
    for words in [&[0x7e061502][..], &[0x7e0614f9, 0x00060602]] {
        let i = Isa::Ps5.decode(words).unwrap();
        for (reads, why) in [
            (None, Some("unknown high half reads")),
            (Some(1 << 63), Some("live high half")),
            (Some(1), None),
        ] {
            let mut t = Tx::new(&o);
            t.waves = Some(1);
            t.wave_math = Some(false);
            t.narrow_tracking = Some(NarrowTracking {
                word: 17,
                may_exec: 1 << 63,
                later: Box::new(move |obligation| {
                    assert_eq!(
                        obligation,
                        HalfUse {
                            word: 17,
                            vgpr: 3,
                            lanes: 1 << 63,
                            half: 1
                        }
                    );
                    reads
                }),
            });
            let result = t.inst(&i);
            if let Some(reason) = why {
                assert!(result.unwrap_err().to_string().contains(reason));
            } else {
                result.unwrap();
            }
            assert!(
                t.inst(&i)
                    .unwrap_err()
                    .to_string()
                    .contains("sibling unproved")
            );
        }
    }
}

/// Ordinary PS5 compute wave ABI with opt-in FP32, half and mixed instructions.
/// `bank` promises the immutable graphics math ABI 3 buffer (GFX_TRIG_WORDS
/// words at set 1 binding 2). Returns the required ABI, zero if unused.
/// This is not a geometry launch or a proof of operand readiness.
pub fn lower_ps5_wave_math(p: &[Inst], o: &Options, bank: bool) -> Res<(Vec<u32>, u32)> {
    if o.stage != Stage::Compute
        || o.workgroup.is_none()
        || !o.wave64
        || o.known_answer
        || o.float_mode != 0xc0
        || o.ieee
    {
        return Err(LowerError::Unsupported(
            "PS5 math requires ordinary compute Wave64 c0 IEEE off".into(),
        ));
    }
    super::validate_target(crate::Isa::Ps5, p, o.stage)?;
    translate_with_table(p, o, Variant::WaveMath(bank))
}

pub(super) fn lower_matrix(p: &[Inst], o: &Options, xy: bool) -> Res<Vec<u32>> {
    translate(p, o, Variant::Matrix(xy))
}

pub(super) fn lower_wide(p: &[Inst], o: &Options, xy: bool) -> Res<Vec<u32>> {
    translate(p, o, Variant::WideSnapshot(xy))
}

pub(super) fn lower_packed_arithmetic(p: &[Inst], o: &Options, xy: bool) -> Res<Vec<u32>> {
    translate(p, o, Variant::PackedArithmetic(xy))
}

pub(super) fn lower_param1_xy(p: &[Inst], o: &Options) -> Res<Vec<u32>> {
    translate(p, o, Variant::Param1Xy)
}

pub(super) fn lower_position_snapshot(p: &[Inst], o: &Options) -> Res<Vec<u32>> {
    translate(p, o, Variant::PositionSnapshot)
}

pub(super) fn lower_point(p: &[Inst], o: &Options) -> Res<Vec<u32>> {
    translate(p, o, Variant::Point)
}

pub(super) fn lower_global_rows(p: &[Inst], o: &Options) -> Res<Vec<u32>> {
    translate(p, o, Variant::GlobalRows)
}

/// Mesa d31140da ac_nir_lower_ps_late.c packs signed pairs for compressed
/// GFX10 exports. ac_shader_util.c selects this format for matching SNORM16
/// targets without blending. Require both pairs from PKNORM: raw -32768
/// has no distinct normalized float representation in the attachment.
fn validate_snorm(p: &[Inst], o: &Options) -> Res<()> {
    let fail = || {
        LowerError::Unsupported(
            "V_CVT_PKNORM_I16_F32: SNORM16 requires two packed pairs, PS5 pixel MODE c0 IEEE off"
                .into(),
        )
    };
    let [prefix @ .., rg, ba, exp, end] = p else {
        return Err(fail());
    };
    if o.stage != Stage::Pixel
        || o.known_answer
        || o.color_format != 6
        || o.float_mode != 0xc0
        || o.ieee
        || p.iter().any(|i| i.isa != crate::Isa::Ps5)
        || prefix
            .iter()
            .any(|i| !matches!(i.name(), "S_MOV_B32" | "V_INTERP_MOV_F32" | "V_MOV_B32"))
        || rg.name() != "V_CVT_PKNORM_I16_F32"
        || ba.name() != rg.name()
        || rg.raw[0] & 255 == ba.raw[0] & 255
        || exp.name() != "EXP"
        || exp.raw[0] != 0xf8001c0f
        || exp.raw[1] & 255 != rg.raw[0] & 255
        || (exp.raw[1] >> 8) & 255 != ba.raw[0] & 255
        || end.name() != "S_ENDPGM"
    {
        return Err(fail());
    }
    Ok(())
}

pub(super) fn lower_discard(p: &[Inst], users: u32, dx10: bool) -> Res<Vec<u32>> {
    let mut o = Options::graphics(Stage::Pixel, users, 2);
    o.float_mode = 0xc0;
    o.ieee = false;
    o.color_format = 4;
    o.dx10_clamp = Some(dx10);
    let mut t = Tx::new(&o);
    t.flush = true;
    t.discard = true;
    let void = t.m.t_void();
    let ty = t.m.t_fn(void);
    let main = t.m.id();
    let entry = t.m.id();
    t.m.emit_void(op::FUNCTION, &[void, main, 0, ty]);
    t.m.emit_void(op::LABEL, &[entry]);
    let splice = t.m.body.len();
    t.graphics_inputs(&o)?;
    for i in &p[4..13] {
        t.inst(i)?;
    }
    let bypass = t.branch_cond(&p[13])?;
    let sample = t.m.id();
    let join = t.m.id();
    t.m.emit_void(op::SELECTION_MERGE, &[join, 0]);
    t.m.emit_void(op::BRANCH_CONDITIONAL, &[bypass, join, sample]);
    t.m.emit_void(op::LABEL, &[sample]);
    t.sample_single_level(&p[28])?;
    t.m.emit_void(op::BRANCH, &[join]);
    t.m.emit_void(op::LABEL, &[join]);
    for i in &p[29..33] {
        t.inst(i)?;
    }
    let lane = t.cu(0);
    let threshold = t.sreg(p[33].raw[0] & 255);
    let alpha = t.vreg(p[33].raw[0] >> 9 & 255, lane);
    let reject = t.ftest(op::F_ORD_GREATER_THAN, threshold, alpha);
    let kill = t.m.id();
    let keep = t.m.id();
    t.m.emit_void(op::SELECTION_MERGE, &[keep, 0]);
    t.m.emit_void(op::BRANCH_CONDITIONAL, &[reject, kill, keep]);
    t.m.emit_void(op::LABEL, &[kill]);
    t.m.emit_void(op::KILL, &[]);
    t.m.emit_void(op::LABEL, &[keep]);
    for i in &p[37..74] {
        t.inst(i)?;
    }
    t.export(&p[75])?;
    t.m.emit_void(op::RETURN, &[]);
    t.m.emit_void(op::FUNCTION_END, &[]);
    Ok(t.finish(main, splice, false))
}

/// Lower a lane-local center shader after the caller's descriptor, WQM
/// and scalar proof has removed the prefetch and sampler construction.
pub fn lower_inline_prefetched_texture(
    p: &[Inst],
    o: &Options,
    indexed_pair: bool,
) -> Res<Vec<u32>> {
    if o.stage != Stage::Pixel
        || o.known_answer
        || !(o.user_sgprs == 2
            || o.user_sgprs == 4 && !p.iter().any(|i| is_branch(i.name()))
            || o.user_sgprs == 5
                && o.dx10_clamp == Some(true)
                && !p.iter().any(|i| is_branch(i.name())))
        || o.ps_input_addr != 2
        || o.color_format != 4
        || o.float_mode != 0xc0
        || o.ieee
        || !o.combined_sampler
        || (indexed_pair && o.user_sgprs != 5)
        || p.iter().any(|i| {
            i.isa != crate::Isa::Ps5 || (is_branch(i.name()) && i.name() != "S_CBRANCH_EXECZ")
        })
    {
        return Err(LowerError::Unsupported(
            "pixel inline sampler lowering contract".into(),
        ));
    }
    if let Some(first) = p.iter().position(|i| i.name() == "S_CBRANCH_EXECZ") {
        let start = p[..first]
            .iter()
            .position(|i| i.raw[0] == 0xbeea047e)
            .ok_or_else(|| LowerError::Unsupported("pixel curve without saved EXEC".into()))?;
        if !super::pixel_curve_lane_local(&p[start..])
            || p[..start].iter().any(|i| i.name().starts_with("V_CMP"))
        {
            return Err(LowerError::Unsupported("unproved pixel curve".into()));
        }
        let projected: Vec<_> = p
            .iter()
            .copied()
            .filter(|i| i.name() != "S_CBRANCH_EXECZ")
            .collect();
        return translate(&projected, o, Variant::InlineCurve);
    }
    let variant = if indexed_pair {
        Variant::IndexedPair
    } else {
        Variant::InlineTexture
    };
    translate(p, o, variant)
}

/// Lower after proving the ordered scalar recipe, wait dependencies, M0,
/// helper coverage, export paths and live sampler slots at the call site.
pub fn lower_pixel_snapshot(p: &[Inst], o: &Options) -> Res<Vec<u32>> {
    let mut images = 0;
    for i in p {
        if i.encoding().name.contains("MIMG") {
            let fetch = o.ps_input_addr == 0x302
                && o.color_format == 4
                && i.name() == "IMAGE_LOAD"
                && i.raw[0] == 0xf000_0128
                && i.raw[1] >> 21 == 0;
            if !(fetch || matches!(i.name(), "IMAGE_SAMPLE" | "IMAGE_SAMPLE_LZ")) || i.words() != 2
            {
                return unsupported(i, "pixel snapshot image");
            }
            images += 1;
        }
    }
    if o.stage != Stage::Pixel
        || o.known_answer
        || o.native_f32_flush
        || o.float_mode != 0xc0
        || o.ieee
        || o.user_sgprs > 32
        || images > 4
        || o.combined_sampler != (images != 0)
        || !p.iter().any(|i| i.encoding().name == "ENC_SMEM")
        || p.iter().any(|i| {
            i.isa != crate::Isa::Ps5
                || is_branch(i.name()) && !matches!(i.name(), "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1")
        })
    {
        return Err(LowerError::Unsupported("pixel snapshot launch".into()));
    }
    translate(p, o, Variant::PixelSnapshot)
}

/// Lower the ordered plane snapshot after the caller has proved descriptor,
/// mask, uniform guard, and register dependencies for both paths.
pub fn lower_plane_snapshot(p: &[Inst], o: &Options) -> Res<Vec<u32>> {
    if o.stage != Stage::Pixel
        || o.known_answer
        || o.ps_input_addr != 2
        || o.native_f32_flush
        || o.flat_param0
        || !o.combined_sampler
        || o.float_mode != 0xc0
        || o.ieee
        || o.user_sgprs != 2
        || o.color_format != 4
        || p.iter().any(|i| {
            i.isa != crate::Isa::Ps5 || is_branch(i.name()) && i.name() != "S_CBRANCH_SCC0"
        })
    {
        return Err(LowerError::Unsupported("plane snapshot launch".into()));
    }
    translate(p, o, Variant::PlaneSnapshot)
}

pub(super) fn lower_join(p: &[Inst], o: &Options) -> Res<Vec<u32>> {
    translate(p, o, Variant::Joined)
}

/// Checked PS5 compute with one affine guest allocation at binding 1.
/// Dispatch exactly one group with shaderInt64 and [`super::ABI_LIVE_WORDS`]
/// at binding 0; discard all output on fault, after the completion barrier.
/// Atomics act on the private snapshot only. Exclude concurrent CPU and GPU
/// access until publication. A retry must restart from the original bytes.
pub fn lower_ps5_live_v1(p: &[Inst], o: &Options) -> Res<Vec<u32>> {
    live(p, o, Variant::Live).map(|(words, _)| words)
}

/// As v1, with a page-aligned, GPU-readable snapshot and one binding 0
/// word per 16 KiB page after the header. Only 1 permits ordinary stores and
/// atomics; 2 is the dedicated write-only tiled image target.
pub fn lower_ps5_live_v2(p: &[Inst], o: &Options) -> Res<Vec<u32>> {
    lower_ps5_live_v2_with_table(p, o).map(|(words, _)| words)
}

/// Checked PS5 compute SPIR-V and its immutable lookup table ABI, or zero.
pub fn lower_ps5_live_v2_with_table(p: &[Inst], o: &Options) -> Res<(Vec<u32>, u32)> {
    live(p, o, Variant::Guarded)
}

fn tiled_read_waits(p: &[Inst]) -> Res<()> {
    let mut pending = [false; 256];
    for i in p {
        match i.name() {
            "IMAGE_LOAD" => {
                let a = i.field("VADDR").unwrap_or(256) as usize;
                let d = i.field("VDATA").unwrap_or(256) as usize;
                let Some(read) = pending.get(a..a + 2) else {
                    return unsupported(i, "guarded image coordinates exceed VGPRs");
                };
                if read.iter().any(|&r| r) {
                    return unsupported(i, "guarded image reads pending coordinates");
                }
                let Some(write) = pending.get_mut(d..d + 2) else {
                    return unsupported(i, "guarded image results exceed VGPRs");
                };
                if write.iter().any(|&r| r) {
                    return unsupported(i, "guarded image overlaps pending results");
                }
                write.fill(true);
            }
            "S_WAITCNT" if i.raw[0] & 0xc00f == 0 => pending.fill(false),
            "S_WAITCNT" | "S_NOP" => {}
            _ if matches!(i.encoding().name, "ENC_SMEM" | "ENC_SOPC") => {}
            _ if pending.iter().any(|&r| r) => {
                return unsupported(
                    i,
                    "guarded image requires vmcnt(0) before vector use or control transfer",
                );
            }
            _ => {}
        }
    }
    if pending.iter().any(|&r| r) {
        return Err(LowerError::Unsupported(
            "guarded image missing final vmcnt(0)".into(),
        ));
    }
    Ok(())
}

fn live(p: &[Inst], o: &Options, variant: Variant) -> Res<(Vec<u32>, u32)> {
    let n = o
        .workgroup
        .and_then(|g| g.threads.into_iter().try_fold(1u32, u32::checked_mul));
    let linear = p
        .iter()
        .any(|i| i.name() == "IMAGE_STORE" && i.field("DIM") == Some(0));
    let multiwave = matches!(variant, Variant::Guarded)
        && o.user_sgprs == 4
        && o.workgroup.is_some_and(|g| {
            g.threads == [128, 1, 1]
                && g.group_ids == 1
                && g.thread_components == 0
                && g.lds_blocks == 0
        })
        && (linear || !p.iter().any(|i| i.name().starts_with("IMAGE_")));
    let single = matches!(n, Some(1..=32)) || o.wave64 && matches!(n, Some(33..=64));
    if !(single || multiwave) || o.known_answer || o.stage != Stage::Compute || p.is_empty() {
        return Err(LowerError::Unsupported(
            "live view needs one compute wave".into(),
        ));
    }
    let tiled = matches!(variant, Variant::Guarded)
        && p.iter()
            .any(|i| matches!(i.name(), "IMAGE_LOAD" | "IMAGE_STORE"));
    if tiled {
        let bindings = crate::cfg::compute::program_image_bindings(p, o.user_sgprs)
            .map_err(LowerError::Unsupported)?;
        use crate::cfg::compute::ImageAccess::{Read2d, Write1d, Write3d};
        let access: Vec<_> = bindings.bindings.iter().map(|b| b.access).collect();
        match &access[..] {
            [Read2d] => (),
            [Write1d] | [Write3d] | [Read2d, Write3d] => {
                crate::cfg::compute::image_store::prove(p, o)
                    .map_err(|e| LowerError::Unsupported(e.into()))?
            }
            _ => {
                return Err(LowerError::Unsupported(
                    "guarded image binding multiplicity".into(),
                ));
            }
        }
        tiled_read_waits(p)?;
    }
    for i in p {
        if i.isa != crate::Isa::Ps5
            || i.name() == "S_BARRIER"
            || match i.encoding().name {
                "ENC_SMEM" => !super::smem::live_load(i),
                "ENC_MUBUF" => {
                    !(super::vmem::live_buffer(i, o.float_mode)
                        || matches!(variant, Variant::Guarded)
                            && super::vmem::live_formatted_store(i))
                        || (i.field("OFFEN") == Some(1)
                            && i.field("IDXEN") == Some(1)
                            && i.field("VADDR") == Some(255))
                        || i.field("SOFFSET") != Some(128)
                }
                "ENC_FLAT_GLBL" => {
                    !super::vmem::live_global(i, matches!(variant, Variant::Guarded))
                }
                "ENC_DS" => {
                    !matches!(
                        i.name(),
                        "DS_BPERMUTE_B32"
                            | "DS_ADD_U32"
                            | "DS_ADD_RTN_U32"
                            | "DS_AND_B32"
                            | "DS_MAX_U32"
                            | "DS_MIN_F32"
                            | "DS_MAX_F32"
                    ) && !i.name().starts_with("DS_READ")
                        && !i.name().starts_with("DS_WRITE")
                }
                "ENC_MIMG" => !(tiled && matches!(i.name(), "IMAGE_LOAD" | "IMAGE_STORE")),
                "MIMG_NSA1" | "MIMG_NSA2" | "MIMG_NSA3" => true,
                _ => false,
            }
        {
            return unsupported(i, "PS5 live view v1");
        }
    }
    if matches!(variant, Variant::Guarded)
        && projected_proof::proves(p, o)
        && let Ok(words) = translate_with_table(p, o, Variant::GuardedProjected)
    {
        return Ok(words);
    }
    translate_with_table(p, o, variant)
}

/// Attach POS1.x to the adjacent POS0 export in a canonical projected VS.
/// The caller verifies the distance control and removes the POS1 instruction.
pub fn lower_ps5_distance(p: &[Inst], o: &Options, reg: u8, cull: bool) -> Res<Vec<u32>> {
    if o.stage != Stage::Vertex
        || o.known_answer
        || o.workgroup.is_some()
        || p.iter().any(|i| i.isa != crate::Isa::Ps5)
    {
        return Err(LowerError::Unsupported(
            "distance requires projected PS5 VS".into(),
        ));
    }
    check_vertex_exports(p)?;
    let distance = Distance {
        regs: [reg, 0, 0, 0],
        count: 1,
        cull,
    };
    translate_with_distance(p, o, Variant::Default, Some(distance)).map(|(words, _)| words)
}

#[derive(Clone, Copy)]
pub(super) struct Distance {
    pub regs: [u8; 4],
    pub count: u32,
    pub cull: bool,
}

pub(super) fn lower_inline_clip(p: &[Inst], o: &Options, distance: Distance) -> Res<Vec<u32>> {
    translate_with_distance(p, o, Variant::PackedArithmetic(false), Some(distance))
        .map(|(words, _)| words)
}

pub(super) fn lower_ngg_clip(
    p: &[Inst],
    o: &Options,
    distance: Distance,
    global: bool,
    matrix: bool,
    xy: bool,
) -> Res<Vec<u32>> {
    if global && (matrix || xy) {
        return Err(LowerError::Unsupported(
            "NGG POS1 GLOBAL output or matrix combination".into(),
        ));
    }
    let variant = match (global, matrix, xy) {
        (true, _, _) => Variant::GlobalRows,
        (_, true, _) => Variant::Matrix(xy),
        (_, _, true) => Variant::Param1Xy,
        _ => Variant::Default,
    };
    translate_with_distance(p, o, variant, Some(distance)).map(|(words, _)| words)
}

pub fn lower_mixed_center(p: &[Inst], o: &Options, flat: u32) -> Res<Vec<u32>> {
    mixed_center(p, o, flat, false)
}

/// Guest wave size is independent of the lane-local host projection.
pub fn lower_mixed_center_wave(p: &[Inst], o: &Options, flat: u32, wave: u32) -> Res<Vec<u32>> {
    if wave != 64 || o.float_mode != 0xc0 || o.ieee || o.native_f32_flush {
        return Err(LowerError::Unsupported("mixed center wave mode".into()));
    }
    for i in p {
        if matches!(i.name(), "V_RSQ_F32" | "V_RCP_F32")
            && (i.encoding().name != "ENC_VOP1" || !matches!(i.field("SRC0"), Some(256..=511)))
        {
            return unsupported(i, "mixed center requires plain VOP1 VGPR");
        }
    }
    mixed_center(p, o, flat, true)
}

fn mixed_center(p: &[Inst], o: &Options, flat: u32, guest64: bool) -> Res<Vec<u32>> {
    if o.stage != Stage::Pixel
        || o.known_answer
        || o.flat_param0
        || o.ps_input_addr != 2
        || o.color_format != 9
        || o.combined_sampler
        || p.iter().any(|i| i.isa != crate::Isa::Ps5)
    {
        return Err(LowerError::Unsupported("mixed center launch".into()));
    }
    let mut seen = 0u32;
    let mut smooth = false;
    for i in p.iter().filter(|i| i.encoding().name == "ENC_VINTRP") {
        let attr = i.field("ATTR").unwrap_or(63);
        if attr >= 31 {
            return unsupported(i, "mixed center attribute");
        }
        if i.name() == "V_INTERP_MOV_F32" && i.field("VSRC") == Some(2) {
            seen |= 1 << attr;
        } else if flat & (1 << attr) == 0
            && matches!(i.name(), "V_INTERP_P1_F32" | "V_INTERP_P2_F32")
        {
            smooth = true;
        } else {
            return unsupported(i, "mixed center input mode");
        }
    }
    if !smooth || flat == 0 || seen != flat {
        return Err(LowerError::Unsupported("mixed center flat mask".into()));
    }
    translate(p, o, Variant::MixedCenter(flat, guest64))
}

pub fn lower_depth_center(p: &[Inst], o: &Options) -> Res<Vec<u32>> {
    let form = || LowerError::Unsupported("depth-only normalized center contract".into());
    let [body @ .., export, end] = p else {
        return Err(form());
    };
    let (body, retire) = match body {
        [prefix @ .., mask] if mask.name() == "S_ANDN2_B64" => {
            if mask.field("SSRC0") != Some(EXEC_LO)
                || mask.field("SSRC1") != Some(VCC_LO)
                || o.ps_input_addr != 0x702
                || o.ps_live_inputs.is_none_or(|bits| bits & 0x400 == 0)
                || o.dx10_clamp != Some(true)
                || !prefix.last().is_some_and(|cmp| {
                    cmp.name() == "V_CMP_LT_F32" && cmp.encoding().name == "ENC_VOPC"
                })
            {
                return Err(form());
            }
            (prefix, true)
        }
        _ => (body, false),
    };
    if o.stage != Stage::Pixel
        || o.known_answer
        || o.workgroup.is_some()
        || match o.ps_live_inputs {
            None => !matches!(o.ps_input_addr, 0 | 2),
            Some(live) => {
                !matches!(o.ps_input_addr, 0x302 | 0x702)
                    || live & !o.ps_input_addr != 0
                    || live & 0x700 == 0
            }
        }
        || o.color_format != 0
        || o.ieee
        || o.float_mode != 0xc0
        || o.native_f32_flush
        || o.combined_sampler
        || export.raw[0] != 0xf8001881
        || export.name() != "EXP"
        || end.name() != "S_ENDPGM"
        || p.iter().any(|i| i.isa != crate::Isa::Ps5)
        || body.iter().any(|i| {
            !(i.encoding().name.starts_with("ENC_V")
                || i.encoding().name.ends_with("_INST_LITERAL")
                || retire && matches!(i.name(), "S_ADD_I32" | "S_AND_B32")
                || matches!(
                    i.encoding().name,
                    "ENC_SMEM"
                        | "VOP2_VOP_SDWA"
                        | "VOPC_VOP_SDWA_SDST_ENC"
                        | "VOP1_VOP_DPP16"
                        | "VOP2_VOP_DPP16"
                ))
        })
    {
        return Err(form());
    }
    let measured_depth = o.wave64 && o.dx10_clamp == Some(true) && !retire;
    if super::projection::depth_snapshot(body, false, retire, false).is_none()
        || super::projection::depth_snapshot(body, true, retire, measured_depth).is_none()
    {
        return Err(LowerError::Unsupported(
            "depth-only observable guest mask".into(),
        ));
    }
    let mut projected = o.clone();
    projected.wave64 = false;
    translate(p, &projected, Variant::DepthCenter)
}

enum Variant {
    MixedCenter(u32, bool),
    DepthCenter,
    GlobalRows,
    Default,
    Param1Xy,
    Matrix(bool),
    PackedArithmetic(bool),
    WideSnapshot(bool),
    Point,
    Joined,
    InlineTexture,
    WaveForms,
    IndexedPair,
    InlineCurve,
    PlaneSnapshot,
    PixelSnapshot,
    PositionSnapshot,
    LayeredSample,
    Live,
    VertexBatch { recorded: bool },
    NggCompute(u32),
    FastEntry(fast_entry::Plan),
    WaveMath(bool),
    Guarded,
    GuardedProjected,
}

fn translate(p: &[Inst], o: &Options, variant: Variant) -> Res<Vec<u32>> {
    translate_with_table(p, o, variant).map(|(words, _)| words)
}

/// PS5 MODE 0xc0: truncation maps either sign of a subnormal to integer zero.
/// A nonzero integer converts to a normal float; retain RTE for inexact conversions.
fn pixel_branch_conversions(p: &[Inst], o: &Options) -> bool {
    if o.stage != Stage::Pixel
        || o.known_answer
        || o.ieee
        || o.native_f32_flush
        || o.ps_input_addr != 0
        || o.combined_sampler
    {
        return false;
    }
    let mut branch = false;
    let mut conversion = false;
    for i in p {
        match i.name() {
            "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" => branch = true,
            "V_CVT_U32_F32" | "V_CVT_I32_F32" | "V_CVT_F32_I32"
                if matches!(i.encoding().name, "ENC_VOP1" | "VOP1_INST_LITERAL") =>
            {
                conversion = true;
            }
            "S_CMP_EQ_U32" | "S_CMP_LG_U32" | "S_CMP_LE_U32" | "S_BRANCH" | "S_MOV_B32"
            | "S_MOV_B64" | "S_BFE_U32" | "S_LSHR_B32" | "S_LSHL_B32" | "S_AND_B32"
            | "S_CSELECT_B64" | "S_NOP" | "S_INST_PREFETCH" | "EXP" | "S_ENDPGM" => {}
            "V_MOV_B32" if matches!(i.encoding().name, "ENC_VOP1" | "VOP1_INST_LITERAL") => {}
            "V_CVT_PKRTZ_F16_F32" if i.encoding().name == "ENC_VOP2" => {}
            _ => return false,
        }
    }
    branch && conversion
}

fn translate_with_table(p: &[Inst], o: &Options, variant: Variant) -> Res<(Vec<u32>, u32)> {
    translate_with_distance(p, o, variant, None)
}

fn translate_with_distance(
    p: &[Inst],
    o: &Options,
    variant: Variant,
    distance: Option<Distance>,
) -> Res<(Vec<u32>, u32)> {
    translate_observed(p, o, variant, distance, None)
}

fn translate_observed(
    p: &[Inst],
    o: &Options,
    variant: Variant,
    distance: Option<Distance>,
    mut rows: Option<&mut [Option<RegisterAccess>]>,
) -> Res<(Vec<u32>, u32)> {
    let ngg = if let Variant::NggCompute(n) = variant {
        Some(n)
    } else {
        None
    };
    let packed = ngg.is_some() || matches!(variant, Variant::VertexBatch { .. });
    let recorded = matches!(variant, Variant::VertexBatch { recorded: true });
    let point = matches!(variant, Variant::Point | Variant::PositionSnapshot);
    let joined = matches!(variant, Variant::Joined);
    let snapshot = matches!(variant, Variant::PixelSnapshot | Variant::PositionSnapshot)
        || matches!(variant, Variant::MixedCenter(..) | Variant::DepthCenter)
            && p.iter().any(|i| i.encoding().name == "ENC_SMEM");
    let planes = matches!(variant, Variant::PlaneSnapshot);
    let layered = matches!(variant, Variant::LayeredSample);
    let indexed_pair = matches!(variant, Variant::IndexedPair);
    let inline_texture = indexed_pair
        || snapshot
        || planes
        || layered
        || matches!(variant, Variant::InlineTexture | Variant::InlineCurve);
    let live_view = matches!(
        variant,
        Variant::Live | Variant::Guarded | Variant::GuardedProjected
    );
    let form = |why: &str| Err(LowerError::Unsupported(why.to_string()));
    let quad = o.stage == Stage::Pixel
        && !o.known_answer
        && !point
        && p.iter().any(|i| i.encoding().name.ends_with("DPP16"));
    let depth_quad = quad && matches!(variant, Variant::DepthCenter);
    let position_quad = quad && !joined && o.ps_input_addr == 0x302 && o.color_format == 4;
    if quad && !joined && !depth_quad {
        if p.iter().any(|i| i.isa != crate::Isa::Ps5)
            || o.user_sgprs != 4
            || o.float_mode != 0xc0
            || (!position_quad && (o.ps_input_addr, o.color_format) != (2, 9))
            || o.ieee
            || o.native_f32_flush
            || o.combined_sampler
        {
            return form("pixel quad launch");
        }
        let clamp = if position_quad {
            super::prove_position_quad(p)
        } else {
            super::prove_quad(p)
        }
        .map_err(LowerError::Unsupported)?;
        if clamp != o.dx10_clamp.is_some() {
            return form("pixel DX10_CLAMP key");
        }
    }
    if o.workgroup.is_some() && (o.known_answer || o.stage != Stage::Compute) {
        return form("gfx10_3: workgroup requires runtime compute");
    }
    if o.flat_param0
        && (o.stage != Stage::Pixel
            || o.known_answer
            || o.ps_input_addr != 0
            || p.iter().any(|i| i.isa != crate::Isa::Ps5))
    {
        return form("flat PARAM0 requires PS5 pixel stage without barycentric inputs");
    }
    let fast_alu = matches!(variant, Variant::FastEntry(_))
        || rows.is_some() && matches!(variant, Variant::WaveMath(_));
    if o.color_format == 6
        || p.iter().any(|i| {
            i.name() == "V_CVT_PKNORM_I16_F32"
                && !(fast_alu
                    && i.isa == crate::Isa::Ps5
                    && i.encoding().name == "ENC_VOP3"
                    && i.raw[0] & 0xff00 == 0
                    && matches!(i.raw[1] >> 18, 0 | 128))
        })
    {
        validate_snorm(p, o)?;
    }
    let layout = layout(p)?;
    let mut live = vec![o.workgroup.is_none(); p.len()];
    if o.workgroup.is_some() {
        let mut todo = vec![0usize];
        while let Some(k) = todo.pop() {
            let Some(i) = p.get(k) else {
                return form("gfx10_3: reachable path past end of wave compute");
            };
            if std::mem::replace(&mut live[k], true) {
                continue;
            }
            if matches!(i.name(), "S_SETPC_B64" | "S_SWAPPC_B64") {
                return unsupported(i, "unresolved register jump");
            }
            if is_branch(i.name()) {
                todo.push(target(p, &layout, k)?);
            }
            if !matches!(i.name(), "S_BRANCH" | "S_ENDPGM" | "S_TRAP") {
                todo.push(k + 1);
            }
            if matches!(variant, Variant::WaveMath(_) | Variant::FastEntry(_))
                && super::valu::wave_half::handles(i)
            {
                continue;
            }
            if i.name() == "S_CODE_END"
                || ((i.name().contains("_F64") || i.name().contains("_F16"))
                    && i.name() != "V_PACK_B32_F16"
                    && !super::valu::half_round(i)
                    && !super::valu::half::accepts(i)
                    && !super::valu::half::packed_half(i)
                    && !super::valu::half::convert::accepts(i)
                    && !super::valu::double::accepts(i)
                    && !super::valu::compare::accepts(i)
                    && super::ps5_zero_ballot(i).is_none())
                || (i.name().starts_with("V_PK_") && !super::valu::half::packed_half(i))
            {
                return unsupported(i, "wave compute");
            }
        }
    }
    if !o.known_answer && o.stage == Stage::Compute && o.workgroup.is_none() {
        if o.user_sgprs > 16 || p.last().map(Inst::name) != Some("S_ENDPGM") {
            return form(
                "gfx10_3: expected a terminated single-work-item kernel with at most 16 user SGPRs",
            );
        }
        for i in &p[..p.len() - 1] {
            match i.name() {
                "V_MOV_B32"
                    if i.encoding().name == "ENC_VOP1"
                        && i.field("SRC0").is_some_and(|src| {
                            src < o.user_sgprs || matches!(src, 128..=208 | 240..=248 | 255..=511)
                        }) => {}
                "GLOBAL_STORE_DWORD" | "GLOBAL_LOAD_DWORD"
                    if i.field("SADDR").is_some_and(|s| {
                        s == NULL || (s.is_multiple_of(2) && s + 1 < o.user_sgprs)
                    }) => {}
                "BUFFER_LOAD_DWORD" | "BUFFER_STORE_DWORD"
                    if i.field("SRSRC").is_some_and(|q| 4 * q + 3 < o.user_sgprs)
                        && i.field("SOFFSET") == Some(128)
                        && ["IDXEN", "OFFEN", "TFE", "LDS", "GLC", "SLC", "DLC"]
                            .iter()
                            .all(|f| i.field(f) == Some(0)) => {}
                "S_WAITCNT" | "S_ENDPGM" => (),
                "S_NOP" if i.raw[0] == 0xbf800000 => (),
                "S_BRANCH" | "S_CBRANCH_EXECZ" | "S_CBRANCH_EXECNZ"
                    if i.field("SIMM16").is_some_and(|d| d < 0x8000) => {}
                _ => return unsupported(i, "single-work-item compute"),
            }
        }
    }
    if !matches!(o.stage, Stage::Compute | Stage::Vertex | Stage::Pixel) {
        return form("gfx10_3: only compute, vertex and pixel programs");
    }
    let projects_masks = !o.known_answer
        && o.workgroup.is_none()
        && matches!(o.stage, Stage::Vertex | Stage::Pixel)
        && p.first().is_some_and(|i| i.isa == crate::Isa::Ps5)
        && p.iter().any(|i| {
            let name = i.name();
            name.starts_with("V_CMP") || name.contains("_CO_")
        });
    let projected = matches!(
        variant,
        Variant::InlineCurve | Variant::DepthCenter | Variant::WideSnapshot(_)
    ) || projects_masks
        && super::projection::prove(p, o.wave64, o.stage == Stage::Pixel).is_some();
    let needs_projection = projects_masks
        && p.iter().zip(&live).any(|(i, &l)| {
            l && super::valu::compare::accepts(i) && super::ps5_zero_ballot(i).is_none()
        });
    let position_discard = projects_masks
        && matches!(variant, Variant::Default)
        && o.stage == Stage::Pixel
        && o.ps_input_addr == 1 << 8
        && p.last().is_some_and(|i| i.name() == "S_ENDPGM")
        && p.get(p.len().saturating_sub(2)).is_some_and(|i| {
            i.name() == "EXP"
                && i.field("TGT") == Some(0)
                && i.field("DONE") == Some(1)
                && i.field("VM") == Some(1)
        })
        && p.iter().filter(|i| i.name() == "EXP").count() == 1
        && p[..p.len().saturating_sub(1)]
            .iter()
            .all(|i| !is_branch(i.name()) && i.name() != "S_ENDPGM");
    let mixed_wave = matches!(variant, Variant::MixedCenter(_, true));
    let observes_mask = projects_masks
        && !o.wave64
        && !point
        && !quad
        && !projected
        && super::projection::observes_compare_mask(p, mixed_wave);
    if (needs_projection || position_discard || observes_mask) && !projected {
        return form("ps5: observable guest wave placement requires a launch map");
    }
    let fast = match &variant {
        Variant::FastEntry(plan) => Some(plan),
        _ => None,
    };
    if o.wave64 && !point && !projected && !layered {
        if projects_masks {
            return form("ps5: observable guest wave placement requires a launch map");
        }
        if o.workgroup.is_none() || p.first().is_none_or(|i| i.isa != crate::Isa::Ps5) {
            return form("gfx10_3: unsupported wave64 workgroup program");
        }
        for (i, _) in p.iter().zip(&live).filter(|(_, l)| **l) {
            if i.name().starts_with("S_SUBVECTOR_LOOP")
                || i.encoding().name == "ENC_VINTRP"
                || (!packed && fast.is_none() && i.encoding().name == "ENC_EXP")
            {
                return unsupported(i, "wave64 compute");
            }
        }
    }
    let single_phase = fast.is_some_and(fast_entry::Plan::single_phase);
    let phases = fast.is_some() && !single_phase
        || o.workgroup.is_some()
            && p.iter().zip(&live).any(|(i, &l)| l && is_branch(i.name()))
            && p.iter()
                .zip(&live)
                .any(|(i, &l)| l && i.name() == "S_BARRIER");
    let mut leader = vec![false; p.len() + 1];
    leader[0] = true;
    for (k, i) in p.iter().enumerate() {
        if !live[k] {
            continue;
        }
        let name = i.name();
        if is_branch(name) {
            if fast.is_some() {
                leader[k] = true;
            }
            leader[target(p, &layout, k)?] = true;
        }
        if ends_block(name) || (phases && name == "S_BARRIER") {
            leader[k + 1] = true;
        }
    }
    let firsts: Vec<usize> = (0..p.len()).filter(|&k| leader[k] && live[k]).collect();
    let block_of = |k: usize| {
        if k == p.len() {
            firsts.len()
        } else {
            firsts.iter().position(|&f| f == k).unwrap_or(firsts.len())
        }
    };
    let mut t = Tx::buffers(o, MEMORY_BINDING, fast.is_some());
    if fast.is_some() {
        t.m.deco(t.buf, 24, &[]);
    }
    if let Variant::MixedCenter(mask, _) = variant {
        t.flat_params = mask;
    }
    t.projected_masks = projected;
    t.position_discard = position_discard;
    t.wave_forms = matches!(variant, Variant::WaveForms)
        || rows.is_some() && matches!(variant, Variant::WaveMath(_));
    t.fast_compare_alias = fast_alu;
    t.distance = distance;
    t.param1_xy = matches!(
        variant,
        Variant::Param1Xy
            | Variant::Matrix(true)
            | Variant::PackedArithmetic(true)
            | Variant::WideSnapshot(true)
    );
    t.point = point;
    t.live_view = live_view;
    if let Variant::WaveMath(bank) = variant {
        t.wave_math = Some(bank);
    }
    t.guarded = matches!(variant, Variant::Guarded | Variant::GuardedProjected);
    if matches!(variant, Variant::GuardedProjected) {
        t.projection = Some(projected::Projection::default());
    }
    t.ps5_cos = p
        .iter()
        .zip(&live)
        .any(|(i, &reachable)| reachable && i.name() == "V_COS_F32");
    t.image_target = t.guarded && p.iter().any(|i| i.name() == "IMAGE_STORE");
    t.quad = quad;
    let size =
        !joined && o.combined_sampler && super::prove_size(p).map_err(LowerError::Unsupported)?;
    let center = o.stage == Stage::Pixel
        && !o.known_answer
        && (o.ps_input_addr == 2
            || matches!(o.ps_input_addr, 0x302 | 0x402) && o.combined_sampler && !point)
        && !o.native_f32_flush
        && p.iter().any(|i| i.name() == "V_INTERP_P1_F32")
        && p.iter().all(|i| {
            matches!(
                i.name(),
                "V_INTERP_P1_F32"
                    | "V_INTERP_P2_F32"
                    | "EXP"
                    | "S_ENDPGM"
                    | "S_MOV_B32"
                    | "S_INST_PREFETCH"
                    | "S_NOP"
                    | "V_MOV_B32"
                    | "S_BRANCH"
                    | "S_CBRANCH_SCC0"
                    | "S_CBRANCH_SCC1"
                    | "S_CMP_LG_U32"
                    | "S_CMP_EQ_U32"
                    | "V_CVT_PKRTZ_F16_F32"
                    | "S_MOV_B64"
                    | "S_BFE_U32"
                    | "S_LSHR_B32"
                    | "S_LSHL_B32"
                    | "S_AND_B32"
                    | "S_CSELECT_B64"
                    | "S_CMP_LE_U32"
                    | "S_SUB_U32"
            ) || projected
                && matches!(
                    i.name(),
                    "S_CBRANCH_EXECNZ"
                        | "V_ADD_F32"
                        | "V_MIN_F32"
                        | "V_MAX_F32"
                        | "V_CMPX_GT_F32"
                        | "V_CMPX_LT_F32"
                )
                || i.words() == 1
                    && (i.name() == "V_MUL_F32"
                        && i.encoding().name == "ENC_VOP2"
                        && (i.raw[0] & 511 < o.user_sgprs
                            || o.color_format == 4 && i.raw[0] & 256 != 0)
                        || o.color_format == 4
                            && i.name() == "V_MAC_F32"
                            && i.encoding().name == "ENC_VOP2"
                            && i.raw[0] & 256 != 0
                        || i.name() == "V_CNDMASK_B32"
                        || i.encoding().name == "ENC_VOPC"
                            && i.name().starts_with("V_CMP_")
                            && (i.name().ends_with("_U32") || i.name().ends_with("_I32")))
                || o.color_format == 4
                    && i.name() == "V_MAC_F32"
                    && i.encoding().name == "ENC_VOP3"
                    && i.raw[0] >> 8 & 0x7f == 0
                    && i.raw[1] >> 17 == 1
                    && i.raw[1] & 256 != 0
                || o.combined_sampler
                    && (i.name() == "S_WAITCNT"
                        || size && matches!(i.name(), "IMAGE_GET_RESINFO" | "V_CVT_F32_I32")
                        || (i.name() == "IMAGE_SAMPLE"
                            && i.words() == 2
                            && i.raw[0] & !1 == 0xf0800108
                            && i.raw[1] >> 16 == 0x40
                            && i.raw[1] & 255 != 255))
        });
    if size
        && (!center
            || point
            || o.user_sgprs != 6
            || o.color_format != 4
            || o.float_mode != 0xc0
            || o.ieee
            || p.iter().any(|i| i.isa != crate::Isa::Ps5))
    {
        return form("pixel size launch");
    }
    t.flush = o.float_mode == 0xc0
        && (inline_texture
            || quad
            || matches!(variant, Variant::MixedCenter(..))
            || center
            || matches!(
                variant,
                Variant::Matrix(_)
                    | Variant::PackedArithmetic(_)
                    | Variant::DepthCenter
                    | Variant::WideSnapshot(_)
            )
            || matches!(variant, Variant::GlobalRows)
            || matches!(variant, Variant::Default) && pixel_branch_conversions(p, o)
            || (o.stage == Stage::Compute && (o.workgroup.is_some() || o.known_answer)))
        && p.first().is_some_and(|i| i.isa == crate::Isa::Ps5);
    t.native_flush = t.flush && o.native_f32_flush;
    t.combined_sampler = (joined || point || center || inline_texture) && o.combined_sampler;
    t.implicit_sampler = inline_texture;
    t.wide_param1 = indexed_pair
        || !snapshot
            && inline_texture
            && p.iter()
                .any(|i| i.name() == "V_INTERP_P1_F32" && matches!(i.raw[0] >> 8 & 255, 6 | 7));
    t.indexed_pair = indexed_pair;
    t.planes = planes || snapshot;
    t.ngg_arithmetic = matches!(
        variant,
        Variant::PackedArithmetic(_) | Variant::WideSnapshot(_)
    ) || matches!(variant, Variant::Matrix(_))
        && p.iter().any(|i| i.name() == "V_RSQ_F32");
    t.wide_snapshot = matches!(variant, Variant::WideSnapshot(_)).then_some(o.user_sgprs);
    t.depth_center = matches!(variant, Variant::DepthCenter);
    t.pixel_sqrt = layered
        || t.depth_center
        || matches!(variant, Variant::PixelSnapshot) && p.iter().any(|i| i.name() == "IMAGE_LOAD");
    t.snapshot_rcp = matches!(variant, Variant::PixelSnapshot);
    t.mixed_rcp = mixed_wave;
    let z_snapshot =
        t.snapshot_rcp && o.ps_input_addr == 0x402 && o.color_format == 0x14 && o.combined_sampler;
    t.gfx_trig = (t.ngg_arithmetic || mixed_wave || z_snapshot)
        && p.iter()
            .any(|i| matches!(i.name(), "V_SIN_F32" | "V_COS_F32"));
    t.pixel_rsq = (mixed_wave || z_snapshot) && p.iter().any(|i| i.name() == "V_RSQ_F32");
    let void = t.m.t_void();
    let fnt = t.m.t_fn(void);
    let main = t.m.id();
    let entry = t.m.id();
    t.m.emit_void(op::FUNCTION, &[void, main, 0, fnt]);
    t.m.emit_void(op::LABEL, &[entry]);
    let splice_at = t.m.body.len();
    if t.projection.is_some() && o.workgroup.is_some_and(|g| g.threads == [128, 1, 1]) {
        t.begin_passes(entry);
    }
    if o.workgroup.is_some()
        && p.iter().zip(&live).any(|(i, &l)| {
            l && matches!(
                i.name(),
                "V_MOVRELD_B32" | "V_MOVRELS_B32" | "V_MOVRELSD_B32"
            )
        })
    {
        let ty = t.m.t_array(t.u32t, 256 * t.width());
        let pt = t.m.t_ptr(STORAGE_FUNCTION, ty);
        let var = t.m.id();
        inst(&mut t.prologue, op::VARIABLE, &[pt, var, STORAGE_FUNCTION]);
        let zero = t.m.c_null(ty);
        t.inits.push((var, zero));
        t.indexed_bank = Some(var);
    }
    let batch = if let Some(n) = ngg {
        t.waves = Some(o.workgroup.unwrap().threads[0].div_ceil(t.width()));
        Some(vertex_batch::Batch::ngg(&mut t, n)?)
    } else if packed {
        Some(vertex_batch::Batch::begin(&mut t, o.user_sgprs, recorded)?)
    } else {
        None
    };
    let mut plane_offset = 0;
    let appendix = snapshot || joined && p.iter().any(|i| i.encoding().name == "ENC_SMEM");
    let plane_data = if planes || layered || appendix {
        t.pixel_snapshot_data()
    } else {
        0
    };
    let mut quad_lane = 0;
    if !o.known_answer && !packed && fast.is_none() {
        if depth_quad {
            if o.ps_input_addr == 0x702 {
                return form("depth quad position Z");
            }
            let mut inputs = o.clone();
            inputs.ps_input_addr = o.ps_live_inputs.unwrap_or(o.ps_input_addr) & 2;
            inputs.ps_live_inputs = None;
            t.graphics_inputs(&inputs)?;
        } else {
            t.graphics_inputs(o)?;
        }
        if layered {
            let zero = t.cu(0);
            let ptr =
                t.m.emit(op::ACCESS_CHAIN, t.pword, &[plane_data, zero, zero]);
            let value = t.m.emit(op::LOAD, t.u32t, &[ptr]);
            t.set_sreg(107, value);
        }
        if quad {
            quad_lane = t.check_quad_layout(
                !joined && p.iter().any(super::quad_permutation),
                position_quad || depth_quad,
            );
        }
    }
    let mut fixed = None;
    if let Some(g) = o.workgroup {
        if phases && (fast.is_some() || t.waves != Some(1)) {
            fixed = common_barriers(p, &live, &layout, fast.is_some())?;
        }
        if p.iter()
            .zip(&live)
            .any(|(i, &l)| l && i.encoding().name == "ENC_DS")
            && (1..=128).contains(&g.lds_blocks)
        {
            let words = g.lds_blocks * 128;
            let ty = t.m.t_array(t.u32t, words);
            let var = t.io_var(4, ty, None, None);
            t.lds = Some((var, words));
        }
    }
    let worker = fast.map(|plan| plan.begin(&mut t)).transpose()?;
    if let Some(wave) = worker {
        t.fast_slots = fast_body::layout(p, wave)?;
    }
    let entry_wave = fast.zip(worker);
    let pc = t.var(0);
    let running = t.var(1);
    let remaining = fixed.map(|count| t.var(count));
    let phase = if phases && (fast.is_some() || t.waves != Some(1)) {
        let next = t.var(0);
        let [outer, begin, sync, exit] = [(); 4].map(|_| t.m.id());
        t.m.emit_void(op::BRANCH, &[outer]);
        t.m.emit_void(op::LABEL, &[outer]);
        t.m.emit_void(op::LOOP_MERGE, &[exit, sync, 0]);
        t.m.emit_void(op::BRANCH, &[begin]);
        t.m.emit_void(op::LABEL, &[begin]);
        let zero = t.cu(0);
        t.st(next, zero);
        Some((next, outer, sync, exit))
    } else {
        None
    };
    let [header, body, cont, merge, sw_merge, dflt] = [(); 6].map(|_| t.m.id());
    t.m.emit_void(op::BRANCH, &[header]);
    t.m.emit_void(op::LABEL, &[header]);
    let active = (remaining.is_some() || single_phase).then(|| {
        let r = t.ld(running);
        let active = t.nz(r);
        if let Some(wave) = worker {
            let ok = wave.ok(&mut t);
            t.and_b(active, ok)
        } else {
            active
        }
    });
    t.m.emit_void(op::LOOP_MERGE, &[merge, cont, 0]);
    if let Some(active) = active {
        t.m.emit_void(op::BRANCH_CONDITIONAL, &[active, body, merge]);
    } else {
        t.m.emit_void(op::BRANCH, &[body]);
    }
    t.m.emit_void(op::LABEL, &[body]);
    let pcv = t.ld(pc);
    let labels: Vec<u32> = firsts.iter().map(|_| t.m.id()).collect();
    t.m.emit_void(op::SELECTION_MERGE, &[sw_merge, 0]);
    let mut sw = vec![pcv, dflt];
    for (b, l) in labels.iter().enumerate() {
        sw.extend([b as u32, *l]);
    }
    t.m.emit_void(op::SWITCH, &sw);
    for (b, &first) in firsts.iter().enumerate() {
        t.m.emit_void(op::LABEL, &[labels[b]]);
        let last = firsts.get(b + 1).copied().unwrap_or(p.len());
        let mut end = End::Next;
        let mut next = first;
        while next < last && live[next] {
            let k = next;
            if t.projection.is_some() {
                let n = t.projected_run(&p[k..last], &live[k..last])?;
                if n != 0 {
                    next += n;
                    end = End::Next;
                    continue;
                }
            }
            next += 1;
            let i = &p[k];
            let name = i.name();
            if let Some((plan, wave)) = entry_wave
                && !is_branch(name)
                && !matches!(name, "S_BARRIER" | "S_ENDPGM")
            {
                plan.issue(&mut t, wave, k, i)?;
                end = End::Next;
                continue;
            }
            if let Some(projection) = &mut t.projection {
                projection.ordinal = k as u32;
            }
            if rows.is_some() {
                t.access = Some(RegisterAccess::default());
                if t.wave_math.is_some() {
                    t.observe_half_stop(i);
                }
            }
            end = match name {
                "S_ENDPGM" => End::Stop,
                "S_ANDN2_B64" if t.depth_center && k + 3 == p.len() => {
                    let exec = t.sreg(EXEC_LO);
                    let rejected = t.sreg(VCC_LO);
                    let keep = t.not(rejected);
                    let survivors = t.op(op::BITWISE_AND, exec, keep);
                    t.set_sreg(EXEC_LO, survivors);
                    End::Next
                }
                "S_SENDMSG" if ngg.is_some() => {
                    batch.as_ref().unwrap().allocate(&mut t);
                    End::Next
                }
                "EXP" if ngg.is_some() && i.field("TGT") == Some(20) => {
                    batch.as_ref().unwrap().primitive(&mut t, i);
                    End::Next
                }
                "EXP" if let Some(batch) = &batch => {
                    batch.export(&mut t, i, ngg.is_some())?;
                    End::Next
                }
                "V_INTERP_P1LL_F16" | "V_INTERP_P2_F16" if t.snapshot_rcp => {
                    t.interpolate_half(i)?;
                    End::Next
                }
                _ if appendix && i.encoding().name == "ENC_SMEM" => {
                    t.pixel_snapshot_load(i, plane_data, &mut plane_offset)?;
                    End::Next
                }
                "S_WQM_B64" | "S_MOV_B64"
                    if snapshot && (i.raw[0] & 255 == 126 || (i.raw[0] >> 16) & 127 == 126) =>
                {
                    End::Next
                }
                "S_MOV_B32" if snapshot && (i.raw[0] >> 16) & 127 == 124 => End::Next,
                "S_WQM_B64" | "S_MOV_B64" | "S_MOVK_I32" | "S_BFM_B32" | "S_MOV_B32" if planes => {
                    End::Next
                }
                "S_LOAD_DWORDX2" | "S_LOAD_DWORDX8" | "S_LOAD_DWORDX16" if planes => {
                    let n = match name {
                        "S_LOAD_DWORDX2" => 2,
                        "S_LOAD_DWORDX8" => 8,
                        _ => 16,
                    };
                    if plane_offset + n > 128 {
                        return form("ordered plane snapshot size");
                    }
                    let dst = (i.raw[0] >> 6) & 127;
                    let zero = t.cu(0);
                    for j in 0..n {
                        let index = t.cu(plane_offset + j);
                        let ptr =
                            t.m.emit(op::ACCESS_CHAIN, t.pword, &[plane_data, zero, index]);
                        let val = t.m.emit(op::LOAD, t.u32t, &[ptr]);
                        t.set_sreg(dst + j, val);
                    }
                    plane_offset += n;
                    End::Next
                }
                "S_WQM_B64" | "S_MOV_B64" if quad => End::Next,
                "V_ADD_F32" | "V_MUL_F32"
                    if quad && !depth_quad && i.encoding().name == "VOP2_VOP_SDWA" =>
                {
                    t.quad_sdwa(i, o.dx10_clamp);
                    End::Next
                }
                "V_MOV_B32" | "V_SUB_F32" if quad && i.encoding().name.ends_with("DPP16") => {
                    let zero = t.cu(0);
                    let source = t.vreg(i.raw[1] & 255, zero);
                    let x = if !joined && super::quad_permutation(i) {
                        t.quad_permute(source, quad_lane, i.raw[1] >> 8)
                    } else {
                        t.quad_broadcast(source, i.raw[1] >> 8 & 3)
                    };
                    let value = if name == "V_SUB_F32" {
                        let y = t.vreg(i.raw[0] >> 9 & 255, zero);
                        t.farith(op::F_SUB, x, y)
                    } else {
                        x
                    };
                    t.set_vreg(i.raw[0] >> 17 & 255, zero, value);
                    End::Next
                }
                "S_BARRIER" => {
                    if let Some((next, ..)) = phase {
                        let one = t.cu(1);
                        t.st(next, one);
                    } else {
                        t.inst(i)?;
                    }
                    End::Next
                }
                "S_TRAP" if o.workgroup.is_some() => {
                    t.trap(i)?;
                    End::Stop
                }
                "S_CODE_END" => End::RanOff,
                "V_LSHLREV_B32" if matches!(variant, Variant::GlobalRows) => {
                    let lane = t.cu(0);
                    let row = t.vreg((i.raw[0] >> 9) & 255, lane);
                    let valid = t.testk(op::U_LESS_THAN, row, 1 << 28);
                    let bits = t.selk(valid, 0, 0x0800_0000);
                    t.fault(bits);
                    t.inst(i)?;
                    End::Next
                }
                "GLOBAL_LOAD_DWORDX4" if matches!(variant, Variant::GlobalRows) => {
                    t.global_snapshot(i)?;
                    End::Next
                }
                "S_BRANCH" => End::Jump(block_of(target(p, &layout, k)?)),
                _ if is_branch(name) => {
                    let c = t.branch_cond(i)?;
                    if let Some((plan, wave)) = entry_wave
                        && matches!(name, "S_CBRANCH_SCC0" | "S_CBRANCH_EXECZ")
                    {
                        plan.check_turn(&mut t, wave, k, c)?;
                    }
                    End::Cond(c, block_of(target(p, &layout, k)?))
                }
                _ => {
                    t.inst(i)?;
                    End::Next
                }
            };
            if let Some(rows) = &mut rows {
                rows[k] = t.access.take();
            }
        }
        match end {
            End::Next => {
                let n = t.cu(b as u32 + 1);
                t.st(pc, n);
            }
            End::Stop => {
                let z = t.cu(0);
                t.st(running, z);
            }
            End::RanOff => {
                let n = t.cu(firsts.len() as u32);
                t.st(pc, n);
            }
            End::Jump(to) => {
                let n = t.cu(to as u32);
                t.st(pc, n);
            }
            End::Cond(c, to) => {
                let n = t.selk(c, to as u32, b as u32 + 1);
                t.st(pc, n);
            }
        }
        t.m.emit_void(op::BRANCH, &[sw_merge]);
    }
    t.m.emit_void(op::LABEL, &[dflt]);
    if let Some(wave) = worker {
        wave.ran_off(&mut t);
    } else {
        let bits = t.cu(fault::RAN_OFF);
        t.fault(bits);
    }
    let z = t.cu(0);
    t.st(running, z);
    t.m.emit_void(op::BRANCH, &[sw_merge]);
    t.m.emit_void(op::LABEL, &[sw_merge]);
    t.m.emit_void(op::BRANCH, &[cont]);
    t.m.emit_void(op::LABEL, &[cont]);
    let r = t.ld(running);
    let mut go = t.nz(r);
    if let Some((next, ..)) = phase {
        let n = t.ld(next);
        let more = t.testk(op::I_EQUAL, n, 0);
        go = t.and_b(go, more);
    }
    t.m.emit_void(op::BRANCH_CONDITIONAL, &[go, header, merge]);
    t.m.emit_void(op::LABEL, &[merge]);
    if let Some((next, outer, sync, exit)) = phase {
        let n = t.ld(remaining.unwrap_or(next));
        let again = t.nz(n);
        t.m.emit_void(op::BRANCH_CONDITIONAL, &[again, sync, exit]);
        t.m.emit_void(op::LABEL, &[sync]);
        if let Some(counter) = remaining {
            let left = t.opk(op::I_SUB, n, 1);
            t.st(counter, left);
        }
        if let Some((plan, wave)) = entry_wave {
            plan.barrier(&mut t, wave)?;
        } else {
            t.rendezvous();
        }
        t.m.emit_void(op::BRANCH, &[outer]);
        t.m.emit_void(op::LABEL, &[exit]);
    }
    if let Some((plan, wave)) = entry_wave {
        plan.finish(&mut t, wave, running)?;
    }
    t.publish_projected_miss()?;
    t.end_passes();
    if let Some(valid) = t.valid {
        let v = t.ld(valid);
        let b = t.opk(op::BITWISE_AND, v, 1);
        let off = t.testk(op::I_EQUAL, b, 0);
        let [kill, keep] = [(); 2].map(|_| t.m.id());
        t.m.emit_void(op::SELECTION_MERGE, &[keep, 0]);
        t.m.emit_void(op::BRANCH_CONDITIONAL, &[off, kill, keep]);
        t.m.emit_void(op::LABEL, &[kill]);
        t.m.emit_void(op::KILL, &[]);
        t.m.emit_void(op::LABEL, &[keep]);
    }
    t.m.emit_void(op::RETURN, &[]);
    t.m.emit_void(op::FUNCTION_END, &[]);
    let bitwise_exports = !o.known_answer
        && matches!(o.stage, Stage::Vertex | Stage::Pixel)
        && p.iter().all(|i| {
            (o.stage == Stage::Vertex
                && i.isa == crate::Isa::Ps5
                && matches!(
                    i.name(),
                    "S_LSHL_B64"
                        | "S_LSHR_B32"
                        | "S_LSHL_B32"
                        | "S_OR_B32"
                        | "S_AND_B32"
                        | "S_MOV_B32"
                        | "S_BUFFER_LOAD_DWORD"
                        | "V_LSHLREV_B32"
                        | "V_CMP_EQ_U32"
                        | "V_CNDMASK_B32"
                        | "S_CMP_LG_U32"
                        | "S_CBRANCH_SCC1"
                        | "V_MUL_LO_U32"
                        | "V_ADD_NC_U32"
                        | "BUFFER_LOAD_FORMAT_XY"
                        | "BUFFER_LOAD_FORMAT_XYZ"
                        | "BUFFER_LOAD_FORMAT_XYZW"
                        | "BUFFER_LOAD_DWORDX2"
                        | "BUFFER_LOAD_DWORDX3"
                        | "BUFFER_LOAD_DWORDX4"
                        | "S_WAITCNT"
                ))
                || (o.stage == Stage::Pixel
                    && i.isa == crate::Isa::Ps5
                    && matches!(
                        i.name(),
                        "S_CMP_EQ_U32"
                            | "S_CMP_LG_U32"
                            | "S_MOV_B32"
                            | "S_MOV_B64"
                            | "S_BFE_U32"
                            | "S_LSHR_B32"
                            | "S_LSHL_B32"
                            | "S_AND_B32"
                            | "S_CSELECT_B64"
                            | "S_CMP_LE_U32"
                            | "S_SUB_U32"
                            | "S_CBRANCH_SCC0"
                            | "S_CBRANCH_SCC1"
                            | "S_BRANCH"
                            | "S_NOP"
                            | "S_INST_PREFETCH"
                            | "V_ASHRREV_I32"
                            | "V_BFREV_B32"
                    ))
                || super::ps5_zero_ballot(i).is_some()
                || super::valu::half_round(i)
                || super::valu::half::accepts(i)
                || super::valu::half::packed_half(i)
                || super::valu::half::convert::accepts(i)
                || (o.flat_param0 && matches!(i.name(), "V_INTERP_MOV_F32" | "S_MOV_B32"))
                || matches!(
                    i.name(),
                    "V_MOV_B32"
                        | "V_CVT_PKRTZ_F16_F32"
                        | "V_PACK_B32_F16"
                        | "V_CVT_PK_U16_U32"
                        | "V_CVT_PK_I16_I32"
                        | "V_CVT_PKNORM_I16_F32"
                        | "V_CVT_PKNORM_U16_F32"
                        | "V_AND_B32"
                        | "V_XOR_B32"
                        | "V_LSHRREV_B32"
                        | "V_SUB_NC_U32"
                        | "EXP"
                        | "S_ENDPGM"
                )
        });
    let reachable = || p.iter().zip(&live).filter_map(|(i, &yes)| yes.then_some(i));
    if o.float_mode & 0x80 == 0 && reachable().any(|i| i.name() == "V_CVT_PKRTZ_F16_F32") {
        return form("PKRTZ requires FP16 denormal output preservation");
    }
    let float_ops = reachable().any(|i| {
        super::ps5_zero_ballot(i).is_none()
            && !super::valu::half::convert::accepts(i)
            && !super::valu::double::accepts(i)
            && !(o.flat_param0 && i.name() == "V_INTERP_MOV_F32")
            && !(i.isa == crate::Isa::Ps5
                && matches!(
                    i.name(),
                    "DS_MIN_F32" | "DS_MAX_F32" | "DS_MIN_RTN_F32" | "DS_MAX_RTN_F32"
                ))
            && !matches!(
                i.name(),
                "V_CVT_PKRTZ_F16_F32" | "V_CVT_PKNORM_I16_F32" | "V_CVT_PKNORM_U16_F32"
            )
            && (i.name().contains("_F32")
                || i.op().operands.iter().any(|arg| arg.format == "NUM_F32"))
    });
    let fract_only = o.stage == Stage::Pixel
        && reachable().any(|i| i.name() == "V_FRACT_F32")
        && reachable()
            .all(|i| matches!(i.name(), "V_FRACT_F32" | "V_MOV_B32" | "EXP" | "S_ENDPGM"));
    let explicit_flush = fract_only
        || reachable().all(|i| {
            matches!(
                i.name(),
                "V_MAC_F32"
                    | "V_MAD_F32"
                    | "V_MADAK_F32"
                    | "V_MADMK_F32"
                    | "V_MOV_B32"
                    | "GLOBAL_STORE_DWORD"
                    | "GLOBAL_LOAD_DWORD"
                    | "S_ENDPGM"
                    | "S_WAITCNT"
            )
        });
    if !point
        && !t.flush
        && (float_ops || (t.m.has_f32() && !bitwise_exports))
        && (o.float_mode & 3 != 0 || (!explicit_flush && (o.float_mode >> 4) & 3 != 3))
    {
        return form("gfx10_3: only round to nearest even with single-precision denormals kept");
    }
    let table_abi = t.table_abi;
    Ok((
        t.finish(main, splice_at, bitwise_exports || point),
        table_abi,
    ))
}
