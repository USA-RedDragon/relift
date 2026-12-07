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
//! * Flow control (§3.6, §3.7): the stage's SQ_LOOP_CONST_n and
//!   SQ_BOOL_CONST are the uniform at [`FLOW_CONSTS_BINDING`].
//!
//! Flow control runs per invocation: each invocation is a thread group of
//! one pixel, with its own active state (Active, InactiveBranch,
//! InactiveContinue, InactiveBreak; §3.6.1), stack, loop state (count,
//! aL, increment) and call depth in function variables. A program with
//! flow control becomes a loop over a CF program counter with a switch on
//! it, one case per CF instruction, each doing what the instruction's page
//! in §9.1 says for a group whose only pixel is this one (so "jump if all
//! pixels fail" jumps when this pixel fails). Straight-line programs keep
//! the plain form.
//!
//! When the CF graph is structured (forward jumps, loops entered only at
//! their LOOP_START and left only to their LOOP_END or the program's end,
//! subroutines that keep the stack balanced; see [`flow_path`]), the
//! dispatch loop is replaced by selection constructs, one SPIR-V loop per
//! R700 loop and each subroutine inlined at its CALL. The same per-CF code
//! runs in both forms and keeps setting the program counter; the
//! structured form tests it only where paths join.

use crate::ColorExport;
use crate::decode::{AluClause, AluGroup, AluInst, Cf, CfKind, Cond, Program, Slot, Src};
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
    /// Pixel: colour targets whose exports the colour block converts as
    /// [`ColorExport`] says (an unsigned integer output, for a UINT view of
    /// the target); other targets export the float.
    pub color_exports: BTreeMap<u32, ColorExport>,
    /// Pixel, diagnostic: also write each converted target `t`'s exported
    /// bits, before the conversion, to `uvec4` location `raw + t` (a
    /// location no target uses).
    pub raw_exports: Option<u32>,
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
/// Flow-control constants (uniform, this binding of the stage's set): 9
/// `uvec4`. SQ_LOOP_CONST_n of the stage (n = 0..31: the pixel shader's
/// SQ_LOOP_CONST_0..31, the vertex shader's 32..63) is element `n / 4`,
/// component `n % 4` (COUNT [11:0], INIT [23:12], INC [31:24]; a DX10 loop
/// ignores it); element 8.x is the stage's SQ_BOOL_CONST (boolean `b` is
/// bit `b`).
pub const FLOW_CONSTS_BINDING: u32 = 31;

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
            color_exports: BTreeMap::new(),
            raw_exports: None,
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
            color_exports: BTreeMap::new(),
            raw_exports: None,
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
    /// Per-invocation flow state, for programs with flow control.
    flow: Option<Flow>,
    flow_consts: Option<u32>,
    /// The clause's predicate bit (§4.10), 1 or 0.
    pred: Option<u32>,
    /// The enable of the ALU instruction being translated (PRED_SEL).
    cur_en: Option<u32>,
    pending_pred: Option<(u32, u32)>,
    /// AR.x..w (signed integers), set by MOVA*.
    ar: Option<[u32; 4]>,
}

/// Function variables of the flow state (all `u32`).
#[derive(Clone, Copy)]
struct Flow {
    /// 0 Active, 1 InactiveBranch, 2 InactiveContinue, 3 InactiveBreak.
    state: u32,
    depth: u32,
    /// `uvec4[len]`: (state, count or return index, aL or call depth,
    /// increment | loop base << 8).
    stack: u32,
    len: u32,
    pc: u32,
    running: u32,
    count: u32,
    al: u32,
    inc: u32,
    /// The stack depth inside the innermost loop.
    lbase: u32,
    call_depth: u32,
    /// The program counter's value once the program has ended.
    end: u32,
}

const ACTIVE: u32 = 0;
const INACTIVE_BRANCH: u32 = 1;
const INACTIVE_CONTINUE: u32 = 2;
const INACTIVE_BREAK: u32 = 3;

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
            flow: None,
            flow_consts: None,
            pred: None,
            cur_en: None,
            pending_pred: None,
            ar: None,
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
    /// AR elements a MOVA* of an earlier group of this clause wrote
    /// (§4.6.1: AR indexing needs one).
    ar_set: [bool; 4],
}

impl<'a> Tx<'a> {
    fn src(
        &mut self,
        s: &Src,
        cs: &ClauseState,
        literals: &[u32],
        three: bool,
        index_mode: u32,
    ) -> Result<u32, Error> {
        let al = if s.rel {
            match (index_mode, s.sel) {
                (4, 0..=sel::GPR_LAST | 256..=511) => Some(self.loop_index()?),
                // Table 4.2: GPRs add AR.X whatever the mode, constants
                // the mode's element; kcache operands cannot use AR.
                (0..=3, 0..=sel::GPR_LAST) => Some(self.ar_index(cs, 0)?),
                (0..=3, 256..=511) => Some(self.ar_index(cs, index_mode)?),
                _ => {
                    return unsupported(format!(
                        "relative source with INDEX_MODE {index_mode} (§4.6.1)"
                    ));
                }
            }
        } else {
            None
        };
        let bits = match s.sel {
            0..=sel::GPR_LAST if al.is_some() => {
                let idx = self.add_k(al.unwrap(), s.sel);
                self.load_dyn(idx, s.chan)
            }
            256..=511 if al.is_some() => {
                let var = self.cfile_var();
                let idx = self.add_k(al.unwrap(), s.sel - sel::CFILE);
                // Outside c[0..255] reads 0 (relift's choice).
                let k255 = self.cu(255);
                let i = self.ext(self.u32t, glsl::U_MIN, &[idx, k255]);
                let pt = self.m.t_ptr(STORAGE_UNIFORM, self.u32t);
                let z = self.cu(0);
                let c = self.cu(s.chan);
                let p = self.m.emit(op::ACCESS_CHAIN, pt, &[var, z, i, c]);
                let v = self.m.emit(op::LOAD, self.u32t, &[p]);
                let inside = self.cmp(op::U_LESS_THAN_EQUAL, idx, k255);
                self.sel(inside, v, z)
            }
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
                let var = self.cfile_var();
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

    /// AR element `e` as a signed index (bits of an `i32`), for an operand
    /// of a group after the clause's MOVA* to it (§4.6.1).
    fn ar_index(&mut self, cs: &ClauseState, e: u32) -> Result<u32, Error> {
        if !cs.ar_set[e as usize] {
            return unsupported(format!(
                "AR.{} index with no MOVA* to it earlier in the clause (§4.6.1)",
                ['x', 'y', 'z', 'w'][e as usize]
            ));
        }
        let v = self.ar_var(e);
        Ok(self.vld(v))
    }

    fn ar_var(&mut self, e: u32) -> u32 {
        if self.ar.is_none() {
            let v = [self.fvar(0), self.fvar(0), self.fvar(0), self.fvar(0)];
            self.ar = Some(v);
        }
        self.ar.expect("AR")[e as usize]
    }

    /// The value a MOVA* puts in AR (§9.2 MOVA, MOVA_FLOOR, MOVA_INT): a
    /// signed integer in [-256, 255], and -256 for anything outside it
    /// (NaN included).
    fn mova(&mut self, name: &str, s: u32) -> Result<u32, Error> {
        let it = self.m.t_i32();
        let lo = self.cu((-256i32) as u32);
        Ok(match name {
            "MOVA" | "MOVA_FLOOR" => {
                let mut x = self.f(s);
                if name == "MOVA" {
                    // FLOOR(src0 + 0.5f).
                    let h = self.m.c_f32(0x3f00_0000);
                    x = self.farith(op::F_ADD, x, h);
                }
                let flf = self.ext(self.f32t, glsl::FLOOR, &[x]);
                let kl = self.m.c_f32((-256.0f32).to_bits());
                let kh = self.m.c_f32(255.0f32.to_bits());
                let ge = self.cmp(op::F_ORD_GREATER_THAN_EQUAL, flf, kl);
                let le = self.cmp(op::F_ORD_LESS_THAN_EQUAL, flf, kh);
                let ok = self.and_b(ge, le);
                let i = self.m.emit(op::CONVERT_F_TO_S, it, &[flf]);
                let i = self.m.emit(op::BITCAST, self.u32t, &[i]);
                self.sel(ok, i, lo)
            }
            "MOVA_INT" => {
                let kh = self.cu(255);
                let ge = self.cmp(op::S_GREATER_THAN_EQUAL, s, lo);
                let le = self.cmp(op::S_LESS_THAN_EQUAL, s, kh);
                let ok = self.and_b(ge, le);
                self.sel(ok, s, lo)
            }
            _ => return unsupported(format!("{name} (§4.9.5)")),
        })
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
        // A predicated-off KILL has no effect (§4.10).
        let c = match self.cur_en {
            Some(en) => self.m.emit(op::LOGICAL_AND, self.boolt, &[c, en]),
            None => c,
        };
        self.kill_if(c);
        // Surviving pixels see 0.0.
        Ok((self.cu(0), true))
    }

    /// Ends the pixel where `c` holds (KAT form: marks it killed).
    fn kill_if(&mut self, c: u32) {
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
        // The predicate as the group starts: an update takes effect on the
        // next group (§4.9.3).
        let pred_now = if g.insts.iter().any(|(_, i)| i.pred_sel != 0) {
            let pv = self.pred_var();
            Some(self.vld(pv))
        } else {
            None
        };
        // Read every source first (§4.3: one group runs in parallel).
        let mut srcs: Vec<Vec<u32>> = Vec::new();
        let mut ens: Vec<Option<u32>> = Vec::new();
        for (_, i) in &g.insts {
            if i.dst_rel && i.index_mode > 4 {
                return unsupported(format!(
                    "relative destination with INDEX_MODE {} (§4.6.1)",
                    i.index_mode
                ));
            }
            if (i.update_pred || i.update_exec_mask) && pred_set_op(i).is_none() {
                return unsupported(format!("predicate update by {} (§4.9.3)", i.op.name));
            }
            if i.update_exec_mask && self.flow.is_none() {
                return unsupported("exec mask update outside a flow program");
            }
            // PRED_SEL (§10.2): 2 executes where the predicate is 0, 3
            // where it is 1.
            ens.push(match (i.pred_sel, pred_now) {
                (0, _) => None,
                (2 | 3, Some(p)) => {
                    let want = self.cu(i.pred_sel - 2);
                    Some(self.cmp(op::I_EQUAL, p, want))
                }
                _ => return unsupported("PRED_SEL 1 (reserved, §10.2)"),
            });
            let mut v = Vec::new();
            for k in 0..i.op.srcs as usize {
                v.push(self.src(&i.src[k], cs, &g.literals, i.op3, i.index_mode)?);
            }
            srcs.push(v);
        }
        if g.insts
            .iter()
            .filter(|(_, i)| pred_set_op(i).is_some())
            .count()
            > 1
        {
            return unsupported("two PRED_SET* in one group (§4.10)");
        }
        let is_mova = |i: &AluInst| matches!(i.op.name, "MOVA" | "MOVA_FLOOR" | "MOVA_INT");
        if g.insts.iter().any(|(_, i)| is_mova(i))
            && g.insts.iter().any(|(_, i)| {
                i.index_mode < 4 && (i.dst_rel || i.src[..i.op.srcs as usize].iter().any(|s| s.rel))
            })
        {
            return unsupported("AR indexing in a group with a MOVA* (§4.6.1)");
        }
        let mut ar_writes: Vec<(u32, u32, Option<u32>)> = Vec::new();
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
            self.cur_en = ens[k];
            if let Some(kind) = pred_set_op(i) {
                let (dst, exec) = self.pred_set(kind, &srcs[k]);
                let en = ens[k];
                if i.update_pred {
                    let pv = self.pred_var();
                    let one = self.cu(1);
                    let zero = self.cu(0);
                    let mut nb = self.sel(exec, one, zero);
                    if let Some(en) = en {
                        let old = pred_now.expect("predicate loaded");
                        nb = self.sel(en, nb, old);
                    }
                    self.pending_pred = Some((pv, nb));
                }
                if i.update_exec_mask {
                    // Active where the predicate executes, else
                    // inactive-branch (§3.7 Table 3.7 ALU).
                    let f = self.flow.expect("flow program");
                    let a = self.cu(ACTIVE);
                    let b = self.cu(INACTIVE_BRANCH);
                    let mut ns = self.sel(exec, a, b);
                    if let Some(en) = en {
                        let old = self.vld(f.state);
                        ns = self.sel(en, ns, old);
                    }
                    self.vst(f.state, ns);
                }
                results.push(Some(self.omod_clamp(i, dst)));
                continue;
            }
            let r = if i.op.unit == Unit::Reduction {
                let r = reduced.expect("reduction value");
                Some(self.omod_clamp(i, r))
            } else {
                match i.op.name {
                    "NOP" => None,
                    "MOVA" | "MOVA_FLOOR" | "MOVA_INT" => {
                        // The unit's AR element (§9.2 MOVA: "MOVA* issued
                        // in ALU.X writes AR.X"); a GPR write and the PV
                        // value are undefined (§4.9.5), so a GPR write is
                        // refused and PV holds nothing.
                        let slot = g.insts[k].0;
                        if slot == Slot::T {
                            return unsupported(format!("{} on ALU.Trans", i.op.name));
                        }
                        if i.write_mask {
                            return unsupported(format!(
                                "{} with a GPR write (undefined, §4.9.5)",
                                i.op.name
                            ));
                        }
                        let v = self.mova(i.op.name, srcs[k][0])?;
                        ar_writes.push((slot as u32, v, ens[k]));
                        None
                    }
                    "MOVA_GPR_INT" => {
                        return unsupported(format!("{} (§4.9.5)", i.op.name));
                    }
                    _ => {
                        let (r, float) = self.alu(i, &srcs[k])?;
                        Some(if float { self.omod_clamp(i, r) } else { r })
                    }
                }
            };
            results.push(r);
        }
        self.cur_en = None;
        // Writes: vector slots, then ALU.Trans, which wins a shared element
        // (§4.9.2). Out-of-range GPRs are not written. A predicated-off
        // instruction writes nothing (§4.10).
        let temps_from = 128 - self.o.clause_temps;
        let writable = |gpr: u32, o: &Options| gpr < o.num_gprs || gpr >= temps_from;
        let mut order: Vec<usize> = (0..g.insts.len()).collect();
        order.sort_by_key(|&k| g.insts[k].0 == Slot::T);
        for k in order {
            let (_, i) = &g.insts[k];
            let Some(r) = results[k] else { continue };
            if !i.write_mask {
                continue;
            }
            if i.dst_rel {
                // aL, or AR.X for any AR mode (Table 4.2).
                let al = if i.index_mode == 4 {
                    self.loop_index()?
                } else {
                    self.ar_index(cs, 0)?
                };
                let idx = self.add_k(al, i.dst_gpr);
                self.store_dyn(idx, i.dst_elem, r, ens[k]);
            } else if writable(i.dst_gpr, self.o) {
                let v = match ens[k] {
                    Some(en) => {
                        let old = self.load(i.dst_gpr, i.dst_elem);
                        self.sel(en, r, old)
                    }
                    None => r,
                };
                self.store(i.dst_gpr, i.dst_elem, v);
            }
        }
        if let Some((pv, nb)) = self.pending_pred.take() {
            self.vst(pv, nb);
        }
        // AR changes take effect for the next group; a predicated-off
        // MOVA* leaves AR as it was (§4.10).
        for (e, v, en) in ar_writes {
            let var = self.ar_var(e);
            let v = match en {
                Some(en) => {
                    let old = self.vld(var);
                    self.sel(en, v, old)
                }
                None => v,
            };
            self.vst(var, v);
            cs.ar_set[e as usize] = true;
        }
        // PV and PS keep their old values where the instruction is off.
        let mut pv = cs.pv;
        let mut ps = cs.ps;
        for (k, (slot, _)) in g.insts.iter().enumerate() {
            let old = match slot {
                Slot::T => ps,
                s => pv[*s as usize],
            };
            let new = match (results[k], ens[k], old) {
                (Some(r), Some(en), Some(o)) => Some(self.sel(en, r, o)),
                (r, _, _) => r,
            };
            match slot {
                Slot::T => ps = new,
                s => pv[*s as usize] = new,
            }
        }
        // Slots no instruction ran on hold nothing (NOP, §4.9.4).
        for (e, p) in pv.iter_mut().enumerate() {
            if !g
                .insts
                .iter()
                .any(|(s, _)| *s as usize == e && *s != Slot::T)
            {
                *p = None;
            }
        }
        if !g.insts.iter().any(|(s, _)| *s == Slot::T) {
            ps = None;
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
            ar_set: [false; 4],
        };
        // The predicate starts as the active mask (§4.10): the clause runs
        // only for active pixels.
        if c.groups.iter().any(|g| {
            g.insts
                .iter()
                .any(|(_, i)| i.pred_sel != 0 || i.update_pred)
        }) {
            let pv = self.pred_var();
            let one = self.cu(1);
            self.vst(pv, one);
        }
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
                (Stage::Pixel, 0) if base < 8 => {
                    if let Some(&ce) = self.o.color_exports.get(&base) {
                        let port = self.color_output(base);
                        let raw = match self.o.raw_exports {
                            Some(r) if !self.o.kat => Some(self.color_output(r + base)),
                            _ => None,
                        };
                        for (k, &s) in e.swizzle.iter().enumerate() {
                            if let Some(v) = self.export_elem(gpr, s) {
                                let c = self.color_convert(&ce, k, v);
                                self.output_uelem(port, k as u32, c);
                                if let Some(r) = raw {
                                    self.output_uelem(r, k as u32, v);
                                }
                            }
                        }
                        continue;
                    }
                    self.output(base)
                }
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

    /// Colour output `loc` as a `uvec4` (the target's integer components).
    fn color_output(&mut self, loc: u32) -> Port {
        if let Some(&v) = self.outputs.get(&loc) {
            return v;
        }
        let v = if self.o.kat {
            Port::Kat(KAT_OUT + loc)
        } else {
            let v4 = self.m.t_vec(self.u32t, 4);
            let pt = self.m.t_ptr(STORAGE_OUTPUT, v4);
            let v = self.m.global(pt, STORAGE_OUTPUT);
            self.m.deco(v, DECO_LOCATION, &[loc]);
            self.interface.push(v);
            Port::Var(v)
        };
        self.outputs.insert(loc, v);
        v
    }

    /// Stores `u32` element `e` of a `uvec4` output.
    fn output_uelem(&mut self, port: Port, e: u32, v: u32) {
        let p = match port {
            Port::Var(var) => {
                let pt = self.m.t_ptr(STORAGE_OUTPUT, self.u32t);
                let c = self.cu(e);
                self.m.emit(op::ACCESS_CHAIN, pt, &[var, c])
            }
            Port::Kat(i) => self.kat_ptr(i, e),
        };
        self.m.emit_void(op::STORE, &[p, v]);
    }

    /// The component the colour block makes of channel `c`'s export bits
    /// `b` (crate::export): flush, mantissa cut, clamp, exact scale and
    /// round, in 32-bit integer arithmetic only (no host float rounding,
    /// no Int64, which some hosts lack). The product `m * S` (a 24-bit
    /// mantissa times a scale under 2^16) and the rounding term are kept
    /// as two words; `floor((P + K) / 2^sh)` with `sh = 150 - exponent`
    /// takes K = 2^(sh-1) (half, positive), 2^(sh-1) - 1 (half, negative,
    /// so that the negated quotient is the floor), 0 or 2^sh - 1 (truncate,
    /// positive or negative). Past sh = 48 the quotient is 0, or 1 for a
    /// negative truncation.
    fn color_convert(&mut self, ce: &ColorExport, c: usize, b: u32) -> u32 {
        let n = ce.bits[c];
        if n == 0 {
            return self.cu(0);
        }
        let s = ce.scale(c);
        let u = self.u32t;
        let k = |t: &mut Self, v: u32| t.cu(v);
        let and = |t: &mut Self, a: u32, v: u32| {
            let kv = t.cu(v);
            t.m.emit(op::BITWISE_AND, u, &[a, kv])
        };
        let shr = |t: &mut Self, a: u32, v: u32| {
            let kv = t.cu(v);
            t.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[a, kv])
        };
        let e = shr(self, b, 23);
        let e = and(self, e, 0xff);
        let f = and(self, b, 0x7f_ffff);
        let sign = shr(self, b, 31);
        let one = k(self, 1);
        let zero = k(self, 0);
        let neg = self.cmp(op::I_EQUAL, sign, one);
        let k255 = k(self, 255);
        let e255 = self.cmp(op::I_EQUAL, e, k255);
        let fnz = self.cmp(op::I_NOT_EQUAL, f, zero);
        let nan = self.m.emit(op::LOGICAL_AND, self.boolt, &[e255, fnz]);
        let bc = if ce.cut {
            and(
                self,
                b,
                !((1u32 << (23 - crate::export::MANTISSA_BITS)) - 1),
            )
        } else {
            b
        };
        let fc = and(self, bc, 0x7f_ffff);
        let absb = and(self, bc, 0x7fff_ffff);
        let kone = k(self, 0x3f80_0000);
        let ge1 = self.cmp(op::U_GREATER_THAN_EQUAL, absb, kone);
        let mut is_zero = self.cmp(op::I_EQUAL, absb, zero);
        if ce.flush {
            let kmin = k(self, crate::export::EXPORT_NORM_MIN_EXPONENT);
            let tiny = self.cmp(op::U_LESS_THAN, e, kmin);
            is_zero = self.m.emit(op::LOGICAL_OR, self.boolt, &[is_zero, tiny]);
        }
        // m: the mantissa with its hidden bit; sh = 150 - max(e, 1).
        let enz = self.cmp(op::I_NOT_EQUAL, e, zero);
        let hidden = self.fsel_k(enz, 0x80_0000, zero);
        let m = self.m.emit(op::BITWISE_OR, u, &[fc, hidden]);
        let ee = self.ext(u, glsl::U_MAX, &[e, one]);
        let k150 = k(self, 150);
        let sh = self.m.emit(op::I_SUB, u, &[k150, ee]);
        let k48 = k(self, 48);
        let shc = self.ext(u, glsl::U_MIN, &[sh, k48]);
        // P = m * S as (hi, lo).
        let ks = k(self, s);
        let ml = and(self, m, 0xffff);
        let mh = shr(self, m, 16);
        let a = self.m.emit(op::I_MUL, u, &[ml, ks]);
        let cm = self.m.emit(op::I_MUL, u, &[mh, ks]);
        let k16 = k(self, 16);
        let cl = self.m.emit(op::SHIFT_LEFT_LOGICAL, u, &[cm, k16]);
        let lo = self.m.emit(op::I_ADD, u, &[a, cl]);
        let carry = self.cmp(op::U_LESS_THAN, lo, a);
        let carry = self.sel(carry, one, zero);
        let ch = self.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[cm, k16]);
        let hi = self.m.emit(op::I_ADD, u, &[ch, carry]);
        // K = 2^p (p = shc - 1 when rounding by half, else shc), minus one
        // for negative values; 0 for a positive truncation.
        let p = if ce.round_half {
            self.m.emit(op::I_SUB, u, &[shc, one])
        } else {
            shc
        };
        let k32 = k(self, 32);
        let k31 = k(self, 31);
        let pbig = self.cmp(op::U_GREATER_THAN_EQUAL, p, k32);
        let pl = self.m.emit(op::BITWISE_AND, u, &[p, k31]);
        let pw = self.m.emit(op::SHIFT_LEFT_LOGICAL, u, &[one, pl]);
        let plo = self.sel(pbig, zero, pw);
        let phi = self.sel(pbig, pw, zero);
        let lz = self.cmp(op::I_EQUAL, plo, zero);
        let borrow = self.sel(lz, one, zero);
        let dlo = self.m.emit(op::I_SUB, u, &[plo, one]);
        let dhi = self.m.emit(op::I_SUB, u, &[phi, borrow]);
        let (pos_lo, pos_hi) = if ce.round_half {
            (plo, phi)
        } else {
            (zero, zero)
        };
        let klo = self.sel(neg, dlo, pos_lo);
        let khi = self.sel(neg, dhi, pos_hi);
        // T = P + K.
        let tlo = self.m.emit(op::I_ADD, u, &[lo, klo]);
        let c2 = self.cmp(op::U_LESS_THAN, tlo, lo);
        let c2 = self.sel(c2, one, zero);
        let thi = self.m.emit(op::I_ADD, u, &[hi, khi]);
        let thi = self.m.emit(op::I_ADD, u, &[thi, c2]);
        // Q = T >> shc (shc in [24, 48]).
        let sa = self.m.emit(op::I_SUB, u, &[shc, k32]);
        let sa = self.m.emit(op::BITWISE_AND, u, &[sa, k31]);
        let qa = self.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[thi, sa]);
        let sb = self.m.emit(op::BITWISE_AND, u, &[shc, k31]);
        let qb0 = self.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[tlo, sb]);
        let sc = self.m.emit(op::I_SUB, u, &[k32, shc]);
        let sc = self.m.emit(op::BITWISE_AND, u, &[sc, k31]);
        let qb1 = self.m.emit(op::SHIFT_LEFT_LOGICAL, u, &[thi, sc]);
        let qb = self.m.emit(op::BITWISE_OR, u, &[qb0, qb1]);
        let sbig = self.cmp(op::U_GREATER_THAN_EQUAL, shc, k32);
        let q = self.sel(sbig, qa, qb);
        let tail = if ce.round_half {
            zero
        } else {
            self.sel(neg, one, zero)
        };
        let far = self.cmp(op::U_GREATER_THAN, sh, k48);
        let q = self.sel(far, tail, q);
        // Clamp, sign, the cases with no arithmetic.
        let mag = self.sel(ge1, ks, q);
        let negm = self.m.emit(op::I_SUB, u, &[zero, mag]);
        let mut r = self.sel(neg, negm, mag);
        if !ce.signed[c] {
            r = self.sel(neg, zero, r);
        }
        let none = self.m.emit(op::LOGICAL_OR, self.boolt, &[is_zero, nan]);
        let r = self.sel(none, zero, r);
        and(self, r, ((1u64 << n) - 1) as u32)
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

/// The kind of a predicate-setting instruction (§9.2 PRED_SET*).
#[derive(Clone, Copy)]
enum PredSet {
    /// Compare src0 with src1: float, signed or unsigned.
    Cmp(u16, bool),
    /// PRED_SET*_PUSH*: a predicate counter; executes where src1 compares
    /// with zero (float or signed) and src0 is 0.0.
    Counter(u16, bool),
    Inv,
    Pop,
    Clr,
    Restore,
}

fn pred_set_op(i: &AluInst) -> Option<PredSet> {
    if i.op3 {
        return None;
    }
    Some(match i.opcode {
        30 => PredSet::Cmp(op::U_GREATER_THAN, false),
        31 => PredSet::Cmp(op::U_GREATER_THAN_EQUAL, false),
        32 => PredSet::Cmp(op::F_ORD_EQUAL, true),
        33 => PredSet::Cmp(op::F_ORD_GREATER_THAN, true),
        34 => PredSet::Cmp(op::F_ORD_GREATER_THAN_EQUAL, true),
        // Unordered, as SETNE (§9.2).
        35 => PredSet::Cmp(op::F_UNORD_NOT_EQUAL, true),
        36 => PredSet::Inv,
        37 => PredSet::Pop,
        38 => PredSet::Clr,
        39 => PredSet::Restore,
        66 => PredSet::Cmp(op::I_EQUAL, false),
        67 => PredSet::Cmp(op::S_GREATER_THAN, false),
        68 => PredSet::Cmp(op::S_GREATER_THAN_EQUAL, false),
        69 => PredSet::Cmp(op::I_NOT_EQUAL, false),
        40 => PredSet::Counter(op::F_ORD_EQUAL, true),
        41 => PredSet::Counter(op::F_ORD_GREATER_THAN, true),
        42 => PredSet::Counter(op::F_ORD_GREATER_THAN_EQUAL, true),
        // Unordered, as SETNE.
        43 => PredSet::Counter(op::F_UNORD_NOT_EQUAL, true),
        74 => PredSet::Counter(op::I_EQUAL, false),
        75 => PredSet::Counter(op::S_GREATER_THAN, false),
        76 => PredSet::Counter(op::S_GREATER_THAN_EQUAL, false),
        77 => PredSet::Counter(op::I_NOT_EQUAL, false),
        78 => PredSet::Counter(op::S_LESS_THAN, false),
        79 => PredSet::Counter(op::S_LESS_THAN_EQUAL, false),
        _ => return None,
    })
}

impl Tx<'_> {
    fn vld(&mut self, var: u32) -> u32 {
        self.m.emit(op::LOAD, self.u32t, &[var])
    }

    fn vst(&mut self, var: u32, val: u32) {
        self.m.emit_void(op::STORE, &[var, val]);
    }

    /// A `u32` function variable set to `init` at the start.
    fn fvar(&mut self, init: u32) -> u32 {
        let pt = self.m.t_ptr(STORAGE_FUNCTION, self.u32t);
        let v = self.m.id();
        inst(&mut self.prologue, op::VARIABLE, &[pt, v, STORAGE_FUNCTION]);
        let c = self.cu(init);
        self.inits.push((v, c));
        v
    }

    fn pred_var(&mut self) -> u32 {
        match self.pred {
            Some(v) => v,
            None => {
                let v = self.fvar(1);
                self.pred = Some(v);
                v
            }
        }
    }

    fn cfile_var(&mut self) -> u32 {
        match self.cfile {
            Some(v) => v,
            None => {
                let v = self.uniform_vec4_array(256, 0);
                self.cfile = Some(v);
                v
            }
        }
    }

    fn add_k(&mut self, a: u32, k: u32) -> u32 {
        let k = self.cu(k);
        self.iadd(a, k)
    }

    /// The loop index aL (§3.7.3), inside a flow program.
    fn loop_index(&mut self) -> Result<u32, Error> {
        match self.flow {
            Some(f) => Ok(self.vld(f.al)),
            None => unsupported("loop-relative addressing outside a loop"),
        }
    }

    /// GPR `idx` element `e` for a computed index: a declared GPR, or 0
    /// past them (relift's choice; clause temporaries cannot be indexed,
    /// §4.6.1).
    fn load_dyn(&mut self, idx: u32, e: u32) -> u32 {
        let mut acc = self.cu(0);
        for g in 0..self.o.num_gprs.min(128) {
            let v = self.load(g, e);
            let k = self.cu(g);
            let c = self.cmp(op::I_EQUAL, idx, k);
            acc = self.sel(c, v, acc);
        }
        acc
    }

    /// Writes GPR `idx` element `e` for a computed index; past the
    /// declared GPRs nothing is written.
    fn store_dyn(&mut self, idx: u32, e: u32, val: u32, en: Option<u32>) {
        for g in 0..self.o.num_gprs.min(128) {
            let old = self.load(g, e);
            let k = self.cu(g);
            let mut c = self.cmp(op::I_EQUAL, idx, k);
            if let Some(en) = en {
                c = self.m.emit(op::LOGICAL_AND, self.boolt, &[c, en]);
            }
            let v = self.sel(c, val, old);
            self.store(g, e, v);
        }
    }

    /// A PRED_SET* result: dst bits and whether the predicate says
    /// execute (§9.2: dst is 0.0 where it executes).
    fn pred_set(&mut self, kind: PredSet, s: &[u32]) -> (u32, u32) {
        let zero = self.cu(0);
        let one = self.cu(0x3f80_0000);
        let fz = self.m.c_f32(0);
        let f1 = self.m.c_f32(0x3f80_0000);
        match kind {
            PredSet::Cmp(o, float) => {
                let c = if float {
                    let a = self.f(s[0]);
                    let b = self.f(s[1]);
                    self.cmp(o, a, b)
                } else {
                    self.cmp(o, s[0], s[1])
                };
                (self.sel(c, zero, one), c)
            }
            PredSet::Counter(o, float) => {
                // (src1 cmp 0) && src0 == 0.0: 0.0, execute; else
                // src0 + 1.0 (the PRED_SET*_PUSH* pages; PRED_SETGT_PUSH's
                // "src0.W" is read as src0, as on the other pages).
                let c1 = if float {
                    let b = self.f(s[1]);
                    self.cmp(o, b, fz)
                } else {
                    self.cmp(o, s[1], zero)
                };
                let a = self.f(s[0]);
                let a0 = self.cmp(op::F_ORD_EQUAL, a, fz);
                let c = self.and_b(c1, a0);
                let inc = self.farith(op::F_ADD, a, f1);
                let inc = self.u(inc);
                (self.sel(c, zero, inc), c)
            }
            PredSet::Inv => {
                // src0 == 1.0: 0.0, execute; else src0 == 0.0 ? 1.0 : src0.
                let a = self.f(s[0]);
                let is1 = self.cmp(op::F_ORD_EQUAL, a, f1);
                let is0 = self.cmp(op::F_ORD_EQUAL, a, fz);
                let r = self.sel(is0, one, s[0]);
                (self.sel(is1, zero, r), is1)
            }
            PredSet::Pop => {
                // src0 <= src1: 0.0, execute; else src0 - src1.
                let a = self.f(s[0]);
                let b = self.f(s[1]);
                let c = self.cmp(op::F_ORD_LESS_THAN_EQUAL, a, b);
                let d = self.farith(op::F_SUB, a, b);
                let d = self.u(d);
                (self.sel(c, zero, d), c)
            }
            PredSet::Clr => (self.cu(F32_MAX), self.m.c_bool(false)),
            PredSet::Restore => {
                let a = self.f(s[0]);
                let c = self.cmp(op::F_ORD_EQUAL, a, fz);
                (self.sel(c, zero, s[0]), c)
            }
        }
    }

    /// `if c { f }` as a selection construct.
    fn if_then(
        &mut self,
        c: u32,
        f: impl FnOnce(&mut Self) -> Result<(), Error>,
    ) -> Result<(), Error> {
        let then = self.m.id();
        let merge = self.m.id();
        self.m.emit_void(op::SELECTION_MERGE, &[merge, 0]);
        self.m.emit_void(op::BRANCH_CONDITIONAL, &[c, then, merge]);
        self.m.emit_void(op::LABEL, &[then]);
        f(self)?;
        self.m.emit_void(op::BRANCH, &[merge]);
        self.m.emit_void(op::LABEL, &[merge]);
        Ok(())
    }

    fn not(&mut self, c: u32) -> u32 {
        self.m.emit(op::LOGICAL_NOT, self.boolt, &[c])
    }

    fn and_b(&mut self, a: u32, b: u32) -> u32 {
        self.m.emit(op::LOGICAL_AND, self.boolt, &[a, b])
    }

    fn eq_k(&mut self, a: u32, k: u32) -> u32 {
        let k = self.cu(k);
        self.cmp(op::I_EQUAL, a, k)
    }

    fn flow_const(&mut self, index: u32, chan: u32) -> u32 {
        let var = match self.flow_consts {
            Some(v) => v,
            None => {
                let v = self.uniform_vec4_array(9, FLOW_CONSTS_BINDING);
                self.flow_consts = Some(v);
                v
            }
        };
        self.uniform_word(var, index, chan)
    }

    /// The boolean-constant part of a COND test (§3.6.3): ACTIVE true,
    /// FALSE false, BOOL / NOT_BOOL the SQ_BOOL_CONST bit CF_CONST set /
    /// clear (Table 3.4's NOT_BOOL row repeats "is one"; §3.6.3's text
    /// says zero, which is followed).
    fn cond_bool(&mut self, cond: Cond, cf_const: u32) -> u32 {
        match cond {
            Cond::Active => self.m.c_bool(true),
            Cond::False => self.m.c_bool(false),
            Cond::Bool | Cond::NotBool => {
                let w = self.flow_const(8, 0);
                let b = self.shr(w, cf_const);
                let b = self.and(b, 1);
                self.eq_k(b, u32::from(cond == Cond::Bool))
            }
        }
    }

    /// The condition test (§3.6.4, Table 3.4 default column): the pixel is
    /// active and the COND holds.
    fn cond_test(&mut self, cond: Cond, cf_const: u32) -> u32 {
        let f = self.flow.expect("flow program");
        let s = self.vld(f.state);
        let act = self.eq_k(s, ACTIVE);
        let b = self.cond_bool(cond, cf_const);
        self.and_b(act, b)
    }

    fn stack_ptr(&mut self, i: u32) -> u32 {
        let f = self.flow.expect("flow program");
        let v4 = self.m.t_vec(self.u32t, 4);
        let pt = self.m.t_ptr(STORAGE_FUNCTION, v4);
        // In range whatever the program does (the length bounds every
        // non-recursive program's depth).
        let max = self.cu(f.len - 1);
        let i = self.ext(self.u32t, glsl::U_MIN, &[i, max]);
        self.m.emit(op::ACCESS_CHAIN, pt, &[f.stack, i])
    }

    fn push(&mut self, vals: [u32; 4]) {
        let f = self.flow.expect("flow program");
        let d = self.vld(f.depth);
        let v4 = self.m.t_vec(self.u32t, 4);
        let v = self.m.emit(op::COMPOSITE_CONSTRUCT, v4, &vals);
        let p = self.stack_ptr(d);
        self.m.emit_void(op::STORE, &[p, v]);
        let nd = self.add_k(d, 1);
        self.vst(f.depth, nd);
    }

    /// Pushes the per-pixel state.
    fn push_state(&mut self) {
        let f = self.flow.expect("flow program");
        let s = self.vld(f.state);
        let z = self.cu(0);
        self.push([s, z, z, z]);
    }

    /// Pops `n` entries (none below the bottom) and returns the last one.
    fn pop(&mut self, n: u32) -> u32 {
        let f = self.flow.expect("flow program");
        let d = self.vld(f.depth);
        let k = self.cu(n);
        let lt = self.cmp(op::U_LESS_THAN, d, k);
        let sub = self.m.emit(op::I_SUB, self.u32t, &[d, k]);
        let z = self.cu(0);
        let nd = self.sel(lt, z, sub);
        self.vst(f.depth, nd);
        let p = self.stack_ptr(nd);
        let v4 = self.m.t_vec(self.u32t, 4);
        self.m.emit(op::LOAD, v4, &[p])
    }

    fn elem(&mut self, v: u32, e: u32) -> u32 {
        self.m.emit(op::COMPOSITE_EXTRACT, self.u32t, &[v, e])
    }

    /// Pops `n` entries; the per-pixel state becomes the last one's
    /// (§3.6.4).
    fn pop_state(&mut self, n: u32) {
        if n == 0 {
            return;
        }
        let f = self.flow.expect("flow program");
        let e = self.pop(n);
        let s = self.elem(e, 0);
        self.vst(f.state, s);
    }

    /// The per-pixel state of the last surviving push (Active below the
    /// bottom).
    fn top_state(&mut self) -> u32 {
        let f = self.flow.expect("flow program");
        let d = self.vld(f.depth);
        let one = self.cu(1);
        let i = self.m.emit(op::I_SUB, self.u32t, &[d, one]);
        let p = self.stack_ptr(i);
        let v4 = self.m.t_vec(self.u32t, 4);
        let e = self.m.emit(op::LOAD, v4, &[p]);
        let s = self.elem(e, 0);
        let empty = self.eq_k(d, 0);
        let a = self.cu(ACTIVE);
        self.sel(empty, a, s)
    }

    /// INC (SQ_LOOP_CONST [31:24], kept in the low 8 bits) as a signed
    /// step.
    fn sext8(&mut self, v: u32) -> u32 {
        let it = self.m.t_i32();
        let s = self.shl(v, 24);
        let si = self.m.emit(op::BITCAST, it, &[s]);
        let k = self.cu(24);
        let r = self.m.emit(op::SHIFT_RIGHT_ARITHMETIC, it, &[si, k]);
        self.m.emit(op::BITCAST, self.u32t, &[r])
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

/// Whether an ALU_ELSE_AFTER clause pushes: its page has each PRED_SET*
/// push first; relift pushes once (as ALU_PUSH_BEFORE, Table 3.7) when
/// the clause has one.
fn else_after_pushes(c: &AluClause) -> bool {
    c.groups
        .iter()
        .any(|g| g.insts.iter().any(|(_, i)| pred_set_op(i).is_some()))
}

/// Whether a program needs the per-invocation flow state: any CF
/// instruction other than NOP, CALL_FS, ALU and exports, or an ALU
/// instruction that updates the active mask or indexes by aL.
fn needs_flow(p: &Program) -> bool {
    p.cf.iter().any(|c| match &c.kind {
        CfKind::Plain { inst, .. } => !matches!(inst, 0 | 19),
        CfKind::Alu { inst, clause, .. } => {
            *inst != 8
                || clause.groups.iter().any(|g| {
                    g.insts.iter().any(|(_, i)| {
                        i.update_exec_mask
                            || (i.index_mode == 4
                                && (i.dst_rel || i.src[..i.op.srcs as usize].iter().any(|s| s.rel)))
                    })
                })
        }
        _ => false,
    })
}

impl Tx<'_> {
    fn begin_flow(&mut self, p: &Program) -> Result<(), Error> {
        let main_end =
            p.cf.iter()
                .position(|c| c.flags.end_of_program)
                .unwrap_or(p.cf.len());
        let mut pushes = 0;
        let mut nested_calls = false;
        for c in &p.cf {
            match &c.kind {
                CfKind::Plain { inst, .. }
                    if matches!(inst, 4 | 6 | 7 | 11 | 12 | 16 | 17 | 18) =>
                {
                    nested_calls |= *inst == 18 && c.index as usize > main_end;
                    pushes += 1;
                }
                CfKind::Alu { inst: 9, .. } => pushes += 1,
                CfKind::Alu {
                    inst: 15, clause, ..
                } if else_after_pushes(clause) => pushes += 1,
                _ => {}
            }
        }
        let v4 = self.m.t_vec(self.u32t, 4);
        // Each pushing instruction holds at most one entry per subroutine
        // activation, and calls nest at most 33 deep while CALL_COUNT > 0
        // (§3.7.6; deeper recursion with CALL_COUNT 0 is clamped to the
        // top entry, as the host's STACK_SIZE is not modeled).
        let len = if nested_calls {
            (pushes + 1) * 33
        } else {
            pushes + 1
        };
        let arr = self.m.t_array(v4, len);
        let pt = self.m.t_ptr(STORAGE_FUNCTION, arr);
        let stack = self.m.id();
        inst(
            &mut self.prologue,
            op::VARIABLE,
            &[pt, stack, STORAGE_FUNCTION],
        );
        let null = self.m.c_null(arr);
        self.inits.push((stack, null));
        let f = Flow {
            state: self.fvar(ACTIVE),
            depth: self.fvar(0),
            stack,
            len,
            pc: self.fvar(0),
            running: self.fvar(1),
            count: self.fvar(0),
            al: self.fvar(0),
            inc: self.fvar(0),
            lbase: self.fvar(0),
            call_depth: self.fvar(0),
            end: p.cf.len() as u32,
        };
        self.flow = Some(f);
        Ok(())
    }

    /// The dispatch loop: `while running { switch pc { case k: ... } }`.
    fn flow_program(&mut self, p: &Program) -> Result<(), Error> {
        self.begin_flow(p)?;
        let f = self.flow.expect("flow state");
        let header = self.m.id();
        let body = self.m.id();
        let cont = self.m.id();
        let merge = self.m.id();
        let sw_merge = self.m.id();
        let dflt = self.m.id();
        self.m.emit_void(op::BRANCH, &[header]);
        self.m.emit_void(op::LABEL, &[header]);
        self.m.emit_void(op::LOOP_MERGE, &[merge, cont, 0]);
        self.m.emit_void(op::BRANCH, &[body]);
        self.m.emit_void(op::LABEL, &[body]);
        let pcv = self.vld(f.pc);
        let labels: Vec<u32> = p.cf.iter().map(|_| self.m.id()).collect();
        self.m.emit_void(op::SELECTION_MERGE, &[sw_merge, 0]);
        let mut sw = vec![pcv, dflt];
        for (k, l) in labels.iter().enumerate() {
            sw.extend([k as u32, *l]);
        }
        self.m.emit_void(op::SWITCH, &sw);
        let mut called = false;
        for (k, l) in labels.iter().enumerate() {
            self.m.emit_void(op::LABEL, &[*l]);
            self.flow_cf(p, k, &mut called)?;
            self.m.emit_void(op::BRANCH, &[sw_merge]);
        }
        // A program counter past the program ends it.
        self.m.emit_void(op::LABEL, &[dflt]);
        let z = self.cu(0);
        self.vst(f.running, z);
        self.m.emit_void(op::BRANCH, &[sw_merge]);
        self.m.emit_void(op::LABEL, &[sw_merge]);
        self.m.emit_void(op::BRANCH, &[cont]);
        self.m.emit_void(op::LABEL, &[cont]);
        let r = self.vld(f.running);
        let go = self.cmp(op::I_NOT_EQUAL, r, z);
        self.m
            .emit_void(op::BRANCH_CONDITIONAL, &[go, header, merge]);
        self.m.emit_void(op::LABEL, &[merge]);
        Ok(())
    }

    /// One CF instruction for this invocation (§3.7, §9.1).
    fn flow_cf(&mut self, p: &Program, k: usize, called: &mut bool) -> Result<(), Error> {
        let f = self.flow.expect("flow state");
        let c = &p.cf[k];
        let next = self.cu(k as u32 + 1);
        self.vst(f.pc, next);
        match &c.kind {
            CfKind::Plain {
                inst,
                addr,
                pop_count,
                cf_const,
                cond,
                call_count,
            } => {
                let (inst, pops, cc, cond) = (*inst, *pop_count, *cf_const, *cond);
                let target = self.cu(*addr);
                match inst {
                    0 => {}
                    19 => {
                        if *called {
                            return unsupported("a second CALL_FS");
                        }
                        *called = true;
                        let t = self.cond_test(cond, cc);
                        self.if_then(t, |t| t.call_fs())?;
                    }
                    // JUMP: pop, then jump if the test fails.
                    10 => {
                        self.pop_state(pops);
                        let t = self.cond_test(cond, cc);
                        let pc = self.sel(t, next, target);
                        self.vst(f.pc, pc);
                    }
                    // PUSH: if the test fails pop and jump, else push.
                    // POP_PUSH: pop POP_COUNT, then PUSH with pop count 0
                    // (§10.1 CF_INST 16).
                    11 | 16 => {
                        let pops = if inst == 16 {
                            self.pop_state(pops);
                            0
                        } else {
                            pops
                        };
                        let t = self.cond_test(cond, cc);
                        let nt = self.not(t);
                        self.if_then(nt, |s| {
                            s.pop_state(pops);
                            s.vst(f.pc, target);
                            Ok(())
                        })?;
                        self.if_then(t, |s| {
                            s.push_state();
                            Ok(())
                        })?;
                    }
                    // POP_JUMP: pop POP_COUNT, then JUMP with pop count 0
                    // (§10.1 CF_INST 15).
                    15 => {
                        self.pop_state(pops);
                        let t = self.cond_test(cond, cc);
                        let pc = self.sel(t, next, target);
                        self.vst(f.pc, pc);
                    }
                    // PUSH_ELSE: the ELSE operation against the stack as it
                    // was, with the state before it pushed; jump when the
                    // pixel is not active after it. POP_PUSH_ELSE pops
                    // POP_COUNT first (§10.1 CF_INST 12, 17; Table 3.7).
                    12 | 17 => {
                        if inst == 17 {
                            self.pop_state(pops);
                        } else if pops != 0 {
                            return unsupported("PUSH_ELSE with POP_COUNT (Table 3.7: no pop)");
                        }
                        let before = self.vld(f.state);
                        self.else_op(cond, cc);
                        let after = self.vld(f.state);
                        self.vst(f.state, before);
                        self.push_state();
                        self.vst(f.state, after);
                        let act = self.eq_k(after, ACTIVE);
                        let pc = self.sel(act, next, target);
                        self.vst(f.pc, pc);
                    }
                    // ELSE: pop, then swap active and inactive-branch where
                    // the last surviving push was active and COND holds;
                    // jump if inactive.
                    13 => {
                        self.pop_state(pops);
                        self.else_op(cond, cc);
                        let ns = self.vld(f.state);
                        let act = self.eq_k(ns, ACTIVE);
                        let pc = self.sel(act, next, target);
                        self.vst(f.pc, pc);
                    }
                    // POP: pop, then active pixels failing COND go
                    // inactive-branch. Never jumps.
                    14 => {
                        self.pop_state(pops);
                        if cond != Cond::Active {
                            let t = self.cond_test(cond, cc);
                            let st = self.vld(f.state);
                            let act = self.eq_k(st, ACTIVE);
                            let nt = self.not(t);
                            let off = self.and_b(act, nt);
                            let k1 = self.cu(INACTIVE_BRANCH);
                            let ns = self.sel(off, k1, st);
                            self.vst(f.state, ns);
                        }
                    }
                    4 | 6 | 7 => self.loop_start(inst, cond, cc, pops, target, next)?,
                    5 => {
                        let start = (*addr as usize)
                            .checked_sub(1)
                            .and_then(|a| p.cf.get(a))
                            .and_then(|s| match s.kind {
                                CfKind::Plain {
                                    inst: i @ (4 | 6 | 7),
                                    ..
                                } => Some(i),
                                _ => None,
                            });
                        let Some(kind) = start else {
                            return unsupported("LOOP_END whose ADDR - 1 is no LOOP_START");
                        };
                        self.loop_end(kind, cond, cc, target)?;
                    }
                    // LOOP_CONTINUE / LOOP_BREAK: passing pixels go inactive;
                    // when this pixel is out of the iteration, jump to the
                    // LOOP_END with the stack back at the loop's level.
                    8 | 9 => {
                        let t = self.cond_test(cond, cc);
                        let st = self.vld(f.state);
                        let code = self.cu(if inst == 8 {
                            INACTIVE_CONTINUE
                        } else {
                            INACTIVE_BREAK
                        });
                        let ns = self.sel(t, code, st);
                        self.vst(f.state, ns);
                        let k1 = self.cu(INACTIVE_BRANCH);
                        let out = self.cmp(op::U_GREATER_THAN, ns, k1);
                        self.if_then(out, |s| {
                            let b = s.vld(f.lbase);
                            s.vst(f.depth, b);
                            s.vst(f.pc, target);
                            Ok(())
                        })?;
                    }
                    // CALL: unless the test fails or the depth would pass
                    // 32, push the return index and jump (§3.7.6).
                    18 => {
                        if pops != 0 {
                            return unsupported("CALL with POP_COUNT (must be zero)");
                        }
                        let t = self.cond_test(cond, cc);
                        let cd = self.vld(f.call_depth);
                        let nd = self.add_k(cd, *call_count);
                        let k32 = self.cu(32);
                        let ok = self.cmp(op::U_LESS_THAN_EQUAL, nd, k32);
                        let go = self.and_b(t, ok);
                        self.if_then(go, |s| {
                            let st = s.vld(f.state);
                            let z = s.cu(0);
                            s.push([st, next, cd, z]);
                            s.vst(f.call_depth, nd);
                            s.vst(f.pc, target);
                            Ok(())
                        })?;
                    }
                    // RETURN: pop the return index and the call depth; a
                    // RETURN outside a subroutine (illegal) ends the program.
                    20 => {
                        let d = self.vld(f.depth);
                        let top = self.eq_k(d, 0);
                        self.if_then(top, |s| {
                            s.stop();
                            Ok(())
                        })?;
                        let inside = self.not(top);
                        self.if_then(inside, |s| {
                            let e = s.pop(1);
                            let r = s.elem(e, 1);
                            let cd = s.elem(e, 2);
                            s.vst(f.pc, r);
                            s.vst(f.call_depth, cd);
                            Ok(())
                        })?;
                    }
                    // KILL: pixels passing the test are killed (pixel
                    // programs only).
                    24 => {
                        if self.o.stage != Stage::Pixel {
                            return unsupported("CF KILL outside a pixel program");
                        }
                        let t = self.cond_test(cond, cc);
                        self.kill_if(t);
                    }
                    _ => return unsupported(format!("CF {}", c.name())),
                }
            }
            CfKind::Alu {
                inst,
                kcache,
                clause,
                ..
            } => {
                let inst = *inst;
                if !matches!(inst, 8..=11 | 13..=15) {
                    return unsupported(format!("CF {}", c.name()));
                }
                // ALU_PUSH_BEFORE pushes before the clause (Table 3.7);
                // ALU_ELSE_AFTER when the clause has a PRED_SET* (its page).
                if inst == 9 || (inst == 15 && else_after_pushes(clause)) {
                    self.push_state();
                }
                let s0 = self.vld(f.state);
                let was = self.eq_k(s0, ACTIVE);
                let kc = *kcache;
                self.if_then(was, |t| t.clause(clause, kc))?;
                match inst {
                    10 => self.pop_state(1),
                    11 => self.pop_state(2),
                    // ALU_ELSE_AFTER: an ELSE after the clause (§9.1 page,
                    // §10.1 CF_ALU_INST 15), no pop.
                    15 => self.else_op(Cond::Active, 0),
                    // ALU_CONTINUE / ALU_BREAK: pixels the clause's
                    // PRED_SET* turned inactive-branch continue / break.
                    13 | 14 => {
                        let st = self.vld(f.state);
                        let br = self.eq_k(st, INACTIVE_BRANCH);
                        let hit = self.and_b(was, br);
                        let code = self.cu(if inst == 13 {
                            INACTIVE_CONTINUE
                        } else {
                            INACTIVE_BREAK
                        });
                        let ns = self.sel(hit, code, st);
                        self.vst(f.state, ns);
                    }
                    _ => {}
                }
            }
            CfKind::Fetch { .. } => {
                return unsupported(format!("CF {} (fetch clause)", c.name()));
            }
            // Exports have no COND: active pixels only (§3.6.3).
            CfKind::Export(_) => {
                let st = self.vld(f.state);
                let act = self.eq_k(st, ACTIVE);
                self.if_then(act, |t| t.export(c))?;
            }
        }
        if c.flags.end_of_program {
            self.stop();
        }
        Ok(())
    }

    /// The ELSE operation (§3.7.2): where the last surviving push was
    /// active and COND's boolean holds, Active and InactiveBranch swap.
    fn else_op(&mut self, cond: Cond, cc: u32) {
        let f = self.flow.expect("flow state");
        let top = self.top_state();
        let st = self.vld(f.state);
        let top_a = self.eq_k(top, ACTIVE);
        let b = self.cond_bool(cond, cc);
        let k1 = self.cu(INACTIVE_BRANCH);
        let le = self.cmp(op::U_LESS_THAN_EQUAL, st, k1);
        let flip = self.and_b(top_a, b);
        let flip = self.and_b(flip, le);
        let x = self.m.emit(op::BITWISE_XOR, self.u32t, &[st, k1]);
        let ns = self.sel(flip, x, st);
        self.vst(f.state, ns);
    }

    /// Ends the program: the dispatch loop stops, and the program counter
    /// goes past the program (the structured form's end value).
    fn stop(&mut self) {
        let f = self.flow.expect("flow state");
        let z = self.cu(0);
        self.vst(f.running, z);
        let end = self.cu(f.end);
        self.vst(f.pc, end);
    }

    /// LOOP_START, LOOP_START_DX10, LOOP_START_NO_AL (§3.7.3 to §3.7.5).
    fn loop_start(
        &mut self,
        inst: u32,
        cond: Cond,
        cc: u32,
        pops: u32,
        target: u32,
        next: u32,
    ) -> Result<(), Error> {
        let f = self.flow.expect("flow state");
        let mut t = self.cond_test(cond, cc);
        let w = if inst == 6 {
            self.cu(0)
        } else {
            // All pixels fail when the count is zero.
            let w = self.flow_const(cc / 4, cc % 4);
            let n = self.and(w, 0xfff);
            let z = self.cu(0);
            let nz = self.cmp(op::I_NOT_EQUAL, n, z);
            t = self.and_b(t, nz);
            w
        };
        let nt = self.not(t);
        self.if_then(nt, |s| {
            s.pop_state(pops);
            s.vst(f.pc, target);
            Ok(())
        })?;
        self.if_then(t, |s| {
            // Push the per-pixel state and the loop state.
            let st = s.vld(f.state);
            let cnt = s.vld(f.count);
            let al = s.vld(f.al);
            let inc = s.vld(f.inc);
            let lb = s.vld(f.lbase);
            let lb8 = s.shl(lb, 8);
            let w3 = s.or(inc, lb8);
            s.push([st, cnt, al, w3]);
            let n = s.and(w, 0xfff);
            s.vst(f.count, n);
            if inst == 4 {
                let init = s.shr(w, 12);
                let init = s.and(init, 0xfff);
                s.vst(f.al, init);
                let inc = s.shr(w, 24);
                s.vst(f.inc, inc);
            }
            let d = s.vld(f.depth);
            s.vst(f.lbase, d);
            s.vst(f.pc, next);
            Ok(())
        })
    }

    /// LOOP_END: inactive-continue pixels come back; jump back while the
    /// test passes and (DX9, repeat) the count is not used up; on exit pop
    /// the loop state and the per-pixel state.
    fn loop_end(&mut self, kind: u32, cond: Cond, cc: u32, target: u32) -> Result<(), Error> {
        let f = self.flow.expect("flow state");
        let st = self.vld(f.state);
        let isc = self.eq_k(st, INACTIVE_CONTINUE);
        let a = self.cu(ACTIVE);
        let st = self.sel(isc, a, st);
        self.vst(f.state, st);
        let t = self.cond_test(cond, cc);
        let again = if kind == 6 {
            t
        } else {
            let n = self.vld(f.count);
            let one = self.cu(1);
            let n = self.m.emit(op::I_SUB, self.u32t, &[n, one]);
            self.vst(f.count, n);
            let z = self.cu(0);
            let nz = self.cmp(op::I_NOT_EQUAL, n, z);
            self.and_b(t, nz)
        };
        if kind == 4 {
            // aL steps by INC each iteration (§3.7.3).
            let al = self.vld(f.al);
            let inc = self.vld(f.inc);
            let inc = self.sext8(inc);
            let al = self.iadd(al, inc);
            self.vst(f.al, al);
        }
        self.if_then(again, |s| {
            s.vst(f.pc, target);
            Ok(())
        })?;
        let out = self.not(again);
        self.if_then(out, |s| {
            let e = s.pop(1);
            let v = s.elem(e, 0);
            s.vst(f.state, v);
            let v = s.elem(e, 1);
            s.vst(f.count, v);
            let v = s.elem(e, 2);
            s.vst(f.al, v);
            let w = s.elem(e, 3);
            let inc = s.and(w, 0xff);
            s.vst(f.inc, inc);
            let lb = s.shr(w, 8);
            s.vst(f.lbase, lb);
            Ok(())
        })
    }
}

/// How a program's CF instructions become SPIR-V.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum FlowPath {
    /// No flow control: the CF instructions in order.
    Straight,
    /// Flow control lowered to selection constructs, loops and inlined
    /// subroutines (see [`plan`]).
    Structured,
    /// Flow control as a loop over the CF index with a switch on it.
    Dispatch,
}

/// Which lowering [`translate_with`] may choose for a flow program.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FlowMode {
    /// Structured when the CF graph allows it, else the dispatch loop.
    Auto,
    /// Always the dispatch loop.
    Dispatch,
}

/// The lowering [`translate`] uses for `p`.
pub fn flow_path(p: &Program) -> FlowPath {
    if !needs_flow(p) {
        FlowPath::Straight
    } else if plan(p).is_some() {
        FlowPath::Structured
    } else {
        FlowPath::Dispatch
    }
}

/// A structured CF program. Every CF instruction still sets the flow
/// state's program counter exactly as in the dispatch loop; the tree only
/// replaces the loop and switch with constructs that test that counter
/// where control can join, so both forms run the same instructions in the
/// same order for every invocation.
#[derive(Debug)]
enum Node {
    /// CF instruction `k`; the program counter is `k` on entry.
    Inst(usize),
    /// `if (pc == k) { nodes }`.
    Guard(u32, Vec<Node>),
    /// LOOP_START `start`, then `if (pc == start + 1) do { body; LOOP_END
    /// end } while (pc == start + 1)`; the LOOP_END is guarded by `pc ==
    /// end` when the body may also leave with the program ended, and left
    /// out when the body always ends the program.
    Loop {
        start: usize,
        body: Vec<Node>,
        end: usize,
        end_reached: bool,
        end_guarded: bool,
    },
    /// CALL `at`, then `if (pc == target) { body }`: the subroutine
    /// inlined at this call.
    Call {
        at: usize,
        target: u32,
        body: Vec<Node>,
    },
}

/// Whether CF instruction `c` may change the stack depth other than by a
/// LOOP_START / LOOP_END pair or a CALL / RETURN pair (instructions a
/// subroutine may hold and still be inlined: its RETURN must pop the entry
/// its CALL pushed).
fn moves_stack(c: &Cf) -> bool {
    match &c.kind {
        CfKind::Plain {
            inst, pop_count, ..
        } => match inst {
            // PUSH, PUSH_ELSE, POP_PUSH, POP_PUSH_ELSE, CALL_FS (run once).
            11 | 12 | 16 | 17 | 19 => true,
            // JUMP, ELSE, POP, POP_JUMP and the LOOP_STARTs pop POP_COUNT.
            4 | 6 | 7 | 10 | 13 | 14 | 15 => *pop_count != 0,
            _ => false,
        },
        // ALU_PUSH_BEFORE, ALU_POP_AFTER, ALU_POP2_AFTER, ALU_ELSE_AFTER.
        // (The PRED_SET*_PUSH ALU forms only count in their dst, §9.2.)
        CfKind::Alu { inst, .. } => matches!(inst, 9 | 10 | 11 | 15),
        _ => false,
    }
}

struct Planner<'p> {
    p: &'p Program,
    /// The program counter after the program ends.
    end: u32,
    /// Subroutines being inlined (recursion is left to the dispatch loop).
    calls: Vec<u32>,
    /// The END_OF_PROGRAM instruction; inlined subroutines follow it.
    main_end: u32,
}

/// Plans the structured form of `p`'s CF program, or `None` when its CF
/// graph is not structured: a backward jump other than a LOOP_END to its
/// LOOP_START, a jump into a loop or out of it other than to its LOOP_END
/// (or ending the program), a RETURN outside a subroutine, or a subroutine
/// that recurses, moves the stack (so its RETURN might not pop its CALL's
/// entry), or that a jump leaves.
fn plan(p: &Program) -> Option<Vec<Node>> {
    let main_end =
        p.cf.iter()
            .position(|c| c.flags.end_of_program)
            .unwrap_or(p.cf.len().saturating_sub(1));
    let mut pl = Planner {
        p,
        end: p.cf.len() as u32,
        calls: Vec::new(),
        main_end: main_end as u32,
    };
    let (nodes, exits) = pl.region(0, main_end as u32 + 1, None)?;
    exits.iter().all(|&v| v == pl.end).then_some(nodes)
}

impl Planner<'_> {
    /// Plans CF instructions `lo..hi`, entered with the program counter at
    /// `lo`. Returns the nodes and the program counter values (all `>= hi`)
    /// control may leave with. `ret` is the return index of the subroutine
    /// being inlined.
    fn region(
        &mut self,
        lo: u32,
        hi: u32,
        ret: Option<u32>,
    ) -> Option<(Vec<Node>, std::collections::BTreeSet<u32>)> {
        let mut pend = std::collections::BTreeSet::from([lo]);
        let mut out = Vec::new();
        while let Some(&k) = pend.range(lo..hi).next() {
            pend.remove(&k);
            if !pend.is_empty() {
                // Control may be elsewhere: run k.. only where pc == k, up
                // to the next place another path joins.
                let m = pend.range(k + 1..hi).next().copied().unwrap_or(hi);
                let (nodes, ex) = self.region(k, m, ret)?;
                out.push(Node::Guard(k, nodes));
                pend.extend(ex);
                continue;
            }
            let succ = self.inst(k as usize, hi, ret, &mut out)?;
            pend.extend(succ);
        }
        Some((out, pend))
    }

    /// Plans instruction `k` (the program counter is `k`), returning where
    /// control may go next.
    fn inst(
        &mut self,
        k: usize,
        hi: u32,
        ret: Option<u32>,
        out: &mut Vec<Node>,
    ) -> Option<Vec<u32>> {
        let c = self.p.cf.get(k)?;
        let eop = c.flags.end_of_program;
        let next = k as u32 + 1;
        let CfKind::Plain {
            inst,
            addr,
            pop_count,
            ..
        } = &c.kind
        else {
            out.push(Node::Inst(k));
            return Some(vec![if eop { self.end } else { next }]);
        };
        let target = (*addr).min(self.end);
        match inst {
            // LOOP_START*: ADDR is past the LOOP_END whose ADDR is the body.
            4 | 6 | 7 => {
                let e = target.checked_sub(1)? as usize;
                let le = self.p.cf.get(e)?;
                let ok = matches!(le.kind, CfKind::Plain { inst: 5, addr, .. } if addr == next);
                if eop || !ok || le.flags.end_of_program || e <= k || e as u32 >= hi {
                    return None;
                }
                let (body, ex) = self.region(next, e as u32, ret)?;
                if ex.iter().any(|&v| v != e as u32 && v != self.end) {
                    return None;
                }
                let end_reached = ex.contains(&(e as u32));
                let ended = ex.contains(&self.end);
                out.push(Node::Loop {
                    start: k,
                    body,
                    end: e,
                    end_reached,
                    end_guarded: end_reached && ended,
                });
                let mut s = vec![e as u32 + 1];
                if ended {
                    s.push(self.end);
                }
                Some(s)
            }
            // LOOP_END outside its loop's plan.
            5 => None,
            18 => {
                if eop
                    || *pop_count != 0
                    || target <= self.main_end
                    || self.calls.contains(&target)
                    || self.calls.len() >= 32
                {
                    return None;
                }
                let r = (target as usize..self.p.cf.len())
                    .find(|&i| matches!(self.p.cf[i].kind, CfKind::Plain { inst: 20, .. }))?;
                if self.p.cf[target as usize..=r].iter().any(moves_stack) {
                    return None;
                }
                self.calls.push(target);
                let planned = self.region(target, r as u32 + 1, Some(next));
                self.calls.pop();
                let (body, ex) = planned?;
                if ex.iter().any(|&v| v != next) {
                    return None;
                }
                out.push(Node::Call {
                    at: k,
                    target,
                    body,
                });
                Some(vec![next])
            }
            // RETURN pops the entry its CALL pushed: back to the call.
            20 => {
                out.push(Node::Inst(k));
                if eop {
                    return None;
                }
                ret.map(|r| vec![r])
            }
            // Jumps: LOOP_CONTINUE, LOOP_BREAK, JUMP, PUSH, PUSH_ELSE, ELSE,
            // POP_JUMP, POP_PUSH, POP_PUSH_ELSE.
            8..=13 | 15..=17 => {
                if target <= k as u32 {
                    return None;
                }
                out.push(Node::Inst(k));
                Some(if eop {
                    vec![self.end]
                } else {
                    vec![next, target]
                })
            }
            _ => {
                out.push(Node::Inst(k));
                Some(vec![if eop { self.end } else { next }])
            }
        }
    }
}

impl Tx<'_> {
    fn pc_is(&mut self, k: u32) -> u32 {
        let f = self.flow.expect("flow state");
        let pc = self.vld(f.pc);
        self.eq_k(pc, k)
    }

    /// Emits a structured plan (see [`Node`]).
    fn emit_nodes(&mut self, p: &Program, nodes: &[Node], called: &mut bool) -> Result<(), Error> {
        for n in nodes {
            match n {
                Node::Inst(k) => self.flow_cf(p, *k, called)?,
                Node::Guard(k, ns) => {
                    let c = self.pc_is(*k);
                    self.if_then(c, |t| t.emit_nodes(p, ns, called))?;
                }
                Node::Call { at, target, body } => {
                    self.flow_cf(p, *at, called)?;
                    let c = self.pc_is(*target);
                    self.if_then(c, |t| t.emit_nodes(p, body, called))?;
                }
                Node::Loop {
                    start,
                    body,
                    end,
                    end_reached,
                    end_guarded,
                } => {
                    self.flow_cf(p, *start, called)?;
                    let again = *start as u32 + 1;
                    let c = self.pc_is(again);
                    self.if_then(c, |t| {
                        let header = t.m.id();
                        let first = t.m.id();
                        let cont = t.m.id();
                        let merge = t.m.id();
                        t.m.emit_void(op::BRANCH, &[header]);
                        t.m.emit_void(op::LABEL, &[header]);
                        t.m.emit_void(op::LOOP_MERGE, &[merge, cont, 0]);
                        t.m.emit_void(op::BRANCH, &[first]);
                        t.m.emit_void(op::LABEL, &[first]);
                        t.emit_nodes(p, body, called)?;
                        if *end_guarded {
                            let e = t.pc_is(*end as u32);
                            t.if_then(e, |s| s.flow_cf(p, *end, called))?;
                        } else if *end_reached {
                            t.flow_cf(p, *end, called)?;
                        }
                        t.m.emit_void(op::BRANCH, &[cont]);
                        t.m.emit_void(op::LABEL, &[cont]);
                        let go = t.pc_is(again);
                        t.m.emit_void(op::BRANCH_CONDITIONAL, &[go, header, merge]);
                        t.m.emit_void(op::LABEL, &[merge]);
                        Ok(())
                    })?;
                }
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
    translate_with(p, o, FlowMode::Auto)
}

/// [`translate`] with the flow lowering chosen by `mode`.
pub fn translate_with(p: &Program, o: &Options, mode: FlowMode) -> Result<Vec<u32>, Error> {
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
    if needs_flow(p) {
        match (mode, plan(p)) {
            (FlowMode::Auto, Some(nodes)) => {
                t.begin_flow(p)?;
                let mut called = false;
                t.emit_nodes(p, &nodes, &mut called)?;
            }
            _ => t.flow_program(p)?,
        }
        t.m.emit_void(op::RETURN, &[]);
        t.m.emit_void(op::FUNCTION_END, &[]);
        return Ok(t.finish(label, splice_at));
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
