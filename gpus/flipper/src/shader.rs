//! The vertex and fragment programs of a [`Config`], as SPIR-V (written
//! with relift-gpu-nv's module builder, the tree's one SPIR-V writer).
//!
//! What the programs read:
//! - binding 0: the register buffer ([`State::regs_words`]), read-only:
//!   matrices, lights, colours, the projection and the TEV registers are
//!   data there, never part of the key.
//! - binding 1 + n: texture map n, a combined image and sampler.
//! - bindings 9 and 10: the EFB; binding 11: the writable PE feedback words.
//! - vertex inputs: [`VERTEX_FLOATS`] floats a vertex, at the locations
//!   [`LOC_POS`] and on (the caller unpacks the guest's formats).
//!
//! The TEV runs in integer arithmetic as the hardware does: 8-bit inputs a,
//! b and c, the 11-bit signed d and registers, the lerp with c widened to
//! 9 bits, bias, scale, rounding and clamp (YAGCD; Dolphin's software
//! renderer is the behavioural oracle, its code is not used).
//!
//! [`State::regs_words`]: crate::State::regs_words

use alloc::format;
use alloc::vec;
use alloc::vec::Vec;

mod indirect;

use relift_gpu_nv::spirv::{Module, glsl, inst, op, str_words};

use crate::config::{Combiner, Config, Stage, Unsupported};
use crate::setup;
use crate::state::{REGS_BP, REGS_KONST, REGS_WORDS};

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
/// Location 12 carries, after setup, the triangle's number (as a float).
pub const LOC_TRIANGLE: u32 = 12;

const CAP_SHADER: u32 = 1;
const STORAGE_BUFFER: u32 = 12;
const UNIFORM_CONSTANT: u32 = 0;
const INPUT: u32 = 1;
const OUTPUT: u32 = 3;
const DECO_BLOCK: u32 = 2;
const DECO_ARRAY_STRIDE: u32 = 6;
const DECO_BUILTIN: u32 = 11;
const DECO_FLAT: u32 = 14;
const DECO_NO_CONTRACTION: u32 = 42;
const DECO_NON_WRITABLE: u32 = 24;
const DECO_LOCATION: u32 = 30;
const DECO_BINDING: u32 = 33;
const DECO_SET: u32 = 34;
const DECO_OFFSET: u32 = 35;
const BUILTIN_POSITION: u32 = 0;
const BUILTIN_FRAG_COORD: u32 = 15;
const GLSL_EXP2: u32 = 29;
const GLSL_FMAX: u32 = 40;
const GLSL_FCLAMP: u32 = 43;
const GLSL_FABS: u32 = 4;
const GLSL_SMIN: u32 = 39;
const GLSL_SMAX: u32 = 42;
const GLSL_FIND_UMSB: u32 = 75;
const OP_IMAGE: u16 = 100;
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
    v3: u32,
    v4: u32,
    regs: u32,
    p_u: u32,
    iface: Vec<u32>,
    /// The input variables made so far, by location: a location is
    /// declared once however often it is read.
    inputs: Vec<(u32, u32)>,
    /// Execution modes a fragment program adds to OriginUpperLeft.
    frag_modes: Vec<u32>,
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
            v3,
            v4,
            regs,
            p_u,
            iface: vec![regs],
            inputs: Vec::new(),
            frag_modes: Vec::new(),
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

    /// A built-in input (FragCoord is 15), declared once however often it
    /// is read.
    fn builtin_input(&mut self, ty: u32, builtin: u32) -> u32 {
        let key = 0x8000_0000 | builtin;
        let v = match self.inputs.iter().find(|(l, _)| *l == key) {
            Some(&(_, v)) => v,
            None => {
                let v = self.var(INPUT, ty);
                self.m.deco(v, DECO_BUILTIN, &[builtin]);
                self.inputs.push((key, v));
                v
            }
        };
        self.e(op::LOAD, ty, &[v])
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
            // OriginUpperLeft, and the modes the EFB's access adds.
            inst(&mut self.m.modes, op::EXECUTION_MODE, &[main, 7]);
            for &m in &self.frag_modes {
                inst(&mut self.m.modes, op::EXECUTION_MODE, &[main, m]);
            }
        }
        self.m.finish()
    }
}

/// The vertex program of `c`: the front end has transformed, lit,
/// clipped and set up every triangle on the CPU ([`crate::setup`]), so the
/// position arrives ready (clip coordinates for [`crate::setup::VIEWPORT`],
/// w = 1) and the only other output is the triangle's number, flat, for
/// the fragment program to find its record. `c` does not change it.
pub fn vertex(_c: &Config) -> Result<Vec<u32>, Unsupported> {
    let mut g = G::new();
    let main = g.begin();
    let (f, v3, v4, u) = (g.f, g.v3, g.v4, g.u);
    let pos = g.input(v3, LOC_POS);
    let x = g.extract(f, pos, 0);
    let y = g.extract(f, pos, 1);
    let z = g.extract(f, pos, 2);
    let one = g.cf(1.0);
    let clip = g.e(op::COMPOSITE_CONSTRUCT, v4, &[x, y, z, one]);
    let pos_out = g.var(OUTPUT, v4);
    g.m.deco(pos_out, DECO_BUILTIN, &[BUILTIN_POSITION]);
    g.m.emit_void(op::STORE, &[pos_out, clip]);
    let t = g.input(f, LOC_TRIANGLE);
    let t = g.e(op::CONVERT_F_TO_U, u, &[t]);
    // InstanceIndex is zero for a normal draw; the AA passes use 1..12.
    let instance = g.builtin_input(u, 43);
    let shift = g.cu(24);
    let tag = g.e(op::SHIFT_LEFT_LOGICAL, u, &[instance, shift]);
    let t = g.e(op::BITWISE_OR, u, &[tag, t]);
    let out = g.var(OUTPUT, u);
    g.m.deco(out, DECO_LOCATION, &[0]);
    g.m.deco(out, DECO_FLAT, &[]);
    g.m.emit_void(op::STORE, &[out, t]);
    Ok(g.finish(main, 0))
}

/// A texture coordinate at the pixel: s and t in s17.7 texels, and the
/// absolute steps du/dx, dv/dx, du/dy, dv/dy across the pixel's 2x2
/// block.
#[derive(Clone, Copy)]
struct TexAt {
    s: u32,
    t: u32,
    d: [u32; 4],
}

/// A triangle's record in the register buffer ([`crate::setup`]).
struct Record {
    base: u32,
    x0: u32,
    y0: u32,
    x_off: u32,
    y_off: u32,
}

impl Record {
    fn read(g: &mut G, base: u32) -> Record {
        let i = g.i;
        let x0 = g.reg(base);
        let x0 = g.e(op::BITCAST, i, &[x0]);
        let a = g.uadd(base, 1);
        let y0 = g.reg(a);
        let y0 = g.e(op::BITCAST, i, &[y0]);
        let a = g.uadd(base, 2);
        let x_off = g.regf(a);
        let a = g.uadd(base, 3);
        let y_off = g.regf(a);
        Record {
            base,
            x0,
            y0,
            x_off,
            y_off,
        }
    }

    /// Vulkan standard sample locations, supplied as two packed sets of
    /// four-bit sixteenths by gxvk. Offset the z plane, not the TEV inputs.
    fn sample_depth(&self, g: &mut G, p: usize, x: u32, y: u32, sample: u32) -> u32 {
        let four = g.ci(4);
        let shift = g.ibin(op::I_MUL, sample, four);
        let mut offset = |id, centre| {
            let packed = g.m.spec_u32(0x8888_8888, id);
            let packed = g.e(op::BITCAST, g.i, &[packed]);
            let v = g.ibin(op::SHIFT_RIGHT_LOGICAL, packed, shift);
            let mask = g.ci(15);
            let v = g.ibin(op::BITWISE_AND, v, mask);
            let eight = g.ci(8);
            let v = g.ibin(op::I_SUB, v, eight);
            let v = g.e(op::CONVERT_S_TO_F, g.f, &[v]);
            let step = g.cf(1.0 / 16.0);
            let v = g.fbin(op::F_MUL, v, step);
            g.fbin(op::F_ADD, centre, v)
        };
        let r = Record {
            x_off: offset(0, self.x_off),
            y_off: offset(1, self.y_off),
            ..*self
        };
        let v = r.at(g, p, x, y);
        let (lo, hi) = (g.cf(0.0), g.cf(16_777_215.0));
        let v = g.ext(g.f, GLSL_FCLAMP, &[v, lo, hi]);
        g.e(op::CONVERT_F_TO_S, g.i, &[v])
    }

    /// Plane `p` at pixel (x, y): `f0 + dfdx * dx + dfdy * dy` with
    /// `dx = xOff + (x - x0)`, in that order and unfused, as
    /// [`setup::plane_at`].
    fn at(&self, g: &mut G, p: usize, x: u32, y: u32) -> u32 {
        let f = g.f;
        let k = |g: &mut G, j: u32| {
            let a = g.uadd(self.base, 4 + 3 * p as u32 + j);
            g.regf(a)
        };
        let (f0, fx, fy) = (k(g, 0), k(g, 1), k(g, 2));
        let dx = g.ibin(op::I_SUB, x, self.x0);
        let dx = g.e(op::CONVERT_S_TO_F, f, &[dx]);
        let dx = g.fbin(op::F_ADD, self.x_off, dx);
        let dy = g.ibin(op::I_SUB, y, self.y0);
        let dy = g.e(op::CONVERT_S_TO_F, f, &[dy]);
        let dy = g.fbin(op::F_ADD, self.y_off, dy);
        let a = g.fbin(op::F_MUL, fx, dx);
        let s = g.fbin(op::F_ADD, f0, a);
        let b = g.fbin(op::F_MUL, fy, dy);
        let v = g.fbin(op::F_ADD, s, b);
        for id in [dx, dy, a, s, b, v] {
            g.m.deco(id, DECO_NO_CONTRACTION, &[]);
        }
        v
    }
}

/// `a / b` rounded to nearest as the CPU divides (Vulkan only bounds a
/// division's error): the quotient corrected by its exact remainder, the
/// product `q * b` split exactly by Dekker's method (no fused operations
/// needed). Correct unless the true quotient lies within about 2^-46 of
/// it of a rounding midpoint.
fn div_rn(g: &mut G, a: u32, b: u32) -> u32 {
    let f = g.f;
    let mut ops = Vec::new();
    let mut e = |g: &mut G, opc: u16, x: u32, y: u32| {
        let r = g.fbin(opc, x, y);
        ops.push(r);
        r
    };
    let q = e(g, op::F_DIV, a, b);
    let p = e(g, op::F_MUL, q, b);
    let k = g.cf(4097.0);
    let mut split = |g: &mut G, x: u32| {
        let c = e(g, op::F_MUL, k, x);
        let d = e(g, op::F_SUB, c, x);
        let hi = e(g, op::F_SUB, c, d);
        let lo = e(g, op::F_SUB, x, hi);
        (hi, lo)
    };
    let (qh, ql) = split(g, q);
    let (bh, bl) = split(g, b);
    let hh = e(g, op::F_MUL, qh, bh);
    let t = e(g, op::F_SUB, hh, p);
    let hl = e(g, op::F_MUL, qh, bl);
    let t = e(g, op::F_ADD, t, hl);
    let lh = e(g, op::F_MUL, ql, bh);
    let t = e(g, op::F_ADD, t, lh);
    let ll = e(g, op::F_MUL, ql, bl);
    let err = e(g, op::F_ADD, t, ll);
    let r = e(g, op::F_SUB, a, p);
    let r = e(g, op::F_SUB, r, err);
    let corr = e(g, op::F_DIV, r, b);
    let out = e(g, op::F_ADD, q, corr);
    for id in ops {
        g.m.deco(id, DECO_NO_CONTRACTION, &[]);
    }
    // A quotient that is not finite (b = 0, overflow) stays as divided.
    let fin = {
        let inf = g.e(op::IS_INF, g.b, &[q]);
        let nan = g.e(op::IS_NAN, g.b, &[q]);
        let bad = g.e(op::LOGICAL_OR, g.b, &[inf, nan]);
        g.e(op::LOGICAL_NOT, g.b, &[bad])
    };
    g.e(op::SELECT, f, &[fin, out, q])
}

/// Four integer lanes (R, G, B, A).
type Lanes = [u32; 4];

/// How a fragment program reaches the EFB for the pixel engine stage it
/// runs itself (z test, blend, logic op, destination alpha, dither and the
/// EFB format's store, all exact): every mode runs the same arithmetic, on
/// two 32-bit unsigned images, the colour (the format's packed pixel, 24
/// bits) and the depth (24 bits), bindings 9 and 10.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Pe {
    /// Framebuffer fetch: the images are colour attachments 0 and 1 read
    /// as input attachments 0 and 1 in rasterization order
    /// (VK_EXT_rasterization_order_attachment_access).
    Fetch,
    /// Storage images inside a pixel interlock in primitive order
    /// (VK_EXT_fragment_shader_interlock).
    Interlock,
    /// Storage images; the host orders draws so that no two primitives
    /// that may share a pixel run without a barrier between them.
    Ordered,
    /// Like Interlock, but the pixel engine sees each covered sample in its
    /// own 640-wide colour and depth plane. The TEV still shades once.
    CoveredInterlock,
    /// As CoveredInterlock with host ordering instead of a pixel interlock.
    CoveredOrdered,
}

/// The fragment program of `c`, reaching the EFB by `pe`.
pub fn fragment(c: &Config, pe: Pe) -> Result<Vec<u32>, Unsupported> {
    let mut g = G::new();
    let access = match pe {
        Pe::CoveredOrdered => Pe::Ordered,
        Pe::CoveredInterlock => Pe::Interlock,
        p => p,
    };
    let efb = Efb::declare(&mut g, access);
    // Textures: binding 1 + map, declared before main's body.
    let mut maps = [0u32; 8];
    for m in c.maps() {
        if maps[m as usize] == 0 {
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
    let (f, i, u, v4) = (g.f, g.i, g.u, g.v4);
    // The triangle's record (crate::setup) and the pixel.
    let tri = {
        let v = g.var(INPUT, u);
        g.m.deco(v, DECO_LOCATION, &[0]);
        g.m.deco(v, DECO_FLAT, &[]);
        g.e(op::LOAD, u, &[v])
    };
    let shift = g.cu(24);
    let pass = g.e(op::SHIFT_RIGHT_LOGICAL, u, &[tri, shift]);
    let mask = g.cu(0xff_ffff);
    let tri = g.e(op::BITWISE_AND, u, &[tri, mask]);
    let words = g.cu(setup::record_words(c) as u32);
    let rec = g.e(op::I_MUL, u, &[tri, words]);
    let rec = g.uadd(rec, REGS_WORDS as u32);
    let fc = g.builtin_input(v4, BUILTIN_FRAG_COORD);
    let px_x = {
        let x = g.extract(f, fc, 0);
        g.e(op::CONVERT_F_TO_S, i, &[x])
    };
    let px = px_x;
    let py = {
        let y = g.extract(f, fc, 1);
        g.e(op::CONVERT_F_TO_S, i, &[y])
    };
    let physical_y = py;
    let mut r = Record::read(&mut g, rec);
    let (py, covered) = sample_position(&mut g, pass, px, physical_y, &mut r);
    // The depth: the plane clamped to 0..2^24-1 and truncated
    // (Rasterizer.cpp:153), read by fog and the z test.
    let z24i = {
        let v = r.at(&mut g, setup::z_plane(c), px, py);
        let (z, m) = (g.cf(0.0), g.cf(16_777_215.0));
        let v = g.ext(f, GLSL_FCLAMP, &[v, z, m]);
        g.e(op::CONVERT_F_TO_S, i, &[v])
    };
    // Colours: each component's plane at the pixel, clamped to 0..255 and
    // truncated (Rasterizer.cpp:175-182).
    let mut cols: Vec<Lanes> = Vec::new();
    for k in 0..c.channels.len() {
        let mut l = [0; 4];
        for (comp, out) in l.iter_mut().enumerate() {
            let v = r.at(&mut g, setup::color_plane(k, comp), px, py);
            let (z, m) = (g.cf(0.0), g.cf(255.0));
            let v = g.ext(f, GLSL_FCLAMP, &[v, z, m]);
            *out = g.e(op::CONVERT_F_TO_S, i, &[v]);
        }
        cols.push(l);
    }
    // Texture coordinates at the pixel and at the 2x2 block's pixels (0,
    // 0), (1, 0) and (0, 1), which give the level of detail
    // (Rasterizer.cpp:216-239, :416-417).
    let used: Vec<u8> = {
        let carry = !c.texgens.is_empty() && c.stages.iter().any(|s| s.indirect.add_prev);
        let mut v: Vec<u8> = c
            .stages
            .iter()
            .filter(|s| s.texmap.is_some() || carry)
            .map(|s| s.texcoord)
            .chain(c.indirect.iter().map(|s| s.texcoord))
            .collect();
        v.sort_unstable();
        v.dedup();
        v
    };
    for &t in &used {
        if usize::from(t) >= c.texgens.len() {
            return Err(Unsupported(format!("a stage reads absent texcoord {t}")));
        }
    }
    let mut coords: Vec<Option<indirect::Block>> = vec![None; c.texgens.len()];
    if !used.is_empty() {
        let m2 = g.ci(-2);
        let bx = g.ibin(op::BITWISE_AND, px, m2);
        let by = g.ibin(op::BITWISE_AND, py, m2);
        let one = g.ci(1);
        let bx1 = g.ibin(op::I_ADD, bx, one);
        let by1 = g.ibin(op::I_ADD, by, one);
        let points = [(px, py), (bx, by), (bx1, by), (bx, by1)];
        let inv_w: Vec<u32> = points
            .iter()
            .map(|&(x, y)| {
                let w = r.at(&mut g, 0, x, y);
                let one = g.cf(1.0);
                div_rn(&mut g, one, w)
            })
            .collect();
        for &t in &used {
            let t = usize::from(t);
            let mut uv = [[0u32; 2]; 4];
            for (k, &(x, y)) in points.iter().enumerate() {
                let iw = inv_w[k];
                let q = r.at(&mut g, setup::tex_plane(c, t, 2), x, y);
                let q = g.fbin(op::F_MUL, q, iw);
                g.m.deco(q, DECO_NO_CONTRACTION, &[]);
                let zf = g.cf(0.0);
                let nz = g.e(op::F_ORD_NOT_EQUAL, g.b, &[q, zf]);
                let d = div_rn(&mut g, iw, q);
                let proj = g.e(op::SELECT, f, &[nz, d, iw]);
                for (j, o) in uv[k].iter_mut().enumerate() {
                    let v = r.at(&mut g, setup::tex_plane(c, t, j), x, y);
                    *o = g.fbin(op::F_MUL, v, proj);
                    g.m.deco(*o, DECO_NO_CONTRACTION, &[]);
                }
            }
            // (s32)(uv * 128): s17.7, truncated toward zero.
            let k128 = g.cf(128.0);
            let fixed = |g: &mut G, x: u32| {
                let x = g.fbin(op::F_MUL, x, k128);
                g.e(op::CONVERT_F_TO_S, i, &[x])
            };
            let mut fixed_uv = [uv[0].map(|x| fixed(&mut g, x)); 4];
            if indirect::needs_block(c) {
                for k in 1..4 {
                    fixed_uv[k] = uv[k].map(|x| fixed(&mut g, x));
                }
            }
            let step = |g: &mut G, a: u32, b: u32| {
                let d = g.fbin(op::F_SUB, a, b);
                g.m.deco(d, DECO_NO_CONTRACTION, &[]);
                g.ext(f, GLSL_FABS, &[d])
            };
            let dudx = step(&mut g, uv[1][0], uv[2][0]);
            let dvdx = step(&mut g, uv[1][1], uv[2][1]);
            let dudy = step(&mut g, uv[1][0], uv[3][0]);
            let dvdy = step(&mut g, uv[1][1], uv[3][1]);
            coords[t] = Some(indirect::Block {
                uv: fixed_uv,
                d: [dudx, dvdx, dudy, dvdy],
            });
        }
    }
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
    let mut indirect = indirect::Pipeline::new(&mut g, c, &maps, &coords);
    let mut raw_tex = [zero; 4];
    for (n, s) in c.stages.iter().enumerate() {
        let coord = coords.get(usize::from(s.texcoord)).copied().flatten();
        let (tc, bump) = indirect.advance(&mut g, s.indirect, coord, s.channel);
        let live_ras =
            s.color.abcd.iter().any(|&v| matches!(v, 10 | 11)) || alpha_inputs(s).contains(&5);
        let ras: Lanes = match if live_ras { s.channel } else { 7 } {
            7 => [zero; 4],
            ch @ 0..=1 => {
                let v = *cols
                    .get(ch as usize)
                    .ok_or_else(|| Unsupported(format!("stage {n} reads absent channel {ch}")))?;
                swap(&v, &c.swaps[s.ras_swap as usize])
            }
            5 | 6 => [bump; 4],
            ch => return Err(Unsupported(format!("stage {n}'s rasterized input {ch}"))),
        };
        let tex: Lanes = match s.texmap {
            Some(m) => {
                let tc = tc.expect("checked above");
                let var = maps[m as usize];
                raw_tex = sample_map(&mut g, var, m, &tc);
                swap(&raw_tex, &c.swaps[s.tex_swap as usize])
            }
            // VideoCommon returns white here, not the previous texel
            // retained by the software renderer (Tev.cpp:451-478).
            None if !c.texgens.is_empty() => [c255; 4],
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
                    false,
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
            combine(&mut g, &s.alpha, [ia[0], ia[1], ia[2], ia[3]], true)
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
        *p = g.ibin(op::BITWISE_AND, *p, c255);
    }
    let alpha_ok = alpha_test(&mut g, c, px[3]);
    let late = match c.z_texture {
        Some((fmt, add)) => z_texture(&mut g, raw_tex, fmt, add, z24i),
        None => z24i,
    };
    if let Some((kind, ortho)) = c.fog {
        let z24 = g.e(op::CONVERT_S_TO_F, f, &[late]);
        fog(
            &mut g,
            kind,
            ortho,
            z24,
            c.fog_range.then_some(px_x),
            &mut px,
        );
    }
    if access == pe {
        pixel_engine(
            &mut g,
            &efb,
            px,
            [z24i, late],
            alpha_ok,
            [px_x, physical_y, covered],
            access == pe,
        );
    } else {
        let samples = g.m.spec_u32(1, 2);
        let one = g.cu(1);
        let is_ms = g.e(op::I_NOT_EQUAL, g.b, &[samples, one]);
        if access == Pe::Interlock {
            g.m.emit_void(OP_BEGIN_INTERLOCK, &[]);
        }
        let [ms, single, end] = core::array::from_fn(|_| g.m.id());
        g.m.emit_void(op::SELECTION_MERGE, &[end, 0]);
        g.m.emit_void(op::BRANCH_CONDITIONAL, &[is_ms, ms, single]);
        g.m.emit_void(op::LABEL, &[single]);
        pixel_engine(
            &mut g,
            &efb,
            px,
            [z24i, late],
            alpha_ok,
            [px_x, physical_y, covered],
            access == pe,
        );
        g.m.emit_void(op::BRANCH, &[end]);
        g.m.emit_void(op::LABEL, &[ms]);
        let ty = g.m.t_array(i, 1);
        let mask = g.builtin_input(ty, 20);
        let bits = g.extract(i, mask, 0);
        let entry = g.m.block();
        let [head, body, cont, done, next] = core::array::from_fn(|_| g.m.id());
        g.m.emit_void(op::BRANCH, &[head]);
        g.m.emit_void(op::LABEL, &[head]);
        let left = g.e(op::PHI, i, &[bits, entry, next, cont]);
        let zero = g.ci(0);
        let more = g.e(op::I_NOT_EQUAL, g.b, &[left, zero]);
        g.m.emit_void(op::LOOP_MERGE, &[done, cont, 0]);
        g.m.emit_void(op::BRANCH_CONDITIONAL, &[more, body, done]);
        g.m.emit_void(op::LABEL, &[body]);
        let sample = g.ext(i, 73, &[left]);
        let stride = g.ci(640);
        let offset = g.ibin(op::I_MUL, sample, stride);
        let x = g.ibin(op::I_ADD, px_x, offset);
        let z = r.sample_depth(&mut g, setup::z_plane(c), px_x, py, sample);
        let zlate = match c.z_texture {
            Some((fmt, add)) => z_texture(&mut g, raw_tex, fmt, add, z),
            None => z,
        };
        pixel_engine(
            &mut g,
            &efb,
            px,
            [z, zlate],
            alpha_ok,
            [x, py, covered],
            false,
        );
        g.m.emit_void(op::BRANCH, &[cont]);
        g.m.emit_void(op::LABEL, &[cont]);
        let one = g.ci(1);
        let less = g.ibin(op::I_SUB, left, one);
        inst(&mut g.m.body, op::BITWISE_AND, &[i, next, left, less]);
        g.m.emit_void(op::BRANCH, &[head]);
        g.m.emit_void(op::LABEL, &[done]);
        g.m.emit_void(op::BRANCH, &[end]);
        g.m.emit_void(op::LABEL, &[end]);
        if access == Pe::Interlock {
            g.m.emit_void(OP_END_INTERLOCK, &[]);
        }
    }
    Ok(g.finish(main, 4))
}

/// The last enabled sample, before the TEV swap. Only the low 24 bits
/// survive the bias and optional plane depth (Tev.cpp:551-572).
fn z_texture(g: &mut G, tex: Lanes, fmt: u8, add: bool, plane: u32) -> u32 {
    let channels: &[usize] = match fmt {
        0 => &[3],
        1 => &[3, 0],
        _ => &[0, 1, 2],
    };
    let mut z = tex[channels[0]];
    let byte = g.ci(8);
    for &lane in &channels[1..] {
        z = g.ibin(op::SHIFT_LEFT_LOGICAL, z, byte);
        z = g.ibin(op::BITWISE_OR, z, tex[lane]);
    }
    let bias = g.reg_c(REGS_BP + 0xF4);
    let bias = g.e(op::BITCAST, g.i, &[bias]);
    z = g.ibin(op::I_ADD, z, bias);
    if add {
        z = g.ibin(op::I_ADD, z, plane);
    }
    let mask = g.ci(0xFF_FFFF);
    g.ibin(op::BITWISE_AND, z, mask)
}

/// AA uses three vertically stacked sample planes. Each viewport is shifted
/// for one of the four pixels in the 2x2 pattern. Convert its physical row to
/// an EFB row and evaluate the planes at the selected twelfths, not at centre.
fn sample_position(g: &mut G, pass: u32, x: u32, y: u32, r: &mut Record) -> (u32, u32) {
    let (u, i, f, b) = (g.u, g.i, g.f, g.b);
    let (zero, one, two, three) = (g.cu(0), g.cu(1), g.cu(2), g.cu(3));
    let single = g.e(op::I_EQUAL, b, &[pass, zero]);
    let index = g.e(op::I_SUB, u, &[pass, one]);
    let index = g.e(op::SELECT, u, &[single, zero, index]);
    let parity = g.e(op::BITWISE_AND, u, &[index, three]);
    let sample = g.e(op::SHIFT_RIGHT_LOGICAL, u, &[index, two]);
    let height = g.cu(528);
    let offset = g.e(op::I_MUL, u, &[sample, height]);
    let offset = g.e(op::BITCAST, i, &[offset]);
    let row = g.ibin(op::I_SUB, y, offset);
    let bit = |g: &mut G, v| {
        let v = g.e(op::BITCAST, u, &[v]);
        g.e(op::BITWISE_AND, u, &[v, one])
    };
    let (xb, yb) = (bit(g, x), bit(g, row));
    let yb = g.e(op::SHIFT_LEFT_LOGICAL, u, &[yb, one]);
    let xy = g.e(op::BITWISE_OR, u, &[xb, yb]);
    let matches = g.e(op::I_EQUAL, b, &[xy, parity]);
    let covered = g.e(op::LOGICAL_OR, b, &[single, matches]);
    let addr = g.uadd(parity, REGS_BP + 1);
    let pattern = g.reg(addr);
    let shift = g.e(op::SHIFT_LEFT_LOGICAL, u, &[sample, three]);
    let pos = g.e(op::SHIFT_RIGHT_LOGICAL, u, &[pattern, shift]);
    let adjust = |g: &mut G, base, pos| {
        let mask = g.cu(15);
        let value = g.e(op::BITWISE_AND, u, &[pos, mask]);
        let value = g.e(op::CONVERT_U_TO_F, f, &[value]);
        let unit = g.cf(1.0 / 12.0);
        let value = g.fbin(op::F_MUL, value, unit);
        let center = g.cf(0.495);
        let delta = g.fbin(op::F_SUB, value, center);
        let shifted = g.fbin(op::F_ADD, base, delta);
        g.e(op::SELECT, f, &[single, base, shifted])
    };
    r.x_off = adjust(g, r.x_off, pos);
    let four = g.cu(4);
    let pos = g.e(op::SHIFT_RIGHT_LOGICAL, u, &[pos, four]);
    r.y_off = adjust(g, r.y_off, pos);
    (row, covered)
}

/// The EFB's two images as the fragment program reaches them ([`Pe`]).
struct Efb {
    pe: Pe,
    /// The colour and depth image variables (storage images or input
    /// attachments), bindings 9 and 10.
    img: [u32; 2],
    /// Fetch: the colour attachment outputs, locations 0 and 1.
    out: [u32; 2],
    img_ty: u32,
    feedback: u32,
}

/// SPIR-V numbers the EFB access needs.
const CAP_INPUT_ATTACHMENT: u32 = 40;
const CAP_PIXEL_INTERLOCK: u32 = 5378;
const MODE_PIXEL_INTERLOCK_ORDERED: u32 = 5366;
const OP_BEGIN_INTERLOCK: u16 = 5364;
const OP_END_INTERLOCK: u16 = 5365;
const OP_EXTENSION: u16 = 10;
const OP_IMAGE_READ: u16 = 98;
const OP_IMAGE_WRITE: u16 = 99;
const DECO_INPUT_ATTACHMENT_INDEX: u32 = 43;
const DECO_COHERENT: u32 = 23;
const DIM_2D: u32 = 1;
const DIM_SUBPASS: u32 = 6;
const FORMAT_R32UI: u32 = 33;
/// The EFB's first binding.
pub const EFB_BINDING: u32 = 9;

impl Efb {
    fn declare(g: &mut G, pe: Pe) -> Efb {
        let u = g.u;
        let img_ty = match pe {
            Pe::Fetch => {
                inst(&mut g.m.caps, op::CAPABILITY, &[CAP_INPUT_ATTACHMENT]);
                g.m.t_image([u, DIM_SUBPASS, 0, 0, 0, 2, 0])
            }
            Pe::CoveredInterlock | Pe::CoveredOrdered => unreachable!(),
            Pe::Interlock | Pe::Ordered => {
                if pe == Pe::Interlock {
                    inst(&mut g.m.caps, op::CAPABILITY, &[CAP_PIXEL_INTERLOCK]);
                    let mut a = Vec::new();
                    a.extend(str_words("SPV_EXT_fragment_shader_interlock"));
                    let mut words = Vec::new();
                    inst(&mut words, OP_EXTENSION, &a);
                    words.extend_from_slice(&g.m.ext);
                    g.m.ext = words;
                    g.frag_modes.push(MODE_PIXEL_INTERLOCK_ORDERED);
                }
                g.m.t_image([u, DIM_2D, 0, 0, 0, 2, FORMAT_R32UI])
            }
        };
        let mut img = [0; 2];
        let mut out = [0; 2];
        for k in 0..2 {
            let v = g.var(UNIFORM_CONSTANT, img_ty);
            g.m.deco(v, DECO_SET, &[0]);
            g.m.deco(v, DECO_BINDING, &[EFB_BINDING + k as u32]);
            if pe == Pe::Interlock {
                // Reads must see the writes the interlock orders before
                // them, not a cached copy.
                g.m.deco(v, DECO_COHERENT, &[]);
            }
            if pe == Pe::Fetch {
                g.m.deco(v, DECO_INPUT_ATTACHMENT_INDEX, &[k as u32]);
                let o = g.var(OUTPUT, u);
                g.m.deco(o, DECO_LOCATION, &[k as u32]);
                out[k] = o;
            }
            img[k] = v;
        }
        let arr = g.m.t_runtime_array(u);
        let block = g.m.t_struct_unique(&[arr]);
        g.m.deco(block, DECO_BLOCK, &[]);
        g.m.member_deco(block, 0, DECO_OFFSET, &[0]);
        let feedback = g.var(STORAGE_BUFFER, block);
        g.m.deco(feedback, DECO_SET, &[0]);
        g.m.deco(feedback, DECO_BINDING, &[EFB_BINDING + 2]);
        Efb {
            pe,
            feedback,
            img,
            out,
            img_ty,
        }
    }

    /// Device-scope relaxed reduction. BP updates fence the whole block outside the render pass.
    fn reduce(&self, g: &mut G, op: u16, index: u32, value: u32) -> u32 {
        let zero = g.cu(0);
        let device = g.cu(1);
        let ptr = g.e(op::ACCESS_CHAIN, g.p_u, &[self.feedback, zero, index]);
        g.e(op, g.u, &[ptr, device, zero, value])
    }

    /// Count pixels before changing units. A carry from the pixel word matters: the PE exposes
    /// 32 bits of *quads*, not 30. Only the invocation which wrapped the word adds the carry.
    fn count(&self, g: &mut G, index: u32, reached: u32) {
        let increment = g.m.id();
        let done = g.m.id();
        g.m.emit_void(op::SELECTION_MERGE, &[done, 0]);
        g.m.emit_void(op::BRANCH_CONDITIONAL, &[reached, increment, done]);
        g.m.emit_void(op::LABEL, &[increment]);
        let one = g.cu(1);
        let old = self.reduce(g, op::ATOMIC_I_ADD, index, one);
        let max = g.cu(u32::MAX);
        let wraps = g.e(op::I_EQUAL, g.b, &[old, max]);
        let carry = g.m.id();
        let merge = g.m.id();
        g.m.emit_void(op::SELECTION_MERGE, &[merge, 0]);
        g.m.emit_void(op::BRANCH_CONDITIONAL, &[wraps, carry, merge]);
        g.m.emit_void(op::LABEL, &[carry]);
        let high = g.uadd(index, 1);
        self.reduce(g, op::ATOMIC_I_ADD, high, one);
        g.m.emit_void(op::BRANCH, &[merge]);
        g.m.emit_void(op::LABEL, &[merge]);
        g.m.emit_void(op::BRANCH, &[done]);
        g.m.emit_void(op::LABEL, &[done]);
    }

    /// Dolphin SW Tev.cpp:674-677: survivors cover the inclusive bounds of their 2x2 group.
    fn bounds(&self, g: &mut G, alive: u32, x: u32, y: u32) {
        let update = g.m.id();
        let done = g.m.id();
        g.m.emit_void(op::SELECTION_MERGE, &[done, 0]);
        g.m.emit_void(op::BRANCH_CONDITIONAL, &[alive, update, done]);
        g.m.emit_void(op::LABEL, &[update]);
        let even = g.cu(!1);
        let one = g.cu(1);
        for (axis, coord) in [(0, x), (2, y)] {
            let coord = g.e(op::BITCAST, g.u, &[coord]);
            let lo = g.e(op::BITWISE_AND, g.u, &[coord, even]);
            let hi = g.e(op::BITWISE_OR, g.u, &[coord, one]);
            let left = g.cu(axis);
            let right = g.cu(axis + 1);
            self.reduce(g, op::ATOMIC_U_MIN, left, lo);
            self.reduce(g, op::ATOMIC_U_MAX, right, hi);
        }
        g.m.emit_void(op::BRANCH, &[done]);
        g.m.emit_void(op::LABEL, &[done]);
    }

    fn coord(&self, g: &mut G, x: u32, y: u32) -> u32 {
        let v2i = g.m.t_vec(g.i, 2);
        if self.pe == Pe::Fetch {
            // A subpass read's coordinate must be the constant (0, 0).
            let z = g.ci(0);
            g.m.c_composite(v2i, &[z, z])
        } else {
            g.e(op::COMPOSITE_CONSTRUCT, v2i, &[x, y])
        }
    }

    /// Image `k`'s word at (x, y), as a signed integer (24 bits used).
    fn read(&self, g: &mut G, k: usize, x: u32, y: u32) -> u32 {
        let uv4 = g.m.t_vec(g.u, 4);
        let im = g.e(op::LOAD, self.img_ty, &[self.img[k]]);
        let co = self.coord(g, x, y);
        let t = g.e(OP_IMAGE_READ, uv4, &[im, co]);
        let w = g.extract(g.u, t, 0);
        g.e(op::BITCAST, g.i, &[w])
    }

    fn write(&self, g: &mut G, k: usize, x: u32, y: u32, v: u32) {
        let w = g.e(op::BITCAST, g.u, &[v]);
        if self.pe == Pe::Fetch {
            g.m.emit_void(op::STORE, &[self.out[k], w]);
            return;
        }
        let uv4 = g.m.t_vec(g.u, 4);
        let z = g.cu(0);
        let t = g.e(op::COMPOSITE_CONSTRUCT, uv4, &[w, z, z, z]);
        let im = g.e(op::LOAD, self.img_ty, &[self.img[k]]);
        let co = self.coord(g, x, y);
        g.m.emit_void(OP_IMAGE_WRITE, &[im, co, t]);
    }
}

/// The pixel engine for the pixel (x, y) with the TEV's (and fog's) colour
/// `src` (R, G, B, A, 0..255), the depth `z` (24 bits) and whether the
/// alpha test passed, as Dolphin's software renderer (the oracle) does it,
/// reading BP 0x40 (z mode), 0x41 (blend mode), 0x42 (destination alpha)
/// and 0x43 (pixel format, early z) at run time:
/// - the z test (SWEfbInterface.cpp:666-711) before the alpha test when
///   early (BP 0x43 bit 6; Rasterizer.cpp:155-166), else after it and fog
///   (Tev.cpp:662-672); a passing test writes the depth when z update is
///   on; a disabled test neither tests nor writes;
/// - the destination read back as 8 bits a channel: RGB8 with alpha 255,
///   RGBA6 widened by (v << 2) | (v >> 4) (:147-172);
/// - blending (:230-332) in integers with each factor + (factor >> 7),
///   (s * sf + d * df) >> 8, clamped; subtraction d - s clamped at 0
///   (:389-396); else the logic op on the four bytes (:334-387); else the
///   source; then the destination alpha (:435-436);
/// - with colour update, the RGBA6 dither ((c - (c >> 6)) + bayer[y & 1][x
///   & 1]) & 0xfc on R, G and B when BP 0x41 bit 2 is on (:398-410);
/// - the store: RGB8 keeps 24 bits of colour and no alpha; RGBA6 six bits
///   a channel, colour only or alpha only keeping the other bits (:40-145).
fn pixel_engine(
    g: &mut G,
    efb: &Efb,
    src: Lanes,
    [plane, late]: [u32; 2],
    alpha_ok: u32,
    [x, y, covered]: [u32; 3],
    lock: bool,
) {
    let (i, b) = (g.i, g.b);
    let c = |g: &mut G, v: i32| g.ci(v);
    let and = |g: &mut G, a: u32, k: i32| {
        let k = g.ci(k);
        g.ibin(op::BITWISE_AND, a, k)
    };
    let shr = |g: &mut G, a: u32, n: i32| {
        let n = g.ci(n);
        g.ibin(op::SHIFT_RIGHT_ARITHMETIC, a, n)
    };
    let shl = |g: &mut G, a: u32, n: i32| {
        let n = g.ci(n);
        g.ibin(op::SHIFT_LEFT_LOGICAL, a, n)
    };
    let or = |g: &mut G, a: u32, v: u32| g.ibin(op::BITWISE_OR, a, v);
    let bit = |g: &mut G, w: u32, at: i32| {
        let v = shr(g, w, at);
        let v = and(g, v, 1);
        let z = g.ci(0);
        g.e(op::I_NOT_EQUAL, g.b, &[v, z])
    };
    let sel = |g: &mut G, cnd: u32, a: u32, v: u32| g.e(op::SELECT, g.i, &[cnd, a, v]);
    let selb = |g: &mut G, cnd: u32, a: u32, v: u32| g.e(op::SELECT, g.b, &[cnd, a, v]);
    let eqk = |g: &mut G, a: u32, k: i32| {
        let k = g.ci(k);
        g.e(op::I_EQUAL, g.b, &[a, k])
    };
    let land = |g: &mut G, a: u32, v: u32| g.e(op::LOGICAL_AND, g.b, &[a, v]);
    let lnot = |g: &mut G, a: u32| g.e(op::LOGICAL_NOT, g.b, &[a]);
    let ri = |g: &mut G, w: u32| {
        let r = g.reg_c(REGS_BP + w);
        g.e(op::BITCAST, g.i, &[r])
    };
    let zm = ri(g, 0x40);
    let cm = ri(g, 0x41);
    let dsta = ri(g, 0x42);
    let pc = ri(g, 0x43);
    let test = bit(g, zm, 0);
    let func = {
        let v = shr(g, zm, 1);
        and(g, v, 7)
    };
    let upd = bit(g, zm, 4);
    let early = bit(g, pc, 6);
    let z = sel(g, early, plane, late);
    let fmt = and(g, pc, 7);
    let rgba6 = eqk(g, fmt, 1);
    let rgb565 = eqk(g, fmt, 2);
    if lock && efb.pe == Pe::Interlock {
        g.m.emit_void(OP_BEGIN_INTERLOCK, &[]);
    }
    let cold = efb.read(g, 0, x, y);
    let zold = efb.read(g, 1, x, y);
    // Compare the codes, not expanded depths: different Z24 values in
    // the same bin must pass EQUAL. The saturated exponent includes the
    // otherwise implicit zero bit in the mantissa (VideoCommon.h).
    let zraw = zold;
    let zold16 = and(g, zold, 65535);
    let zold = sel(g, rgb565, zold16, zold);
    let z16 = {
        let mode = shr(g, pc, 3);
        let mode = and(g, mode, 7);
        let mut ones = g.ci(0);
        for n in 1..=12 {
            let prefix = shr(g, z, 24 - n);
            let full = eqk(g, prefix, (1 << n) - 1);
            let count = g.ci(n);
            ones = sel(g, full, count, ones);
        }
        let mut code = shr(g, z, 8);
        for (kind, limit, bits) in [(1, 3, 14), (2, 7, 13), (3, 12, 12)] {
            let cap = g.ci(limit);
            let exp = g.ext(i, glsl::S_MIN, &[ones, cap]);
            let maxed = eqk(g, exp, limit);
            let hi = g.ci(24 - bits);
            let lo = g.ci(23 - bits);
            let top = sel(g, maxed, hi, lo);
            let shift = g.ibin(op::I_SUB, top, exp);
            let value = g.ibin(op::SHIFT_RIGHT_ARITHMETIC, z, shift);
            let mantissa = and(g, value, (1 << bits) - 1);
            let prefix = shl(g, exp, bits);
            let packed = or(g, prefix, mantissa);
            let active = eqk(g, mode, kind);
            code = sel(g, active, packed, code);
        }
        code
    };
    let z = sel(g, rgb565, z16, z);
    // The z test: z (new) against the stored depth.
    let zpass = {
        let mut r = g.m.c_bool(false);
        for (k, opc) in [
            (1, op::S_LESS_THAN),
            (2, op::I_EQUAL),
            (3, op::S_LESS_THAN_EQUAL),
            (4, op::S_GREATER_THAN),
            (5, op::I_NOT_EQUAL),
            (6, op::S_GREATER_THAN_EQUAL),
        ] {
            let t = g.e(opc, b, &[z, zold]);
            let is = eqk(g, func, k);
            r = selb(g, is, t, r);
        }
        let is7 = eqk(g, func, 7);
        let t = g.m.c_bool(true);
        selb(g, is7, t, r)
    };
    let zpass = land(g, zpass, covered);
    let fails = {
        let nz = lnot(g, zpass);
        land(g, test, nz)
    };
    let early_fail = land(g, early, fails);
    let late_fail = {
        let ne = lnot(g, early);
        land(g, ne, fails)
    };
    let alive = {
        let ef = lnot(g, early_fail);
        let lf = lnot(g, late_fail);
        let a = land(g, ef, alpha_ok);
        let a = land(g, a, covered);
        land(g, a, lf)
    };
    // The depth written: a passing enabled test with update, reached (the
    // early test is reached whatever the alpha test says).
    let zwrite = {
        let reached = g.e(op::LOGICAL_OR, b, &[early, alpha_ok]);
        let t = land(g, test, upd);
        let t = land(g, t, zpass);
        land(g, t, reached)
    };
    let spare = and(g, zraw, 0xff_0000);
    let packed = or(g, spare, z16);
    let zw = sel(g, rgb565, packed, z);
    let znew = sel(g, zwrite, zw, zraw);
    // The destination as 8 bits a channel, R, G, B, A.
    let six = |g: &mut G, at: i32| {
        let v = shr(g, cold, at);
        let v = and(g, v, 63);
        let hi = shl(g, v, 2);
        let lo = shr(g, v, 4);
        or(g, hi, lo)
    };
    let eight = |g: &mut G, at: i32| {
        let v = shr(g, cold, at);
        and(g, v, 255)
    };
    let c255 = c(g, 255);
    let dst: Lanes = {
        let r6 = six(g, 18);
        let g6 = six(g, 12);
        let b6 = six(g, 6);
        let a6 = six(g, 0);
        let five = |g: &mut G, at: i32| {
            let v = shr(g, cold, at);
            let v = and(g, v, 31);
            let hi = shl(g, v, 3);
            let lo = shr(g, v, 2);
            or(g, hi, lo)
        };
        let (r5, green, b5) = (five(g, 11), six(g, 5), five(g, 0));
        let (r8, g8, b8) = (eight(g, 16), eight(g, 8), eight(g, 0));
        let r8 = sel(g, rgb565, r5, r8);
        let g8 = sel(g, rgb565, green, g8);
        let b8 = sel(g, rgb565, b5, b8);
        [
            sel(g, rgba6, r6, r8),
            sel(g, rgba6, g6, g8),
            sel(g, rgba6, b6, b8),
            sel(g, rgba6, a6, c255),
        ]
    };
    let blend_en = bit(g, cm, 0);
    let logic_en = bit(g, cm, 1);
    let dither = bit(g, cm, 2);
    let cupd = bit(g, cm, 3);
    let aupd = bit(g, cm, 4);
    let sub = bit(g, cm, 11);
    let df = {
        let v = shr(g, cm, 5);
        and(g, v, 7)
    };
    let sf = {
        let v = shr(g, cm, 8);
        and(g, v, 7)
    };
    let lop = {
        let v = shr(g, cm, 12);
        and(g, v, 15)
    };
    let inv = |g: &mut G, v: u32| g.ibin(op::I_SUB, c255, v);
    let zero = c(g, 0);
    let (sa, da) = (src[3], dst[3]);
    let mut out: Lanes = [0; 4];
    for k in 0..4 {
        let (s, d) = (src[k], dst[k]);
        let pick = |g: &mut G, f: u32, own: u32| {
            let own_i = inv(g, own);
            let sa_i = inv(g, sa);
            let da_i = inv(g, da);
            let vals = [zero, c255, own, own_i, sa, sa_i, da, da_i];
            let mut r = zero;
            for (n, &v) in vals.iter().enumerate().skip(1) {
                let is = eqk(g, f, n as i32);
                r = sel(g, is, v, r);
            }
            let h = shr(g, r, 7);
            g.ibin(op::I_ADD, r, h)
        };
        let sfac = pick(g, sf, d);
        let dfac = pick(g, df, s);
        let blended = {
            let a = g.ibin(op::I_MUL, s, sfac);
            let bb = g.ibin(op::I_MUL, d, dfac);
            let t = g.ibin(op::I_ADD, a, bb);
            let t = shr(g, t, 8);
            g.ext(i, GLSL_SMIN, &[t, c255])
        };
        let subbed = {
            let t = g.ibin(op::I_SUB, d, s);
            g.ext(i, GLSL_SMAX, &[t, zero])
        };
        let logic = {
            let ns = inv(g, s);
            let nd = inv(g, d);
            let s_and_d = g.ibin(op::BITWISE_AND, s, d);
            let s_or_d = or(g, s, d);
            let s_xor_d = g.ibin(op::BITWISE_XOR, s, d);
            let vals = [
                zero,
                s_and_d,
                g.ibin(op::BITWISE_AND, s, nd),
                s,
                g.ibin(op::BITWISE_AND, ns, d),
                d,
                s_xor_d,
                s_or_d,
                inv(g, s_or_d),
                inv(g, s_xor_d),
                nd,
                or(g, s, nd),
                ns,
                or(g, ns, d),
                inv(g, s_and_d),
                c255,
            ];
            let mut r = zero;
            for (n, &v) in vals.iter().enumerate().skip(1) {
                let is = eqk(g, lop, n as i32);
                r = sel(g, is, v, r);
            }
            r
        };
        let bl = sel(g, sub, subbed, blended);
        let lo = sel(g, logic_en, logic, s);
        out[k] = sel(g, blend_en, bl, lo);
    }
    // The destination alpha register.
    let dsta_on = bit(g, dsta, 8);
    let dsta_v = and(g, dsta, 255);
    out[3] = sel(g, dsta_on, dsta_v, out[3]);
    // RGB565 doubles the Bayer increment on its two five-bit channels.
    let dith = {
        let xb = and(g, x, 1);
        let yb = and(g, y, 1);
        let x1 = eqk(g, xb, 1);
        let y1 = eqk(g, yb, 1);
        let (k0, k1, k2, k3) = (c(g, 0), c(g, 1), c(g, 2), c(g, 3));
        let row1 = sel(g, x1, k1, k3);
        let row0 = sel(g, x1, k2, k0);
        sel(g, y1, row1, row0)
    };
    let reduced = g.e(op::LOGICAL_OR, b, &[rgba6, rgb565]);
    let do_dither = land(g, dither, reduced);
    for (channel, v) in out.iter_mut().take(3).enumerate() {
        let h = shr(g, *v, 6);
        let t = g.ibin(op::I_SUB, *v, h);
        let mut t = g.ibin(op::I_ADD, t, dith);
        if channel != 1 {
            let high = shr(g, *v, 5);
            let v5 = g.ibin(op::I_SUB, *v, high);
            let bias = shl(g, dith, 1);
            let v5 = g.ibin(op::I_ADD, v5, bias);
            t = sel(g, rgb565, v5, t);
        }
        *v = sel(g, do_dither, t, *v);
    }
    // The store.
    let [r, gg, bb, a] = out;
    let rgb8 = {
        let r = shl(g, r, 16);
        let gg = shl(g, gg, 8);
        let t = or(g, r, gg);
        or(g, t, bb)
    };
    let six_of = |g: &mut G, v: u32, at: i32| {
        let v = shr(g, v, 2);
        shl(g, v, at)
    };
    let col6 = {
        let r = six_of(g, r, 18);
        let gg = six_of(g, gg, 12);
        let bb = six_of(g, bb, 6);
        let t = or(g, r, gg);
        or(g, t, bb)
    };
    let a6 = six_of(g, a, 0);
    let full6 = or(g, col6, a6);
    let keep_a = and(g, cold, 0x3f);
    let col_only6 = or(g, col6, keep_a);
    let keep_c = and(g, cold, 0xff_ffc0);
    let a_only6 = or(g, keep_c, a6);
    let with_c6 = sel(g, aupd, full6, col_only6);
    let packed565 = {
        let spare = and(g, cold, 0xff_0000);
        let red = shr(g, r, 3);
        let red = shl(g, red, 11);
        let green = six_of(g, gg, 5);
        let blue = shr(g, bb, 3);
        let hi = or(g, spare, red);
        let lo = or(g, green, blue);
        or(g, hi, lo)
    };
    let opaque = sel(g, rgb565, packed565, rgb8);
    let with_c = sel(g, rgba6, with_c6, opaque);
    let a_only = sel(g, rgba6, a_only6, cold);
    let stored = sel(g, aupd, a_only, cold);
    let stored = sel(g, cupd, with_c, stored);
    let cnew = sel(g, alive, stored, cold);
    efb.write(g, 0, x, y, cnew);
    efb.write(g, 1, x, y, znew);
    if lock && efb.pe == Pe::Interlock {
        g.m.emit_void(OP_END_INTERLOCK, &[]);
    }
    let bbox = ri(g, 0x55);
    let tracking = bit(g, bbox, 24);
    let covered = land(g, tracking, alive);
    efb.bounds(g, covered, x, y);
    // SW Rasterizer.cpp:155-166, Tev.cpp:663-680: early tests precede alpha, late tests follow it.
    let top = g.cu(4);
    let bottom = g.cu(8);
    let input = g.e(op::SELECT, g.u, &[early, top, bottom]);
    let output = g.uadd(input, 2);
    let blend = g.cu(12);
    let reached = g.e(op::LOGICAL_OR, b, &[early, alpha_ok]);
    let ok = lnot(g, fails);
    let passed = land(g, reached, ok);
    efb.count(g, input, reached);
    efb.count(g, output, passed);
    efb.count(g, blend, alive);
}

/// Horizontal range correction following the software renderer
/// (Tev.cpp:596-627). Its table order and K scale are not hardware-confirmed.
fn range_depth(g: &mut G, ze: u32, x: u32) -> u32 {
    let base = g.reg_c(REGS_BP + 0xE8);
    let mask = g.cu(1023);
    let center = g.e(op::BITWISE_AND, g.u, &[base, mask]);
    let center = g.e(op::BITCAST, g.i, &[center]);
    let bias = g.ci(342);
    let center = g.ibin(op::I_SUB, center, bias);
    let distance = g.ibin(op::I_SUB, x, center);
    let distance = g.e(op::CONVERT_S_TO_F, g.f, &[distance]);
    let width = g.cu(0x101A);
    let width = g.regf(width);
    let offset = g.fbin(op::F_DIV, distance, width);
    let abs = g.ext(g.f, GLSL_FABS, &[offset]);
    let nine = g.cf(9.0);
    let zero = g.cf(0.0);
    let scaled = g.fbin(op::F_MUL, abs, nine);
    let index = g.fbin(op::F_SUB, nine, scaled);
    let index = g.ext(g.f, GLSL_FCLAMP, &[index, zero, nine]);
    let lo = g.e(op::CONVERT_F_TO_S, g.i, &[index]);
    let one = g.ci(1);
    let end = g.ci(9);
    let first = g.ci(0);
    let lo = g.ext(g.i, glsl::S_CLAMP, &[lo, first, end]);
    let hi = g.ibin(op::I_ADD, lo, one);
    let hi = g.ext(g.i, GLSL_SMIN, &[hi, end]);
    let entry = |g: &mut G, at: u32| {
        let pair = g.ibin(op::SHIFT_RIGHT_LOGICAL, at, one);
        let pair = g.e(op::BITCAST, g.u, &[pair]);
        let addr = g.uadd(pair, REGS_BP + 0xE9);
        let word = g.reg(addr);
        let odd = g.ibin(op::BITWISE_AND, at, one);
        let even = g.ibin(op::I_SUB, one, odd);
        let bits = g.ci(12);
        let shift = g.ibin(op::I_MUL, even, bits);
        let k = g.e(op::BIT_FIELD_U_EXTRACT, g.u, &[word, shift, bits]);
        let k = g.e(op::CONVERT_U_TO_F, g.f, &[k]);
        let scale = g.cf(4.0 / 256.0);
        g.fbin(op::F_MUL, k, scale)
    };
    let a = entry(g, lo);
    let b = entry(g, hi);
    let lo = g.e(op::CONVERT_S_TO_F, g.f, &[lo]);
    let t = g.fbin(op::F_SUB, index, lo);
    let one = g.cf(1.0);
    let inv = g.fbin(op::F_SUB, one, t);
    let a = g.fbin(op::F_MUL, a, inv);
    let b = g.fbin(op::F_MUL, b, t);
    let k = g.fbin(op::F_ADD, a, b);
    let k2 = g.fbin(op::F_MUL, k, k);
    let d2 = g.fbin(op::F_MUL, offset, offset);
    let sum = g.fbin(op::F_ADD, k2, d2);
    let hyp = g.ext(g.f, glsl::SQRT, &[sum]);
    let factor = g.fbin(op::F_DIV, hyp, k);
    g.fbin(op::F_MUL, ze, factor)
}

/// Mixes the fog colour into the TEV result, leaving alpha alone. The depth
/// the fog reads is the pixel's 24-bit Z; FOG_PARAM0 to 3 (BP 0xEE to
/// 0xF1) hold A and C as floats (24 bits, the top bits of an f32 with the
/// low 12 zero), B as an integer magnitude and a shift; the fog colour is
/// BP 0xF2. Linear fog takes `ze - c` clamped to 0..1; the others curve
/// it: 4 `1 - 2^(-8f)`, 5 `1 - 2^(-8f^2)`, 6 `2^(8(f-1))`, 7 with `1 - f`
/// squared (Dolphin's software renderer is the oracle).
fn fog(g: &mut G, kind: u8, ortho: bool, z24f: u32, range_x: Option<u32>, px: &mut [u32; 4]) {
    let (f, u) = (g.f, g.u);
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
    let ze = range_x.map_or(ze, |x| range_depth(g, ze, x));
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
    let mut result = [g.ci(0); 4];
    if s.color.abcd.contains(&14) {
        for (lane, value) in result[..3].iter_mut().enumerate() {
            *value = one(g, s.kcsel, lane)?;
        }
    }
    if alpha_inputs(s).contains(&6) {
        let ka = s.kasel;
        if (0x0C..=0x0F).contains(&ka) {
            return Err(Unsupported(format!("alpha konst select {ka:#x}")));
        }
        result[3] = one(g, ka, 3)?;
    }
    Ok(result)
}

/// Packed compares take A and B from the colour combiner instead.
fn alpha_inputs(s: &Stage) -> &[u8] {
    if s.alpha.bias == 3 && s.alpha.scale < 3 {
        &s.alpha.abcd[2..]
    } else {
        &s.alpha.abcd
    }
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
/// `alpha`: the alpha combiner, whose subtraction negates before the
/// shift ((-t) >> 8, rounding toward minus infinity) where the colour one
/// negates after it (-(t >> 8)) (Dolphin's software renderer, the oracle:
/// Tev.cpp:91-92 colour, :149 alpha).
fn combine(g: &mut G, cb: &Combiner, abcd: [u32; 4], alpha: bool) -> u32 {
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
    if cb.sub && alpha {
        t = g.e(op::S_NEGATE, i, &[t]);
        t = g.ibin(op::SHIFT_RIGHT_ARITHMETIC, t, eight);
    } else {
        t = g.ibin(op::SHIFT_RIGHT_ARITHMETIC, t, eight);
        if cb.sub {
            t = g.e(op::S_NEGATE, i, &[t]);
        }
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

/// Whether the alpha test passes (BP 0xF3: references
/// in bits 0-7 and 8-15, the ops, the logic that joins them).
fn alpha_test(g: &mut G, c: &Config, a: u32) -> u32 {
    let (op0, op1, logic) = c.alpha_test;
    let always = |o: u8| o == 7;
    let never = |o: u8| o == 0;
    let passes_always = match logic {
        0 => always(op0) && always(op1),
        1 => always(op0) || always(op1),
        _ => false,
    };
    if passes_always {
        return g.m.c_bool(true);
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
    match logic {
        0 => g.e(op::LOGICAL_AND, b, &[p0, p1]),
        1 => g.e(op::LOGICAL_OR, b, &[p0, p1]),
        2 => g.e(op::LOGICAL_NOT_EQUAL, b, &[p0, p1]),
        _ => g.e(OP_LOGICAL_EQUAL, b, &[p0, p1]),
    }
}

/// The texture lookup of map `m` at the coordinate `tc` (s17.7 texels and
/// the block's steps), done as the hardware does it in fixed point
/// (Dolphin's software renderer, the oracle: Rasterizer.cpp:207-256 and
/// TextureSampler.cpp): the level of detail from the steps (log2 in 28.4
/// from the float's exponent and top four mantissa bits, TX_MODE0's bias
/// in 1/32), the filter chosen by it, 7-bit fractions, the wrap modes by
/// mask and clamp, and the two mip levels mixed in 16ths. Texels come
/// from `OpImageFetch` on the level images of the decoded chain. Returns
/// the four 8-bit lanes.
fn sample_map(g: &mut G, var: u32, m: u8, tc: &TexAt) -> Lanes {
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
    let (sx, tx) = (tc.s, tc.t);
    let [dudx, dvdx, dudy, dvdy] = tc.d;
    let diag = {
        let b = and(g, m0, 0x100);
        let z = c(g, 0);
        g.e(op::I_NOT_EQUAL, g.b, &[b, z])
    };
    let sum_u = g.fbin(op::F_ADD, dudx, dudy);
    let sum_v = g.fbin(op::F_ADD, dvdx, dvdy);
    g.m.deco(sum_u, DECO_NO_CONTRACTION, &[]);
    g.m.deco(sum_v, DECO_NO_CONTRACTION, &[]);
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
