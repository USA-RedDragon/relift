//! The vertex and fragment programs of a [`Config`], as SPIR-V (written
//! with relift-gpu-nv's module builder, the tree's one SPIR-V writer).
//!
//! What the programs read:
//! - binding 0: the register buffer ([`State::regs_words`]), read-only:
//!   matrices, lights, colours, the projection and the TEV registers are
//!   data there, never part of the key.
//! - binding 1 + n: texture map n, a combined image and sampler.
//! - vertex inputs: [`VERTEX_FLOATS`] floats a vertex, at the locations
//!   [`LOC_POS`] and on (the caller unpacks the guest's formats).
//!
//! The TEV runs in integer arithmetic as the hardware does: 8-bit inputs a,
//! b and c, the 11-bit signed d and registers, the lerp with c widened to
//! 9 bits, bias, scale, rounding and clamp (YAGCD; Dolphin's software
//! renderer is the behavioural oracle, its code is not used).
//!
//! [`State::regs_words`]: crate::State::regs_words

use relift_gpu_nv::spirv::{Module, glsl, inst, op, str_words};

use crate::config::{Channel, Combiner, Config, Stage, Unsupported};
use crate::state::{REGS_BP, REGS_KONST};

/// Floats a vertex takes in the vertex buffer the caller fills.
pub const VERTEX_FLOATS: usize = 32;
/// Location 0: the position (3 floats at float 0).
pub const LOC_POS: u32 = 0;
/// The float offset of each location's data in a vertex: position,
/// normal, colour 0, colour 1, texture coordinates 0 to 7, the position
/// matrix index.
pub const LOC_OFFSETS: [u32; 13] = [0, 3, 6, 10, 14, 16, 18, 20, 22, 24, 26, 28, 30];
/// The components of each location.
pub const LOC_SIZES: [u32; 13] = [3, 3, 4, 4, 2, 2, 2, 2, 2, 2, 2, 2, 1];

const CAP_SHADER: u32 = 1;
const STORAGE_BUFFER: u32 = 12;
const UNIFORM_CONSTANT: u32 = 0;
const INPUT: u32 = 1;
const OUTPUT: u32 = 3;
const DECO_BLOCK: u32 = 2;
const DECO_ARRAY_STRIDE: u32 = 6;
const DECO_BUILTIN: u32 = 11;
const DECO_NON_WRITABLE: u32 = 24;
const DECO_LOCATION: u32 = 30;
const DECO_BINDING: u32 = 33;
const DECO_SET: u32 = 34;
const DECO_OFFSET: u32 = 35;
const BUILTIN_POSITION: u32 = 0;
const BUILTIN_FRAG_COORD: u32 = 15;
const GLSL_EXP2: u32 = 29;
const GLSL_SQRT: u32 = 31;
const GLSL_NORMALIZE: u32 = 69;
const GLSL_FMAX: u32 = 40;
const GLSL_FCLAMP: u32 = 43;
const GLSL_FABS: u32 = 4;
const GLSL_SMIN: u32 = 39;
const GLSL_SMAX: u32 = 42;
const GLSL_FIND_UMSB: u32 = 75;
const OP_IMAGE: u16 = 100;
const OP_DPDX_COARSE: u16 = 213;
const OP_DPDY_COARSE: u16 = 214;
const CAP_DERIVATIVE_CONTROL: u32 = 51;
const OP_VECTOR_TIMES_SCALAR: u16 = 142;
const OP_DOT: u16 = 148;
/// `OpLogicalEqual`, which relift-gpu-nv's opcode list has no name for.
const OP_LOGICAL_EQUAL: u16 = 164;

/// The writer of one program.
struct G {
    m: Module,
    glsl: u32,
    f: u32,
    i: u32,
    u: u32,
    b: u32,
    v2: u32,
    v3: u32,
    v4: u32,
    regs: u32,
    p_u: u32,
    iface: Vec<u32>,
    /// The input variables made so far, by location: a location is
    /// declared once however often it is read.
    inputs: Vec<(u32, u32)>,
}

impl G {
    fn new() -> G {
        let mut m = Module::new();
        inst(&mut m.caps, op::CAPABILITY, &[CAP_SHADER]);
        let glsl = m.id();
        let mut a = vec![glsl];
        a.extend(str_words("GLSL.std.450"));
        inst(&mut m.ext, op::EXT_INST_IMPORT, &a);
        inst(&mut m.head, op::MEMORY_MODEL, &[0, 1]);
        let f = m.t_f32();
        let i = m.t_i32();
        let u = m.t_u32();
        let b = m.t_bool();
        let v2 = m.t_vec(f, 2);
        let v3 = m.t_vec(f, 3);
        let v4 = m.t_vec(f, 4);
        // The register buffer: struct { uint words[]; }, read-only.
        let arr = m.t_runtime_array(u);
        m.deco(arr, DECO_ARRAY_STRIDE, &[4]);
        let st = m.t_struct_unique(&[arr]);
        m.deco(st, DECO_BLOCK, &[]);
        m.member_deco(st, 0, DECO_OFFSET, &[0]);
        m.member_deco(st, 0, DECO_NON_WRITABLE, &[]);
        let ps = m.t_ptr(STORAGE_BUFFER, st);
        let regs = m.global(ps, STORAGE_BUFFER);
        m.deco(regs, DECO_SET, &[0]);
        m.deco(regs, DECO_BINDING, &[0]);
        let p_u = m.t_ptr(STORAGE_BUFFER, u);
        G {
            m,
            glsl,
            f,
            i,
            u,
            b,
            v2,
            v3,
            v4,
            regs,
            p_u,
            iface: vec![regs],
            inputs: Vec::new(),
        }
    }

    fn e(&mut self, opcode: u16, ty: u32, args: &[u32]) -> u32 {
        self.m.emit(opcode, ty, args)
    }

    fn ext(&mut self, ty: u32, f: u32, args: &[u32]) -> u32 {
        let mut a = vec![self.glsl, f];
        a.extend_from_slice(args);
        self.e(op::EXT_INST, ty, &a)
    }

    fn cu(&mut self, v: u32) -> u32 {
        self.m.c_u32(v)
    }

    fn ci(&mut self, v: i32) -> u32 {
        self.m.c_i32(v)
    }

    fn cf(&mut self, v: f32) -> u32 {
        self.m.c_f32(v.to_bits())
    }

    /// The register word at the u32 value `idx`.
    fn reg(&mut self, idx: u32) -> u32 {
        let zero = self.cu(0);
        let (p, regs, u) = (self.p_u, self.regs, self.u);
        let ptr = self.e(op::ACCESS_CHAIN, p, &[regs, zero, idx]);
        self.e(op::LOAD, u, &[ptr])
    }

    /// The register word at constant index `w`.
    fn reg_c(&mut self, w: u32) -> u32 {
        let i = self.cu(w);
        self.reg(i)
    }

    /// The float in the register word at the u32 value `idx`.
    fn regf(&mut self, idx: u32) -> u32 {
        let w = self.reg(idx);
        let f = self.f;
        self.e(op::BITCAST, f, &[w])
    }

    fn regf_c(&mut self, w: u32) -> u32 {
        let i = self.cu(w);
        self.regf(i)
    }

    fn uadd(&mut self, a: u32, k: u32) -> u32 {
        let c = self.cu(k);
        let u = self.u;
        self.e(op::I_ADD, u, &[a, c])
    }

    fn fbin(&mut self, opc: u16, a: u32, b: u32) -> u32 {
        let f = self.f;
        self.e(opc, f, &[a, b])
    }

    fn ibin(&mut self, opc: u16, a: u32, b: u32) -> u32 {
        let i = self.i;
        self.e(opc, i, &[a, b])
    }

    fn extract(&mut self, ty: u32, v: u32, k: u32) -> u32 {
        self.e(op::COMPOSITE_EXTRACT, ty, &[v, k])
    }

    fn var(&mut self, class: u32, ty: u32) -> u32 {
        let p = self.m.t_ptr(class, ty);
        let v = self.m.global(p, class);
        self.iface.push(v);
        v
    }

    fn input(&mut self, ty: u32, loc: u32) -> u32 {
        let v = match self.inputs.iter().find(|(l, _)| *l == loc) {
            Some(&(_, v)) => v,
            None => {
                let v = self.var(INPUT, ty);
                self.m.deco(v, DECO_LOCATION, &[loc]);
                self.inputs.push((loc, v));
                v
            }
        };
        let t = ty;
        self.e(op::LOAD, t, &[v])
    }

    /// A built-in input (FragCoord is 15).
    fn builtin_input(&mut self, ty: u32, builtin: u32) -> u32 {
        let v = self.var(INPUT, ty);
        self.m.deco(v, DECO_BUILTIN, &[builtin]);
        self.e(op::LOAD, ty, &[v])
    }

    fn output(&mut self, ty: u32, loc: u32, val: u32) {
        let v = self.var(OUTPUT, ty);
        self.m.deco(v, DECO_LOCATION, &[loc]);
        self.m.emit_void(op::STORE, &[v, val]);
    }

    /// Opens `main`; the caller emits its body, then [`G::finish`].
    fn begin(&mut self) -> u32 {
        let void = self.m.t_void();
        let fty = self.m.t_fn(void);
        let main = self.m.id();
        inst(&mut self.m.body, op::FUNCTION, &[void, main, 0, fty]);
        let l = self.m.id();
        self.m.emit_void(op::LABEL, &[l]);
        main
    }

    fn finish(mut self, main: u32, model: u32) -> Vec<u32> {
        self.m.emit_void(op::RETURN, &[]);
        self.m.emit_void(op::FUNCTION_END, &[]);
        let mut a = vec![model, main];
        a.extend(str_words("main"));
        a.extend(self.iface.iter().copied());
        inst(&mut self.m.head, op::ENTRY_POINT, &a);
        if model == 4 {
            inst(&mut self.m.modes, op::EXECUTION_MODE, &[main, 7]);
        }
        self.m.finish()
    }

    /// A register word holding RGBA8 (R in the top byte) as a vec4 of
    /// 0 to 1.
    fn rgba(&mut self, w: u32) -> u32 {
        let mut c = [0; 4];
        for (k, out) in c.iter_mut().enumerate() {
            let sh = self.cu(24 - 8 * k as u32);
            let m = self.cu(255);
            let u = self.u;
            let x = self.e(op::SHIFT_RIGHT_LOGICAL, u, &[w, sh]);
            let x = self.e(op::BITWISE_AND, u, &[x, m]);
            let f = self.f;
            let x = self.e(op::CONVERT_U_TO_F, f, &[x]);
            let d = self.cf(255.0);
            *out = self.fbin(op::F_DIV, x, d);
        }
        let v4 = self.v4;
        self.e(op::COMPOSITE_CONSTRUCT, v4, &c)
    }
}

/// The vertex program of `c`.
pub fn vertex(c: &Config) -> Result<Vec<u32>, Unsupported> {
    let mut g = G::new();
    let main = g.begin();
    let vcd = c.vcd[0];
    let (f, v3, v4, u) = (g.f, g.v3, g.v4, g.u);
    let pos = g.input(v3, 0);
    let px = g.extract(f, pos, 0);
    let py = g.extract(f, pos, 1);
    let pz = g.extract(f, pos, 2);
    // The position and normal matrix index: from the vertex, or the
    // matrix index register (XF 0x1018 bits 0-5).
    let idx = if vcd & 1 != 0 {
        let x = g.input(f, 12);
        g.e(op::CONVERT_F_TO_U, u, &[x])
    } else {
        let w = g.reg_c(0x1018);
        let m = g.cu(0x3F);
        g.e(op::BITWISE_AND, u, &[w, m])
    };
    let four = g.cu(4);
    let base = g.e(op::I_MUL, u, &[idx, four]);
    let one = g.cf(1.0);
    let mut pv = [0; 3];
    for (r, out) in pv.iter_mut().enumerate() {
        let row = g.uadd(base, 4 * r as u32);
        let mut acc = 0;
        for (k, x) in [px, py, pz, one].into_iter().enumerate() {
            let a = g.uadd(row, k as u32);
            let m = g.regf(a);
            let t = g.fbin(op::F_MUL, m, x);
            acc = if k == 0 { t } else { g.fbin(op::F_ADD, acc, t) };
        }
        *out = acc;
    }
    let has_normal = vcd >> 11 & 3 != 0;
    let normal = if has_normal {
        let n = g.input(v3, 1);
        let nx = g.extract(f, n, 0);
        let ny = g.extract(f, n, 1);
        let nz = g.extract(f, n, 2);
        let m31 = g.cu(31);
        let i31 = g.e(op::BITWISE_AND, u, &[idx, m31]);
        let three = g.cu(3);
        let nb = g.e(op::I_MUL, u, &[i31, three]);
        let nb = g.uadd(nb, 0x400);
        let mut nv = [0; 3];
        for (r, out) in nv.iter_mut().enumerate() {
            let row = g.uadd(nb, 3 * r as u32);
            let mut acc = 0;
            for (k, x) in [nx, ny, nz].into_iter().enumerate() {
                let a = g.uadd(row, k as u32);
                let m = g.regf(a);
                let t = g.fbin(op::F_MUL, m, x);
                acc = if k == 0 { t } else { g.fbin(op::F_ADD, acc, t) };
            }
            *out = acc;
        }
        let v = g.e(op::COMPOSITE_CONSTRUCT, v3, &nv);
        Some(g.ext(v3, GLSL_NORMALIZE, &[v]))
    } else {
        None
    };
    // The projection (XF 0x1020-0x1025) and the depth range the viewport
    // gives (XF 0x101C zrange, 0x101F farz), as Vulkan clip coordinates
    // whose z over w is the 24-bit depth scaled to 0..1.
    let p: Vec<u32> = (0..6).map(|k| g.regf_c(0x1020 + k)).collect();
    let (cx, cy, cz, cw) = if c.ortho {
        let x = g.fbin(op::F_MUL, p[0], pv[0]);
        let x = g.fbin(op::F_ADD, x, p[1]);
        let y = g.fbin(op::F_MUL, p[2], pv[1]);
        let y = g.fbin(op::F_ADD, y, p[3]);
        let z = g.fbin(op::F_MUL, p[4], pv[2]);
        let z = g.fbin(op::F_ADD, z, p[5]);
        (x, y, z, one)
    } else {
        let x = g.fbin(op::F_MUL, p[0], pv[0]);
        let t = g.fbin(op::F_MUL, p[1], pv[2]);
        let x = g.fbin(op::F_ADD, x, t);
        let y = g.fbin(op::F_MUL, p[2], pv[1]);
        let t = g.fbin(op::F_MUL, p[3], pv[2]);
        let y = g.fbin(op::F_ADD, y, t);
        let z = g.fbin(op::F_MUL, p[4], pv[2]);
        let z = g.fbin(op::F_ADD, z, p[5]);
        let w = g.e(op::F_NEGATE, f, &[pv[2]]);
        (x, y, z, w)
    };
    // The rasterizer takes screen positions in 1/16 pixels (rounded) and
    // tests coverage 9/16 of a pixel right of and below each pixel's
    // corner (top-left fill rule); Vulkan tests at 8/16. So the position
    // snaps to 1/16 and moves 1/16 up and left. Attributes are read at the
    // moved triangle's pixel centre: reading them 1/16 up and left instead
    // (InterpolateAtOffset) measured worse against Dolphin's software
    // renderer (sweep 805 vs 807 cells, lesson10 0.55 vs 0.34), so the
    // exact attribute sample point is still open. EFB x = x/w * xscale +
    // xorig - the scissor offset (BP 0x59, halved).
    let (cx, cy) = {
        let off = g.reg_c(REGS_BP + 0x59);
        let m = g.cu(0x3FF);
        let ten = g.cu(10);
        let xo = g.e(op::BITWISE_AND, u, &[off, m]);
        let yo = g.e(op::SHIFT_RIGHT_LOGICAL, u, &[off, ten]);
        let yo = g.e(op::BITWISE_AND, u, &[yo, m]);
        let snap = |g: &mut G, c: u32, scale: u16, orig: u16, o: u32| -> u32 {
            let sc = g.regf_c(scale.into());
            let or = g.regf_c(orig.into());
            let o = g.e(op::CONVERT_U_TO_F, f, &[o]);
            let two = g.cf(2.0);
            let o = g.fbin(op::F_MUL, o, two);
            let or = g.fbin(op::F_SUB, or, o);
            let n = g.fbin(op::F_DIV, c, cw);
            let s = g.fbin(op::F_MUL, n, sc);
            let s = g.fbin(op::F_ADD, s, or);
            let k16 = g.cf(16.0);
            let h = g.cf(0.5);
            let s16 = g.fbin(op::F_MUL, s, k16);
            let s16 = g.fbin(op::F_ADD, s16, h);
            let s16 = g.ext(f, glsl::FLOOR, &[s16]);
            let one = g.cf(1.0);
            let s16 = g.fbin(op::F_SUB, s16, one);
            let s = g.fbin(op::F_DIV, s16, k16);
            let n2 = g.fbin(op::F_SUB, s, or);
            let n2 = g.fbin(op::F_DIV, n2, sc);
            let c2 = g.fbin(op::F_MUL, n2, cw);
            // Only in front of the eye: the clipper handles the rest.
            let z = g.cf(0.0);
            let front = g.e(op::F_ORD_GREATER_THAN, g.b, &[cw, z]);
            g.e(op::SELECT, f, &[front, c2, c])
        };
        (
            snap(&mut g, cx, 0x101A, 0x101D, xo),
            snap(&mut g, cy, 0x101B, 0x101E, yo),
        )
    };
    let zr = g.regf_c(0x101C);
    let far = g.regf_c(0x101F);
    let a = g.fbin(op::F_MUL, far, cw);
    let b = g.fbin(op::F_MUL, zr, cz);
    let z = g.fbin(op::F_ADD, a, b);
    let s = g.cf(16_777_215.0);
    let z = g.fbin(op::F_DIV, z, s);
    let clip = g.e(op::COMPOSITE_CONSTRUCT, v4, &[cx, cy, z, cw]);
    let pos_out = g.var(OUTPUT, v4);
    g.m.deco(pos_out, DECO_BUILTIN, &[BUILTIN_POSITION]);
    g.m.emit_void(op::STORE, &[pos_out, clip]);
    // The colour channels.
    let mut chan_out: Vec<u32> = Vec::new();
    for (k, (col, alp)) in c.channels.iter().enumerate() {
        let rgb = channel(&mut g, c, k, col, &pv, normal)?;
        let a = channel(&mut g, c, k, alp, &pv, normal)?;
        let (r0, r1, r2) = (
            g.extract(f, rgb, 0),
            g.extract(f, rgb, 1),
            g.extract(f, rgb, 2),
        );
        let a3 = g.extract(f, a, 3);
        let v = g.e(op::COMPOSITE_CONSTRUCT, v4, &[r0, r1, r2, a3]);
        chan_out.push(v);
        // Perspective-correct, as the rasterizer interpolates colours
        // (screen-space colours brightened lesson 10's receding floor).
        g.output(v4, k as u32, v);
    }
    // The texture coordinates.
    for (t, tg) in c.texgens.iter().enumerate() {
        let mut o = [one; 3];
        if tg.kind >= 2 {
            // The colour of channel 0 or 1 as s and t, untransformed.
            let col = *chan_out
                .get(usize::from(tg.kind - 2))
                .ok_or_else(|| Unsupported(format!("texgen {t} from the absent colour channel")))?;
            o[0] = g.extract(f, col, 0);
            o[1] = g.extract(f, col, 1);
        } else {
            let zero_f0 = g.cf(0.0);
            let (a, b, cc) = match tg.source {
                0 => (px, py, pz),
                1 => {
                    let n =
                        normal.ok_or_else(|| Unsupported("texgen from an absent normal".into()))?;
                    (g.extract(f, n, 0), g.extract(f, n, 1), g.extract(f, n, 2))
                }
                s @ 5..=12 => {
                    let k = u32::from(s - 5);
                    if c.vcd[1] >> (2 * k) & 3 == 0 {
                        return Err(Unsupported(format!("texgen {t} from absent texcoord {k}")));
                    }
                    let v2 = g.v2;
                    let tc = g.input(v2, 4 + k);
                    (g.extract(f, tc, 0), g.extract(f, tc, 1), one)
                }
                // Binormal and tangent rows: the vertices carry no such
                // normals here, so the hardware reads zeros.
                3 | 4 => (zero_f0, zero_f0, zero_f0),
                s => return Err(Unsupported(format!("texgen {t} source {s}"))),
            };
            let cc = if tg.abc1 { cc } else { one };
            let (w, sh) = if t < 4 {
                (0x1018, 6 + 6 * t as u32)
            } else {
                (0x1019, 6 * (t as u32 - 4))
            };
            let r = g.reg_c(w);
            let sh = g.cu(sh);
            let x = g.e(op::SHIFT_RIGHT_LOGICAL, u, &[r, sh]);
            let m = g.cu(0x3F);
            let mi = g.e(op::BITWISE_AND, u, &[x, m]);
            let mb = g.e(op::I_MUL, u, &[mi, four]);
            for (r, out) in o.iter_mut().enumerate().take(if tg.stq { 3 } else { 2 }) {
                let row = g.uadd(mb, 4 * r as u32);
                let mut acc = 0;
                for (k, x) in [a, b, cc, one].into_iter().enumerate() {
                    let ad = g.uadd(row, k as u32);
                    let mv = g.regf(ad);
                    let tm = g.fbin(op::F_MUL, mv, x);
                    acc = if k == 0 {
                        tm
                    } else {
                        g.fbin(op::F_ADD, acc, tm)
                    };
                }
                *out = acc;
            }
        }
        // The dual transform: normalize, then the post matrix (3x4 from
        // XF 0x500 + 4 * its index, which counts from 0x100 in XF's own
        // numbering).
        if let Some(pi) = tg.post {
            if tg.normalize {
                let v = g.e(op::COMPOSITE_CONSTRUCT, v3, &o);
                let nv = g.ext(v3, GLSL_NORMALIZE, &[v]);
                for (k, out) in o.iter_mut().enumerate() {
                    *out = g.extract(f, nv, k as u32);
                }
            }
            let base = g.cu(0x500 + 4 * u32::from(pi));
            let src = [o[0], o[1], o[2], one];
            let mut po = [one; 3];
            for (r, out) in po.iter_mut().enumerate() {
                let row = g.uadd(base, 4 * r as u32);
                let mut acc = 0;
                for (k, &x) in src.iter().enumerate() {
                    let ad = g.uadd(row, k as u32);
                    let mv = g.regf(ad);
                    let tm = g.fbin(op::F_MUL, mv, x);
                    acc = if k == 0 {
                        tm
                    } else {
                        g.fbin(op::F_ADD, acc, tm)
                    };
                }
                *out = acc;
            }
            o = po;
        }
        // Q = 0 is a special case in the hardware (neheGX lesson 8 depends
        // on it: its texture matrix's third row gives q = 0 for every
        // vertex): s and t halved and clamped to -1..1.
        let zero_f = g.cf(0.0);
        let q0 = g.e(op::F_ORD_EQUAL, g.b, &[o[2], zero_f]);
        let (half, lo, hi) = (g.cf(0.5), g.cf(-1.0), g.cf(1.0));
        for out in o.iter_mut().take(2) {
            let h = g.fbin(op::F_MUL, *out, half);
            let h = g.ext(f, GLSL_FCLAMP, &[h, lo, hi]);
            *out = g.e(op::SELECT, f, &[q0, h, *out]);
        }
        let v = g.e(op::COMPOSITE_CONSTRUCT, v3, &o);
        g.output(v3, 2 + t as u32, v);
    }
    Ok(g.finish(main, 0))
}

/// One lighting channel's colour (all four components; the caller takes
/// the colour or the alpha part).
fn channel(
    g: &mut G,
    c: &Config,
    k: usize,
    ch: &Channel,
    pv: &[u32; 3],
    normal: Option<u32>,
) -> Result<u32, Unsupported> {
    let (f, v3, v4) = (g.f, g.v3, g.v4);
    // A colour the vertex descriptor leaves out reads as opaque white (the
    // hardware's default for a missing attribute; Dolphin's software
    // renderer, the oracle, does the same).
    let vertex_colour = |g: &mut G| -> Result<u32, Unsupported> {
        if c.vcd[0] >> (13 + 2 * k) & 3 == 0 {
            let o = g.cf(1.0);
            return Ok(g.e(op::COMPOSITE_CONSTRUCT, v4, &[o, o, o, o]));
        }
        Ok(g.input(v4, 2 + k as u32))
    };
    let mat = if ch.mat_vertex {
        vertex_colour(g)?
    } else {
        let w = g.reg_c(0x100C + k as u32);
        g.rgba(w)
    };
    if !ch.lit {
        return Ok(mat);
    }
    // Lighting sums in 0..255 units, as whole numbers (the hardware's
    // colours are 8-bit): ambient plus each light's colour scaled by its
    // attenuation and diffuse term, then truncated and clamped.
    let to255 = |g: &mut G, v: u32| -> u32 {
        let k = g.cf(255.0);
        let k4 = g.e(op::COMPOSITE_CONSTRUCT, g.v4, &[k, k, k, k]);
        let x = g.e(op::F_MUL, g.v4, &[v, k4]);
        let h = g.cf(0.5);
        let h4 = g.e(op::COMPOSITE_CONSTRUCT, g.v4, &[h, h, h, h]);
        let x = g.e(op::F_ADD, g.v4, &[x, h4]);
        g.ext(g.v4, glsl::FLOOR, &[x])
    };
    let amb = if ch.amb_vertex {
        vertex_colour(g)?
    } else {
        let w = g.reg_c(0x100A + k as u32);
        g.rgba(w)
    };
    let mut sum = to255(g, amb);
    let pos = g.e(op::COMPOSITE_CONSTRUCT, v3, pv);
    for n in 0..8u32 {
        if ch.lights >> n & 1 == 0 {
            continue;
        }
        let base = 0x600 + 16 * n;
        let w = g.reg_c(base + 3);
        let lc = g.rgba(w);
        let lc = to255(g, lc);
        let lp: Vec<u32> = (10..13).map(|o| g.regf_c(base + o)).collect();
        let lp = g.e(op::COMPOSITE_CONSTRUCT, v3, &lp);
        let ld = g.e(op::F_SUB, v3, &[lp, pos]);
        let dist2 = g.e(OP_DOT, f, &[ld, ld]);
        let dist = g.ext(f, GLSL_SQRT, &[dist2]);
        let l = g.ext(v3, GLSL_NORMALIZE, &[ld]);
        let ndl = |g: &mut G| -> Result<u32, Unsupported> {
            let nv = normal.ok_or_else(|| Unsupported("lighting without a normal".into()))?;
            Ok(g.e(OP_DOT, f, &[nv, l]))
        };
        let d = match ch.diffuse {
            0 => g.cf(1.0),
            mode => {
                let d = ndl(g)?;
                if mode == 2 {
                    let z = g.cf(0.0);
                    g.ext(f, GLSL_FMAX, &[d, z])
                } else {
                    d
                }
            }
        };
        let attn = match ch.attn {
            0 => g.cf(1.0),
            kind => {
                let one = g.cf(1.0);
                let zero = g.cf(0.0);
                let dir: Vec<u32> = (13..16).map(|o| g.regf_c(base + o)).collect();
                let dir = g.e(op::COMPOSITE_CONSTRUCT, v3, &dir);
                let cosatt: Vec<u32> = (4..7).map(|o| g.regf_c(base + o)).collect();
                let cosatt = g.e(op::COMPOSITE_CONSTRUCT, v3, &cosatt);
                let distatt: Vec<u32> = (7..10).map(|o| g.regf_c(base + o)).collect();
                let distatt = g.e(op::COMPOSITE_CONSTRUCT, v3, &distatt);
                // a: the cosine term; x: what the distance polynomial takes.
                let (a, x) = if kind == 1 {
                    // Specular: the normal's dot with the half-angle
                    // direction, zero for a light behind the surface.
                    let nv = normal
                        .ok_or_else(|| Unsupported("specular lighting without a normal".into()))?;
                    let nl = g.e(OP_DOT, f, &[nv, l]);
                    let nd = g.e(OP_DOT, f, &[nv, dir]);
                    let nd = g.ext(f, GLSL_FMAX, &[nd, zero]);
                    let front = g.e(op::F_ORD_GREATER_THAN_EQUAL, g.b, &[nl, zero]);
                    let a = g.e(op::SELECT, f, &[front, nd, zero]);
                    (a, a)
                } else {
                    let c = g.e(OP_DOT, f, &[l, dir]);
                    let a = g.ext(f, GLSL_FMAX, &[c, zero]);
                    (a, dist)
                };
                let a2 = g.fbin(op::F_MUL, a, a);
                let cp = g.e(op::COMPOSITE_CONSTRUCT, v3, &[one, a, a2]);
                let dp = if kind == 1 {
                    cp
                } else {
                    g.e(op::COMPOSITE_CONSTRUCT, v3, &[one, x, dist2])
                };
                // The specular function normalizes the distance
                // coefficients unless the diffuse function is none.
                let distatt = if kind == 1 && ch.diffuse != 0 {
                    g.ext(v3, GLSL_NORMALIZE, &[distatt])
                } else {
                    distatt
                };
                let num = g.e(OP_DOT, f, &[cosatt, cp]);
                let num = g.ext(f, GLSL_FMAX, &[num, zero]);
                let den = g.e(OP_DOT, f, &[distatt, dp]);
                // A zero denominator gives 1 for a positive numerator, else 0.
                let d0 = g.e(op::F_ORD_EQUAL, g.b, &[den, zero]);
                let pos = g.e(op::F_ORD_GREATER_THAN, g.b, &[num, zero]);
                let alt = g.e(op::SELECT, f, &[pos, one, zero]);
                let q = g.fbin(op::F_DIV, num, den);
                g.e(op::SELECT, f, &[d0, alt, q])
            }
        };
        let da = g.fbin(op::F_MUL, d, attn);
        let t = g.e(OP_VECTOR_TIMES_SCALAR, v4, &[lc, da]);
        sum = g.e(op::F_ADD, v4, &[sum, t]);
    }
    // Truncate toward zero, clamp to 0..255, then the material times
    // (light + light >> 7), >> 8, per lane.
    let m4 = to255(g, mat);
    let (i32t, zi, c255, c7, c8) = (g.i, g.ci(0), g.ci(255), g.ci(7), g.ci(8));
    let mut out = [0; 4];
    for (l, o) in out.iter_mut().enumerate() {
        let x = g.extract(f, sum, l as u32);
        let x = g.e(op::CONVERT_F_TO_S, i32t, &[x]);
        let x = g.ext(i32t, glsl::S_CLAMP, &[x, zi, c255]);
        let hi = g.ibin(op::SHIFT_RIGHT_ARITHMETIC, x, c7);
        let x = g.ibin(op::I_ADD, x, hi);
        let mm = g.extract(f, m4, l as u32);
        let mm = g.e(op::CONVERT_F_TO_S, i32t, &[mm]);
        let p = g.ibin(op::I_MUL, mm, x);
        let p = g.ibin(op::SHIFT_RIGHT_ARITHMETIC, p, c8);
        let pf = g.e(op::CONVERT_S_TO_F, f, &[p]);
        let k = g.cf(255.0);
        *o = g.fbin(op::F_DIV, pf, k);
    }
    Ok(g.e(op::COMPOSITE_CONSTRUCT, v4, &out))
}

/// Four integer lanes (R, G, B, A).
type Lanes = [u32; 4];

/// The fragment program of `c`.
pub fn fragment(c: &Config) -> Result<Vec<u32>, Unsupported> {
    let mut g = G::new();
    // Textures: binding 1 + map, declared before main's body.
    let mut maps = [0u32; 8];
    if c.stages.iter().any(|s| s.texmap.is_some()) {
        inst(&mut g.m.caps, op::CAPABILITY, &[CAP_DERIVATIVE_CONTROL]);
    }
    for s in &c.stages {
        if let Some(m) = s.texmap
            && maps[m as usize] == 0
        {
            let f = g.f;
            let img = g.m.t_image([f, 1, 0, 0, 0, 1, 0]);
            let si = g.m.t_sampled_image(img);
            let v = g.var(UNIFORM_CONSTANT, si);
            g.m.deco(v, DECO_SET, &[0]);
            g.m.deco(v, DECO_BINDING, &[1 + u32::from(m)]);
            maps[m as usize] = v;
        }
    }
    let main = g.begin();
    let (f, i, v3, v4) = (g.f, g.i, g.v3, g.v4);
    let cols: Vec<u32> = (0..c.channels.len())
        .map(|k| g.input(v4, k as u32))
        .collect();
    let coords: Vec<u32> = (0..c.texgens.len())
        .map(|t| g.input(v3, 2 + t as u32))
        .collect();
    // A float of 0..1 as the 8-bit integer the hardware has.
    let q8 = |g: &mut G, x: u32| -> u32 {
        let z = g.cf(0.0);
        let o = g.cf(1.0);
        let x = g.ext(f, GLSL_FCLAMP, &[x, z, o]);
        let s = g.cf(255.0);
        let x = g.fbin(op::F_MUL, x, s);
        // The hardware truncates the interpolated 0..255 value; the
        // epsilon absorbs float interpolation error.
        let h = g.cf(0.001);
        let x = g.fbin(op::F_ADD, x, h);
        let x = g.ext(f, glsl::FLOOR, &[x]);
        g.e(op::CONVERT_F_TO_S, i, &[x])
    };
    let lanes_of = |g: &mut G, v: u32| -> Lanes {
        let mut l = [0; 4];
        for (k, out) in l.iter_mut().enumerate() {
            let x = g.extract(f, v, k as u32);
            *out = q8(g, x);
        }
        l
    };
    // The TEV registers' starting values: BP 0xE0 + 2r (R bits 0-10, A
    // bits 12-22) and 0xE1 + 2r (B, G), 11-bit signed; the constants
    // likewise from the konst words.
    let sext = |g: &mut G, w: u32, at: u32| -> u32 {
        let wi = g.e(op::BITCAST, i, &[w]);
        let o = g.cu(at);
        let n = g.cu(11);
        g.e(op::BIT_FIELD_S_EXTRACT, i, &[wi, o, n])
    };
    let mut regs: [Lanes; 4] = [[0; 4]; 4];
    let mut konst: [Lanes; 4] = [[0; 4]; 4];
    for r in 0..4u32 {
        for (base, out) in [(REGS_BP + 0xE0, &mut regs), (REGS_KONST, &mut konst)] {
            let lo = g.reg_c(base + 2 * r);
            let hi = g.reg_c(base + 2 * r + 1);
            let rr = sext(&mut g, lo, 0);
            let aa = sext(&mut g, lo, 12);
            let bb = sext(&mut g, hi, 0);
            let gg = sext(&mut g, hi, 12);
            out[r as usize] = [rr, gg, bb, aa];
        }
    }
    let zero = g.ci(0);
    let c255 = g.ci(255);
    for (n, s) in c.stages.iter().enumerate() {
        let ras: Lanes = match s.channel {
            7 => [zero; 4],
            ch @ 0..=1 => {
                let v = *cols
                    .get(ch as usize)
                    .ok_or_else(|| Unsupported(format!("stage {n} reads absent channel {ch}")))?;
                swap(&lanes_of(&mut g, v), &c.swaps[s.ras_swap as usize])
            }
            // The alpha bump channels: zero without an indirect stage (which
            // Config refuses).
            5 | 6 => [zero; 4],
            ch => return Err(Unsupported(format!("stage {n}'s rasterized input {ch}"))),
        };
        let tex: Lanes = match s.texmap {
            Some(m) => {
                let tc = *coords.get(s.texcoord as usize).ok_or_else(|| {
                    Unsupported(format!("stage {n} reads absent texcoord {}", s.texcoord))
                })?;
                let sc = g.extract(f, tc, 0);
                let tt = g.extract(f, tc, 1);
                let q = g.extract(f, tc, 2);
                // The interpolated q of 0 means no divide (see the vertex
                // program's q = 0 case).
                let zero_f = g.cf(0.0);
                let q0 = g.e(op::F_ORD_EQUAL, g.b, &[q, zero_f]);
                let sd = g.fbin(op::F_DIV, sc, q);
                let td = g.fbin(op::F_DIV, tt, q);
                let sc = g.e(op::SELECT, f, &[q0, sc, sd]);
                let tt = g.e(op::SELECT, f, &[q0, tt, td]);
                let var = maps[m as usize];
                swap(
                    &sample_map(&mut g, var, m, s.texcoord, sc, tt),
                    &c.swaps[s.tex_swap as usize],
                )
            }
            None => [zero; 4],
        };
        let k = konst_sel(&mut g, &konst, s)?;
        let pick_c = |g: &mut G, sel: u8, regs: &[Lanes; 4]| -> [u32; 3] {
            let rgb = |l: &Lanes| [l[0], l[1], l[2]];
            let aaa = |l: &Lanes| [l[3], l[3], l[3]];
            match sel {
                0 => rgb(&regs[0]),
                1 => aaa(&regs[0]),
                2 => rgb(&regs[1]),
                3 => aaa(&regs[1]),
                4 => rgb(&regs[2]),
                5 => aaa(&regs[2]),
                6 => rgb(&regs[3]),
                7 => aaa(&regs[3]),
                8 => rgb(&tex),
                9 => aaa(&tex),
                10 => rgb(&ras),
                11 => aaa(&ras),
                12 => [c255; 3],
                13 => {
                    let h = g.ci(128);
                    [h; 3]
                }
                14 => rgb(&k),
                _ => [zero; 3],
            }
        };
        let pick_a = |sel: u8, regs: &[Lanes; 4]| -> u32 {
            match sel {
                0 => regs[0][3],
                1 => regs[1][3],
                2 => regs[2][3],
                3 => regs[3][3],
                4 => tex[3],
                5 => ras[3],
                6 => k[3],
                _ => zero,
            }
        };
        let ins: Vec<[u32; 3]> = s
            .color
            .abcd
            .iter()
            .map(|&x| pick_c(&mut g, x, &regs))
            .collect();
        let mut out = [0; 4];
        if s.color.bias == 3 {
            let r = compare(&mut g, &s.color, [&ins[0], &ins[1], &ins[2], &ins[3]]);
            out[..3].copy_from_slice(&r);
        } else {
            for l in 0..3 {
                out[l] = combine(
                    &mut g,
                    &s.color,
                    [ins[0][l], ins[1][l], ins[2][l], ins[3][l]],
                );
            }
        }
        let ia: Vec<u32> = s.alpha.abcd.iter().map(|&x| pick_a(x, &regs)).collect();
        out[3] = if s.alpha.bias == 3 && s.alpha.scale < 3 {
            // R8, GR16 and BGR24 compare the colour inputs a and b (the
            // hardware's alpha compare shares the colour side's operands);
            // c and d are the alpha inputs.
            let (c3, d3) = ([ia[2]; 3], [ia[3]; 3]);
            compare(&mut g, &s.alpha, [&ins[0], &ins[1], &c3, &d3])[0]
        } else if s.alpha.bias == 3 {
            compare(
                &mut g,
                &s.alpha,
                [&ia[0..1], &ia[1..2], &ia[2..3], &ia[3..4]],
            )[0]
        } else {
            combine(&mut g, &s.alpha, [ia[0], ia[1], ia[2], ia[3]])
        };
        let dc = s.color.dest as usize;
        regs[dc][0] = out[0];
        regs[dc][1] = out[1];
        regs[dc][2] = out[2];
        regs[s.alpha.dest as usize][3] = out[3];
    }
    let last = c.stages.last().expect("one stage at least");
    let mut px = regs[last.color.dest as usize];
    px[3] = regs[last.alpha.dest as usize][3];
    for p in px.iter_mut() {
        *p = g.ext(i, glsl::S_CLAMP, &[*p, zero, c255]);
    }
    alpha_test(&mut g, c, px[3]);
    if let Some((kind, ortho)) = c.fog {
        fog(&mut g, kind, ortho, &mut px);
    }
    let mut o = [0; 4];
    for (k, out) in o.iter_mut().enumerate() {
        let x = g.e(op::CONVERT_S_TO_F, f, &[px[k]]);
        let d = g.cf(255.0);
        *out = g.fbin(op::F_DIV, x, d);
    }
    let v = g.e(op::COMPOSITE_CONSTRUCT, v4, &o);
    g.output(v4, 0, v);
    Ok(g.finish(main, 4))
}

/// Mixes the fog colour into `o` (the colour as floats 0..1). The depth
/// the fog reads is the pixel's 24-bit Z; FOG_PARAM0 to 3 (BP 0xEE to
/// 0xF1) hold A and C as floats (24 bits, the top bits of an f32 with the
/// low 12 zero), B as an integer magnitude and a shift; the fog colour is
/// BP 0xF2. Linear fog takes `ze - c` clamped to 0..1; the others curve
/// it: 4 `1 - 2^(-8f)`, 5 `1 - 2^(-8f^2)`, 6 `2^(8(f-1))`, 7 with `1 - f`
/// squared (Dolphin's software renderer is the oracle).
fn fog(g: &mut G, kind: u8, ortho: bool, px: &mut [u32; 4]) {
    let (f, u, v4) = (g.f, g.u, g.v4);
    let fc = g.builtin_input(v4, BUILTIN_FRAG_COORD);
    let z = g.extract(f, fc, 2);
    let big = g.cf(16_777_215.0);
    let z24f = g.fbin(op::F_MUL, z, big);
    let half = g.cf(0.5);
    let z24f = g.fbin(op::F_ADD, z24f, half);
    let z24f = g.ext(f, glsl::FLOOR, &[z24f]);
    let float_of = |g: &mut G, w: u32| -> u32 {
        let r = g.reg_c(REGS_BP + w);
        let m = g.cu(0xF_FFFF);
        let r = g.e(op::BITWISE_AND, g.u, &[r, m]);
        let sh = g.cu(12);
        let r = g.e(op::SHIFT_LEFT_LOGICAL, g.u, &[r, sh]);
        g.e(op::BITCAST, g.f, &[r])
    };
    let a = float_of(g, 0xEE);
    let c = float_of(g, 0xF1);
    let bmag = g.reg_c(REGS_BP + 0xEF);
    let m24 = g.cu(0xFF_FFFF);
    let bmag = g.e(op::BITWISE_AND, u, &[bmag, m24]);
    let bshift = g.reg_c(REGS_BP + 0xF0);
    let m5 = g.cu(0x1F);
    let bshift = g.e(op::BITWISE_AND, u, &[bshift, m5]);
    let ze = if ortho {
        let den = g.cf(16_777_215.0);
        let zn = g.fbin(op::F_DIV, z24f, den);
        g.fbin(op::F_MUL, a, zn)
    } else {
        let zu = g.e(op::CONVERT_F_TO_U, u, &[z24f]);
        let zs = g.e(op::SHIFT_RIGHT_LOGICAL, u, &[zu, bshift]);
        let bf = g.e(op::CONVERT_U_TO_F, f, &[bmag]);
        let zf = g.e(op::CONVERT_U_TO_F, f, &[zs]);
        let d = g.fbin(op::F_SUB, bf, zf);
        let big = g.cf(16_777_215.0);
        let n = g.fbin(op::F_MUL, a, big);
        g.fbin(op::F_DIV, n, d)
    };
    let x = g.fbin(op::F_SUB, ze, c);
    let (zero, one) = (g.cf(0.0), g.cf(1.0));
    let x = g.ext(f, GLSL_FCLAMP, &[x, zero, one]);
    let eight = g.cf(-8.0);
    let curve = |g: &mut G, e: u32| -> u32 {
        let p = g.fbin(op::F_MUL, e, eight);
        g.ext(f, GLSL_EXP2, &[p])
    };
    let fogv = match kind {
        4 => {
            let e = curve(g, x);
            g.fbin(op::F_SUB, one, e)
        }
        5 => {
            let x2 = g.fbin(op::F_MUL, x, x);
            let e = curve(g, x2);
            g.fbin(op::F_SUB, one, e)
        }
        6 => {
            let m = g.fbin(op::F_SUB, x, one);
            let n8 = g.cf(8.0);
            let p = g.fbin(op::F_MUL, m, n8);
            g.ext(f, GLSL_EXP2, &[p])
        }
        7 => {
            let r = g.fbin(op::F_SUB, one, x);
            let r2 = g.fbin(op::F_MUL, r, r);
            curve(g, r2)
        }
        _ => x,
    };
    // The blend in 8.8 fixed point: fog scaled to 0..256 (truncated), then
    // (pixel * (256 - fog) + fog * colour) >> 8 per lane.
    let k256 = g.cf(256.0);
    let fi = g.fbin(op::F_MUL, fogv, k256);
    let fi = g.e(op::CONVERT_F_TO_S, g.i, &[fi]);
    let c256 = g.ci(256);
    let inv = g.ibin(op::I_SUB, c256, fi);
    let fw = g.reg_c(REGS_BP + 0xF2);
    let fwi = g.e(op::BITCAST, g.i, &[fw]);
    for (k, p) in px.iter_mut().enumerate().take(3) {
        let sh = g.ci(16 - 8 * k as i32);
        let m = g.ci(255);
        let x = g.ibin(op::SHIFT_RIGHT_LOGICAL, fwi, sh);
        let x = g.ibin(op::BITWISE_AND, x, m);
        let a = g.ibin(op::I_MUL, *p, inv);
        let b = g.ibin(op::I_MUL, fi, x);
        let t = g.ibin(op::I_ADD, a, b);
        let e = g.ci(8);
        *p = g.ibin(op::SHIFT_RIGHT_ARITHMETIC, t, e);
    }
}

/// `l` through swap table `sw` (each entry names the source lane).
fn swap(l: &Lanes, sw: &[u8; 4]) -> Lanes {
    [
        l[sw[0] as usize],
        l[sw[1] as usize],
        l[sw[2] as usize],
        l[sw[3] as usize],
    ]
}

/// The stage's constant colour and alpha (KSEL selects).
fn konst_sel(g: &mut G, konst: &[Lanes; 4], s: &Stage) -> Result<Lanes, Unsupported> {
    // Fractions 8/8 to 1/8 as the hardware's 8-bit values.
    const FRAC: [i32; 8] = [255, 223, 191, 159, 128, 96, 64, 32];
    let one = |g: &mut G, sel: u8, lane: usize| -> Result<u32, Unsupported> {
        Ok(match sel {
            0..=7 => g.ci(FRAC[sel as usize]),
            0x0C..=0x0F => konst[(sel - 0x0C) as usize][lane],
            0x10..=0x1F => {
                let r = ((sel - 0x10) & 3) as usize;
                let comp = ((sel - 0x10) >> 2) as usize;
                konst[r][[0, 1, 2, 3][comp]]
            }
            _ => return Err(Unsupported(format!("konst select {sel:#x}"))),
        })
    };
    let kc = s.kcsel;
    let ka = s.kasel;
    if (0x0C..=0x0F).contains(&ka) {
        return Err(Unsupported(format!("alpha konst select {ka:#x}")));
    }
    Ok([
        one(g, kc, 0)?,
        one(g, kc, 1)?,
        one(g, kc, 2)?,
        one(g, ka, 3)?,
    ])
}

/// A compare-mode combiner (bias 3): `d + (a > b or a == b ? c : 0)` per
/// lane, the compared value one 8-bit channel (R8), two (GR16), three
/// (BGR24) or each lane on its own (scale 3). `ins` are the inputs a to d
/// per lane (red, green, blue; one lane for alpha). The result is clamped
/// as the combiner says.
fn compare(g: &mut G, cb: &Combiner, ins: [&[u32]; 4]) -> Vec<u32> {
    let m255 = g.ci(255);
    let eq = cb.sub;
    let lanes = ins[0].len();
    let val = |g: &mut G, x: &[u32], n: usize| -> u32 {
        // The first n colour lanes as one number, red lowest.
        let mut v = g.ibin(op::BITWISE_AND, x[0], m255);
        for (k, &l) in x.iter().enumerate().take(n).skip(1) {
            let l = g.ibin(op::BITWISE_AND, l, m255);
            let sh = g.ci(8 * k as i32);
            let l = g.ibin(op::SHIFT_LEFT_LOGICAL, l, sh);
            v = g.ibin(op::BITWISE_OR, v, l);
        }
        v
    };
    let cmp = |g: &mut G, a: u32, b: u32| -> u32 {
        let (bl, opc) = (g.b, if eq { op::I_EQUAL } else { op::S_GREATER_THAN });
        g.e(opc, bl, &[a, b])
    };
    let width = if lanes == 1 { 3 } else { cb.scale as usize };
    let shared = if width == 3 {
        None
    } else {
        let n = width + 1;
        let (a, b) = (val(g, ins[0], n), val(g, ins[1], n));
        Some(cmp(g, a, b))
    };
    let zero = g.ci(0);
    let (lo, hi) = if cb.clamp { (0, 255) } else { (-1024, 1023) };
    let (lo, hi) = (g.ci(lo), g.ci(hi));
    (0..lanes)
        .map(|l| {
            let c = match shared {
                Some(c) => c,
                None => {
                    let a = g.ibin(op::BITWISE_AND, ins[0][l], m255);
                    let b = g.ibin(op::BITWISE_AND, ins[1][l], m255);
                    cmp(g, a, b)
                }
            };
            let cm = g.ibin(op::BITWISE_AND, ins[2][l], m255);
            let i = g.i;
            let t = g.e(op::SELECT, i, &[c, cm, zero]);
            let r = g.ibin(op::I_ADD, ins[3][l], t);
            g.ext(i, glsl::S_CLAMP, &[r, lo, hi])
        })
        .collect()
}

/// One lane of a TEV combiner: `d ± lerp(a, b, c)`, biased, scaled,
/// rounded and clamped as the hardware does it.
fn combine(g: &mut G, cb: &Combiner, abcd: [u32; 4]) -> u32 {
    let i = g.i;
    let m255 = g.ci(255);
    let [a, b, c, d] = abcd;
    let a = g.ibin(op::BITWISE_AND, a, m255);
    let b = g.ibin(op::BITWISE_AND, b, m255);
    let c = g.ibin(op::BITWISE_AND, c, m255);
    // c widened: c + (c >> 7), so 255 means 256.
    let seven = g.ci(7);
    let ch = g.ibin(op::SHIFT_RIGHT_ARITHMETIC, c, seven);
    let c = g.ibin(op::I_ADD, c, ch);
    let c256 = g.ci(256);
    let ic = g.ibin(op::I_SUB, c256, c);
    let t0 = g.ibin(op::I_MUL, a, ic);
    let t1 = g.ibin(op::I_MUL, b, c);
    let mut t = g.ibin(op::I_ADD, t0, t1);
    let lshift = [0, 1, 2, 0][cb.scale as usize];
    let rshift = [0, 0, 0, 1][cb.scale as usize];
    if lshift > 0 {
        let s = g.ci(lshift);
        t = g.ibin(op::SHIFT_LEFT_LOGICAL, t, s);
    }
    if cb.scale != 3 {
        let r = g.ci(if cb.sub { 127 } else { 128 });
        t = g.ibin(op::I_ADD, t, r);
    }
    let eight = g.ci(8);
    t = g.ibin(op::SHIFT_RIGHT_ARITHMETIC, t, eight);
    if cb.sub {
        t = g.e(op::S_NEGATE, i, &[t]);
    }
    let bias = [0, 128, -128, 0][cb.bias as usize];
    let mut r = d;
    if bias != 0 {
        let bv = g.ci(bias);
        r = g.ibin(op::I_ADD, r, bv);
    }
    if lshift > 0 {
        let s = g.ci(lshift);
        r = g.ibin(op::SHIFT_LEFT_LOGICAL, r, s);
    }
    r = g.ibin(op::I_ADD, r, t);
    if rshift > 0 {
        let s = g.ci(rshift);
        r = g.ibin(op::SHIFT_RIGHT_ARITHMETIC, r, s);
    }
    let (lo, hi) = if cb.clamp { (0, 255) } else { (-1024, 1023) };
    let lo = g.ci(lo);
    let hi = g.ci(hi);
    g.ext(i, glsl::S_CLAMP, &[r, lo, hi])
}

/// Discards the fragment when the alpha test fails (BP 0xF3: references
/// in bits 0-7 and 8-15, the ops, the logic that joins them).
fn alpha_test(g: &mut G, c: &Config, a: u32) {
    let (op0, op1, logic) = c.alpha_test;
    let always = |o: u8| o == 7;
    let never = |o: u8| o == 0;
    let passes_always = match logic {
        0 => always(op0) && always(op1),
        1 => always(op0) || always(op1),
        _ => false,
    };
    if passes_always {
        return;
    }
    let (i, b, u) = (g.i, g.b, g.u);
    let w = g.reg_c(REGS_BP + 0xF3);
    let m = g.cu(255);
    let r0 = g.e(op::BITWISE_AND, u, &[w, m]);
    let eight = g.cu(8);
    let r1 = g.e(op::SHIFT_RIGHT_LOGICAL, u, &[w, eight]);
    let r1 = g.e(op::BITWISE_AND, u, &[r1, m]);
    let r0 = g.e(op::BITCAST, i, &[r0]);
    let r1 = g.e(op::BITCAST, i, &[r1]);
    let cmp = |g: &mut G, o: u8, r: u32| -> u32 {
        let opc = match o {
            1 => op::S_LESS_THAN,
            2 => op::I_EQUAL,
            3 => op::S_LESS_THAN_EQUAL,
            4 => op::S_GREATER_THAN,
            5 => op::I_NOT_EQUAL,
            6 => op::S_GREATER_THAN_EQUAL,
            _ => return g.m.c_bool(!never(o)),
        };
        g.e(opc, b, &[a, r])
    };
    let p0 = cmp(g, op0, r0);
    let p1 = cmp(g, op1, r1);
    let pass = match logic {
        0 => g.e(op::LOGICAL_AND, b, &[p0, p1]),
        1 => g.e(op::LOGICAL_OR, b, &[p0, p1]),
        2 => g.e(op::LOGICAL_NOT_EQUAL, b, &[p0, p1]),
        _ => g.e(OP_LOGICAL_EQUAL, b, &[p0, p1]),
    };
    let kill = g.m.id();
    let cont = g.m.id();
    g.m.emit_void(op::SELECTION_MERGE, &[cont, 0]);
    g.m.emit_void(op::BRANCH_CONDITIONAL, &[pass, cont, kill]);
    g.m.emit_void(op::LABEL, &[kill]);
    g.m.emit_void(op::KILL, &[]);
    g.m.emit_void(op::LABEL, &[cont]);
}

/// The texture lookup of map `m` for the texture coordinate `k` (s and t
/// already divided by q, as 0..1 over the coordinate's scale), done as the
/// hardware does it in fixed point: the coordinate scaled to texels by
/// SU_SSIZE/TSIZE (BP 0x30 + 2k, 0x31 + 2k), the level of detail from the
/// quad's coordinate steps (log2 in 28.4 from the float's exponent and top
/// four mantissa bits, TX_MODE0's bias in 1/32), the filter chosen by it,
/// 7-bit fractions, the wrap modes by mask and clamp, and the two mip
/// levels mixed in 16ths. Texels come from `OpImageFetch` on the level
/// images of the decoded chain. Returns the four 8-bit lanes.
fn sample_map(g: &mut G, var: u32, m: u8, k: u8, sc: u32, tt: u32) -> Lanes {
    let (f, i, v2i, v4) = (g.f, g.i, g.m.t_vec(g.i, 2), g.v4);
    let bank = if m < 4 {
        u32::from(m)
    } else {
        0x20 + u32::from(m) - 4
    };
    let ri = |g: &mut G, w: u32| -> u32 {
        let r = g.reg_c(REGS_BP + w);
        g.e(op::BITCAST, i, &[r])
    };
    let c = |g: &mut G, v: i32| g.ci(v);
    let and = |g: &mut G, a: u32, v: i32| {
        let k = g.ci(v);
        g.ibin(op::BITWISE_AND, a, k)
    };
    let sra = |g: &mut G, a: u32, n: u32| g.ibin(op::SHIFT_RIGHT_ARITHMETIC, a, n);
    let img = ri(g, 0x88 + bank);
    let m0 = ri(g, 0x80 + bank);
    let m1 = ri(g, 0x84 + bank);
    let w = {
        let x = and(g, img, 0x3FF);
        let o = c(g, 1);
        g.ibin(op::I_ADD, x, o)
    };
    let h = {
        let ten = c(g, 10);
        let x = sra(g, img, ten);
        let x = and(g, x, 0x3FF);
        let o = c(g, 1);
        g.ibin(op::I_ADD, x, o)
    };
    // The coordinate in texels: the scale registers hold size - 1.
    let sz = |g: &mut G, reg: u32| -> u32 {
        let x = ri(g, reg);
        let x = and(g, x, 0xFFFF);
        let o = g.ci(1);
        let x = g.ibin(op::I_ADD, x, o);
        g.e(op::CONVERT_S_TO_F, f, &[x])
    };
    let ssz = sz(g, 0x30 + 2 * u32::from(k));
    let tsz = sz(g, 0x31 + 2 * u32::from(k));
    let sf = g.fbin(op::F_MUL, sc, ssz);
    let tf = g.fbin(op::F_MUL, tt, tsz);
    let q128 = g.cf(128.0);
    let sx = g.fbin(op::F_MUL, sf, q128);
    let sx = g.e(op::CONVERT_F_TO_S, i, &[sx]);
    let tx = g.fbin(op::F_MUL, tf, q128);
    let tx = g.e(op::CONVERT_F_TO_S, i, &[tx]);
    // LOD from the coarse (per quad) steps.
    let step = |g: &mut G, opc: u16, x: u32| -> u32 {
        let d = g.e(opc, f, &[x]);
        g.ext(f, GLSL_FABS, &[d])
    };
    let dudx = step(g, OP_DPDX_COARSE, sf);
    let dvdx = step(g, OP_DPDX_COARSE, tf);
    let dudy = step(g, OP_DPDY_COARSE, sf);
    let dvdy = step(g, OP_DPDY_COARSE, tf);
    let diag = {
        let b = and(g, m0, 0x100);
        let z = c(g, 0);
        g.e(op::I_NOT_EQUAL, g.b, &[b, z])
    };
    let sum_u = g.fbin(op::F_ADD, dudx, dudy);
    let sum_v = g.fbin(op::F_ADD, dvdx, dvdy);
    let max_u = g.ext(f, GLSL_FMAX, &[dudx, dudy]);
    let max_v = g.ext(f, GLSL_FMAX, &[dvdx, dvdy]);
    let sd = g.e(op::SELECT, f, &[diag, sum_u, max_u]);
    let td = g.e(op::SELECT, f, &[diag, sum_v, max_v]);
    let d = g.ext(f, GLSL_FMAX, &[sd, td]);
    let bits = g.e(op::BITCAST, g.u, &[d]);
    let nineteen = g.cu(19);
    let e = g.e(op::SHIFT_RIGHT_LOGICAL, g.u, &[bits, nineteen]);
    let e = g.e(op::BITCAST, i, &[e]);
    let e = and(g, e, 0xFFF);
    let k2032 = c(g, 2032);
    let raw = g.ibin(op::I_SUB, e, k2032);
    // The bias: TX_MODE0 bits 9-16, signed, in 1/32; halved to 1/16.
    let nine = g.cu(9);
    let eight = g.cu(8);
    let bias = g.e(op::BIT_FIELD_S_EXTRACT, i, &[m0, nine, eight]);
    let one_i = c(g, 1);
    let bias = sra(g, bias, one_i);
    let lod = g.ibin(op::I_ADD, raw, bias);
    let zero = c(g, 0);
    let bit = |g: &mut G, x: u32, at: u32| -> u32 {
        let a = g.cu(at);
        let one = g.cu(1);
        let t = g.e(op::BIT_FIELD_U_EXTRACT, g.i, &[x, a, one]);
        g.e(op::I_NOT_EQUAL, g.b, &[t, zero])
    };
    let mag_lin = bit(g, m0, 4);
    let min_lin = bit(g, m0, 7);
    let pos = g.e(op::S_GREATER_THAN, g.b, &[lod, zero]);
    let linear = g.e(op::SELECT, g.b, &[pos, min_lin, mag_lin]);
    // Clamp to TX_MODE1's min and max (max first, as the hardware's order).
    let minl = and(g, m1, 0xFF);
    let eight_i = c(g, 8);
    let maxl = sra(g, m1, eight_i);
    let maxl = and(g, maxl, 0xFF);
    let over = g.e(op::S_GREATER_THAN, g.b, &[lod, maxl]);
    let under = g.e(op::S_LESS_THAN, g.b, &[lod, minl]);
    let lo_c = g.e(op::SELECT, i, &[under, minl, lod]);
    let lod = g.e(op::SELECT, i, &[over, maxl, lo_c]);
    // The mip choice.
    let five = c(g, 5);
    let mipf = sra(g, m0, five);
    let mipf = and(g, mipf, 3);
    let mip_on = {
        let nz = g.e(op::I_NOT_EQUAL, g.b, &[mipf, zero]);
        let p = g.e(op::S_GREATER_THAN, g.b, &[lod, zero]);
        g.e(op::LOGICAL_AND, g.b, &[nz, p])
    };
    let lf = and(g, lod, 15);
    let four = c(g, 4);
    let lod_int = sra(g, lod, four);
    let base0 = g.e(op::SELECT, i, &[mip_on, lod_int, zero]);
    let two = c(g, 2);
    let one = c(g, 1);
    let mip_lin = {
        let nz = g.e(op::I_NOT_EQUAL, g.b, &[lf, zero]);
        let l = g.e(op::I_EQUAL, g.b, &[mipf, two]);
        let a = g.e(op::LOGICAL_AND, g.b, &[nz, l]);
        g.e(op::LOGICAL_AND, g.b, &[mip_on, a])
    };
    let round_up = {
        let p = g.e(op::I_EQUAL, g.b, &[mipf, one]);
        let c8 = c(g, 8);
        let ge = g.e(op::S_GREATER_THAN_EQUAL, g.b, &[lf, c8]);
        let a = g.e(op::LOGICAL_AND, g.b, &[p, ge]);
        g.e(op::LOGICAL_AND, g.b, &[mip_on, a])
    };
    let up = g.e(op::SELECT, i, &[round_up, one, zero]);
    let base = g.ibin(op::I_ADD, base0, up);
    // Levels the chain has: the larger side's log2 plus one, one without a
    // mipmap filter.
    let big = g.ext(i, GLSL_SMAX, &[w, h]);
    let msb = g.ext(i, GLSL_FIND_UMSB, &[big]);
    let nl = g.ibin(op::I_ADD, msb, one);
    let has_mips = g.e(op::I_NOT_EQUAL, g.b, &[mipf, zero]);
    let nlev = g.e(op::SELECT, i, &[has_mips, nl, one]);
    let last = g.ibin(op::I_SUB, nlev, one);
    let base = g.ext(i, GLSL_SMIN, &[base, last]);
    let b1 = g.ibin(op::I_ADD, base, one);
    let base2 = g.ext(i, GLSL_SMIN, &[b1, last]);
    let wrap_s = and(g, m0, 3);
    let t2 = sra(g, m0, two);
    let wrap_t = and(g, t2, 3);
    let ity = {
        let img = g.m.t_image([f, 1, 0, 0, 0, 1, 0]);
        let ty = g.m.t_sampled_image(img);
        (img, ty)
    };
    let smp = g.e(op::LOAD, ity.1, &[var]);
    let im = g.e(OP_IMAGE, ity.0, &[smp]);
    let m255 = g.cf(255.0);
    let half = g.cf(0.5);
    let at_level = |g: &mut G, lv: u32| -> Lanes {
        let one = g.ci(1);
        let dim = |g: &mut G, x: u32| {
            let s = g.ibin(op::SHIFT_RIGHT_ARITHMETIC, x, lv);
            g.ext(g.i, GLSL_SMAX, &[s, one])
        };
        let wl = dim(g, w);
        let hl = dim(g, h);
        let sl = g.ibin(op::SHIFT_RIGHT_ARITHMETIC, sx, lv);
        let tl = g.ibin(op::SHIFT_RIGHT_ARITHMETIC, tx, lv);
        let k64 = g.ci(64);
        let z = g.ci(0);
        let sl = {
            let t = g.ibin(op::I_SUB, sl, k64);
            g.e(op::SELECT, g.i, &[linear, t, sl])
        };
        let tl = {
            let t = g.ibin(op::I_SUB, tl, k64);
            g.e(op::SELECT, g.i, &[linear, t, tl])
        };
        let seven = g.ci(7);
        let m127 = g.ci(127);
        let xs = g.ibin(op::SHIFT_RIGHT_ARITHMETIC, sl, seven);
        let ys = g.ibin(op::SHIFT_RIGHT_ARITHMETIC, tl, seven);
        let fs = {
            let t = g.ibin(op::BITWISE_AND, sl, m127);
            g.e(op::SELECT, g.i, &[linear, t, z])
        };
        let ft = {
            let t = g.ibin(op::BITWISE_AND, tl, m127);
            g.e(op::SELECT, g.i, &[linear, t, z])
        };
        let wrap = |g: &mut G, x: u32, size: u32, mode: u32| -> u32 {
            let one = g.ci(1);
            let sm1 = g.ibin(op::I_SUB, size, one);
            let z = g.ci(0);
            let clamp = g.ext(g.i, glsl::S_CLAMP, &[x, z, sm1]);
            let rep = g.ibin(op::BITWISE_AND, x, sm1);
            let bs = g.ibin(op::BITWISE_AND, x, size);
            let flip = g.e(op::I_NOT_EQUAL, g.b, &[bs, z]);
            let nx = g.e(op::NOT, g.i, &[x]);
            let mx = g.e(op::SELECT, g.i, &[flip, nx, x]);
            let mir = g.ibin(op::BITWISE_AND, mx, sm1);
            let is_rep = g.e(op::I_EQUAL, g.b, &[mode, one]);
            let two = g.ci(2);
            let is_mir = g.e(op::I_EQUAL, g.b, &[mode, two]);
            let r = g.e(op::SELECT, g.i, &[is_mir, mir, clamp]);
            g.e(op::SELECT, g.i, &[is_rep, rep, r])
        };
        let x1 = g.ibin(op::I_ADD, xs, one);
        let y1 = g.ibin(op::I_ADD, ys, one);
        let xa = wrap(g, xs, wl, wrap_s);
        let xb = wrap(g, x1, wl, wrap_s);
        let ya = wrap(g, ys, hl, wrap_t);
        let yb = wrap(g, y1, hl, wrap_t);
        let k128 = g.ci(128);
        let ifs = g.ibin(op::I_SUB, k128, fs);
        let ift = g.ibin(op::I_SUB, k128, ft);
        let taps = [
            (xa, ya, g.ibin(op::I_MUL, ifs, ift)),
            (xb, ya, g.ibin(op::I_MUL, fs, ift)),
            (xa, yb, g.ibin(op::I_MUL, ifs, ft)),
            (xb, yb, g.ibin(op::I_MUL, fs, ft)),
        ];
        let mut acc = [z; 4];
        for (x, y, wt) in taps {
            let co = g.e(op::COMPOSITE_CONSTRUCT, v2i, &[x, y]);
            let t = g.e(op::IMAGE_FETCH, v4, &[im, co, 2, lv]);
            for (l, a) in acc.iter_mut().enumerate() {
                let c = g.extract(f, t, l as u32);
                let c = g.fbin(op::F_MUL, c, m255);
                let c = g.fbin(op::F_ADD, c, half);
                let c = g.ext(f, glsl::FLOOR, &[c]);
                let c = g.e(op::CONVERT_F_TO_S, g.i, &[c]);
                let p = g.ibin(op::I_MUL, c, wt);
                *a = g.ibin(op::I_ADD, *a, p);
            }
        }
        let k14 = g.ci(14);
        let mut out = [z; 4];
        for (o, a) in out.iter_mut().zip(acc) {
            *o = g.ibin(op::SHIFT_RIGHT_ARITHMETIC, a, k14);
        }
        out
    };
    let a = at_level(g, base);
    let b = at_level(g, base2);
    let k16 = g.ci(16);
    let wa = g.ibin(op::I_SUB, k16, lf);
    let mut out = [zero; 4];
    for l in 0..4 {
        let pa = g.ibin(op::I_MUL, a[l], wa);
        let pb = g.ibin(op::I_MUL, b[l], lf);
        let s = g.ibin(op::I_ADD, pa, pb);
        let four = g.ci(4);
        let s = g.ibin(op::SHIFT_RIGHT_ARITHMETIC, s, four);
        out[l] = g.e(op::SELECT, i, &[mip_lin, s, a[l]]);
    }
    out
}
