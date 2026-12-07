//! Translation of decoded R700 programs to SPIR-V (Vulkan, SPIR-V 1.5).
//!
//! Registers are 128 GPRs of four untyped 32-bit elements (§2.5, Table 2.6);
//! each element used becomes a `u32` function variable, set to zero at the
//! start, and every operation bit-casts to the type it works on. An ALU
//! instruction group reads all its sources before any of its results is
//! written (§4.3, §4.6.2), and its results become PV and PS for the next
//! group of the same clause.
//!
//! The arithmetic follows each instruction's page in §9.2 to the bit where
//! the page defines it; [`README.md`](../README.md) lists every rule and
//! every place the document leaves open and what relift does there.
//!
//! Interface:
//! * Vertex stage: `R0` = (VertexIndex, 0, 0, InstanceIndex). `CALL_FS`
//!   loads GPR `k + 1` from the input at location `SQ_VTX_SEMANTIC[k]` (the
//!   fetch shader GX2 builds loads each attribute's semantic into that GPR);
//!   the runtime gives each input the attribute's format as a 4-element
//!   float. `POS0` is `Position`; parameter `p` is written to location
//!   `SEMANTIC` of `SPI_VS_OUT_ID[p / 4]` byte `p % 4`.
//! * Pixel stage: input `i` (of `SPI_PS_INPUT_CNTL_i`) is read from location
//!   `SEMANTIC` into GPR `i`, flat, linear or centroid by its bits. `PIXn` is
//!   colour output `n`; `PIX61` is `FragDepth` (§10.1 ARRAY_BASE).
//! * Constants: the constant file (`UniformRegister` mode) is set 0
//!   binding 0, 256 × `uvec4`; kcache bank `b` (`UniformBlock` mode, §4.6.4)
//!   is set 0 binding `1 + b`, 4096 × `uvec4`. Words are host order.

use crate::decode::{AluClause, AluGroup, AluInst, Cf, CfKind, Program, Slot, Src};
use crate::gfd::{PixelShader, VertexShader};
use crate::isa::{self, Unit, sel};
use relift_gpu_nv::spirv::{Module, glsl, inst, op, str_words};
use std::collections::BTreeMap;
use std::fmt;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Error(pub String);

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for Error {}

fn unsupported<T>(what: impl Into<String>) -> Result<T, Error> {
    Err(Error(format!("not translated: {}", what.into())))
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Stage {
    Vertex,
    Pixel,
}

/// One pixel shader input (SPI_PS_INPUT_CNTL_i fields from the R6xx/R7xx
/// register guide: SEMANTIC [7:0], DEFAULT_VAL [9:8], FLAT_SHADE 10,
/// SEL_CENTROID 11, SEL_LINEAR 12).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PsInput {
    pub semantic: u32,
    /// DEFAULT_VAL: what the input reads when no vertex shader output has
    /// its semantic (0: (0,0,0,0), 1: (0,0,0,1), 2: (1,1,1,0), 3: (1,1,1,1)).
    pub default: u32,
    pub flat: bool,
    pub centroid: bool,
    pub linear: bool,
}

impl PsInput {
    pub fn of(cntl: u32) -> PsInput {
        PsInput {
            semantic: cntl & 0xff,
            default: cntl >> 8 & 3,
            flat: cntl >> 10 & 1 != 0,
            centroid: cntl >> 11 & 1 != 0,
            linear: cntl >> 12 & 1 != 0,
        }
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct Options {
    pub stage: Stage,
    /// GPRs the program declared (SQ_PGM_RESOURCES_* NUM_GPRS, bits [7:0]).
    pub num_gprs: u32,
    /// Clause temporaries GPR[128 - n, 127] (§4.6, footnote: 4 typical).
    pub clause_temps: u32,
    /// Vertex: SQ_VTX_SEMANTIC_k for GPR k + 1 (0xff: none).
    pub vtx_semantics: Vec<u32>,
    /// Vertex: the semantic of each parameter export.
    pub param_semantics: Vec<u32>,
    /// Pixel: the inputs in GPR order.
    pub ps_inputs: Vec<PsInput>,
    /// Known-answer test form: a compute entry point whose inputs and
    /// outputs are words of one storage buffer (see [`KAT_BINDING`]), so a
    /// SPIR-V interpreter can run it.
    pub kat: bool,
    /// Vertex: the fetch shader `CALL_FS` runs (decoded with
    /// [`crate::decode::decode_fetch_shader`]). Without one, `CALL_FS` loads
    /// GPR `k + 1` from the input at location `SQ_VTX_SEMANTIC[k]`.
    pub fetch: Option<Program>,
    /// The descriptor set of this stage's constants and fetch resources.
    pub set: u32,
    /// Interface locations by semantic, linking a vertex and a pixel shader:
    /// a parameter whose semantic is not listed is not written, and a pixel
    /// input whose semantic is not listed reads its DEFAULT_VAL. `None`:
    /// the location is the semantic.
    pub locations: Option<BTreeMap<u32, u32>>,
}

/// Fetch constants (uniform, this binding of the stage's set): 34 `uvec4`.
/// Elements `2s` and `2s + 1` hold SQ_VTX_CONSTANT words 0..6 of fetch
/// resource `160 + s` (GX2's attribute buffer `s`); element 32 holds
/// (SQ_VTX_BASE_VTX_LOC, SQ_VTX_START_INST_LOC, 0, 0).
pub const FETCH_CONSTS_BINDING: u32 = 30;
/// Fetch resource `160 + s`'s bytes from its base address (WORD0), as a
/// storage buffer of words at binding `FETCH_BUFFER_BINDING + s`.
pub const FETCH_BUFFER_BINDING: u32 = 32;
/// The first fetch resource of the vertex shader's attribute buffers.
pub const FETCH_RESOURCE_BASE: u32 = 160;
pub const FETCH_SLOTS: u32 = 16;

/// The KAT buffer: set 0, this binding, 128 × `uvec4`. Elements 0..63 are
/// inputs by location (VertexIndex in 62.x, InstanceIndex in 63.x),
/// 64..127 outputs: `64 + location`, Position at 124, FragDepth at 125.x,
/// and 127.x is set to 1 when the pixel is killed.
pub const KAT_BINDING: u32 = 15;
pub const KAT_OUT: u32 = 64;
pub const KAT_POSITION: u32 = 124;
pub const KAT_DEPTH: u32 = 125;
pub const KAT_KILLED: u32 = 127;
const KAT_VERTEX_INDEX: u32 = 62;
const KAT_INSTANCE_INDEX: u32 = 63;

/// Where an input or output lives.
#[derive(Clone, Copy)]
enum Port {
    Var(u32),
    /// An element of the KAT buffer.
    Kat(u32),
}

impl Options {
    pub fn vertex(vs: &VertexShader) -> Options {
        let r = &vs.regs;
        let n = (r.num_sq_vtx_semantic as usize).min(32);
        let params = (r.num_spi_vs_out_id as usize).min(10);
        Options {
            stage: Stage::Vertex,
            num_gprs: r.sq_pgm_resources_vs & 0xff,
            clause_temps: 4,
            vtx_semantics: r.sq_vtx_semantic[..n].iter().map(|s| s & 0xff).collect(),
            param_semantics: r.spi_vs_out_id[..params]
                .iter()
                .flat_map(|w| (0..4).map(move |k| w >> (8 * k) & 0xff))
                .collect(),
            ps_inputs: Vec::new(),
            kat: false,
            fetch: None,
            set: 0,
            locations: None,
        }
    }

    pub fn pixel(ps: &PixelShader) -> Options {
        let r = &ps.regs;
        let n = (r.num_spi_ps_input_cntl as usize).min(32);
        Options {
            stage: Stage::Pixel,
            num_gprs: r.sq_pgm_resources_ps & 0xff,
            clause_temps: 4,
            vtx_semantics: Vec::new(),
            param_semantics: Vec::new(),
            ps_inputs: r.spi_ps_input_cntls[..n]
                .iter()
                .map(|&c| PsInput::of(c))
                .collect(),
            kat: false,
            fetch: None,
            set: 0,
            locations: None,
        }
    }
}

const STORAGE_INPUT: u32 = 1;
const STORAGE_UNIFORM: u32 = 2;
const STORAGE_OUTPUT: u32 = 3;
const STORAGE_PRIVATE: u32 = 6;
const STORAGE_FUNCTION: u32 = 7;
const STORAGE_BUFFER: u32 = 12;
const DECO_BLOCK: u32 = 2;
const DECO_ARRAY_STRIDE: u32 = 6;
const DECO_BUILTIN: u32 = 11;
const DECO_NO_PERSPECTIVE: u32 = 13;
const DECO_FLAT: u32 = 14;
const DECO_CENTROID: u32 = 16;
const DECO_LOCATION: u32 = 30;
const DECO_BINDING: u32 = 33;
const DECO_DESCRIPTOR_SET: u32 = 34;
const DECO_OFFSET: u32 = 35;
const DECO_NON_WRITABLE: u32 = 24;
const DECO_NO_CONTRACTION: u32 = 42;
const BUILTIN_POSITION: u32 = 0;
const BUILTIN_FRAG_DEPTH: u32 = 22;
const BUILTIN_VERTEX_INDEX: u32 = 42;
const BUILTIN_INSTANCE_INDEX: u32 = 43;
const F32_MAX: u32 = 0x7f7f_ffff;

struct Tx<'a> {
    m: Module,
    o: &'a Options,
    glsl: u32,
    u32t: u32,
    f32t: u32,
    boolt: u32,
    /// Function variables by (GPR, element).
    regs: BTreeMap<(u32, u32), u32>,
    /// OpVariables, spliced in after the entry label.
    prologue: Vec<u32>,
    /// Zero stores of each variable, after the variables.
    inits: Vec<(u32, u32)>,
    main_fn: u32,
    interface: Vec<u32>,
    inputs: BTreeMap<u32, Port>,
    outputs: BTreeMap<u32, Port>,
    position: Option<Port>,
    frag_depth: Option<Port>,
    kat_io: Option<u32>,
    cfile: Option<u32>,
    kcache: BTreeMap<u32, u32>,
    builtin_in: BTreeMap<u32, u32>,
    killed: bool,
    fetch_consts: Option<u32>,
    fetch_buffers: BTreeMap<u32, u32>,
    norm_tables: BTreeMap<(u32, bool), u32>,
}

impl<'a> Tx<'a> {
    fn new(o: &'a Options) -> Tx<'a> {
        let mut m = Module::new();
        let glsl = m.id();
        let u32t = m.t_u32();
        let f32t = m.t_f32();
        let boolt = m.t_bool();
        Tx {
            m,
            o,
            glsl,
            u32t,
            f32t,
            boolt,
            regs: BTreeMap::new(),
            prologue: Vec::new(),
            inits: Vec::new(),
            main_fn: 0,
            interface: Vec::new(),
            inputs: BTreeMap::new(),
            outputs: BTreeMap::new(),
            position: None,
            frag_depth: None,
            kat_io: None,
            cfile: None,
            kcache: BTreeMap::new(),
            builtin_in: BTreeMap::new(),
            killed: false,
            fetch_consts: None,
            fetch_buffers: BTreeMap::new(),
            norm_tables: BTreeMap::new(),
        }
    }

    fn cu(&mut self, v: u32) -> u32 {
        self.m.c_u32(v)
    }

    fn reg(&mut self, gpr: u32, elem: u32) -> u32 {
        if let Some(&v) = self.regs.get(&(gpr, elem)) {
            return v;
        }
        let pt = self.m.t_ptr(STORAGE_FUNCTION, self.u32t);
        let v = self.m.id();
        let zero = self.cu(0);
        inst(&mut self.prologue, op::VARIABLE, &[pt, v, STORAGE_FUNCTION]);
        self.regs.insert((gpr, elem), v);
        // Stores follow all variables (spliced in `finish`).
        self.inits.push((v, zero));
        v
    }

    fn load(&mut self, gpr: u32, elem: u32) -> u32 {
        let v = self.reg(gpr, elem);
        self.m.emit(op::LOAD, self.u32t, &[v])
    }

    fn store(&mut self, gpr: u32, elem: u32, val: u32) {
        let v = self.reg(gpr, elem);
        self.m.emit_void(op::STORE, &[v, val]);
    }

    fn f(&mut self, bits: u32) -> u32 {
        self.m.emit(op::BITCAST, self.f32t, &[bits])
    }

    fn u(&mut self, f: u32) -> u32 {
        self.m.emit(op::BITCAST, self.u32t, &[f])
    }

    fn ext(&mut self, ty: u32, e: u32, args: &[u32]) -> u32 {
        let mut a = vec![self.glsl, e];
        a.extend_from_slice(args);
        self.m.emit(op::EXT_INST, ty, &a)
    }

    fn sel(&mut self, c: u32, a: u32, b: u32) -> u32 {
        self.m.emit(op::SELECT, self.u32t, &[c, a, b])
    }

    fn cmp(&mut self, o: u16, a: u32, b: u32) -> u32 {
        self.m.emit(o, self.boolt, &[a, b])
    }

    /// A float operation with no contraction into a fused one.
    fn farith(&mut self, o: u16, a: u32, b: u32) -> u32 {
        let r = self.m.emit(o, self.f32t, &[a, b]);
        self.m.deco(r, DECO_NO_CONTRACTION, &[]);
        r
    }

    /// The bits of `x` with the float constant `k` chosen where `c` holds.
    fn fsel_k(&mut self, c: u32, k: u32, x: u32) -> u32 {
        let k = self.cu(k);
        self.sel(c, k, x)
    }

    fn uniform_vec4_array(&mut self, n: u32, binding: u32) -> u32 {
        let v4 = self.m.t_vec(self.u32t, 4);
        let len = self.cu(n);
        // A fresh array type: ArrayStride decorates the type.
        let arr = self.m.id();
        inst(&mut self.m.types, op::TYPE_ARRAY, &[arr, v4, len]);
        self.m.deco(arr, DECO_ARRAY_STRIDE, &[16]);
        let st = self.m.t_struct_unique(&[arr]);
        self.m.deco(st, DECO_BLOCK, &[]);
        self.m.member_deco(st, 0, DECO_OFFSET, &[0]);
        let pt = self.m.t_ptr(STORAGE_UNIFORM, st);
        let var = self.m.global(pt, STORAGE_UNIFORM);
        self.m.deco(var, DECO_DESCRIPTOR_SET, &[self.o.set]);
        self.m.deco(var, DECO_BINDING, &[binding]);
        self.interface.push(var);
        var
    }

    fn uniform_word(&mut self, var: u32, index: u32, chan: u32) -> u32 {
        let pt = self.m.t_ptr(STORAGE_UNIFORM, self.u32t);
        let z = self.cu(0);
        let i = self.cu(index);
        let c = self.cu(chan);
        let p = self.m.emit(op::ACCESS_CHAIN, pt, &[var, z, i, c]);
        self.m.emit(op::LOAD, self.u32t, &[p])
    }

    fn builtin_input(&mut self, b: u32) -> u32 {
        if let Some(&v) = self.builtin_in.get(&b) {
            return v;
        }
        let it = self.m.t_i32();
        let pt = self.m.t_ptr(STORAGE_INPUT, it);
        let v = self.m.global(pt, STORAGE_INPUT);
        self.m.deco(v, DECO_BUILTIN, &[b]);
        self.interface.push(v);
        self.builtin_in.insert(b, v);
        v
    }

    fn vec4_var(&mut self, class: u32, loc: Option<u32>, builtin: Option<u32>) -> u32 {
        let v4 = self.m.t_vec(self.f32t, 4);
        let pt = self.m.t_ptr(class, v4);
        let v = self.m.global(pt, class);
        if let Some(l) = loc {
            self.m.deco(v, DECO_LOCATION, &[l]);
        }
        if let Some(b) = builtin {
            self.m.deco(v, DECO_BUILTIN, &[b]);
        }
        self.interface.push(v);
        v
    }

    /// The KAT buffer's word pointer for element `index`, component `e`.
    fn kat_ptr(&mut self, index: u32, e: u32) -> u32 {
        let var = match self.kat_io {
            Some(v) => v,
            None => {
                let v4 = self.m.t_vec(self.u32t, 4);
                let len = self.cu(128);
                let arr = self.m.id();
                inst(&mut self.m.types, op::TYPE_ARRAY, &[arr, v4, len]);
                self.m.deco(arr, DECO_ARRAY_STRIDE, &[16]);
                let st = self.m.t_struct_unique(&[arr]);
                self.m.deco(st, DECO_BLOCK, &[]);
                self.m.member_deco(st, 0, DECO_OFFSET, &[0]);
                let pt = self.m.t_ptr(STORAGE_BUFFER, st);
                let v = self.m.global(pt, STORAGE_BUFFER);
                self.m.deco(v, DECO_DESCRIPTOR_SET, &[0]);
                self.m.deco(v, DECO_BINDING, &[KAT_BINDING]);
                self.interface.push(v);
                self.kat_io = Some(v);
                v
            }
        };
        let pt = self.m.t_ptr(STORAGE_BUFFER, self.u32t);
        let z = self.cu(0);
        let i = self.cu(index);
        let c = self.cu(e);
        self.m.emit(op::ACCESS_CHAIN, pt, &[var, z, i, c])
    }

    /// An input or output `vec4` at `loc` (or a built-in).
    fn port(&mut self, class: u32, loc: Option<u32>, builtin: Option<u32>, kat: u32) -> Port {
        if self.o.kat {
            Port::Kat(kat)
        } else {
            Port::Var(self.vec4_var(class, loc, builtin))
        }
    }

    /// Element `e` of a `vec4` input as bits.
    fn input_elem(&mut self, port: Port, e: u32) -> u32 {
        match port {
            Port::Var(var) => {
                let pt = self.m.t_ptr(STORAGE_INPUT, self.f32t);
                let c = self.cu(e);
                let p = self.m.emit(op::ACCESS_CHAIN, pt, &[var, c]);
                let f = self.m.emit(op::LOAD, self.f32t, &[p]);
                self.u(f)
            }
            Port::Kat(i) => {
                let p = self.kat_ptr(i, e);
                self.m.emit(op::LOAD, self.u32t, &[p])
            }
        }
    }

    fn output_elem(&mut self, port: Port, e: u32, bits: u32) {
        match port {
            Port::Var(var) => {
                let pt = self.m.t_ptr(STORAGE_OUTPUT, self.f32t);
                let c = self.cu(e);
                let p = self.m.emit(op::ACCESS_CHAIN, pt, &[var, c]);
                let f = self.f(bits);
                self.m.emit_void(op::STORE, &[p, f]);
            }
            Port::Kat(i) => {
                let p = self.kat_ptr(i, e);
                self.m.emit_void(op::STORE, &[p, bits]);
            }
        }
    }
}

/// The state of one ALU clause: PV and PS of the previous group (§4.6.2).
struct ClauseState {
    pv: [Option<u32>; 4],
    ps: Option<u32>,
    kcache: [crate::decode::Kcache; 2],
}

impl<'a> Tx<'a> {
    fn src(
        &mut self,
        s: &Src,
        cs: &ClauseState,
        literals: &[u32],
        three: bool,
    ) -> Result<u32, Error> {
        if s.rel {
            return unsupported("relative source addressing (§4.6.1)");
        }
        let bits = match s.sel {
            0..=sel::GPR_LAST => self.load(s.sel, s.chan),
            128..=191 => {
                let bank_i = usize::from(s.sel >= sel::KCACHE1);
                let k = s.sel
                    - if bank_i == 1 {
                        sel::KCACHE1
                    } else {
                        sel::KCACHE0
                    };
                let kc = cs.kcache[bank_i];
                // §4.6.3: lines past the locked ones are undefined.
                let ok = match kc.mode {
                    1 => k < 16,
                    2 => true,
                    _ => false,
                };
                if !ok {
                    return unsupported(format!(
                        "kcache{bank_i} constant {k} with mode {} (§4.6.3, §10.1)",
                        kc.mode
                    ));
                }
                let var = match self.kcache.get(&kc.bank) {
                    Some(&v) => v,
                    None => {
                        let v = self.uniform_vec4_array(4096, 1 + kc.bank);
                        self.kcache.insert(kc.bank, v);
                        v
                    }
                };
                self.uniform_word(var, kc.addr * 16 + k, s.chan)
            }
            256..=511 => {
                let var = match self.cfile {
                    Some(v) => v,
                    None => {
                        let v = self.uniform_vec4_array(256, 0);
                        self.cfile = Some(v);
                        v
                    }
                };
                self.uniform_word(var, s.sel - sel::CFILE, s.chan)
            }
            sel::ZERO => self.cu(0),
            sel::ONE => self.cu(0x3f80_0000),
            sel::ONE_INT => self.cu(1),
            sel::M_ONE_INT => self.cu(u32::MAX),
            sel::HALF => self.cu(0x3f00_0000),
            sel::LITERAL => match literals.get(s.chan as usize) {
                Some(&v) => self.cu(v),
                None => return unsupported("literal element past the group's literals"),
            },
            sel::PV => match cs.pv[s.chan as usize] {
                Some(v) => v,
                None => return unsupported("PV element of no previous result (§4.6.2)"),
            },
            // PS ignores the channel (§4.7.1).
            sel::PS => match cs.ps {
                Some(v) => v,
                None => return unsupported("PS of no previous result (§4.6.2)"),
            },
            v => return unsupported(format!("source select {v}")),
        };
        // Modifiers on the bits: abs before negate (§4.7.2). OP3 has no abs.
        let mut b = bits;
        if s.abs && !three {
            let k = self.cu(0x7fff_ffff);
            b = self.m.emit(op::BITWISE_AND, self.u32t, &[b, k]);
        }
        if s.neg {
            let k = self.cu(0x8000_0000);
            b = self.m.emit(op::BITWISE_XOR, self.u32t, &[b, k]);
        }
        Ok(b)
    }

    /// `a * b` where a zero factor gives +0 whatever the other is
    /// (MUL: "Zero times anything equals zero", §9.2).
    fn mul_dx9(&mut self, a: u32, b: u32) -> u32 {
        let fa = self.f(a);
        let fb = self.f(b);
        let p = self.farith(op::F_MUL, fa, fb);
        let p = self.u(p);
        let zero = self.m.c_f32(0);
        let za = self.cmp(op::F_ORD_EQUAL, fa, zero);
        let zb = self.cmp(op::F_ORD_EQUAL, fb, zero);
        let z = self.m.emit(op::LOGICAL_OR, self.boolt, &[za, zb]);
        self.fsel_k(z, 0, p)
    }

    fn mul_ieee(&mut self, a: u32, b: u32) -> u32 {
        let fa = self.f(a);
        let fb = self.f(b);
        let p = self.farith(op::F_MUL, fa, fb);
        self.u(p)
    }

    fn add(&mut self, a: u32, b: u32) -> u32 {
        let fa = self.f(a);
        let fb = self.f(b);
        let r = self.farith(op::F_ADD, fa, fb);
        self.u(r)
    }

    fn fcmp_set(&mut self, o: u16, a: u32, b: u32, t: u32) -> u32 {
        let fa = self.f(a);
        let fb = self.f(b);
        let c = self.cmp(o, fa, fb);
        let t = self.cu(t);
        let z = self.cu(0);
        self.sel(c, t, z)
    }

    fn icmp_set(&mut self, o: u16, a: u32, b: u32) -> u32 {
        let c = self.cmp(o, a, b);
        let t = self.cu(u32::MAX);
        let z = self.cu(0);
        self.sel(c, t, z)
    }

    fn fext(&mut self, e: u32, a: u32) -> u32 {
        let fa = self.f(a);
        let r = self.ext(self.f32t, e, &[fa]);
        self.u(r)
    }

    /// The common "src0 == 1.0 gives 1.0 (or 0.0)" special case of the
    /// transcendental pages (§9.2 RECIP_*, RECIPSQRT_*, SQRT_IEEE, LOG_*).
    fn one_case(&mut self, a: u32, r: u32, out: u32) -> u32 {
        let one = self.cu(0x3f80_0000);
        let c = self.cmp(op::I_EQUAL, a, one);
        self.fsel_k(c, out, r)
    }

    /// Infinities replaced: by ±MAX_FLOAT (CLAMPED) or ±0 (FF).
    fn clamp_inf(&mut self, r: u32, to_zero: bool) -> u32 {
        let mag = self.cu(0x7fff_ffff);
        let abs = self.m.emit(op::BITWISE_AND, self.u32t, &[r, mag]);
        let inf = self.cu(0x7f80_0000);
        let is_inf = self.cmp(op::I_EQUAL, abs, inf);
        let sign = self.cu(0x8000_0000);
        let s = self.m.emit(op::BITWISE_AND, self.u32t, &[r, sign]);
        let rep = if to_zero {
            s
        } else {
            let mx = self.cu(F32_MAX);
            self.m.emit(op::BITWISE_OR, self.u32t, &[s, mx])
        };
        self.sel(is_inf, rep, r)
    }

    /// FLT_TO_INT / FLT_TO_UINT: truncation; NaN gives 0 and values out of
    /// range saturate (the page only says "the low-order bits are used";
    /// relift saturates, as its FP IR does).
    fn flt_to_int(&mut self, a: u32, signed: bool) -> u32 {
        let fa = self.f(a);
        let (lo, hi, lo_v, hi_v, conv) = if signed {
            (
                0xcf00_0000u32,
                0x4f00_0000u32,
                0x8000_0000u32,
                0x7fff_ffffu32,
                op::CONVERT_F_TO_S,
            )
        } else {
            (0x0000_0000, 0x4f80_0000, 0, u32::MAX, op::CONVERT_F_TO_U)
        };
        let flo = self.m.c_f32(lo);
        let fhi = self.m.c_f32(hi);
        let clamped = self.ext(self.f32t, glsl::N_CLAMP, &[fa, flo, fhi]);
        let t = self.ext(self.f32t, glsl::TRUNC, &[clamped]);
        let ty = if signed { self.m.t_i32() } else { self.u32t };
        // Convert only values in range; the selects below give the rest.
        let r = self.m.emit(conv, ty, &[t]);
        let r = if signed {
            self.m.emit(op::BITCAST, self.u32t, &[r])
        } else {
            r
        };
        let ge_hi = self.cmp(op::F_ORD_GREATER_THAN_EQUAL, fa, fhi);
        let r = self.fsel_k(ge_hi, hi_v, r);
        let lt_lo = self.cmp(op::F_ORD_LESS_THAN, fa, flo);
        let r = self.fsel_k(lt_lo, lo_v, r);
        let nan = self.m.emit(op::IS_NAN, self.boolt, &[fa]);
        self.fsel_k(nan, 0, r)
    }

    /// One non-reduction instruction's result bits and whether it is a float.
    fn alu(&mut self, i: &AluInst, s: &[u32]) -> Result<(u32, bool), Error> {
        let n = i.op.name;
        let r = if i.op3 {
            match i.opcode {
                16..=19 => {
                    let p = self.mul_dx9(s[0], s[1]);
                    (self.add(p, s[2]), true)
                }
                20..=23 => {
                    let p = self.mul_ieee(s[0], s[1]);
                    (self.add(p, s[2]), true)
                }
                24..=26 => {
                    let fa = self.f(s[0]);
                    let z = self.m.c_f32(0);
                    let o = [
                        op::F_ORD_EQUAL,
                        op::F_ORD_GREATER_THAN,
                        op::F_ORD_GREATER_THAN_EQUAL,
                    ][(i.opcode - 24) as usize];
                    let c = self.cmp(o, fa, z);
                    (self.sel(c, s[1], s[2]), false)
                }
                28..=30 => {
                    let z = self.cu(0);
                    let o = [op::I_EQUAL, op::S_GREATER_THAN, op::S_GREATER_THAN_EQUAL]
                        [(i.opcode - 28) as usize];
                    let c = self.cmp(o, s[0], z);
                    (self.sel(c, s[1], s[2]), false)
                }
                _ => return unsupported(format!("ALU {n}")),
            }
        } else {
            match i.opcode {
                0 => (self.add(s[0], s[1]), true),
                1 => (self.mul_dx9(s[0], s[1]), true),
                2 => (self.mul_ieee(s[0], s[1]), true),
                3 | 4 => {
                    // MAX: src0 >= src1 ? src0 : src1; MIN: src0 < src1 ? ...
                    let fa = self.f(s[0]);
                    let fb = self.f(s[1]);
                    let o = if i.opcode == 3 {
                        op::F_ORD_GREATER_THAN_EQUAL
                    } else {
                        op::F_ORD_LESS_THAN
                    };
                    let c = self.cmp(o, fa, fb);
                    (self.sel(c, s[0], s[1]), true)
                }
                5 | 6 => {
                    // DX10 NaN handling: the non-NaN operand.
                    let fa = self.f(s[0]);
                    let fb = self.f(s[1]);
                    let e = if i.opcode == 5 {
                        glsl::N_MAX
                    } else {
                        glsl::N_MIN
                    };
                    let r = self.ext(self.f32t, e, &[fa, fb]);
                    (self.u(r), true)
                }
                8..=11 => {
                    let o = [
                        op::F_ORD_EQUAL,
                        op::F_ORD_GREATER_THAN,
                        op::F_ORD_GREATER_THAN_EQUAL,
                        op::F_UNORD_NOT_EQUAL,
                    ][(i.opcode - 8) as usize];
                    (self.fcmp_set(o, s[0], s[1], 0x3f80_0000), true)
                }
                12..=15 => {
                    let o = [
                        op::F_ORD_EQUAL,
                        op::F_ORD_GREATER_THAN,
                        op::F_ORD_GREATER_THAN_EQUAL,
                        op::F_UNORD_NOT_EQUAL,
                    ][(i.opcode - 12) as usize];
                    (self.fcmp_set(o, s[0], s[1], u32::MAX), false)
                }
                16 => {
                    // dst = src0 - FLOOR(src0)
                    let fa = self.f(s[0]);
                    let fl = self.ext(self.f32t, glsl::FLOOR, &[fa]);
                    let r = self.farith(op::F_SUB, fa, fl);
                    (self.u(r), true)
                }
                17 => (self.fext(glsl::TRUNC, s[0]), true),
                18 => (self.fext(glsl::CEIL, s[0]), true),
                19 => (self.fext(glsl::ROUND_EVEN, s[0]), true),
                20 => (self.fext(glsl::FLOOR, s[0]), true),
                25 => (s[0], true),
                48 => (
                    self.m.emit(op::BITWISE_AND, self.u32t, &[s[0], s[1]]),
                    false,
                ),
                49 => (self.m.emit(op::BITWISE_OR, self.u32t, &[s[0], s[1]]), false),
                50 => (
                    self.m.emit(op::BITWISE_XOR, self.u32t, &[s[0], s[1]]),
                    false,
                ),
                51 => (self.m.emit(op::NOT, self.u32t, &[s[0]]), false),
                52 => (self.m.emit(op::I_ADD, self.u32t, &[s[0], s[1]]), false),
                53 => (self.m.emit(op::I_SUB, self.u32t, &[s[0], s[1]]), false),
                54..=57 => {
                    let e = [glsl::S_MAX, glsl::S_MIN, glsl::U_MAX, glsl::U_MIN]
                        [(i.opcode - 54) as usize];
                    if i.opcode <= 55 {
                        let it = self.m.t_i32();
                        let a = self.m.emit(op::BITCAST, it, &[s[0]]);
                        let b = self.m.emit(op::BITCAST, it, &[s[1]]);
                        let r = self.ext(it, e, &[a, b]);
                        (self.m.emit(op::BITCAST, self.u32t, &[r]), false)
                    } else {
                        (self.ext(self.u32t, e, &[s[0], s[1]]), false)
                    }
                }
                58..=63 => {
                    let o = [
                        op::I_EQUAL,
                        op::S_GREATER_THAN,
                        op::S_GREATER_THAN_EQUAL,
                        op::I_NOT_EQUAL,
                        op::U_GREATER_THAN,
                        op::U_GREATER_THAN_EQUAL,
                    ][(i.opcode - 58) as usize];
                    (self.icmp_set(o, s[0], s[1]), false)
                }
                44..=47 | 64 | 65 | 70..=73 => return self.kill(i, s),
                97 => {
                    // EXP_IEEE: src0 == 0 gives 1.0.
                    let r = self.fext(glsl::EXP2, s[0]);
                    let fa = self.f(s[0]);
                    let z = self.m.c_f32(0);
                    let c = self.cmp(op::F_ORD_EQUAL, fa, z);
                    (self.fsel_k(c, 0x3f80_0000, r), true)
                }
                98 | 99 => {
                    let r = self.fext(glsl::LOG2, s[0]);
                    let r = self.one_case(s[0], r, 0);
                    let r = if i.opcode == 98 {
                        // LOG_CLAMPED: -inf gives -MAX_FLOAT.
                        let ninf = self.cu(0xff80_0000);
                        let c = self.cmp(op::I_EQUAL, r, ninf);
                        self.fsel_k(c, 0x8000_0000 | F32_MAX, r)
                    } else {
                        r
                    };
                    (r, true)
                }
                100..=102 => {
                    let one = self.m.c_f32(0x3f80_0000);
                    let fa = self.f(s[0]);
                    let q = self.farith(op::F_DIV, one, fa);
                    let r = self.u(q);
                    let r = self.one_case(s[0], r, 0x3f80_0000);
                    let r = match i.opcode {
                        100 => self.clamp_inf(r, false),
                        101 => self.clamp_inf(r, true),
                        _ => r,
                    };
                    (r, true)
                }
                103..=105 => {
                    let r = self.fext(glsl::INVERSE_SQRT, s[0]);
                    let r = self.one_case(s[0], r, 0x3f80_0000);
                    let r = match i.opcode {
                        103 => self.clamp_inf(r, false),
                        104 => self.clamp_inf(r, true),
                        _ => r,
                    };
                    (r, true)
                }
                106 => {
                    let r = self.fext(glsl::SQRT, s[0]);
                    (self.one_case(s[0], r, 0x3f80_0000), true)
                }
                107 => (self.flt_to_int(s[0], true), false),
                121 => (self.flt_to_int(s[0], false), false),
                108 | 109 => {
                    let (ty, o) = if i.opcode == 108 {
                        (self.m.t_i32(), op::CONVERT_S_TO_F)
                    } else {
                        (self.u32t, op::CONVERT_U_TO_F)
                    };
                    let a = if i.opcode == 108 {
                        self.m.emit(op::BITCAST, ty, &[s[0]])
                    } else {
                        s[0]
                    };
                    let r = self.m.emit(o, self.f32t, &[a]);
                    (self.u(r), true)
                }
                110 => (self.fext(glsl::SIN, s[0]), true),
                111 => (self.fext(glsl::COS, s[0]), true),
                112..=114 => {
                    // Shift counts use their low five bits.
                    let k = self.cu(31);
                    let c = self.m.emit(op::BITWISE_AND, self.u32t, &[s[1], k]);
                    let o = [
                        op::SHIFT_RIGHT_ARITHMETIC,
                        op::SHIFT_RIGHT_LOGICAL,
                        op::SHIFT_LEFT_LOGICAL,
                    ][(i.opcode - 112) as usize];
                    (self.m.emit(o, self.u32t, &[s[0], c]), false)
                }
                115 | 117 => (self.m.emit(op::I_MUL, self.u32t, &[s[0], s[1]]), false),
                116 | 118 => {
                    let signed = i.opcode == 116;
                    let ty = if signed { self.m.t_i32() } else { self.u32t };
                    let st = self.m.t_struct_cached(&[ty, ty]);
                    let (a, b) = if signed {
                        (
                            self.m.emit(op::BITCAST, ty, &[s[0]]),
                            self.m.emit(op::BITCAST, ty, &[s[1]]),
                        )
                    } else {
                        (s[0], s[1])
                    };
                    let o = if signed {
                        op::S_MUL_EXTENDED
                    } else {
                        op::U_MUL_EXTENDED
                    };
                    let pr = self.m.emit(o, st, &[a, b]);
                    let hi = self.m.emit(op::COMPOSITE_EXTRACT, ty, &[pr, 1]);
                    let hi = if signed {
                        self.m.emit(op::BITCAST, self.u32t, &[hi])
                    } else {
                        hi
                    };
                    (hi, false)
                }
                _ => return unsupported(format!("ALU {n}")),
            }
        };
        Ok(r)
    }

    /// KILL*: a pixel whose test passes is killed; dst is 1.0 or 0.0
    /// (§9.2 KILLE..KILLNE_INT). The kill is the program's end for that
    /// pixel, so the test ends the invocation here.
    fn kill(&mut self, i: &AluInst, s: &[u32]) -> Result<(u32, bool), Error> {
        if self.o.stage != Stage::Pixel {
            // "the instruction is ignored in other program types"
            return Ok((self.cu(0), true));
        }
        let (o, float) = match i.opcode {
            44 => (op::F_ORD_EQUAL, true),
            45 => (op::F_ORD_GREATER_THAN, true),
            46 => (op::F_ORD_GREATER_THAN_EQUAL, true),
            47 => (op::F_UNORD_NOT_EQUAL, true),
            64 => (op::U_GREATER_THAN, false),
            65 => (op::U_GREATER_THAN_EQUAL, false),
            70 => (op::I_EQUAL, false),
            71 => (op::S_GREATER_THAN, false),
            72 => (op::S_GREATER_THAN_EQUAL, false),
            _ => (op::I_NOT_EQUAL, false),
        };
        let c = if float {
            let a = self.f(s[0]);
            let b = self.f(s[1]);
            self.cmp(o, a, b)
        } else {
            self.cmp(o, s[0], s[1])
        };
        let kill = self.m.id();
        let cont = self.m.id();
        self.m.emit_void(op::SELECTION_MERGE, &[cont, 0]);
        self.m.emit_void(op::BRANCH_CONDITIONAL, &[c, kill, cont]);
        self.m.emit_void(op::LABEL, &[kill]);
        if self.o.kat {
            let p = self.kat_ptr(KAT_KILLED, 0);
            let one = self.cu(1);
            self.m.emit_void(op::STORE, &[p, one]);
            self.m.emit_void(op::RETURN, &[]);
        } else {
            self.m.emit_void(op::KILL, &[]);
        }
        self.m.emit_void(op::LABEL, &[cont]);
        self.killed = true;
        // Surviving pixels see 0.0.
        Ok((self.cu(0), true))
    }

    fn omod_clamp(&mut self, i: &AluInst, r: u32) -> u32 {
        // OP3 MULADD variants carry the modifier in the opcode (§4.9.1).
        let omod = if i.op3 {
            match i.opcode {
                17 | 21 => 1,
                18 | 22 => 2,
                19 | 23 => 3,
                _ => 0,
            }
        } else {
            i.omod
        };
        let mut r = r;
        if omod != 0 {
            let k = [0, 0x4000_0000, 0x4080_0000, 0x3f00_0000][omod as usize];
            let fk = self.m.c_f32(k);
            let fr = self.f(r);
            let p = self.farith(op::F_MUL, fr, fk);
            r = self.u(p);
        }
        if i.clamp {
            // To [0, 1]; NaN gives 0.
            let fr = self.f(r);
            let z = self.m.c_f32(0);
            let o = self.m.c_f32(0x3f80_0000);
            let c = self.ext(self.f32t, glsl::N_CLAMP, &[fr, z, o]);
            r = self.u(c);
        }
        r
    }

    fn group(&mut self, g: &AluGroup, cs: &mut ClauseState) -> Result<(), Error> {
        // Read every source first (§4.3: one group runs in parallel).
        let mut srcs: Vec<Vec<u32>> = Vec::new();
        for (_, i) in &g.insts {
            if i.pred_sel != 0 {
                return unsupported("predicated ALU instruction (§4.10)");
            }
            if i.dst_rel {
                return unsupported("relative destination (§4.6.1)");
            }
            if i.update_pred || i.update_exec_mask {
                return unsupported("predicate update (§4.9.3)");
            }
            let mut v = Vec::new();
            for k in 0..i.op.srcs as usize {
                v.push(self.src(&i.src[k], cs, &g.literals, i.op3)?);
            }
            srcs.push(v);
        }
        // Reductions: all four vector slots compute one value (§4.8.2.1).
        let red: Vec<usize> = g
            .insts
            .iter()
            .enumerate()
            .filter(|(_, (_, i))| i.op.unit == Unit::Reduction)
            .map(|(k, _)| k)
            .collect();
        let mut reduced: Option<u32> = None;
        if !red.is_empty() {
            let name = g.insts[red[0]].1.op.name;
            if red.len() != 4 || red.iter().any(|&k| g.insts[k].1.op.name != name) {
                return unsupported(format!("{name} not in all four vector slots"));
            }
            let by_elem = |e: Slot| red.iter().copied().find(|&k| g.insts[k].0 == e);
            let order = [Slot::W, Slot::Z, Slot::Y, Slot::X];
            let ks: Vec<usize> = order.iter().filter_map(|&e| by_elem(e)).collect();
            match name {
                // dst = W*W + Z*Z + Y*Y + X*X, summed in that order.
                "DOT4" | "DOT4_IEEE" => {
                    let mut acc: Option<u32> = None;
                    for &k in &ks {
                        let p = if name == "DOT4" {
                            self.mul_dx9(srcs[k][0], srcs[k][1])
                        } else {
                            self.mul_ieee(srcs[k][0], srcs[k][1])
                        };
                        acc = Some(match acc {
                            None => p,
                            Some(a) => self.add(a, p),
                        });
                    }
                    reduced = acc;
                }
                "MAX4" => {
                    // DX9 MAX of the four (src0 >= src1 ? src0 : src1).
                    let mut acc = srcs[ks[0]][0];
                    for &k in &ks[1..] {
                        let fa = self.f(acc);
                        let fb = self.f(srcs[k][0]);
                        let c = self.cmp(op::F_ORD_GREATER_THAN_EQUAL, fa, fb);
                        acc = self.sel(c, acc, srcs[k][0]);
                    }
                    reduced = Some(acc);
                }
                _ => return unsupported(format!("ALU {name}")),
            }
        }
        let mut results: Vec<Option<u32>> = Vec::new();
        for (k, (_, i)) in g.insts.iter().enumerate() {
            let r = if i.op.unit == Unit::Reduction {
                let r = reduced.expect("reduction value");
                Some(self.omod_clamp(i, r))
            } else {
                match i.op.name {
                    "NOP" => None,
                    "MOVA" | "MOVA_FLOOR" | "MOVA_INT" | "MOVA_GPR_INT" => {
                        return unsupported(format!("{} (AR, §4.9.5)", i.op.name));
                    }
                    _ => {
                        let (r, float) = self.alu(i, &srcs[k])?;
                        Some(if float { self.omod_clamp(i, r) } else { r })
                    }
                }
            };
            results.push(r);
        }
        // Writes: vector slots, then ALU.Trans, which wins a shared element
        // (§4.9.2). Out-of-range GPRs are not written.
        let temps_from = 128 - self.o.clause_temps;
        let writable = |gpr: u32, o: &Options| gpr < o.num_gprs || gpr >= temps_from;
        let mut order: Vec<usize> = (0..g.insts.len()).collect();
        order.sort_by_key(|&k| g.insts[k].0 == Slot::T);
        for k in order {
            let (_, i) = &g.insts[k];
            if let Some(r) = results[k]
                && i.write_mask
                && writable(i.dst_gpr, self.o)
            {
                self.store(i.dst_gpr, i.dst_elem, r);
            }
        }
        let mut pv = [None; 4];
        let mut ps = None;
        for (k, (slot, _)) in g.insts.iter().enumerate() {
            match slot {
                Slot::T => ps = results[k],
                s => pv[*s as usize] = results[k],
            }
        }
        cs.pv = pv;
        cs.ps = ps;
        Ok(())
    }

    fn clause(&mut self, c: &AluClause, kc: [crate::decode::Kcache; 2]) -> Result<(), Error> {
        let mut cs = ClauseState {
            pv: [None; 4],
            ps: None,
            kcache: kc,
        };
        for g in &c.groups {
            self.group(g, &mut cs)?;
        }
        Ok(())
    }

    fn call_fs(&mut self) -> Result<(), Error> {
        if self.o.stage != Stage::Vertex {
            return unsupported("CALL_FS outside a vertex program");
        }
        if let Some(fs) = &self.o.fetch {
            return self.run_fetch_shader(fs);
        }
        for (k, &sem) in self.o.vtx_semantics.clone().iter().enumerate() {
            if sem == 0xff {
                continue;
            }
            let var = match self.inputs.get(&sem) {
                Some(&v) => v,
                None => {
                    let v = self.port(STORAGE_INPUT, Some(sem), None, sem);
                    self.inputs.insert(sem, v);
                    v
                }
            };
            for e in 0..4 {
                let b = self.input_elem(var, e);
                self.store(k as u32 + 1, e, b);
            }
        }
        Ok(())
    }

    fn export(&mut self, c: &Cf) -> Result<(), Error> {
        let CfKind::Export(e) = &c.kind else {
            unreachable!()
        };
        if !matches!(e.inst, 39 | 40) {
            return unsupported(format!("{} (memory export)", c.name()));
        }
        if e.rw_rel || e.index_gpr != 0 && e.elem_size != 0 {
            return unsupported("indexed export");
        }
        for b in 0..=e.burst_count {
            let gpr = e.rw_gpr + b;
            let base = e.array_base + b;
            let target = match (self.o.stage, e.ty) {
                (Stage::Vertex, 1) if base == isa::POS_BASE => match self.position {
                    Some(v) => v,
                    None => {
                        let v =
                            self.port(STORAGE_OUTPUT, None, Some(BUILTIN_POSITION), KAT_POSITION);
                        self.position = Some(v);
                        v
                    }
                },
                (Stage::Vertex, 1) => {
                    return unsupported(format!("export POS{}", base - isa::POS_BASE));
                }
                (Stage::Vertex, 2) => {
                    let Some(&sem) = self.o.param_semantics.get(base as usize) else {
                        return unsupported(format!("PARAM{base} past SPI_VS_OUT_ID"));
                    };
                    let loc = match &self.o.locations {
                        _ if sem == 0xff => None,
                        Some(m) => m.get(&sem).copied(),
                        None => Some(sem),
                    };
                    let Some(loc) = loc else {
                        continue;
                    };
                    self.output(loc)
                }
                (Stage::Pixel, 0) if base == isa::PIX_Z => {
                    let v = match self.frag_depth {
                        Some(v) => v,
                        None if self.o.kat => Port::Kat(KAT_DEPTH),
                        None => {
                            let pt = self.m.t_ptr(STORAGE_OUTPUT, self.f32t);
                            let v = self.m.global(pt, STORAGE_OUTPUT);
                            self.m.deco(v, DECO_BUILTIN, &[BUILTIN_FRAG_DEPTH]);
                            self.interface.push(v);
                            Port::Var(v)
                        }
                    };
                    self.frag_depth = Some(v);
                    if let Some(x) = self.export_elem(gpr, e.swizzle[0]) {
                        match v {
                            Port::Var(var) => {
                                let f = self.f(x);
                                self.m.emit_void(op::STORE, &[var, f]);
                            }
                            Port::Kat(i) => self.output_elem(Port::Kat(i), 0, x),
                        }
                    }
                    continue;
                }
                (Stage::Pixel, 0) if base < 8 => self.output(base),
                _ => return unsupported(format!("export type {} base {base}", e.ty)),
            };
            for (k, &s) in e.swizzle.iter().enumerate() {
                if let Some(v) = self.export_elem(gpr, s) {
                    self.output_elem(target, k as u32, v);
                }
            }
        }
        Ok(())
    }

    fn output(&mut self, loc: u32) -> Port {
        if let Some(&v) = self.outputs.get(&loc) {
            return v;
        }
        let v = self.port(STORAGE_OUTPUT, Some(loc), None, KAT_OUT + loc);
        self.outputs.insert(loc, v);
        v
    }

    /// The bits an export select gives (§10.1 SEL_*), None when masked.
    fn export_elem(&mut self, gpr: u32, s: u32) -> Option<u32> {
        match s {
            0..=3 => Some(self.load(gpr, s)),
            4 => Some(self.cu(0)),
            5 => Some(self.cu(0x3f80_0000)),
            _ => None,
        }
    }
}

/// How a vertex data format's components are stored (§10.3 DATA_FORMAT).
enum FetchFormat {
    /// Packed fields of these widths, little end first.
    Int(&'static [u32]),
    /// IEEE half floats.
    Half(u32),
    /// IEEE single floats.
    Float(u32),
}

fn fetch_format(df: u32) -> Option<FetchFormat> {
    use FetchFormat::*;
    Some(match df {
        1 => Int(&[8]),
        5 => Int(&[16]),
        6 => Half(1),
        7 => Int(&[8, 8]),
        13 => Int(&[32]),
        14 => Float(1),
        15 => Int(&[16, 16]),
        16 => Half(2),
        26 => Int(&[8, 8, 8, 8]),
        29 => Int(&[32, 32]),
        30 => Float(2),
        31 => Int(&[16, 16, 16, 16]),
        32 => Half(4),
        34 => Int(&[32, 32, 32, 32]),
        35 => Float(4),
        47 => Int(&[32, 32, 32]),
        48 => Float(3),
        _ => return None,
    })
}

/// The single nearest to `num / den` (ties to even), for `0 <= num <= den`.
pub fn ratio_f32(num: u64, den: u64) -> u32 {
    if num == 0 {
        return 0;
    }
    // 2^e <= num / den < 2^(e + 1)
    let mut e = (63 - num.leading_zeros() as i32) - (63 - den.leading_zeros() as i32);
    let scaled = |e: i32| -> bool {
        // num / den >= 2^e
        if e >= 0 {
            u128::from(num) >= u128::from(den) << e
        } else {
            u128::from(num) << -e >= u128::from(den)
        }
    };
    if !scaled(e) {
        e -= 1;
    }
    let sh = 23 - e;
    assert!((0..100).contains(&sh), "ratio out of range");
    let n = u128::from(num) << sh;
    let d = u128::from(den);
    let mut q = n / d;
    let r = n % d;
    if 2 * r > d || 2 * r == d && q & 1 == 1 {
        q += 1;
    }
    if q == 1 << 24 {
        q = 1 << 23;
        e += 1;
    }
    ((e + 127) as u32) << 23 | (q as u32 - (1 << 23))
}

impl Tx<'_> {
    fn fetch_const(&mut self, index: u32, chan: u32) -> u32 {
        let var = match self.fetch_consts {
            Some(v) => v,
            None => {
                let v = self.uniform_vec4_array(34, FETCH_CONSTS_BINDING);
                self.fetch_consts = Some(v);
                v
            }
        };
        self.uniform_word(var, index, chan)
    }

    fn fetch_buffer(&mut self, slot: u32) -> u32 {
        if let Some(&v) = self.fetch_buffers.get(&slot) {
            return v;
        }
        // A fresh type: ArrayStride decorates the type.
        let arr = self.m.id();
        inst(&mut self.m.types, op::TYPE_RUNTIME_ARRAY, &[arr, self.u32t]);
        self.m.deco(arr, DECO_ARRAY_STRIDE, &[4]);
        let st = self.m.t_struct_unique(&[arr]);
        self.m.deco(st, DECO_BLOCK, &[]);
        self.m.member_deco(st, 0, DECO_OFFSET, &[0]);
        let pt = self.m.t_ptr(STORAGE_BUFFER, st);
        let v = self.m.global(pt, STORAGE_BUFFER);
        self.m.deco(v, DECO_DESCRIPTOR_SET, &[self.o.set]);
        self.m.deco(v, DECO_BINDING, &[FETCH_BUFFER_BINDING + slot]);
        self.m.deco(v, DECO_NON_WRITABLE, &[]);
        self.interface.push(v);
        self.fetch_buffers.insert(slot, v);
        v
    }

    fn buffer_word(&mut self, var: u32, index: u32) -> u32 {
        let pt = self.m.t_ptr(STORAGE_BUFFER, self.u32t);
        let z = self.cu(0);
        let p = self.m.emit(op::ACCESS_CHAIN, pt, &[var, z, index]);
        self.m.emit(op::LOAD, self.u32t, &[p])
    }

    fn and(&mut self, a: u32, k: u32) -> u32 {
        let k = self.cu(k);
        self.m.emit(op::BITWISE_AND, self.u32t, &[a, k])
    }

    fn shr(&mut self, a: u32, n: u32) -> u32 {
        let n = self.cu(n);
        self.m.emit(op::SHIFT_RIGHT_LOGICAL, self.u32t, &[a, n])
    }

    fn shl(&mut self, a: u32, n: u32) -> u32 {
        let n = self.cu(n);
        self.m.emit(op::SHIFT_LEFT_LOGICAL, self.u32t, &[a, n])
    }

    fn or(&mut self, a: u32, b: u32) -> u32 {
        self.m.emit(op::BITWISE_OR, self.u32t, &[a, b])
    }

    fn iadd(&mut self, a: u32, b: u32) -> u32 {
        self.m.emit(op::I_ADD, self.u32t, &[a, b])
    }

    /// ENDIAN_SWAP of one word (§10.3: 1 8IN16, 2 8IN32).
    fn swap_word(&mut self, w: u32, mode: u32) -> u32 {
        match mode {
            1 => {
                let a = self.and(w, 0x00ff_00ff);
                let a = self.shl(a, 8);
                let b = self.shr(w, 8);
                let b = self.and(b, 0x00ff_00ff);
                self.or(a, b)
            }
            2 | 3 => {
                let h = self.swap_word(w, 1);
                let a = self.shl(h, 16);
                let b = self.shr(h, 16);
                self.or(a, b)
            }
            _ => w,
        }
    }

    /// A Private table of singles indexed by a field's raw bits: the
    /// NORM value of each n-bit field (§10.3 NUM_FORMAT_ALL NORM:
    /// unsigned `v / (2^n - 1)`, signed `max(v / (2^(n-1) - 1), -1)`),
    /// each the single nearest the exact ratio.
    fn norm_table(&mut self, n: u32, signed: bool) -> u32 {
        if let Some(&v) = self.norm_tables.get(&(n, signed)) {
            return v;
        }
        let len = 1u32 << n;
        let vals: Vec<u32> = (0..len)
            .map(|raw| {
                if signed {
                    let v = ((raw << (32 - n)) as i32) >> (32 - n);
                    let m = (1u64 << (n - 1)) - 1;
                    if v < 0 {
                        let a = u64::from(v.unsigned_abs());
                        if a >= m {
                            0xbf80_0000
                        } else {
                            0x8000_0000 | ratio_f32(a, m)
                        }
                    } else {
                        ratio_f32(v as u64, m)
                    }
                } else {
                    ratio_f32(u64::from(raw), (1u64 << n) - 1)
                }
            })
            .collect();
        let lenc = self.cu(len);
        let arr = self.m.id();
        inst(&mut self.m.types, op::TYPE_ARRAY, &[arr, self.u32t, lenc]);
        let parts: Vec<u32> = vals.iter().map(|&v| self.cu(v)).collect();
        let init = self.m.c_composite(arr, &parts);
        let pt = self.m.t_ptr(STORAGE_PRIVATE, arr);
        let var = self.m.id();
        inst(
            &mut self.m.types,
            op::VARIABLE,
            &[pt, var, STORAGE_PRIVATE, init],
        );
        self.interface.push(var);
        self.norm_tables.insert((n, signed), var);
        var
    }

    /// The single equal to half `h` (low 16 bits), exactly: normals and
    /// infinities/NaNs by moving fields, denormals as `mantissa * 2^-24`.
    fn half_to_single(&mut self, h: u32) -> u32 {
        let sign = self.and(h, 0x8000);
        let sign = self.shl(sign, 16);
        let e = self.shr(h, 10);
        let e = self.and(e, 0x1f);
        let m = self.and(h, 0x3ff);
        let m13 = self.shl(m, 13);
        let e112 = self.cu(112);
        let ne = self.iadd(e, e112);
        let ne = self.shl(ne, 23);
        let normal = self.or(ne, m13);
        let inf = self.cu(0x7f80_0000);
        let special = self.or(inf, m13);
        let mf = self.m.emit(op::CONVERT_U_TO_F, self.f32t, &[m]);
        let k = self.m.c_f32(0x3380_0000); // 2^-24
        let d = self.farith(op::F_MUL, mf, k);
        let denorm = self.u(d);
        let zero = self.cu(0);
        let thirty_one = self.cu(31);
        let is_den = self.cmp(op::I_EQUAL, e, zero);
        let is_sp = self.cmp(op::I_EQUAL, e, thirty_one);
        let r = self.sel(is_sp, special, normal);
        let r = self.sel(is_den, denorm, r);
        self.or(r, sign)
    }

    fn table_load(&mut self, table: u32, index: u32) -> u32 {
        let pt = self.m.t_ptr(STORAGE_PRIVATE, self.u32t);
        let p = self.m.emit(op::ACCESS_CHAIN, pt, &[table, index]);
        self.m.emit(op::LOAD, self.u32t, &[p])
    }

    /// Runs GX2's fetch shader: each vertex fetch of its VTX clauses
    /// (§10.3) reads its resource's storage buffer and fills GPRs.
    fn run_fetch_shader(&mut self, fs: &Program) -> Result<(), Error> {
        for c in &fs.cf {
            match &c.kind {
                CfKind::Plain { inst: 0 | 20, .. } => {}
                CfKind::Fetch {
                    inst: 2 | 3,
                    fetches,
                    cond: crate::decode::Cond::Active,
                    ..
                } => {
                    for f in fetches {
                        let crate::decode::Fetch::Vtx { f, .. } = f else {
                            return unsupported("a texture fetch in a fetch shader");
                        };
                        self.vertex_fetch(f)?;
                    }
                }
                _ => return unsupported(format!("CF {} in a fetch shader", c.name())),
            }
        }
        Ok(())
    }

    fn vertex_fetch(&mut self, f: &crate::decode::VtxFetch) -> Result<(), Error> {
        if f.src_rel || f.dst_rel || f.use_const_fields || f.alt_const {
            return unsupported("vertex fetch with relative GPRs or constant fields");
        }
        if f.inst > 1 {
            return unsupported(format!("vertex fetch instruction {}", f.inst));
        }
        let slot = match f.buffer_id.checked_sub(FETCH_RESOURCE_BASE) {
            Some(s) if s < FETCH_SLOTS => s,
            _ => return unsupported(format!("vertex fetch of resource {}", f.buffer_id)),
        };
        let Some(fmt) = fetch_format(f.data_format) else {
            return unsupported(format!(
                "vertex data format {}",
                isa::DATA_FORMAT[f.data_format as usize]
            ));
        };
        // The GPRs written: SEMANTIC fetches go to GPR k + 1 for every
        // SQ_VTX_SEMANTIC_k naming the semantic.
        let dsts: Vec<u32> = if f.inst == 1 {
            self.o
                .vtx_semantics
                .iter()
                .enumerate()
                .filter(|&(_, &s)| s == f.semantic_id)
                .map(|(k, _)| k as u32 + 1)
                .collect()
        } else {
            vec![f.dst_gpr]
        };
        if dsts.is_empty() {
            return Ok(());
        }
        // Index: the source element, plus the base vertex or start instance.
        let idx = self.load(f.src_gpr, f.src_sel_x);
        let idx = match f.fetch_type {
            0 => {
                let b = self.fetch_const(32, 0);
                self.iadd(idx, b)
            }
            1 => {
                let b = self.fetch_const(32, 1);
                self.iadd(idx, b)
            }
            _ => idx,
        };
        let word2 = self.fetch_const(2 * slot, 2);
        let stride = self.shr(word2, 8);
        let stride = self.and(stride, 0x7ff);
        let word1 = self.fetch_const(2 * slot, 1);
        let one = self.cu(1);
        let size = self.iadd(word1, one);
        let off = self.cu(f.offset);
        let at = self.m.emit(op::I_MUL, self.u32t, &[idx, stride]);
        let at = self.iadd(at, off);
        let (nbytes, ncomp) = match fmt {
            FetchFormat::Int(w) => (w.iter().sum::<u32>() / 8, w.len() as u32),
            FetchFormat::Half(n) => (2 * n, n),
            FetchFormat::Float(n) => (4 * n, n),
        };
        let nwords = nbytes.div_ceil(4);
        // In range: at + nbytes <= size (no wrap: at <= size - nbytes).
        let nb = self.cu(nbytes);
        let fits = self.cmp(op::U_GREATER_THAN_EQUAL, size, nb);
        let room = self.m.emit(op::I_SUB, self.u32t, &[size, nb]);
        let inside = self.cmp(op::U_LESS_THAN_EQUAL, at, room);
        let ok = self.m.emit(op::LOGICAL_AND, self.boolt, &[fits, inside]);
        let zero = self.cu(0);
        let safe_at = self.sel(ok, at, zero);
        let buf = self.fetch_buffer(slot);
        let wi = self.shr(safe_at, 2);
        let sh = self.and(safe_at, 3);
        let sh = self.shl(sh, 3);
        let aligned = self.cmp(op::I_EQUAL, sh, zero);
        let k32 = self.cu(32);
        let inv = self.m.emit(op::I_SUB, self.u32t, &[k32, sh]);
        // The buffer holds one spare word past its data for this read.
        let mut raw = Vec::new();
        let mut prev = self.buffer_word(buf, wi);
        for k in 0..nwords {
            let kk = self.cu(k + 1);
            let i = self.iadd(wi, kk);
            let next = self.buffer_word(buf, i);
            let lo = self.m.emit(op::SHIFT_RIGHT_LOGICAL, self.u32t, &[prev, sh]);
            let hi = self.m.emit(op::SHIFT_LEFT_LOGICAL, self.u32t, &[next, inv]);
            let hi = self.sel(aligned, zero, hi);
            let w = self.or(lo, hi);
            let w = self.sel(ok, w, zero);
            raw.push(self.swap_word(w, f.endian_swap));
            prev = next;
        }
        if f.endian_swap == 3 {
            // 8IN64: the two words of each 64 bits trade places.
            for p in raw.chunks_mut(2) {
                if p.len() == 2 {
                    p.swap(0, 1);
                }
            }
        }
        let signed = f.format_comp_all;
        let int_result = f.num_format_all == 1 && matches!(fmt, FetchFormat::Int(_));
        let mut comps = Vec::new();
        match fmt {
            FetchFormat::Float(n) => comps.extend_from_slice(&raw[..n as usize]),
            FetchFormat::Half(n) => {
                for k in 0..n {
                    let w = raw[(k / 2) as usize];
                    let w = if k % 2 == 1 { self.shr(w, 16) } else { w };
                    let h = self.and(w, 0xffff);
                    comps.push(self.half_to_single(h));
                }
            }
            FetchFormat::Int(widths) => {
                let mut bit = 0u32;
                for &n in widths {
                    let w = raw[(bit / 32) as usize];
                    let v = self.shr(w, bit % 32);
                    let v = if n == 32 {
                        v
                    } else {
                        self.and(v, (1 << n) - 1)
                    };
                    bit += n;
                    let sext = |t: &mut Self, v: u32| -> u32 {
                        if n == 32 {
                            return v;
                        }
                        let s = t.shl(v, 32 - n);
                        let it = t.m.t_i32();
                        let si = t.m.emit(op::BITCAST, it, &[s]);
                        let k = t.cu(32 - n);
                        let r = t.m.emit(op::SHIFT_RIGHT_ARITHMETIC, it, &[si, k]);
                        t.m.emit(op::BITCAST, t.u32t, &[r])
                    };
                    let r = match f.num_format_all {
                        1 => {
                            if signed {
                                sext(self, v)
                            } else {
                                v
                            }
                        }
                        2 => {
                            let r = if signed {
                                let s = sext(self, v);
                                let it = self.m.t_i32();
                                let si = self.m.emit(op::BITCAST, it, &[s]);
                                self.m.emit(op::CONVERT_S_TO_F, self.f32t, &[si])
                            } else {
                                self.m.emit(op::CONVERT_U_TO_F, self.f32t, &[v])
                            };
                            self.u(r)
                        }
                        0 if n <= 10 => {
                            let t = self.norm_table(n, signed);
                            self.table_load(t, v)
                        }
                        _ => {
                            return unsupported(format!(
                                "NUM_FORMAT {} of {n}-bit fields",
                                f.num_format_all
                            ));
                        }
                    };
                    comps.push(r);
                }
            }
        }
        let one_bits = if int_result { 1 } else { 0x3f80_0000 };
        for e in ncomp..4 {
            let d = if e == 3 { one_bits } else { 0 };
            comps.push(self.cu(d));
        }
        for gpr in dsts {
            for (e, &s) in f.dst_sel.iter().enumerate() {
                let v = match s {
                    0..=3 => comps[s as usize],
                    4 => self.cu(0),
                    5 => self.cu(one_bits),
                    7 => continue,
                    _ => return unsupported(format!("vertex fetch DST_SEL {s}")),
                };
                self.store(gpr, e as u32, v);
            }
        }
        Ok(())
    }
}

impl Tx<'_> {
    fn finish(mut self, entry_label: u32, splice_at: usize) -> Vec<u32> {
        // Variables first in the entry block, then their zero stores.
        let mut pro = std::mem::take(&mut self.prologue);
        for (v, z) in std::mem::take(&mut self.inits) {
            inst(&mut pro, op::STORE, &[v, z]);
        }
        let _ = entry_label;
        self.m.body.splice(splice_at..splice_at, pro);
        let model = match (self.o.kat, self.o.stage) {
            (true, _) => 5,
            (false, Stage::Vertex) => 0,
            (false, Stage::Pixel) => 4,
        };
        self.m.caps.extend([0x0002_0011, 1]); // OpCapability Shader
        let mut imp = vec![self.glsl];
        imp.extend(str_words("GLSL.std.450"));
        inst(&mut self.m.head, op::EXT_INST_IMPORT, &imp);
        inst(&mut self.m.head, op::MEMORY_MODEL, &[0, 1]);
        let mut ep = vec![model, self.main_fn];
        ep.extend(str_words("main"));
        ep.extend(&self.interface);
        inst(&mut self.m.head, op::ENTRY_POINT, &ep);
        if self.o.kat {
            inst(
                &mut self.m.modes,
                op::EXECUTION_MODE,
                &[self.main_fn, 17, 1, 1, 1],
            ); // LocalSize
        } else if self.o.stage == Stage::Pixel {
            inst(&mut self.m.modes, op::EXECUTION_MODE, &[self.main_fn, 7]); // OriginUpperLeft
            if self.frag_depth.is_some() {
                inst(&mut self.m.modes, op::EXECUTION_MODE, &[self.main_fn, 12]); // DepthReplacing
            }
        }
        self.m.finish()
    }
}

/// Translates `p` to a SPIR-V module whose entry point is `main`.
pub fn translate(p: &Program, o: &Options) -> Result<Vec<u32>, Error> {
    let mut t = Tx::new(o);
    let void = t.m.t_void();
    let fnt = t.m.t_fn(void);
    t.main_fn = t.m.id();
    let label = t.m.id();
    t.m.emit_void(op::FUNCTION, &[void, t.main_fn, 0, fnt]);
    t.m.emit_void(op::LABEL, &[label]);
    let splice_at = t.m.body.len();
    // Initial GPRs.
    match o.stage {
        Stage::Vertex if o.kat => {
            let a = t.input_elem(Port::Kat(KAT_VERTEX_INDEX), 0);
            t.store(0, 0, a);
            let b = t.input_elem(Port::Kat(KAT_INSTANCE_INDEX), 0);
            t.store(0, 3, b);
        }
        Stage::Vertex => {
            let vi = t.builtin_input(BUILTIN_VERTEX_INDEX);
            let ii = t.builtin_input(BUILTIN_INSTANCE_INDEX);
            let it = t.m.t_i32();
            let a = t.m.emit(op::LOAD, it, &[vi]);
            let a = t.m.emit(op::BITCAST, t.u32t, &[a]);
            t.store(0, 0, a);
            let b = t.m.emit(op::LOAD, it, &[ii]);
            let b = t.m.emit(op::BITCAST, t.u32t, &[b]);
            t.store(0, 3, b);
        }
        Stage::Pixel => {
            for (k, inp) in o.ps_inputs.clone().iter().enumerate() {
                let loc = match &o.locations {
                    None => Some(inp.semantic),
                    Some(m) => m.get(&inp.semantic).copied(),
                };
                let Some(loc) = loc else {
                    // §DEFAULT_VAL: no vertex output has the semantic.
                    let d = [
                        [0, 0, 0, 0],
                        [0, 0, 0, 0x3f80_0000],
                        [0x3f80_0000, 0x3f80_0000, 0x3f80_0000, 0],
                        [0x3f80_0000; 4],
                    ][inp.default as usize];
                    for (e, &b) in d.iter().enumerate() {
                        let c = t.cu(b);
                        t.store(k as u32, e as u32, c);
                    }
                    continue;
                };
                let v = t.port(STORAGE_INPUT, Some(loc), None, loc);
                if let Port::Var(v) = v {
                    if inp.flat {
                        t.m.deco(v, DECO_FLAT, &[]);
                    } else {
                        if inp.linear {
                            t.m.deco(v, DECO_NO_PERSPECTIVE, &[]);
                        }
                        if inp.centroid {
                            t.m.deco(v, DECO_CENTROID, &[]);
                        }
                    }
                }
                for e in 0..4 {
                    let b = t.input_elem(v, e);
                    t.store(k as u32, e, b);
                }
            }
        }
    }
    let mut called = false;
    for c in &p.cf {
        if c.flags.whole_quad_mode || c.flags.valid_pixel_mode {
            // Only flow control and gradients observe these (§3.6.2).
        }
        match &c.kind {
            CfKind::Plain { inst, .. } => match inst {
                0 => {}
                19 => {
                    if called {
                        return unsupported("a second CALL_FS");
                    }
                    called = true;
                    t.call_fs()?;
                }
                _ => return unsupported(format!("CF {} (flow control, §3.7)", c.name())),
            },
            CfKind::Alu {
                inst,
                kcache,
                clause,
                ..
            } => {
                if *inst != 8 {
                    return unsupported(format!("CF {} (stack, §3.7)", c.name()));
                }
                t.clause(clause, *kcache)?;
            }
            CfKind::Fetch { .. } => {
                return unsupported(format!("CF {} (fetch clause)", c.name()));
            }
            CfKind::Export(_) => t.export(c)?,
        }
    }
    t.m.emit_void(op::RETURN, &[]);
    t.m.emit_void(op::FUNCTION_END, &[]);
    Ok(t.finish(label, splice_at))
}
