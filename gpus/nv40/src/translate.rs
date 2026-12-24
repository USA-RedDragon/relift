//! Translation of vertex and fragment programs to SPIR-V 1.5 for Vulkan,
//! with relift-gpu-nv's module builder.
//!
//! Every register is a function variable that starts at zero. A fragment
//! program's H registers alias the R registers: H(2n) is R(n).xy and
//! H(2n+1) is R(n).zw, two fp16 values per 32-bit component, the even
//! component in the low half. Vertex programs that branch run as a
//! dispatch loop over the instruction index; others run straight through.
//!
//! The interface: vertex input `v[n]` is location n, output `o[0]` is the
//! position and `o[n]` location n; the constants c[0..467] are a uniform
//! block at set 0 binding 0. A fragment program reads input `COL0` at
//! location 1, `COL1` 2, `FOGC` 5, `TEXn` 7+n (n < 8), `TEX8` 15, `TEX9`
//! 6 (the vertex outputs that feed them), `WPOS` as the fragment
//! coordinate and `FACE` as +1 front, -1 back; it writes R0 (or H0) to
//! colour 0, R2..R4 to colours 1..3 and R1.z to the depth. Its constants
//! are a uniform block at set 0 binding 1 with one vec4 per 16-byte slot of
//! the microcode (the runtime fills it from the patched microcode), or
//! literals with [`Options::fp_inline_constants`]; texture unit n is a
//! combined image sampler at set 1 binding n.
//!
//! In the known-answer form ([`Options::kat`]) the entry point is a
//! compute shader and every input and output is a vec4 of one storage
//! buffer at set 0 binding [`KAT_BINDING`]: inputs from element 0, outputs
//! from [`KAT_OUT`], the kill flag at [`KAT_KILLED`].

use crate::{Error, fp, vp};
use relift_gpu_nv::spirv::{Module, glsl, inst, op, str_words};

/// The known-answer buffer's binding.
pub const KAT_BINDING: u32 = 15;
/// The first output element of the known-answer buffer: vertex output n
/// at `KAT_OUT + n`, fragment colour n at `KAT_OUT + n`, depth at
/// `KAT_OUT + 4`.
pub const KAT_OUT: u32 = 16;
/// Element whose x is 1 when the fragment was killed.
pub const KAT_KILLED: u32 = 40;
/// Elements of the known-answer buffer.
pub const KAT_LEN: u32 = 48;

/// What translation needs besides the microcode.
#[derive(Clone, Debug, Default)]
pub struct Options {
    /// Emit the known-answer form.
    pub kat: bool,
    /// Fragment constants as literals rather than from the uniform block.
    pub fp_inline_constants: bool,
    /// The fragment colour comes from H0, not R0 (`RSX_SHADER_FP_COLOR_H0`).
    pub fp_color_h0: bool,
    /// The fragment program writes the depth (`RSX_SHADER_FP_DEPTH`).
    pub fp_depth: bool,
    /// Colour outputs (1..4).
    pub fp_colors: u32,
    /// The instruction slot a vertex program is loaded at: branch targets
    /// are slots, so this is taken off them.
    pub vp_base_slot: u32,
}

impl Options {
    /// The known-answer form.
    pub fn kat() -> Options {
        Options {
            kat: true,
            fp_inline_constants: true,
            fp_colors: 4,
            fp_depth: true,
            ..Options::default()
        }
    }
}

const SC_UNIFORM_CONSTANT: u32 = 0;
const SC_INPUT: u32 = 1;
const SC_UNIFORM: u32 = 2;
const SC_OUTPUT: u32 = 3;
const SC_FUNCTION: u32 = 7;
const SC_STORAGE: u32 = 12;
const D_BLOCK: u32 = 2;
const D_ARRAY_STRIDE: u32 = 6;
const D_BUILTIN: u32 = 11;
const D_FLAT: u32 = 14;
const D_LOCATION: u32 = 30;
const D_BINDING: u32 = 33;
const D_SET: u32 = 34;
const D_OFFSET: u32 = 35;
const B_POSITION: u32 = 0;
const B_FRAG_COORD: u32 = 15;
const B_FRONT_FACING: u32 = 17;
const B_FRAG_DEPTH: u32 = 22;

#[derive(Clone, Copy, PartialEq, Eq)]
enum Unit {
    Vertex,
    Fragment,
}

struct T {
    m: Module,
    o: Options,
    unit: Unit,
    glsl: u32,
    f: u32,
    u: u32,
    i: u32,
    b: u32,
    v4: u32,
    v4u: u32,
    v4i: u32,
    vars: Vec<u32>,
    interface: Vec<u32>,
    regs: Vec<(u32, u32)>,
    cc: [Option<u32>; 2],
    areg: [Option<u32>; 2],
    inputs: Vec<(u32, u32)>,
    outputs: Vec<(u32, u32)>,
    kat_buf: Option<u32>,
    consts: Option<u32>,
    samplers: Vec<(u32, u32)>,
    killed: Option<u32>,
    main_fn: u32,
}

fn unsupported(unit: Unit, pc: usize, op: &'static str) -> Error {
    Error::Unsupported {
        unit: if unit == Unit::Vertex { "vp" } else { "fp" },
        pc,
        op,
    }
}

impl T {
    fn new(o: &Options, unit: Unit) -> T {
        let mut m = Module::new();
        let glsl = m.id();
        let f = m.t_f32();
        let u = m.t_u32();
        let i = m.t_i32();
        let b = m.t_bool();
        let v4 = m.t_vec(f, 4);
        let v4u = m.t_vec(u, 4);
        let v4i = m.t_vec(i, 4);
        let main_fn = m.id();
        T {
            m,
            o: o.clone(),
            unit,
            glsl,
            f,
            u,
            i,
            b,
            v4,
            v4u,
            v4i,
            vars: Vec::new(),
            interface: Vec::new(),
            regs: Vec::new(),
            cc: [None; 2],
            areg: [None; 2],
            inputs: Vec::new(),
            outputs: Vec::new(),
            kat_buf: None,
            consts: None,
            samplers: Vec::new(),
            killed: None,
            main_fn,
        }
    }

    fn cf(&mut self, v: f32) -> u32 {
        self.m.c_f32(v.to_bits())
    }

    fn cu(&mut self, v: u32) -> u32 {
        self.m.c_u32(v)
    }

    fn v4c(&mut self, v: [f32; 4]) -> u32 {
        let p: Vec<u32> = v.iter().map(|&x| self.cf(x)).collect();
        let t = self.v4;
        self.m.c_composite(t, &p)
    }

    fn e(&mut self, opc: u16, ty: u32, args: &[u32]) -> u32 {
        self.m.emit(opc, ty, args)
    }

    fn ext(&mut self, ty: u32, n: u32, args: &[u32]) -> u32 {
        let mut a = vec![self.glsl, n];
        a.extend_from_slice(args);
        self.m.emit(op::EXT_INST, ty, &a)
    }

    fn local(&mut self, ty: u32, init: u32) -> u32 {
        let pt = self.m.t_ptr(SC_FUNCTION, ty);
        let id = self.m.id();
        inst(&mut self.vars, op::VARIABLE, &[pt, id, SC_FUNCTION, init]);
        id
    }

    fn load(&mut self, ty: u32, var: u32) -> u32 {
        self.m.emit(op::LOAD, ty, &[var])
    }

    fn store(&mut self, var: u32, v: u32) {
        self.m.emit_void(op::STORE, &[var, v]);
    }

    fn reg(&mut self, n: u32) -> u32 {
        if let Some(&(_, v)) = self.regs.iter().find(|r| r.0 == n) {
            return v;
        }
        let t = self.v4;
        let z = self.m.c_null(t);
        let v = self.local(t, z);
        self.regs.push((n, v));
        v
    }

    fn cc_var(&mut self, n: usize) -> u32 {
        if let Some(v) = self.cc[n] {
            return v;
        }
        let t = self.v4;
        let z = self.m.c_null(t);
        let v = self.local(t, z);
        self.cc[n] = Some(v);
        v
    }

    fn areg_var(&mut self, n: usize) -> u32 {
        if let Some(v) = self.areg[n] {
            return v;
        }
        let t = self.v4i;
        let z = self.m.c_null(t);
        let v = self.local(t, z);
        self.areg[n] = Some(v);
        v
    }

    fn comp(&mut self, v: u32, c: u32) -> u32 {
        let f = self.f;
        self.e(op::COMPOSITE_EXTRACT, f, &[v, c])
    }

    fn vec4(&mut self, c: [u32; 4]) -> u32 {
        let t = self.v4;
        self.e(op::COMPOSITE_CONSTRUCT, t, &c)
    }

    fn splat(&mut self, s: u32) -> u32 {
        self.vec4([s, s, s, s])
    }

    fn shuffle(&mut self, v: u32, s: [u8; 4]) -> u32 {
        if s == [0, 1, 2, 3] {
            return v;
        }
        let t = self.v4;
        let a = [
            v,
            v,
            u32::from(s[0]),
            u32::from(s[1]),
            u32::from(s[2]),
            u32::from(s[3]),
        ];
        self.e(op::VECTOR_SHUFFLE, t, &a)
    }

    fn kat_ptr(&mut self, index: u32) -> u32 {
        let buf = match self.kat_buf {
            Some(b) => b,
            None => {
                let v4u = self.v4u;
                let arr = self.m.t_array(v4u, KAT_LEN);
                self.m.deco(arr, D_ARRAY_STRIDE, &[16]);
                let st = self.m.t_struct_unique(&[arr]);
                self.m.deco(st, D_BLOCK, &[]);
                self.m.member_deco(st, 0, D_OFFSET, &[0]);
                let pt = self.m.t_ptr(SC_STORAGE, st);
                let v = self.m.global(pt, SC_STORAGE);
                self.m.deco(v, D_SET, &[0]);
                self.m.deco(v, D_BINDING, &[KAT_BINDING]);
                self.interface.push(v);
                self.kat_buf = Some(v);
                v
            }
        };
        let pt = self.m.t_ptr(SC_STORAGE, self.v4u);
        let z = self.cu(0);
        let i = self.cu(index);
        self.e(op::ACCESS_CHAIN, pt, &[buf, z, i])
    }

    fn kat_read(&mut self, index: u32) -> u32 {
        let p = self.kat_ptr(index);
        let t = self.v4u;
        let w = self.load(t, p);
        let f = self.v4;
        self.e(op::BITCAST, f, &[w])
    }

    fn kat_write(&mut self, index: u32, v: u32) {
        let p = self.kat_ptr(index);
        let t = self.v4u;
        let w = self.e(op::BITCAST, t, &[v]);
        self.store(p, w);
    }

    fn io_var(&mut self, class: u32, loc: Option<u32>, builtin: Option<u32>, ty: u32) -> u32 {
        let pt = self.m.t_ptr(class, ty);
        let v = self.m.global(pt, class);
        if let Some(l) = loc {
            self.m.deco(v, D_LOCATION, &[l]);
        }
        if let Some(b) = builtin {
            self.m.deco(v, D_BUILTIN, &[b]);
        }
        self.interface.push(v);
        v
    }

    fn vp_input(&mut self, n: u32) -> u32 {
        if self.o.kat {
            return self.kat_read(n);
        }
        let var = match self.inputs.iter().find(|x| x.0 == n) {
            Some(&(_, v)) => v,
            None => {
                let t = self.v4;
                let v = self.io_var(SC_INPUT, Some(n), None, t);
                self.inputs.push((n, v));
                v
            }
        };
        let t = self.v4;
        self.load(t, var)
    }

    fn fp_input(&mut self, n: u32) -> u32 {
        if self.o.kat {
            return self.kat_read(n);
        }
        if let Some(&(_, v)) = self.inputs.iter().find(|x| x.0 == n) {
            let t = self.v4;
            return self.load(t, v);
        }
        let t = self.v4;
        let v = match n as u8 {
            fp::IN_WPOS => self.io_var(SC_INPUT, None, Some(B_FRAG_COORD), t),
            fp::IN_FACE => {
                let b = self.b;
                let v = self.io_var(SC_INPUT, None, Some(B_FRONT_FACING), b);
                self.m.deco(v, D_FLAT, &[]);
                let s = self.load(b, v);
                let one = self.cf(1.0);
                let m1 = self.cf(-1.0);
                let f = self.f;
                let r = self.e(op::SELECT, f, &[s, one, m1]);
                return self.splat(r);
            }
            _ => {
                let loc = match n {
                    1 => 1,
                    2 => 2,
                    3 => 5,
                    4..=11 => n + 3,
                    12 => 15,
                    13 => 6,
                    _ => return self.v4c([0.0; 4]),
                };
                self.io_var(SC_INPUT, Some(loc), None, t)
            }
        };
        self.inputs.push((n, v));
        self.load(t, v)
    }

    fn output(&mut self, loc: u32, builtin: Option<u32>, kat: u32, v: u32) {
        if self.o.kat {
            self.kat_write(kat, v);
            return;
        }
        let var = match self.outputs.iter().find(|x| x.0 == kat) {
            Some(&(_, v)) => v,
            None => {
                let t = if builtin == Some(B_FRAG_DEPTH) {
                    self.f
                } else {
                    self.v4
                };
                let v = self.io_var(SC_OUTPUT, builtin.is_none().then_some(loc), builtin, t);
                self.outputs.push((kat, v));
                v
            }
        };
        if builtin == Some(B_FRAG_DEPTH) {
            let z = self.comp(v, 2);
            self.store(var, z);
        } else {
            self.store(var, v);
        }
    }

    fn const_block(&mut self, binding: u32, len: u32) -> u32 {
        if let Some(c) = self.consts {
            return c;
        }
        let t = self.v4;
        let arr = self.m.t_array(t, len.max(1));
        self.m.deco(arr, D_ARRAY_STRIDE, &[16]);
        let st = self.m.t_struct_unique(&[arr]);
        self.m.deco(st, D_BLOCK, &[]);
        self.m.member_deco(st, 0, D_OFFSET, &[0]);
        let pt = self.m.t_ptr(SC_UNIFORM, st);
        let v = self.m.global(pt, SC_UNIFORM);
        self.m.deco(v, D_SET, &[0]);
        self.m.deco(v, D_BINDING, &[binding]);
        self.interface.push(v);
        self.consts = Some(v);
        v
    }

    fn const_load(&mut self, block: u32, index: u32) -> u32 {
        let pt = self.m.t_ptr(SC_UNIFORM, self.v4);
        let z = self.cu(0);
        let p = self.e(op::ACCESS_CHAIN, pt, &[block, z, index]);
        let t = self.v4;
        self.load(t, p)
    }

    fn sel(&mut self, c: u32, a: u32, b: u32) -> u32 {
        let f = self.f;
        self.e(op::SELECT, f, &[c, a, b])
    }

    fn cmp(&mut self, opc: u16, a: u32, b: u32) -> u32 {
        let t = self.b;
        self.e(opc, t, &[a, b])
    }

    /// Per component: `f(a.c, b.c)`.
    fn map2(&mut self, a: u32, b: u32, f: impl Fn(&mut T, u32, u32) -> u32) -> u32 {
        let mut r = [0; 4];
        for (c, x) in r.iter_mut().enumerate() {
            let p = self.comp(a, c as u32);
            let q = self.comp(b, c as u32);
            *x = f(self, p, q);
        }
        self.vec4(r)
    }

    fn map1(&mut self, a: u32, f: impl Fn(&mut T, u32) -> u32) -> u32 {
        let mut r = [0; 4];
        for (c, x) in r.iter_mut().enumerate() {
            let p = self.comp(a, c as u32);
            *x = f(self, p);
        }
        self.vec4(r)
    }

    fn set_on(&mut self, opc: u16, a: u32, b: u32) -> u32 {
        self.map2(a, b, |t, p, q| {
            let c = t.cmp(opc, p, q);
            let one = t.cf(1.0);
            let zero = t.cf(0.0);
            t.sel(c, one, zero)
        })
    }

    fn fadd(&mut self, a: u32, b: u32) -> u32 {
        let t = self.f;
        self.e(op::F_ADD, t, &[a, b])
    }

    fn fmul(&mut self, a: u32, b: u32) -> u32 {
        let t = self.f;
        self.e(op::F_MUL, t, &[a, b])
    }

    /// A product under the unit's rule: in a vertex program 0 times
    /// anything (infinity and NaN included) is +0.
    fn mulz(&mut self, a: u32, b: u32) -> u32 {
        let m = self.fmul(a, b);
        if self.unit != Unit::Vertex {
            return m;
        }
        let zero = self.cf(0.0);
        let za = self.cmp(op::F_ORD_EQUAL, a, zero);
        let zb = self.cmp(op::F_ORD_EQUAL, b, zero);
        let bt = self.b;
        let z = self.e(op::LOGICAL_OR, bt, &[za, zb]);
        self.sel(z, zero, m)
    }

    fn vmul(&mut self, a: u32, b: u32) -> u32 {
        if self.unit != Unit::Vertex {
            let t = self.v4;
            return self.e(op::F_MUL, t, &[a, b]);
        }
        self.map2(a, b, |t, p, q| t.mulz(p, q))
    }

    /// The dot product of the first `n` components, summed in order.
    fn dot(&mut self, a: u32, b: u32, n: u32, plus_w: bool) -> u32 {
        let mut s = 0;
        for c in 0..n {
            let p = self.comp(a, c);
            let q = self.comp(b, c);
            let m = self.mulz(p, q);
            s = if c == 0 { m } else { self.fadd(s, m) };
        }
        if plus_w {
            let w = self.comp(b, 3);
            s = self.fadd(s, w);
        }
        s
    }

    fn floor(&mut self, x: u32) -> u32 {
        let f = self.f;
        self.ext(f, glsl::FLOOR, &[x])
    }

    fn fabs(&mut self, x: u32) -> u32 {
        let f = self.f;
        self.ext(f, glsl::F_ABS, &[x])
    }

    fn exp2(&mut self, x: u32) -> u32 {
        let f = self.f;
        self.ext(f, glsl::EXP2, &[x])
    }

    /// log2 of |x|.
    fn log2_abs(&mut self, x: u32) -> u32 {
        let a = self.fabs(x);
        let f = self.f;
        self.ext(f, glsl::LOG2, &[a])
    }

    fn rcp(&mut self, x: u32) -> u32 {
        let one = self.cf(1.0);
        let f = self.f;
        self.e(op::F_DIV, f, &[one, x])
    }

    /// 1 / sqrt(|x|).
    fn rsq_abs(&mut self, x: u32) -> u32 {
        let a = self.fabs(x);
        let f = self.f;
        let s = self.ext(f, glsl::SQRT, &[a]);
        self.rcp(s)
    }

    /// Clamped to [0, 1]; NaN gives 0.
    fn sat1(&mut self, x: u32) -> u32 {
        let zero = self.cf(0.0);
        let one = self.cf(1.0);
        let gt = self.cmp(op::F_ORD_GREATER_THAN, x, zero);
        let lt = self.cmp(op::F_ORD_LESS_THAN, x, one);
        let a = self.sel(lt, x, one);
        self.sel(gt, a, zero)
    }

    /// LIT on (x, y, w) of `s`.
    fn lit(&mut self, s: u32) -> u32 {
        let x = self.comp(s, 0);
        let y = self.comp(s, 1);
        let w = self.comp(s, 3);
        let zero = self.cf(0.0);
        let one = self.cf(1.0);
        let f = self.f;
        let lim = self.cf(127.996_09);
        let nlim = self.cf(-127.996_09);
        let wc = self.ext(f, glsl::N_CLAMP, &[w, nlim, lim]);
        let xm = self.ext(f, glsl::N_MAX, &[x, zero]);
        let ym = self.ext(f, glsl::N_MAX, &[y, zero]);
        let l = self.ext(f, glsl::LOG2, &[ym]);
        let p = self.mulz(wc, l);
        let pw = self.exp2(p);
        let pos = self.cmp(op::F_ORD_GREATER_THAN, x, zero);
        let z = self.sel(pos, pw, zero);
        self.vec4([one, xm, z, one])
    }

    /// The value rounded to fp16 (nearest even; overflow to infinity;
    /// fp16 subnormals kept), as an f32.
    fn quant_h(&mut self, x: u32) -> u32 {
        let (u, b, f) = (self.u, self.b, self.f);
        let bits = self.e(op::BITCAST, u, &[x]);
        let sm = self.cu(0x8000_0000);
        let am = self.cu(0x7fff_ffff);
        let s = self.e(op::BITWISE_AND, u, &[bits, sm]);
        let a = self.e(op::BITWISE_AND, u, &[bits, am]);
        let c13 = self.cu(13);
        let one = self.cu(1);
        let lsb0 = self.e(op::SHIFT_RIGHT_LOGICAL, u, &[a, c13]);
        let lsb = self.e(op::BITWISE_AND, u, &[lsb0, one]);
        let k = self.cu(0xfff);
        let r0 = self.e(op::I_ADD, u, &[a, k]);
        let r1 = self.e(op::I_ADD, u, &[r0, lsb]);
        let lowm = self.cu(!0x1fff);
        let norm = self.e(op::BITWISE_AND, u, &[r1, lowm]);
        let af = self.e(op::BITCAST, f, &[a]);
        let scale = self.cf(16_777_216.0);
        let unscale = self.cf(1.0 / 16_777_216.0);
        let sc = self.fmul(af, scale);
        let rn = self.ext(f, glsl::ROUND_EVEN, &[sc]);
        let sub = self.fmul(rn, unscale);
        let subb = self.e(op::BITCAST, u, &[sub]);
        let tiny = self.cu(0x3880_0000);
        let is_sub = self.e(op::U_LESS_THAN, b, &[a, tiny]);
        let m0 = self.e(op::SELECT, u, &[is_sub, subb, norm]);
        let big = self.cu(0x477f_f000);
        let inf = self.cu(0x7f80_0000);
        let is_big = self.e(op::U_GREATER_THAN_EQUAL, b, &[a, big]);
        let m1 = self.e(op::SELECT, u, &[is_big, inf, m0]);
        let is_nan = self.e(op::U_GREATER_THAN, b, &[a, inf]);
        let m2 = self.e(op::SELECT, u, &[is_nan, a, m1]);
        let r = self.e(op::BITWISE_OR, u, &[m2, s]);
        self.e(op::BITCAST, f, &[r])
    }

    /// fp16 bits (low 16) of a value already rounded by [`T::quant_h`].
    fn h_bits_of(&mut self, q: u32) -> u32 {
        let (u, b) = (self.u, self.b);
        let bits = self.e(op::BITCAST, u, &[q]);
        let c16 = self.cu(16);
        let c13 = self.cu(13);
        let sm = self.cu(0x8000_0000);
        let am = self.cu(0x7fff_ffff);
        let s0 = self.e(op::BITWISE_AND, u, &[bits, sm]);
        let s = self.e(op::SHIFT_RIGHT_LOGICAL, u, &[s0, c16]);
        let a = self.e(op::BITWISE_AND, u, &[bits, am]);
        let bias = self.cu(0x3800_0000);
        let n0 = self.e(op::I_SUB, u, &[a, bias]);
        let norm = self.e(op::SHIFT_RIGHT_LOGICAL, u, &[n0, c13]);
        let f = self.f;
        let af = self.e(op::BITCAST, f, &[a]);
        let scale = self.cf(16_777_216.0);
        let sc = self.fmul(af, scale);
        let sub = self.e(op::CONVERT_F_TO_U, u, &[sc]);
        let tiny = self.cu(0x3880_0000);
        let is_sub = self.e(op::U_LESS_THAN, b, &[a, tiny]);
        let m0 = self.e(op::SELECT, u, &[is_sub, sub, norm]);
        let inf = self.cu(0x7f80_0000);
        let is_special = self.e(op::U_GREATER_THAN_EQUAL, b, &[a, inf]);
        let man = self.cu(0x007f_ffff);
        let am0 = self.e(op::BITWISE_AND, u, &[a, man]);
        let am1 = self.e(op::SHIFT_RIGHT_LOGICAL, u, &[am0, c13]);
        let nz = self.cu(0);
        let has = self.e(op::I_NOT_EQUAL, b, &[am0, nz]);
        let quiet = self.cu(0x200);
        let am2 = self.e(op::BITWISE_OR, u, &[am1, quiet]);
        let am3 = self.e(op::SELECT, u, &[has, am2, nz]);
        let e31 = self.cu(0x7c00);
        let sp = self.e(op::BITWISE_OR, u, &[e31, am3]);
        let m1 = self.e(op::SELECT, u, &[is_special, sp, m0]);
        self.e(op::BITWISE_OR, u, &[m1, s])
    }

    /// The f32 value of fp16 bits (low 16 of `h`).
    fn h_value(&mut self, h: u32) -> u32 {
        let (u, b, f) = (self.u, self.b, self.f);
        let c10 = self.cu(10);
        let c13 = self.cu(13);
        let c16 = self.cu(16);
        let m5 = self.cu(31);
        let m10 = self.cu(0x3ff);
        let e0 = self.e(op::SHIFT_RIGHT_LOGICAL, u, &[h, c10]);
        let e = self.e(op::BITWISE_AND, u, &[e0, m5]);
        let man = self.e(op::BITWISE_AND, u, &[h, m10]);
        let sm = self.cu(0x8000);
        let s0 = self.e(op::BITWISE_AND, u, &[h, sm]);
        let s = self.e(op::SHIFT_LEFT_LOGICAL, u, &[s0, c16]);
        let mf = self.e(op::CONVERT_U_TO_F, f, &[man]);
        let unscale = self.cf(1.0 / 16_777_216.0);
        let subf = self.fmul(mf, unscale);
        let subb = self.e(op::BITCAST, u, &[subf]);
        let k = self.cu(112);
        let e2 = self.e(op::I_ADD, u, &[e, k]);
        let c23 = self.cu(23);
        let eb = self.e(op::SHIFT_LEFT_LOGICAL, u, &[e2, c23]);
        let mb = self.e(op::SHIFT_LEFT_LOGICAL, u, &[man, c13]);
        let norm = self.e(op::BITWISE_OR, u, &[eb, mb]);
        let spe = self.cu(0x7f80_0000);
        let spec = self.e(op::BITWISE_OR, u, &[spe, mb]);
        let z = self.cu(0);
        let is_sub = self.e(op::I_EQUAL, b, &[e, z]);
        let is_spec = self.e(op::I_EQUAL, b, &[e, m5]);
        let r0 = self.e(op::SELECT, u, &[is_sub, subb, norm]);
        let r1 = self.e(op::SELECT, u, &[is_spec, spec, r0]);
        let r = self.e(op::BITWISE_OR, u, &[r1, s]);
        self.e(op::BITCAST, f, &[r])
    }

    /// Fixed point s1.10: clamped to [-2, 2 - 2^-10], to the nearest
    /// multiple of 2^-10.
    fn quant_x(&mut self, x: u32) -> u32 {
        let f = self.f;
        let lo = self.cf(-2.0);
        let hi = self.cf(2.0 - 1.0 / 1024.0);
        let c = self.ext(f, glsl::N_CLAMP, &[x, lo, hi]);
        let k = self.cf(1024.0);
        let ik = self.cf(1.0 / 1024.0);
        let s = self.fmul(c, k);
        let r = self.ext(f, glsl::ROUND_EVEN, &[s]);
        self.fmul(r, ik)
    }

    /// The four condition tests of `cond` on register `n`, swizzled.
    fn cond_test(&mut self, n: usize, cond: u8, swz: [u8; 4]) -> [u32; 4] {
        if cond == 7 {
            let t = self.m.c_bool(true);
            return [t; 4];
        }
        if cond == 0 {
            let f = self.m.c_bool(false);
            return [f; 4];
        }
        let var = self.cc_var(n);
        let t = self.v4;
        let v = self.load(t, var);
        let zero = self.cf(0.0);
        let mut r = [0; 4];
        for (c, x) in r.iter_mut().enumerate() {
            let p = self.comp(v, u32::from(swz[c]));
            let opc = match cond {
                1 => op::F_ORD_LESS_THAN,
                2 => op::F_ORD_EQUAL,
                3 => op::F_ORD_LESS_THAN_EQUAL,
                4 => op::F_ORD_GREATER_THAN,
                5 => op::F_UNORD_NOT_EQUAL,
                _ => op::F_ORD_GREATER_THAN_EQUAL,
            };
            *x = self.cmp(opc, p, zero);
        }
        r
    }

    fn any(&mut self, c: [u32; 4]) -> u32 {
        let b = self.b;
        let a = self.e(op::LOGICAL_OR, b, &[c[0], c[1]]);
        let d = self.e(op::LOGICAL_OR, b, &[c[2], c[3]]);
        self.e(op::LOGICAL_OR, b, &[a, d])
    }

    /// `var` = `val` where `mask` and the condition hold.
    fn write_masked(&mut self, var: u32, val: u32, mask: u8, cond: Option<[u32; 4]>) {
        if mask == 0 {
            return;
        }
        if mask == 15 && cond.is_none() {
            self.store(var, val);
            return;
        }
        let t = self.v4;
        let old = self.load(t, var);
        let mut r = [0; 4];
        for (c, x) in r.iter_mut().enumerate() {
            let o = self.comp(old, c as u32);
            if mask & (1 << c) == 0 {
                *x = o;
                continue;
            }
            let n = self.comp(val, c as u32);
            *x = match cond {
                Some(cc) => self.sel(cc[c], n, o),
                None => n,
            };
        }
        let v = self.vec4(r);
        self.store(var, v);
    }

    fn label(&mut self, l: u32) {
        self.m.emit_void(op::LABEL, &[l]);
    }

    fn finish(mut self, body_start: usize, entry: u32) -> Vec<u32> {
        let vars = core::mem::take(&mut self.vars);
        self.m.body.splice(body_start..body_start, vars);
        self.m.emit_void(op::RETURN, &[]);
        self.m.emit_void(op::FUNCTION_END, &[]);
        let model = match (self.o.kat, self.unit) {
            (true, _) => 5,
            (false, Unit::Vertex) => 0,
            (false, Unit::Fragment) => 4,
        };
        self.m.caps.extend([0x0002_0011, 1]);
        let mut imp = vec![self.glsl];
        imp.extend(str_words("GLSL.std.450"));
        inst(&mut self.m.head, op::EXT_INST_IMPORT, &imp);
        inst(&mut self.m.head, op::MEMORY_MODEL, &[0, 1]);
        let mut ep = vec![model, self.main_fn];
        ep.extend(str_words("main"));
        ep.extend(&self.interface);
        inst(&mut self.m.head, op::ENTRY_POINT, &ep);
        if self.o.kat {
            inst(&mut self.m.modes, op::EXECUTION_MODE, &[entry, 17, 1, 1, 1]);
        } else if self.unit == Unit::Fragment {
            inst(&mut self.m.modes, op::EXECUTION_MODE, &[entry, 7]);
            if self.o.fp_depth {
                inst(&mut self.m.modes, op::EXECUTION_MODE, &[entry, 12]);
            }
        }
        self.m.finish()
    }

    fn begin(&mut self) -> usize {
        let void = self.m.t_void();
        let fnt = self.m.t_fn(void);
        let f = self.main_fn;
        inst(&mut self.m.body, op::FUNCTION, &[void, f, 0, fnt]);
        let l = self.m.id();
        self.label(l);
        self.m.body.len()
    }
}

/// Scalar ops' and vector ops' results before the write.
fn vp_src(t: &mut T, s: &vp::Src) -> u32 {
    let v = match s.file {
        vp::FILE_TEMP => {
            let r = t.reg(u32::from(s.index));
            let ty = t.v4;
            t.load(ty, r)
        }
        vp::FILE_INPUT => t.vp_input(u32::from(s.index)),
        vp::FILE_CONST => {
            let blk = t.const_block(0, vp::CONSTANTS);
            let base = t.cu(u32::from(s.index));
            let idx = if s.rel {
                let a = t.areg_var(s.areg as usize);
                let ty = t.v4i;
                let av = t.load(ty, a);
                let i = t.i;
                let ac = t.e(op::COMPOSITE_EXTRACT, i, &[av, u32::from(s.acomp)]);
                let u = t.u;
                let au = t.e(op::BITCAST, u, &[ac]);
                let sum = t.e(op::I_ADD, u, &[au, base]);
                let hi = t.cu(vp::CONSTANTS - 1);
                let b = t.b;
                let lt = t.e(op::U_LESS_THAN_EQUAL, b, &[sum, hi]);
                t.e(op::SELECT, u, &[lt, sum, hi])
            } else {
                base
            };
            t.const_load(blk, idx)
        }
        _ => t.v4c([0.0; 4]),
    };
    let mut v = t.shuffle(v, s.swz);
    if s.abs {
        let ty = t.v4;
        v = t.ext(ty, glsl::F_ABS, &[v]);
    }
    if s.neg {
        let ty = t.v4;
        v = t.e(op::F_NEGATE, ty, &[v]);
    }
    v
}

fn vp_write(t: &mut T, i: &vp::Inst, d: &vp::Dst, val: u32) {
    let val = if i.sat {
        t.map1(val, |t, x| t.sat1(x))
    } else {
        val
    };
    let cond = i
        .cc_test
        .then(|| t.cond_test(i.cc_reg as usize, i.cond, i.cc_swz));
    if let Some(r) = d.temp {
        let var = t.reg(u32::from(r));
        t.write_masked(var, val, d.mask, cond);
    }
    if let Some(o) = d.out {
        let var = t.reg(1000 + u32::from(o));
        t.write_masked(var, val, d.mask, cond);
    }
    if i.cc_update {
        let var = t.cc_var(i.cc_reg as usize);
        t.write_masked(var, val, d.mask, cond);
    }
}

fn vp_vec(t: &mut T, i: &vp::Inst, pc: usize) -> Result<(), Error> {
    let s: Vec<u32> = (0..3)
        .map(|k| {
            if vp::vec_slots(i.vec_op) & (1 << k) != 0 {
                vp_src(t, &i.src[k])
            } else {
                0
            }
        })
        .collect();
    let (a, b, c) = (s[0], s[1], s[2]);
    let ty = t.v4;
    let r = match i.vec_op {
        vp::VEC_NOP => return Ok(()),
        vp::VEC_MOV => a,
        vp::VEC_MUL => t.vmul(a, b),
        vp::VEC_ADD => t.e(op::F_ADD, ty, &[a, c]),
        vp::VEC_MAD => {
            let m = t.vmul(a, b);
            t.e(op::F_ADD, ty, &[m, c])
        }
        vp::VEC_DP3 => {
            let d = t.dot(a, b, 3, false);
            t.splat(d)
        }
        vp::VEC_DPH => {
            let d = t.dot(a, b, 3, true);
            t.splat(d)
        }
        vp::VEC_DP4 => {
            let d = t.dot(a, b, 4, false);
            t.splat(d)
        }
        vp::VEC_DST => {
            let one = t.cf(1.0);
            let ay = t.comp(a, 1);
            let by = t.comp(b, 1);
            let y = t.mulz(ay, by);
            let z = t.comp(a, 2);
            let w = t.comp(b, 3);
            t.vec4([one, y, z, w])
        }
        vp::VEC_MIN => t.ext(ty, glsl::N_MIN, &[a, b]),
        vp::VEC_MAX => t.ext(ty, glsl::N_MAX, &[a, b]),
        vp::VEC_SLT => t.set_on(op::F_ORD_LESS_THAN, a, b),
        vp::VEC_SGE => t.set_on(op::F_ORD_GREATER_THAN_EQUAL, a, b),
        vp::VEC_SEQ => t.set_on(op::F_ORD_EQUAL, a, b),
        vp::VEC_SGT => t.set_on(op::F_ORD_GREATER_THAN, a, b),
        vp::VEC_SLE => t.set_on(op::F_ORD_LESS_THAN_EQUAL, a, b),
        vp::VEC_SNE => t.set_on(op::F_UNORD_NOT_EQUAL, a, b),
        vp::VEC_SFL => t.v4c([0.0; 4]),
        vp::VEC_STR => t.v4c([1.0; 4]),
        vp::VEC_FRC => {
            let fl = t.ext(ty, glsl::FLOOR, &[a]);
            t.e(op::F_SUB, ty, &[a, fl])
        }
        vp::VEC_FLR => t.ext(ty, glsl::FLOOR, &[a]),
        vp::VEC_SSG => t.map1(a, |t, x| {
            let zero = t.cf(0.0);
            let one = t.cf(1.0);
            let m1 = t.cf(-1.0);
            let gt = t.cmp(op::F_ORD_GREATER_THAN, x, zero);
            let lt = t.cmp(op::F_ORD_LESS_THAN, x, zero);
            let n = t.sel(lt, m1, zero);
            t.sel(gt, one, n)
        }),
        vp::VEC_ARL | vp::VEC_ARR => {
            let fl = if i.vec_op == vp::VEC_ARL {
                t.ext(ty, glsl::FLOOR, &[a])
            } else {
                t.ext(ty, glsl::ROUND_EVEN, &[a])
            };
            let vi = t.v4i;
            let iv = t.e(op::CONVERT_F_TO_S, vi, &[fl]);
            let n = i.vec.temp.unwrap_or(0) as usize & 1;
            let var = t.areg_var(n);
            let old = t.load(vi, var);
            let it = t.i;
            let mut r = [0; 4];
            for (k, x) in r.iter_mut().enumerate() {
                let src = if i.vec.mask & (1 << k) != 0 { iv } else { old };
                *x = t.e(op::COMPOSITE_EXTRACT, it, &[src, k as u32]);
            }
            let v = t.e(op::COMPOSITE_CONSTRUCT, vi, &r);
            t.store(var, v);
            return Ok(());
        }
        vp::VEC_ARA => return Err(unsupported(Unit::Vertex, pc, "ARA")),
        _ => return Err(unsupported(Unit::Vertex, pc, "TXL")),
    };
    let d = i.vec;
    vp_write(t, i, &d, r);
    Ok(())
}

fn vp_sca(t: &mut T, i: &vp::Inst, pc: usize) -> Result<(), Error> {
    if i.sca_op == vp::SCA_NOP || vp::is_branch(i.sca_op) || i.sca_op == vp::SCA_RET {
        return Ok(());
    }
    if matches!(i.sca_op, vp::SCA_PUSHA | vp::SCA_POPA) {
        return Err(unsupported(
            Unit::Vertex,
            pc,
            vp::SCA_OPS[i.sca_op as usize],
        ));
    }
    let s = vp_src(t, &i.src[2]);
    let x = t.comp(s, 0);
    let r = match i.sca_op {
        vp::SCA_MOV => t.splat(x),
        vp::SCA_RCP => {
            let r = t.rcp(x);
            t.splat(r)
        }
        vp::SCA_RCC => {
            let r = t.rcp(x);
            let a = t.fabs(r);
            let lo = t.cf(f32::from_bits(0x1f80_0000));
            let hi = t.cf(f32::from_bits(0x5f80_0000));
            let f = t.f;
            let c = t.ext(f, glsl::N_CLAMP, &[a, lo, hi]);
            let neg = t.e(op::F_NEGATE, f, &[c]);
            let zero = t.cf(0.0);
            let lt = t.cmp(op::F_ORD_LESS_THAN, r, zero);
            let v = t.sel(lt, neg, c);
            t.splat(v)
        }
        vp::SCA_RSQ => {
            let r = t.rsq_abs(x);
            t.splat(r)
        }
        vp::SCA_EX2 => {
            let r = t.exp2(x);
            t.splat(r)
        }
        vp::SCA_LG2 => {
            let r = t.log2_abs(x);
            t.splat(r)
        }
        vp::SCA_EXP => {
            let fl = t.floor(x);
            let a = t.exp2(fl);
            let f = t.f;
            let b = t.e(op::F_SUB, f, &[x, fl]);
            let c = t.exp2(x);
            let one = t.cf(1.0);
            t.vec4([a, b, c, one])
        }
        vp::SCA_LOG => {
            let l = t.log2_abs(x);
            let e = t.floor(l);
            let p = t.exp2(e);
            let ax = t.fabs(x);
            let f = t.f;
            let m = t.e(op::F_DIV, f, &[ax, p]);
            let one = t.cf(1.0);
            t.vec4([e, m, l, one])
        }
        vp::SCA_LIT => t.lit(s),
        vp::SCA_SIN => {
            let f = t.f;
            let r = t.ext(f, glsl::SIN, &[x]);
            t.splat(r)
        }
        vp::SCA_COS => {
            let f = t.f;
            let r = t.ext(f, glsl::COS, &[x]);
            t.splat(r)
        }
        _ => return Err(unsupported(Unit::Vertex, pc, "scalar op")),
    };
    let d = i.sca;
    vp_write(t, i, &d, r);
    Ok(())
}

fn vp_inst(t: &mut T, i: &vp::Inst, pc: usize) -> Result<(), Error> {
    if i.vec_op == vp::VEC_TXL {
        return Err(unsupported(Unit::Vertex, pc, "TXL"));
    }
    if i.sca_op == vp::SCA_BRB {
        return Err(unsupported(Unit::Vertex, pc, "BRB"));
    }
    vp_vec(t, i, pc)?;
    vp_sca(t, i, pc)
}

fn vp_outputs(t: &mut T, p: &vp::Program) {
    let mut outs: Vec<u8> = p
        .insts
        .iter()
        .flat_map(|i| [i.vec.out, i.sca.out])
        .flatten()
        .collect();
    outs.sort_unstable();
    outs.dedup();
    for o in outs {
        let var = t.reg(1000 + u32::from(o));
        let ty = t.v4;
        let v = t.load(ty, var);
        let o = u32::from(o);
        t.output(o, (o == 0).then_some(B_POSITION), KAT_OUT + o, v);
    }
}

/// Translates a vertex program.
pub fn translate_vp(p: &vp::Program, o: &Options) -> Result<Vec<u32>, Error> {
    let mut t = T::new(o, Unit::Vertex);
    let entry = t.main_fn;
    let start = t.begin();
    let n = p.insts.len();
    let end = p.insts.iter().position(|i| i.last).map_or(n, |k| k + 1);
    let branches = p.insts[..end]
        .iter()
        .any(|i| vp::is_branch(i.sca_op) || i.sca_op == vp::SCA_RET);
    if !branches {
        for (pc, i) in p.insts[..end].iter().enumerate() {
            vp_inst(&mut t, i, pc)?;
        }
    } else {
        vp_dispatch(&mut t, p, n)?;
    }
    vp_outputs(&mut t, p);
    Ok(t.finish(start, entry))
}

const STACK: u32 = 8;

fn vp_dispatch(t: &mut T, p: &vp::Program, end: usize) -> Result<(), Error> {
    let u = t.u;
    let z = t.cu(0);
    let pc = t.local(u, z);
    let sp = t.local(u, z);
    let arr = t.m.t_array(u, STACK);
    let za = t.m.c_null(arr);
    let stack = t.local(arr, za);
    let (h, body, merge, cont, sw_merge) = (t.m.id(), t.m.id(), t.m.id(), t.m.id(), t.m.id());
    t.m.emit_void(op::BRANCH, &[h]);
    t.label(h);
    t.m.emit_void(op::LOOP_MERGE, &[merge, cont, 0]);
    t.m.emit_void(op::BRANCH, &[body]);
    t.label(body);
    let pcv = t.load(u, pc);
    let labels: Vec<u32> = (0..end).map(|_| t.m.id()).collect();
    t.m.emit_void(op::SELECTION_MERGE, &[sw_merge, 0]);
    let dflt = t.m.id();
    let mut sw = vec![pcv, dflt];
    for (k, l) in labels.iter().enumerate() {
        sw.extend([k as u32, *l]);
    }
    t.m.emit_void(op::SWITCH, &sw);
    for (k, i) in p.insts[..end].iter().enumerate() {
        t.label(labels[k]);
        vp_inst(t, i, k)?;
        let fall = if i.last { end as u32 } else { k as u32 + 1 };
        let fall_c = t.cu(fall);
        let next = match i.sca_op {
            vp::SCA_BRI | vp::SCA_CAL => {
                let c = t.cond_test(i.cc_reg as usize, i.cond, i.cc_swz);
                let take = t.any(c);
                let tgt = t.cu(u32::from(i.target).wrapping_sub(t.o.vp_base_slot));
                if i.sca_op == vp::SCA_CAL {
                    let spv = t.load(u, sp);
                    let lim = t.cu(STACK - 1);
                    let b = t.b;
                    let ok = t.e(op::U_LESS_THAN_EQUAL, b, &[spv, lim]);
                    let push = t.e(op::LOGICAL_AND, b, &[take, ok]);
                    let pt = t.m.t_ptr(SC_FUNCTION, u);
                    let depth = t.cu(STACK);
                    let slot = t.e(op::U_MOD, u, &[spv, depth]);
                    let ptr = t.e(op::ACCESS_CHAIN, pt, &[stack, slot]);
                    let old = t.load(u, ptr);
                    let nv = t.e(op::SELECT, u, &[push, fall_c, old]);
                    t.store(ptr, nv);
                    let one = t.cu(1);
                    let inc = t.e(op::I_ADD, u, &[spv, one]);
                    let nsp = t.e(op::SELECT, u, &[push, inc, spv]);
                    t.store(sp, nsp);
                }
                t.e(op::SELECT, u, &[take, tgt, fall_c])
            }
            vp::SCA_RET => {
                let c = t.cond_test(i.cc_reg as usize, i.cond, i.cc_swz);
                let take = t.any(c);
                let spv = t.load(u, sp);
                let b = t.b;
                let zero = t.cu(0);
                let empty = t.e(op::I_EQUAL, b, &[spv, zero]);
                let one = t.cu(1);
                let dec = t.e(op::I_SUB, u, &[spv, one]);
                let pt = t.m.t_ptr(SC_FUNCTION, u);
                let depth = t.cu(STACK);
                let slot = t.e(op::U_MOD, u, &[dec, depth]);
                let ptr = t.e(op::ACCESS_CHAIN, pt, &[stack, slot]);
                let ret = t.load(u, ptr);
                let endc = t.cu(end as u32);
                let dest = t.e(op::SELECT, u, &[empty, endc, ret]);
                let ne = t.e(op::LOGICAL_NOT, b, &[empty]);
                let popping = t.e(op::LOGICAL_AND, b, &[take, ne]);
                let nsp = t.e(op::SELECT, u, &[popping, dec, spv]);
                t.store(sp, nsp);
                t.e(op::SELECT, u, &[take, dest, fall_c])
            }
            _ => fall_c,
        };
        t.store(pc, next);
        t.m.emit_void(op::BRANCH, &[sw_merge]);
    }
    t.label(dflt);
    t.m.emit_void(op::BRANCH, &[merge]);
    t.label(sw_merge);
    t.m.emit_void(op::BRANCH, &[cont]);
    t.label(cont);
    t.m.emit_void(op::BRANCH, &[h]);
    t.label(merge);
    Ok(())
}

fn fp_src(t: &mut T, i: &fp::Inst, k: usize) -> u32 {
    let s = i.src[k];
    let v = match s.file {
        fp::FILE_TEMP if s.half => fp_read_h(t, u32::from(s.index)),
        fp::FILE_TEMP => {
            let r = t.reg(u32::from(s.index));
            let ty = t.v4;
            t.load(ty, r)
        }
        fp::FILE_INPUT => t.fp_input(u32::from(i.input)),
        fp::FILE_CONST => {
            let c = i.constant.unwrap_or_default();
            if t.o.fp_inline_constants {
                t.v4c(c.map(f32::from_bits))
            } else {
                let blk = t.const_block(1, 512);
                let idx = t.cu(i.constant_at / 4);
                t.const_load(blk, idx)
            }
        }
        _ => t.v4c([0.0; 4]),
    };
    let mut v = t.shuffle(v, s.swz);
    if s.abs {
        let ty = t.v4;
        v = t.ext(ty, glsl::F_ABS, &[v]);
    }
    if s.neg {
        let ty = t.v4;
        v = t.e(op::F_NEGATE, ty, &[v]);
    }
    v
}

/// H register `h`: the halves of R(h / 2).xy or .zw.
fn fp_read_h(t: &mut T, h: u32) -> u32 {
    let r = t.reg(h / 2);
    let ty = t.v4;
    let v = t.load(ty, r);
    let u = t.u;
    let mut out = [0; 4];
    for (c, x) in out.iter_mut().enumerate() {
        let word = t.comp(v, 2 * (h & 1) + (c as u32 >> 1));
        let w = t.e(op::BITCAST, u, &[word]);
        let sh = t.cu(16 * (c as u32 & 1));
        let s = t.e(op::SHIFT_RIGHT_LOGICAL, u, &[w, sh]);
        let m = t.cu(0xffff);
        let hb = t.e(op::BITWISE_AND, u, &[s, m]);
        *x = t.h_value(hb);
    }
    t.vec4(out)
}

fn fp_write_h(t: &mut T, h: u32, val: u32, mask: u8, cond: Option<[u32; 4]>) {
    let r = t.reg(h / 2);
    let ty = t.v4;
    let old = t.load(ty, r);
    let (u, f) = (t.u, t.f);
    let mut words = [0; 4];
    for (k, w) in words.iter_mut().enumerate() {
        *w = t.comp(old, k as u32);
    }
    for c in 0..4u32 {
        if mask & (1 << c) == 0 {
            continue;
        }
        let k = (2 * (h & 1) + (c >> 1)) as usize;
        let x = t.comp(val, c);
        let q = t.quant_h(x);
        let hb = t.h_bits_of(q);
        let sh = t.cu(16 * (c & 1));
        let ins = t.e(op::SHIFT_LEFT_LOGICAL, u, &[hb, sh]);
        let keep = t.cu(!(0xffff << (16 * (c & 1))));
        let ow = t.e(op::BITCAST, u, &[words[k]]);
        let kept = t.e(op::BITWISE_AND, u, &[ow, keep]);
        let nw = t.e(op::BITWISE_OR, u, &[kept, ins]);
        let nf = t.e(op::BITCAST, f, &[nw]);
        words[k] = match cond {
            Some(cc) => t.sel(cc[c as usize], nf, words[k]),
            None => nf,
        };
    }
    let v = t.vec4(words);
    t.store(r, v);
}

fn fp_tex(t: &mut T, i: &fp::Inst, pc: usize, a: u32, b: u32, c: u32) -> Result<u32, Error> {
    let unit = u32::from(i.tex_unit);
    let si = match t.samplers.iter().find(|s| s.0 == unit) {
        Some(&(_, v)) => v,
        None => {
            let f = t.f;
            let img = t.m.t_image([f, 1, 0, 0, 0, 1, 0]);
            let st = t.m.t_sampled_image(img);
            let pt = t.m.t_ptr(SC_UNIFORM_CONSTANT, st);
            let v = t.m.global(pt, SC_UNIFORM_CONSTANT);
            t.m.deco(v, D_SET, &[1]);
            t.m.deco(v, D_BINDING, &[unit]);
            t.interface.push(v);
            t.samplers.push((unit, v));
            v
        }
    };
    let f = t.f;
    let img = t.m.t_image([f, 1, 0, 0, 0, 1, 0]);
    let st = t.m.t_sampled_image(img);
    let s = t.load(st, si);
    let v2 = t.m.t_vec(f, 2);
    let mut coord = a;
    if i.op == fp::TXP {
        let w = t.comp(a, 3);
        let ty = t.v4;
        let wv = t.splat(w);
        coord = t.e(op::F_DIV, ty, &[a, wv]);
    }
    let xy = t.e(op::VECTOR_SHUFFLE, v2, &[coord, coord, 0, 1]);
    let ty = t.v4;
    let explicit = t.o.kat || !matches!(i.op, fp::TEX | fp::TXP | fp::TXB);
    let r = if explicit {
        match i.op {
            fp::TXD => {
                let dx = t.e(op::VECTOR_SHUFFLE, v2, &[b, b, 0, 1]);
                let dy = t.e(op::VECTOR_SHUFFLE, v2, &[c, c, 0, 1]);
                t.e(op::IMAGE_SAMPLE_EXPLICIT_LOD, ty, &[s, xy, 4, dx, dy])
            }
            _ => {
                let lod = if i.op == fp::TXL {
                    t.comp(a, 3)
                } else {
                    t.cf(0.0)
                };
                t.e(op::IMAGE_SAMPLE_EXPLICIT_LOD, ty, &[s, xy, 2, lod])
            }
        }
    } else if i.op == fp::TXB {
        let bias = t.comp(a, 3);
        t.e(op::IMAGE_SAMPLE_IMPLICIT_LOD, ty, &[s, xy, 1, bias])
    } else {
        t.e(op::IMAGE_SAMPLE_IMPLICIT_LOD, ty, &[s, xy])
    };
    let _ = pc;
    if i.bx2 {
        let two = t.v4c([2.0; 4]);
        let one = t.v4c([1.0; 4]);
        let m = t.e(op::F_MUL, ty, &[r, two]);
        return Ok(t.e(op::F_SUB, ty, &[m, one]));
    }
    Ok(r)
}

fn fp_inst(t: &mut T, i: &fp::Inst, pc: usize) -> Result<(), Error> {
    if i.flow {
        let name = fp::FLOW_OPS.get(i.op as usize).copied().unwrap_or("FLOW");
        return Err(unsupported(Unit::Fragment, pc, name));
    }
    if i.index_input {
        return Err(unsupported(Unit::Fragment, pc, "indexed input"));
    }
    let n = fp::nsrc(i.op);
    let s: Vec<u32> = (0..n).map(|k| fp_src(t, i, k)).collect();
    let g = |k: usize| s.get(k).copied().unwrap_or(0);
    let (a, b, c) = (g(0), g(1), g(2));
    let ty = t.v4;
    let f = t.f;
    let scalar = |t: &mut T, fun: &dyn Fn(&mut T, u32) -> u32| {
        let x = t.comp(a, 0);
        let r = fun(t, x);
        t.splat(r)
    };
    let r = match i.op {
        fp::NOP | fp::FENCT | fp::FENCB => return Ok(()),
        fp::MOV => a,
        fp::MUL => t.e(op::F_MUL, ty, &[a, b]),
        fp::ADD => t.e(op::F_ADD, ty, &[a, b]),
        fp::MAD => {
            let m = t.e(op::F_MUL, ty, &[a, b]);
            t.e(op::F_ADD, ty, &[m, c])
        }
        fp::DP3 => {
            let d = t.dot(a, b, 3, false);
            t.splat(d)
        }
        fp::DP4 => {
            let d = t.dot(a, b, 4, false);
            t.splat(d)
        }
        fp::DP2 => {
            let d = t.dot(a, b, 2, false);
            t.splat(d)
        }
        fp::DP2A => {
            let d = t.dot(a, b, 2, false);
            let z = t.comp(c, 2);
            let r = t.fadd(d, z);
            t.splat(r)
        }
        fp::DST => {
            let one = t.cf(1.0);
            let ay = t.comp(a, 1);
            let by = t.comp(b, 1);
            let y = t.fmul(ay, by);
            let z = t.comp(a, 2);
            let w = t.comp(b, 3);
            t.vec4([one, y, z, w])
        }
        fp::MIN => t.ext(ty, glsl::N_MIN, &[a, b]),
        fp::MAX => t.ext(ty, glsl::N_MAX, &[a, b]),
        fp::SLT => t.set_on(op::F_ORD_LESS_THAN, a, b),
        fp::SGE => t.set_on(op::F_ORD_GREATER_THAN_EQUAL, a, b),
        fp::SLE => t.set_on(op::F_ORD_LESS_THAN_EQUAL, a, b),
        fp::SGT => t.set_on(op::F_ORD_GREATER_THAN, a, b),
        fp::SNE => t.set_on(op::F_UNORD_NOT_EQUAL, a, b),
        fp::SEQ => t.set_on(op::F_ORD_EQUAL, a, b),
        fp::SFL => t.v4c([0.0; 4]),
        fp::STR => t.v4c([1.0; 4]),
        fp::FRC => {
            let fl = t.ext(ty, glsl::FLOOR, &[a]);
            t.e(op::F_SUB, ty, &[a, fl])
        }
        fp::FLR => t.ext(ty, glsl::FLOOR, &[a]),
        fp::KIL => {
            let cc = t.cond_test(0, i.cond, i.cc_swz);
            let any = t.any(cc);
            if t.o.kat {
                let one = t.v4c([1.0; 4]);
                let zero = t.v4c([0.0; 4]);
                let ty4 = t.v4;
                let k = match t.killed {
                    Some(k) => k,
                    None => {
                        let z = t.m.c_null(ty4);
                        let v = t.local(ty4, z);
                        t.killed = Some(v);
                        v
                    }
                };
                let old = t.load(ty4, k);
                let bt = t.b;
                let b4 = t.m.t_vec(bt, 4);
                let anyv = t.e(op::COMPOSITE_CONSTRUCT, b4, &[any, any, any, any]);
                let nv = t.e(op::SELECT, ty4, &[anyv, one, old]);
                let _ = zero;
                t.store(k, nv);
            } else {
                let (kill, cont) = (t.m.id(), t.m.id());
                t.m.emit_void(op::SELECTION_MERGE, &[cont, 0]);
                t.m.emit_void(op::BRANCH_CONDITIONAL, &[any, kill, cont]);
                t.label(kill);
                t.m.emit_void(op::KILL, &[]);
                t.label(cont);
            }
            return Ok(());
        }
        fp::TEX | fp::TXP | fp::TXL | fp::TXB | fp::TXD => fp_tex(t, i, pc, a, b, c)?,
        fp::DDX | fp::DDY => {
            if t.o.kat {
                t.v4c([0.0; 4])
            } else {
                t.e(if i.op == fp::DDX { 207 } else { 208 }, ty, &[a])
            }
        }
        fp::RCP => scalar(t, &|t, x| t.rcp(x)),
        fp::RSQ => scalar(t, &|t, x| t.rsq_abs(x)),
        fp::EX2 => scalar(t, &|t, x| t.exp2(x)),
        fp::LG2 => scalar(t, &|t, x| t.log2_abs(x)),
        fp::SIN => scalar(t, &|t, x| {
            let f = t.f;
            t.ext(f, glsl::SIN, &[x])
        }),
        fp::COS => scalar(t, &|t, x| {
            let f = t.f;
            t.ext(f, glsl::COS, &[x])
        }),
        fp::LIT => t.lit(a),
        fp::LRP => {
            let d = t.e(op::F_SUB, ty, &[b, c]);
            let m = t.e(op::F_MUL, ty, &[a, d]);
            t.e(op::F_ADD, ty, &[m, c])
        }
        fp::POW => {
            let x = t.comp(a, 0);
            let y = t.comp(b, 0);
            let l = t.log2_abs(x);
            let m = t.fmul(l, y);
            let r = t.exp2(m);
            t.splat(r)
        }
        fp::DIV => {
            let y = t.comp(b, 0);
            let yv = t.splat(y);
            t.e(op::F_DIV, ty, &[a, yv])
        }
        fp::DIVSQ => {
            let y = t.comp(b, 0);
            let r = t.rsq_abs(y);
            let rv = t.splat(r);
            t.e(op::F_MUL, ty, &[a, rv])
        }
        fp::NRM => {
            let d = t.dot(a, a, 3, false);
            let r = t.rsq_abs(d);
            let x = t.comp(a, 0);
            let y = t.comp(a, 1);
            let z = t.comp(a, 2);
            let nx = t.fmul(x, r);
            let ny = t.fmul(y, r);
            let nz = t.fmul(z, r);
            let one = t.cf(1.0);
            t.vec4([nx, ny, nz, one])
        }
        _ => {
            let name = fp::OPS.get(i.op as usize).copied().unwrap_or("?");
            return Err(unsupported(Unit::Fragment, pc, name));
        }
    };
    let _ = f;
    let mut r = r;
    let scale = [1.0, 2.0, 4.0, 8.0, 1.0, 0.5, 0.25, 0.125][i.scale as usize];
    if scale != 1.0 {
        let k = t.v4c([scale; 4]);
        r = t.e(op::F_MUL, ty, &[r, k]);
    }
    if i.sat {
        r = t.map1(r, |t, x| t.sat1(x));
    }
    match i.prec {
        1 => r = t.map1(r, |t, x| t.quant_h(x)),
        2 | 3 => r = t.map1(r, |t, x| t.quant_x(x)),
        _ => {}
    }
    let cond = (i.cond != 7).then(|| t.cond_test(0, i.cond, i.cc_swz));
    if let Some(d) = i.dst {
        if i.dst_half {
            fp_write_h(t, u32::from(d), r, i.mask, cond);
        } else {
            let var = t.reg(u32::from(d));
            t.write_masked(var, r, i.mask, cond);
        }
    }
    if i.cc_update {
        let var = t.cc_var(0);
        let rc = if i.dst_half {
            t.map1(r, |t, x| t.quant_h(x))
        } else {
            r
        };
        t.write_masked(var, rc, i.mask, cond);
    }
    Ok(())
}

/// Emits instructions `lo..hi` as structured code: IFE as a selection,
/// LOOP and REP as a loop running `loop_count` times, BRK as a break out of
/// the innermost loop (`loops` holds the merge blocks).
fn fp_range(
    t: &mut T,
    p: &fp::Program,
    lo: usize,
    hi: usize,
    loops: &mut Vec<u32>,
) -> Result<(), Error> {
    let mut pc = lo;
    while pc < hi {
        let i = &p.insts[pc];
        if !i.flow {
            fp_inst(t, i, pc)?;
            pc += 1;
            continue;
        }
        let bad = || Error::invalid(format!("fp instruction {pc}: flow targets out of order"));
        match i.op {
            fp::IFE => {
                let (e, d) = (i.else_target as usize, i.end_target as usize);
                if !(pc < e && e <= d && d <= hi) {
                    return Err(bad());
                }
                let c = t.cond_test(0, i.cond, i.cc_swz);
                let any = t.any(c);
                let (th, el, m) = (t.m.id(), t.m.id(), t.m.id());
                t.m.emit_void(op::SELECTION_MERGE, &[m, 0]);
                t.m.emit_void(op::BRANCH_CONDITIONAL, &[any, th, el]);
                t.label(th);
                fp_range(t, p, pc + 1, e, loops)?;
                t.m.emit_void(op::BRANCH, &[m]);
                t.label(el);
                fp_range(t, p, e, d, loops)?;
                t.m.emit_void(op::BRANCH, &[m]);
                t.label(m);
                pc = d;
            }
            fp::LOOP | fp::REP => {
                let d = i.end_target as usize;
                if !(pc < d && d <= hi) {
                    return Err(bad());
                }
                let u = t.u;
                let z = t.cu(0);
                let n = t.local(u, z);
                t.store(n, z);
                let count = t.cu(u32::from(i.loop_count));
                let (h, b, body, c, m) = (t.m.id(), t.m.id(), t.m.id(), t.m.id(), t.m.id());
                t.m.emit_void(op::BRANCH, &[h]);
                t.label(h);
                t.m.emit_void(op::LOOP_MERGE, &[m, c, 0]);
                t.m.emit_void(op::BRANCH, &[b]);
                t.label(b);
                let k = t.load(u, n);
                let bt = t.b;
                let more = t.e(op::U_LESS_THAN, bt, &[k, count]);
                t.m.emit_void(op::BRANCH_CONDITIONAL, &[more, body, m]);
                t.label(body);
                loops.push(m);
                fp_range(t, p, pc + 1, d, loops)?;
                loops.pop();
                t.m.emit_void(op::BRANCH, &[c]);
                t.label(c);
                let k = t.load(u, n);
                let one = t.cu(1);
                let k1 = t.e(op::I_ADD, u, &[k, one]);
                t.store(n, k1);
                t.m.emit_void(op::BRANCH, &[h]);
                t.label(m);
                pc = d;
            }
            fp::BRK => {
                let Some(&m) = loops.last() else {
                    return Err(Error::invalid(format!(
                        "fp instruction {pc}: BRK outside a loop"
                    )));
                };
                let c = t.cond_test(0, i.cond, i.cc_swz);
                let any = t.any(c);
                let next = t.m.id();
                t.m.emit_void(op::BRANCH_CONDITIONAL, &[any, m, next]);
                t.label(next);
                pc += 1;
            }
            _ => {
                let name = fp::FLOW_OPS.get(i.op as usize).copied().unwrap_or("FLOW");
                return Err(unsupported(Unit::Fragment, pc, name));
            }
        }
    }
    Ok(())
}

/// Translates a fragment program.
pub fn translate_fp(p: &fp::Program, o: &Options) -> Result<Vec<u32>, Error> {
    let mut t = T::new(o, Unit::Fragment);
    let entry = t.main_fn;
    let start = t.begin();
    fp_range(&mut t, p, 0, p.insts.len(), &mut Vec::new())?;
    let ty = t.v4;
    let colors = o.fp_colors.clamp(1, 4);
    for n in 0..colors {
        let v = if n == 0 && o.fp_color_h0 {
            fp_read_h(&mut t, 0)
        } else {
            let r = t.reg(if n == 0 { 0 } else { n + 1 });
            t.load(ty, r)
        };
        t.output(n, None, KAT_OUT + n, v);
    }
    if o.fp_depth {
        let r = t.reg(1);
        let v = t.load(ty, r);
        t.output(0, Some(B_FRAG_DEPTH), KAT_OUT + 4, v);
    }
    if o.kat
        && let Some(k) = t.killed
    {
        let v = t.load(ty, k);
        t.kat_write(KAT_KILLED, v);
    }
    Ok(t.finish(start, entry))
}
