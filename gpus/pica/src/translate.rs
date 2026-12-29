//! PICA200 programs to SPIR-V 1.5.
//!
//! Every register component is a `u32` function variable holding the f32
//! bits of an f24 value (see [`crate::f24`]); each arithmetic operation is
//! integer and f32 code that gives the f24 result exactly (README.md lists
//! the rules and which are documented). Control flow is a dispatch loop
//! over the program's blocks with the four hardware stacks of 3dbrew's
//! "Control Flow" section modeled as ring buffers.

use crate::decode::{Inst, Kind, Operand, Program};
use crate::f24;
use crate::isa::{CmpOp, CondOp, Desc, Dst, Index, Op, Src};
use crate::shbin::{Dvle, Output, Semantic, Stage};
use relift_gpu_nv::spirv::{Module, glsl, inst, op, str_words};
use std::collections::{BTreeMap, BTreeSet};
use std::fmt;

/// A translation failure.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Error {
    Decode(crate::decode::Error),
    Unsupported(String),
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Decode(e) => write!(f, "{e}"),
            Error::Unsupported(s) => write!(f, "unsupported: {s}"),
        }
    }
}

impl std::error::Error for Error {}

fn unsupported<T>(s: impl Into<String>) -> Result<T, Error> {
    Err(Error::Unsupported(s.into()))
}

/// The shape of the module [`translate`] makes.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Form {
    /// A Vulkan vertex shader: attribute `n` at location `n`, the output
    /// table's semantics as outputs.
    Vertex,
    /// The known-answer form: a compute entry point whose inputs and
    /// outputs are one storage buffer (see [`KAT_BINDING`]).
    Kat,
    /// The vertex program as a compute pass ahead of a geometry shader:
    /// invocation `i` reads vertex `i` ([`VERTEX_WORDS`] words) from
    /// [`IN_BINDING`] and writes its sixteen output registers
    /// ([`RECORD_WORDS`] words) to [`OUT_BINDING`].
    VertexCompute,
    /// A geometry shader as a compute pass (see [`GATHER_BINDING`] for its
    /// inputs and [`OUT_BINDING`] for the triangles it emits).
    Geometry,
}

/// What to translate and in which form.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Options {
    pub form: Form,
    pub stage: Stage,
    /// The entry point (word index).
    pub main: u32,
    /// The output map (vertex and geometry forms).
    pub outputs: Vec<Output>,
    /// Inputs to declare besides those the program reads (vertex form).
    pub input_mask: u16,
    /// Dispatch iterations after which the invocation stops (relift's
    /// guard against a program that never reaches END).
    pub max_steps: u32,
}

/// Dispatch budget shared by DVLE and uploaded geometry programs.
pub const SHADER_STEPS: u32 = 1 << 20;

impl Options {
    /// The known-answer form of a program entered at `main`.
    pub fn kat(main: u32) -> Options {
        Options {
            form: Form::Kat,
            stage: Stage::Vertex,
            main,
            outputs: Vec::new(),
            input_mask: 0,
            max_steps: SHADER_STEPS,
        }
    }

    /// The form of DVLE `d`: a vertex shader or a geometry shader's
    /// compute pass, or the known-answer form.
    pub fn of(d: &Dvle, kat: bool) -> Options {
        let form = match (kat, d.stage) {
            (true, _) => Form::Kat,
            (false, Stage::Geometry) => Form::Geometry,
            (false, Stage::Vertex) => Form::Vertex,
        };
        Options {
            form,
            stage: d.stage,
            main: d.main,
            outputs: d.outputs.clone(),
            input_mask: d.input_mask,
            max_steps: SHADER_STEPS,
        }
    }
}

/// Words of one vertex the compute vertex pass reads: `v0..v15`, four
/// f32 components each (the `cmd::Draw::vertices` layout).
pub const VERTEX_WORDS: u32 = 64;
/// Words of one vertex record the compute vertex pass writes: `o0..o15`,
/// four components each, as f32 bits.
pub const RECORD_WORDS: u32 = 64;
/// The compute passes' input storage buffer (set 0): vertices for the
/// vertex pass, vertex records for the geometry pass.
pub const IN_BINDING: u32 = 7;
/// The compute passes' output storage buffer. The vertex pass writes
/// vertex `i`'s record at word `RECORD_WORDS i`; a placing geometry pass
/// writes invocation `i`'s `t`-th triangle at triangle `P i + t` (`P i`
/// its place, see [`GATHER_BINDING`]; the sum wraps) when that is under
/// the pass's limit `L`, each vertex [`RECORD_WORDS`] words with register
/// `r` of [`out_regs`] at word `4 r`. Places the program leaves unused
/// keep what the buffer held (the runtime clears it to zero, which has no
/// area). A runtime that cannot hold every triangle at once runs the
/// placing pass once per window of `L` triangles, each place less the
/// window's first triangle, and draws after each.
pub const OUT_BINDING: u32 = 8;
/// The geometry pass's input table, `u32` words: 0 the invocation count
/// `N`, 1 the pass ([`COUNT_PASS`] or [`PLACED_PASS`]), then for
/// invocation `i` at word `2 + i` the word offset of its entry list, at
/// word `2 + N + i` its place `P i`, and at word `2 + 2 N` the limit `L`
/// (see [`OUT_BINDING`]). An entry list is a count `n` and `n` pairs (target, source). Target
/// `t < 16` is `v t`, `16 + n` is `c n`; source `s` is vertex record
/// register `s` (record `s / 16`, register `s % 16`) or, with bit 31 set,
/// the value `s & 0x7fff_ffff` in all components.
pub const GATHER_BINDING: u32 = 9;
/// Gather word 1 of a counting pass: each invocation runs to its end,
/// writes no triangle and leaves the primitives it emitted at its place
/// word, so the runtime can place them all (a running sum) for the
/// placing pass. An invocation that did not reach END reports `u32::MAX`
/// for an abnormal exit or `u32::MAX - 1` for an exhausted step budget.
pub const COUNT_PASS: u32 = u32::MAX;
/// Gather word 1 of a placing pass: each invocation writes the
/// primitives it emits from its place on, those under the limit.
pub const PLACED_PASS: u32 = u32::MAX - 1;
/// Invocations a dispatch row holds: invocation `y * DISPATCH_ROW + x`
/// for workgroup `(x, y)`.
pub const DISPATCH_ROW: u32 = 65535;

/// The registers the geometry pass stores per emitted vertex: the
/// distinct registers of `outputs` that have components, in order.
pub fn out_regs(outputs: &[Output]) -> Vec<u16> {
    let set: BTreeSet<u16> = outputs
        .iter()
        .filter(|o| o.mask != 0)
        .map(|o| o.reg & 15)
        .collect();
    set.into_iter().collect()
}

/// The KAT buffer: set 0, this binding, [`KAT_LEN`] × `uvec4`. In:
/// elements 0..15 v0..v15 (f32 bits, rounded to f24 on load), 16..111
/// c0..c95 (f32 bits of f24 values), 112..115 i0..i3 (bytes x, y, z, w
/// in the components), 116.x the b0..b15 bits. Out: 128..143 o0..o15,
/// 144..159 r0..r15, [`KAT_STATE`] = (cmp.x, cmp.y, a0.x, a0.y),
/// `KAT_STATE + 1` = (aL, dispatch steps, how it ended, primitives
/// emitted): 1 END, 2 a program counter outside the program, 3 BREAK with
/// an empty loop stack, 4 EMIT or SETEMIT in a vertex form, 0 the step
/// limit.
pub const KAT_BINDING: u32 = 15;
pub const KAT_LEN: u32 = 256;
pub const KAT_UNIFORMS: u32 = 16;
pub const KAT_OUTPUTS: u32 = 128;
pub const KAT_TEMPS: u32 = 144;
pub const KAT_STATE: u32 = 160;
/// Known-answer form of EMIT: triangle `n < KAT_EMIT_CAP` stores the o0
/// of its three vertices at `KAT_EMITS + 3 n + k`, in emission order
/// (slots 0, 1, 2, or 0, 2, 1 with the winding flag); every primitive
/// counts in `KAT_STATE + 1`.
pub const KAT_EMITS: u32 = 168;
pub const KAT_EMIT_CAP: u32 = 8;
/// The vertex form's uniforms: set 0, this binding, a block of
/// [`UNIFORM_LEN`] `uvec4`: c0..c95, i0..i3, the b bits in `.x`, then
/// [`UNIFORM_DEPTH`]. The binding is not the fragment form's data
/// (`frag::DATA_BINDING`), so both stages share one descriptor set.
pub const UNIFORM_BINDING: u32 = 6;
/// Uniform element offsets inside the uniform array.
const U_INT: u32 = 96;
const U_BOOL: u32 = 100;
/// The depth map: (`GPUREG_DEPTHMAP_SCALE`, `GPUREG_DEPTHMAP_OFFSET` as f32
/// bits, 1 for W buffering (`GPUREG_DEPTHMAP_ENABLE` clear), 0). The
/// vertex form writes `Position.z` so that Vulkan's `z / w` is the
/// PICA200's window depth: `scale z + offset w`, or with W buffering
/// `(scale z + offset w) w`; clipping to `0 <= z <= w` is then the
/// PICA200's `0 <= depth <= 1`.
pub const UNIFORM_DEPTH: u32 = 101;
pub const UNIFORM_LEN: u32 = 102;
const U_LEN: u32 = UNIFORM_LEN;
/// The vertex form's output locations: a semantic's raw type (1..8),
/// dummy outputs `DUMMY_LOCATION + register`.
pub const DUMMY_LOCATION: u32 = 16;

const STORAGE_INPUT: u32 = 1;
const STORAGE_UNIFORM: u32 = 2;
const STORAGE_OUTPUT: u32 = 3;
const STORAGE_FUNCTION: u32 = 7;
const STORAGE_BUFFER: u32 = 12;
const DECO_BLOCK: u32 = 2;
const DECO_ARRAY_STRIDE: u32 = 6;
const DECO_BUILTIN: u32 = 11;
const DECO_LOCATION: u32 = 30;
const DECO_BINDING: u32 = 33;
const DECO_DESCRIPTOR_SET: u32 = 34;
const DECO_OFFSET: u32 = 35;
const DECO_NO_CONTRACTION: u32 = 42;
const BUILTIN_POSITION: u32 = 0;
const BUILTIN_GLOBAL_INVOCATION_ID: u32 = 28;
const OP_ARRAY_LENGTH: u16 = 68;
const U_MUL_EXTENDED: u16 = 151;
const F_DIV: u16 = 136;

/// LITP's clamp of y (3dbrew: 127.9961; 128 - 2^-8 is the f24 value).
const LITP_LIMIT: u32 = 0x42ff_fe00;

#[derive(Clone, Copy)]
enum Which {
    If,
    Call,
    Loop,
}

struct Stack {
    arrays: Vec<u32>,
    head: u32,
    count: u32,
    depth: u32,
}

struct Tx<'a> {
    o: &'a Options,
    clip_plane: Option<[u32; 4]>,
    m: Module,
    u32t: u32,
    f32t: u32,
    boolt: u32,
    glsl: u32,
    prologue: Vec<u32>,
    inits: Vec<(u32, u32)>,
    interface: Vec<u32>,
    main_fn: u32,
    regs: BTreeMap<(u32, u32), u32>,
    buf: Option<u32>,
    pc: u32,
    running: u32,
    steps: u32,
    ended: u32,
    cmpx: u32,
    cmpy: u32,
    a0x: u32,
    a0y: u32,
    al: u32,
    ifs: Stack,
    calls: Stack,
    loops: Stack,
    /// Geometry form: `v0..v15` then `c0..c95`, four words each, as the
    /// gather table and the uniforms leave them.
    gin: Option<u32>,
    ssbos: BTreeMap<u32, u32>,
    invocation: u32,
    emit_vtx: u32,
    emit_prim: u32,
    emit_inv: u32,
    prims: u32,
    capacity: u32,
    base: u32,
    slots: u32,
    oregs: Vec<u16>,
}

/// Register file index: v 0..15, r 16..31, o 32..47.
fn src_file(r: Src) -> Option<u32> {
    match r {
        Src::Input(n) => Some(u32::from(n)),
        Src::Temp(n) => Some(16 + u32::from(n)),
        Src::Const(_) => None,
    }
}

fn dst_file(d: Dst) -> u32 {
    match d {
        Dst::Output(n) => 32 + u32::from(n),
        Dst::Temp(n) => 16 + u32::from(n),
    }
}

impl<'a> Tx<'a> {
    fn new(o: &'a Options) -> Tx<'a> {
        let mut m = Module::new();
        let u32t = m.t_u32();
        let f32t = m.t_f32();
        let boolt = m.t_bool();
        let glsl = m.id();
        let mut t = Tx {
            o,
            clip_plane: None,
            m,
            u32t,
            f32t,
            boolt,
            glsl,
            prologue: Vec::new(),
            inits: Vec::new(),
            interface: Vec::new(),
            main_fn: 0,
            regs: BTreeMap::new(),
            buf: None,
            pc: 0,
            running: 0,
            steps: 0,
            ended: 0,
            cmpx: 0,
            cmpy: 0,
            a0x: 0,
            a0y: 0,
            al: 0,
            ifs: Stack {
                arrays: Vec::new(),
                head: 0,
                count: 0,
                depth: 0,
            },
            calls: Stack {
                arrays: Vec::new(),
                head: 0,
                count: 0,
                depth: 0,
            },
            loops: Stack {
                arrays: Vec::new(),
                head: 0,
                count: 0,
                depth: 0,
            },
            gin: None,
            ssbos: BTreeMap::new(),
            invocation: 0,
            emit_vtx: 0,
            emit_prim: 0,
            emit_inv: 0,
            prims: 0,
            capacity: 0,
            base: 0,
            slots: 0,
            oregs: if o.form == Form::Kat {
                vec![0]
            } else {
                out_regs(&o.outputs)
            },
        };
        t.pc = t.fvar(o.main);
        t.running = t.fvar(1);
        t.steps = t.fvar(0);
        t.ended = t.fvar(0);
        t.cmpx = t.fvar(0);
        t.cmpy = t.fvar(0);
        t.a0x = t.fvar(0);
        t.a0y = t.fvar(0);
        t.al = t.fvar(0);
        t.ifs = t.stack(crate::isa::IF_DEPTH as u32, 2);
        t.calls = t.stack(crate::isa::CALL_DEPTH as u32, 2);
        t.loops = t.stack(crate::isa::LOOP_DEPTH as u32, 4);
        t.invocation = t.fvar(0);
        t.emit_vtx = t.fvar(0);
        t.emit_prim = t.fvar(0);
        t.emit_inv = t.fvar(0);
        t.prims = t.fvar(0);
        t.capacity = t.fvar(0);
        t.base = t.fvar(0);
        if o.form == Form::Kat {
            let cap = t.cu(KAT_EMIT_CAP);
            t.inits.push((t.capacity, cap));
        }
        if matches!(o.form, Form::Geometry | Form::Kat) {
            let k = t.oregs.len().max(1) as u32;
            let n = t.cu(4 * 4 * k);
            let arr = t.m.t_array_of(t.u32t, n);
            let pt = t.m.t_ptr(STORAGE_FUNCTION, arr);
            let v = t.m.id();
            inst(&mut t.prologue, op::VARIABLE, &[pt, v, STORAGE_FUNCTION]);
            let z = t.m.c_null(arr);
            t.inits.push((v, z));
            t.slots = v;
        }
        if o.form == Form::Geometry {
            let n = t.cu(4 * (16 + 96));
            let arr = t.m.t_array_of(t.u32t, n);
            let pt = t.m.t_ptr(STORAGE_FUNCTION, arr);
            let v = t.m.id();
            inst(&mut t.prologue, op::VARIABLE, &[pt, v, STORAGE_FUNCTION]);
            let z = t.m.c_null(arr);
            t.inits.push((v, z));
            t.gin = Some(v);
        }
        t
    }

    fn kat(&self) -> bool {
        self.o.form == Form::Kat
    }

    /// The `u32` runtime-array storage buffer at `binding`.
    fn ssbo(&mut self, binding: u32) -> u32 {
        if let Some(&v) = self.ssbos.get(&binding) {
            return v;
        }
        let arr = self.m.id();
        inst(&mut self.m.types, op::TYPE_RUNTIME_ARRAY, &[arr, self.u32t]);
        self.m.deco(arr, DECO_ARRAY_STRIDE, &[4]);
        let st = self.m.t_struct_unique(&[arr]);
        self.m.deco(st, DECO_BLOCK, &[]);
        self.m.member_deco(st, 0, DECO_OFFSET, &[0]);
        let pt = self.m.t_ptr(STORAGE_BUFFER, st);
        let v = self.m.global(pt, STORAGE_BUFFER);
        self.m.deco(v, DECO_DESCRIPTOR_SET, &[0]);
        self.m.deco(v, DECO_BINDING, &[binding]);
        self.interface.push(v);
        self.ssbos.insert(binding, v);
        v
    }

    fn sb_ptr(&mut self, binding: u32, index: u32) -> u32 {
        let var = self.ssbo(binding);
        let pt = self.m.t_ptr(STORAGE_BUFFER, self.u32t);
        let z = self.cu(0);
        self.m.emit(op::ACCESS_CHAIN, pt, &[var, z, index])
    }

    fn sb_load(&mut self, binding: u32, index: u32) -> u32 {
        let p = self.sb_ptr(binding, index);
        self.ld(p)
    }

    fn sb_store(&mut self, binding: u32, index: u32, v: u32) {
        let p = self.sb_ptr(binding, index);
        self.st(p, v);
    }

    /// Words in the storage buffer at `binding`.
    fn sb_len(&mut self, binding: u32) -> u32 {
        let var = self.ssbo(binding);
        self.m.emit(OP_ARRAY_LENGTH, self.u32t, &[var, 0])
    }

    /// `if c { body }`, the body emitted by `f` in its own block.
    fn when(&mut self, c: u32, f: &mut dyn FnMut(&mut Tx<'_>)) {
        let then = self.m.id();
        let merge = self.m.id();
        self.m.emit_void(op::SELECTION_MERGE, &[merge, 0]);
        self.m.emit_void(op::BRANCH_CONDITIONAL, &[c, then, merge]);
        self.m.emit_void(op::LABEL, &[then]);
        f(self);
        self.m.emit_void(op::BRANCH, &[merge]);
        self.m.emit_void(op::LABEL, &[merge]);
    }

    /// `for i in 0..n { body(i) }` with `i` a function variable.
    fn repeat(&mut self, n: u32, f: &mut dyn FnMut(&mut Tx<'_>, u32)) {
        let pt = self.m.t_ptr(STORAGE_FUNCTION, self.u32t);
        let i = self.m.id();
        inst(&mut self.prologue, op::VARIABLE, &[pt, i, STORAGE_FUNCTION]);
        let z = self.cu(0);
        self.st(i, z);
        let (head, body, cont, merge) = (self.m.id(), self.m.id(), self.m.id(), self.m.id());
        self.m.emit_void(op::BRANCH, &[head]);
        self.m.emit_void(op::LABEL, &[head]);
        let iv = self.ld(i);
        let go = self.b2(op::U_LESS_THAN, iv, n);
        self.m.emit_void(op::LOOP_MERGE, &[merge, cont, 0]);
        self.m.emit_void(op::BRANCH_CONDITIONAL, &[go, body, merge]);
        self.m.emit_void(op::LABEL, &[body]);
        f(self, iv);
        self.m.emit_void(op::BRANCH, &[cont]);
        self.m.emit_void(op::LABEL, &[cont]);
        let i1 = self.uk(op::I_ADD, iv, 1);
        self.st(i, i1);
        self.m.emit_void(op::BRANCH, &[head]);
        self.m.emit_void(op::LABEL, &[merge]);
    }

    /// The flat invocation index of a compute form.
    fn invocation_index(&mut self) -> u32 {
        let v3 = self.m.t_vec(self.u32t, 3);
        let pt = self.m.t_ptr(STORAGE_INPUT, v3);
        let g = self.m.global(pt, STORAGE_INPUT);
        self.m
            .deco(g, DECO_BUILTIN, &[BUILTIN_GLOBAL_INVOCATION_ID]);
        self.interface.push(g);
        let v = self.m.emit(op::LOAD, v3, &[g]);
        let x = self.m.emit(op::COMPOSITE_EXTRACT, self.u32t, &[v, 0]);
        let y = self.m.emit(op::COMPOSITE_EXTRACT, self.u32t, &[v, 1]);
        let row = self.uk(op::I_MUL, y, DISPATCH_ROW);
        self.u2(op::I_ADD, row, x)
    }

    fn gin_ptr(&mut self, index: u32) -> u32 {
        let gin = self.gin.expect("geometry form");
        self.elem(gin, index)
    }

    fn cu(&mut self, v: u32) -> u32 {
        self.m.c_u32(v)
    }

    fn fvar(&mut self, init: u32) -> u32 {
        let pt = self.m.t_ptr(STORAGE_FUNCTION, self.u32t);
        let v = self.m.id();
        inst(&mut self.prologue, op::VARIABLE, &[pt, v, STORAGE_FUNCTION]);
        let c = self.cu(init);
        self.inits.push((v, c));
        v
    }

    fn stack(&mut self, depth: u32, n: usize) -> Stack {
        let len = self.cu(depth);
        let arr = self.m.t_array_of(self.u32t, len);
        let pt = self.m.t_ptr(STORAGE_FUNCTION, arr);
        let mut arrays = Vec::new();
        for _ in 0..n {
            let v = self.m.id();
            inst(&mut self.prologue, op::VARIABLE, &[pt, v, STORAGE_FUNCTION]);
            let z = self.m.c_null(arr);
            self.inits.push((v, z));
            arrays.push(v);
        }
        Stack {
            arrays,
            head: self.fvar(0),
            count: self.fvar(0),
            depth,
        }
    }

    fn ld(&mut self, var: u32) -> u32 {
        self.m.emit(op::LOAD, self.u32t, &[var])
    }

    fn st(&mut self, var: u32, val: u32) {
        self.m.emit_void(op::STORE, &[var, val]);
    }

    fn elem(&mut self, arr: u32, i: u32) -> u32 {
        let pt = self.m.t_ptr(STORAGE_FUNCTION, self.u32t);
        self.m.emit(op::ACCESS_CHAIN, pt, &[arr, i])
    }

    fn reg(&mut self, file: u32, c: u32) -> u32 {
        if let Some(&v) = self.regs.get(&(file, c)) {
            return v;
        }
        let v = self.fvar(0);
        self.regs.insert((file, c), v);
        v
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

    fn not(&mut self, a: u32) -> u32 {
        self.m.emit(op::LOGICAL_NOT, self.boolt, &[a])
    }

    fn sel(&mut self, c: u32, a: u32, b: u32) -> u32 {
        self.m.emit(op::SELECT, self.u32t, &[c, a, b])
    }

    fn selk(&mut self, c: u32, k: u32, b: u32) -> u32 {
        let k = self.cu(k);
        self.sel(c, k, b)
    }

    fn bool_u(&mut self, c: u32) -> u32 {
        let one = self.cu(1);
        let z = self.cu(0);
        self.sel(c, one, z)
    }

    fn f(&mut self, bits: u32) -> u32 {
        self.m.emit(op::BITCAST, self.f32t, &[bits])
    }

    fn u(&mut self, f: u32) -> u32 {
        self.m.emit(op::BITCAST, self.u32t, &[f])
    }

    fn fop(&mut self, o: u16, a: u32, b: u32) -> u32 {
        let r = self.m.emit(o, self.f32t, &[a, b]);
        self.m.deco(r, DECO_NO_CONTRACTION, &[]);
        r
    }

    fn ext(&mut self, ty: u32, e: u32, args: &[u32]) -> u32 {
        let mut a = vec![self.glsl, e];
        a.extend_from_slice(args);
        self.m.emit(op::EXT_INST, ty, &a)
    }

    /// An unsigned key ordering register values as their floats do, with
    /// both zeros equal.
    fn fkey(&mut self, x: u32) -> u32 {
        let a = self.abs(x);
        let z = self.bk(op::I_EQUAL, a, 0);
        let x = self.selk(z, 0, x);
        let s = self.uk(op::SHIFT_RIGHT_LOGICAL, x, 31);
        let neg = self.bk(op::I_EQUAL, s, 1);
        let inv = self.m.emit(op::NOT, self.u32t, &[x]);
        let pos = self.uk(op::BITWISE_OR, x, 0x8000_0000);
        self.sel(neg, inv, pos)
    }

    /// A float comparison by `o` (an ordered or unordered OpF* compare
    /// opcode) done on integer keys, so NaN behaves as IEEE whatever the
    /// host's float controls.
    fn fcmp(&mut self, o: u16, a: u32, b: u32) -> u32 {
        let na = self.is_nan(a);
        let nb = self.is_nan(b);
        let nan = self.m.emit(op::LOGICAL_OR, self.boolt, &[na, nb]);
        let ka = self.fkey(a);
        let kb = self.fkey(b);
        let io = match o {
            op::F_ORD_EQUAL | op::F_UNORD_EQUAL => op::I_EQUAL,
            op::F_ORD_NOT_EQUAL | op::F_UNORD_NOT_EQUAL => op::I_NOT_EQUAL,
            op::F_ORD_LESS_THAN | op::F_UNORD_LESS_THAN => op::U_LESS_THAN,
            op::F_ORD_GREATER_THAN | op::F_UNORD_GREATER_THAN => op::U_GREATER_THAN,
            op::F_ORD_LESS_THAN_EQUAL | op::F_UNORD_LESS_THAN_EQUAL => op::U_LESS_THAN_EQUAL,
            _ => op::U_GREATER_THAN_EQUAL,
        };
        let r = self.b2(io, ka, kb);
        if o.is_multiple_of(2) {
            let n = self.not(nan);
            self.m.emit(op::LOGICAL_AND, self.boolt, &[n, r])
        } else {
            self.m.emit(op::LOGICAL_OR, self.boolt, &[nan, r])
        }
    }

    fn abs(&mut self, x: u32) -> u32 {
        self.uk(op::BITWISE_AND, x, 0x7fff_ffff)
    }

    fn is_nan(&mut self, x: u32) -> u32 {
        let a = self.abs(x);
        self.bk(op::U_GREATER_THAN, a, f24::INF)
    }

    fn is_inf(&mut self, x: u32) -> u32 {
        let a = self.abs(x);
        self.bk(op::I_EQUAL, a, f24::INF)
    }

    /// An arithmetic input: f24 subnormals and zeros read as +0.
    fn flush(&mut self, x: u32) -> u32 {
        let a = self.abs(x);
        let small = self.bk(op::U_LESS_THAN, a, f24::MIN_NORMAL_EXP << 23);
        self.selk(small, 0, x)
    }

    /// The f24 nearest to `s + e` (ties to even), flushed and saturated
    /// as [`f24::round`]; `e` is the exact error of the f32 `s` (0 when
    /// `s` is the value). NaN gives [`f24::NAN`].
    fn round(&mut self, s: u32, e: u32) -> u32 {
        let a = self.abs(s);
        let sign = self.uk(op::BITWISE_AND, s, 0x8000_0000);
        let r = self.uk(op::BITWISE_AND, a, 0x7f);
        let base = self.uk(op::BITWISE_AND, a, !0x7f);
        let es = self.u2(op::BITWISE_XOR, e, s);
        let es = self.uk(op::BITWISE_AND, es, 0x8000_0000);
        let same = self.bk(op::I_EQUAL, es, 0);
        let ea = self.abs(e);
        let enz = self.bk(op::I_NOT_EQUAL, ea, 0);
        let odd = self.uk(op::BITWISE_AND, base, 0x80);
        let odd = self.bk(op::I_NOT_EQUAL, odd, 0);
        let tie_up = self.m.emit(op::SELECT, self.boolt, &[enz, same, odd]);
        let above = self.bk(op::U_GREATER_THAN, r, 0x40);
        let tie = self.bk(op::I_EQUAL, r, 0x40);
        let t = self.m.emit(op::LOGICAL_AND, self.boolt, &[tie, tie_up]);
        let up = self.m.emit(op::LOGICAL_OR, self.boolt, &[above, t]);
        let inc = self.cu(0x80);
        let z = self.cu(0);
        let add = self.sel(up, inc, z);
        let mm = self.u2(op::I_ADD, base, add);
        let under = self.bk(op::U_LESS_THAN, mm, f24::MIN_NORMAL_EXP << 23);
        let over = self.bk(op::U_GREATER_THAN_EQUAL, mm, f24::OVERFLOW_EXP << 23);
        let fin = self.u2(op::BITWISE_OR, sign, mm);
        let inf = self.uk(op::BITWISE_OR, sign, f24::INF);
        let v = self.sel(over, inf, fin);
        let v = self.selk(under, 0, v);
        let isinf = self.is_inf(s);
        let v = self.sel(isinf, s, v);
        let nan = self.is_nan(s);
        self.selk(nan, f24::NAN, v)
    }

    fn round0(&mut self, s: u32) -> u32 {
        let z = self.cu(0);
        self.round(s, z)
    }

    /// ADD: the f32 sum and its exact error (TwoSum), rounded once.
    fn add(&mut self, a: u32, b: u32) -> u32 {
        let a = self.flush(a);
        let b = self.flush(b);
        let (fa, fb) = (self.f(a), self.f(b));
        let s = self.fop(op::F_ADD, fa, fb);
        let bb = self.fop(op::F_SUB, s, fa);
        let ab = self.fop(op::F_SUB, s, bb);
        let da = self.fop(op::F_SUB, fa, ab);
        let db = self.fop(op::F_SUB, fb, bb);
        let e = self.fop(op::F_ADD, da, db);
        let su = self.u(s);
        let eu = self.u(e);
        self.round(su, eu)
    }

    /// MUL: the exact product of the 17-bit significands, rounded to
    /// nearest even; a zero factor gives +0 unless the other is NaN.
    fn mul(&mut self, a: u32, b: u32) -> u32 {
        let a = self.flush(a);
        let b = self.flush(b);
        let x = self.u2(op::BITWISE_XOR, a, b);
        let sign = self.uk(op::BITWISE_AND, x, 0x8000_0000);
        let ea = self.uk(op::SHIFT_RIGHT_LOGICAL, a, 23);
        let ea = self.uk(op::BITWISE_AND, ea, 0xff);
        let eb = self.uk(op::SHIFT_RIGHT_LOGICAL, b, 23);
        let eb = self.uk(op::BITWISE_AND, eb, 0xff);
        let sig = |t: &mut Tx<'_>, v: u32| {
            let m = t.uk(op::BITWISE_AND, v, 0x7f_ffff);
            let m = t.uk(op::BITWISE_OR, m, 0x80_0000);
            t.uk(op::SHIFT_RIGHT_LOGICAL, m, 7)
        };
        let ma = sig(self, a);
        let mb = sig(self, b);
        let pair = self.m.t_struct_cached(&[self.u32t, self.u32t]);
        let p = self.m.emit(U_MUL_EXTENDED, pair, &[ma, mb]);
        let lo = self.m.emit(op::COMPOSITE_EXTRACT, self.u32t, &[p, 0]);
        let hi = self.m.emit(op::COMPOSITE_EXTRACT, self.u32t, &[p, 1]);
        let big = self.bk(op::U_GREATER_THAN_EQUAL, hi, 2);
        let h15 = self.uk(op::SHIFT_LEFT_LOGICAL, hi, 15);
        let l17 = self.uk(op::SHIFT_RIGHT_LOGICAL, lo, 17);
        let k_big = self.u2(op::BITWISE_OR, h15, l17);
        let h16 = self.uk(op::SHIFT_LEFT_LOGICAL, hi, 16);
        let l16 = self.uk(op::SHIFT_RIGHT_LOGICAL, lo, 16);
        let k_small = self.u2(op::BITWISE_OR, h16, l16);
        let kept = self.sel(big, k_big, k_small);
        let r_big = self.uk(op::BITWISE_AND, lo, 0x1_ffff);
        let r_small = self.uk(op::BITWISE_AND, lo, 0xffff);
        let rem = self.sel(big, r_big, r_small);
        let hb = self.cu(0x1_0000);
        let hs = self.cu(0x8000);
        let half = self.sel(big, hb, hs);
        let above = self.b2(op::U_GREATER_THAN, rem, half);
        let tie = self.b2(op::I_EQUAL, rem, half);
        let odd = self.uk(op::BITWISE_AND, kept, 1);
        let odd = self.bk(op::I_EQUAL, odd, 1);
        let t = self.m.emit(op::LOGICAL_AND, self.boolt, &[tie, odd]);
        let up = self.m.emit(op::LOGICAL_OR, self.boolt, &[above, t]);
        let upu = self.bool_u(up);
        let k2 = self.u2(op::I_ADD, kept, upu);
        let carry = self.uk(op::SHIFT_RIGHT_LOGICAL, k2, 17);
        let k3 = self.u2(op::SHIFT_RIGHT_LOGICAL, k2, carry);
        let mant = self.uk(op::BITWISE_AND, k3, 0xffff);
        let bigu = self.bool_u(big);
        let e = self.u2(op::I_ADD, ea, eb);
        let e = self.u2(op::I_ADD, e, bigu);
        let e = self.u2(op::I_ADD, e, carry);
        let e = self.uk(op::I_SUB, e, 127);
        let under = self.bk(op::U_LESS_THAN, e, f24::MIN_NORMAL_EXP);
        let over = self.bk(op::U_GREATER_THAN_EQUAL, e, f24::OVERFLOW_EXP);
        let es = self.uk(op::SHIFT_LEFT_LOGICAL, e, 23);
        let ms = self.uk(op::SHIFT_LEFT_LOGICAL, mant, 7);
        let fin = self.u2(op::BITWISE_OR, sign, es);
        let fin = self.u2(op::BITWISE_OR, fin, ms);
        let inf = self.uk(op::BITWISE_OR, sign, f24::INF);
        let v = self.sel(over, inf, fin);
        let v = self.selk(under, 0, v);
        let ia = self.is_inf(a);
        let ib = self.is_inf(b);
        let anyinf = self.m.emit(op::LOGICAL_OR, self.boolt, &[ia, ib]);
        let v = self.sel(anyinf, inf, v);
        let za = self.bk(op::I_EQUAL, a, 0);
        let zb = self.bk(op::I_EQUAL, b, 0);
        let zero = self.m.emit(op::LOGICAL_OR, self.boolt, &[za, zb]);
        let v = self.selk(zero, 0, v);
        let na = self.is_nan(a);
        let nb = self.is_nan(b);
        let nan = self.m.emit(op::LOGICAL_OR, self.boolt, &[na, nb]);
        self.selk(nan, f24::NAN, v)
    }

    fn max(&mut self, a: u32, b: u32) -> u32 {
        let gt = self.fcmp(op::F_ORD_GREATER_THAN, a, b);
        self.sel(gt, a, b)
    }

    fn min(&mut self, a: u32, b: u32) -> u32 {
        let lt = self.fcmp(op::F_ORD_LESS_THAN, a, b);
        self.sel(lt, a, b)
    }

    fn rcp(&mut self, x: u32) -> u32 {
        let x = self.flush(x);
        let one = self.m.c_f32(f24::ONE);
        let fx = self.f(x);
        let q = self.fop(F_DIV, one, fx);
        let qu = self.u(q);
        let v = self.round0(qu);
        let inf = self.is_inf(x);
        let v = self.selk(inf, 0, v);
        let z = self.bk(op::I_EQUAL, x, 0);
        let v = self.selk(z, f24::INF, v);
        let nan = self.is_nan(x);
        self.selk(nan, f24::NAN, v)
    }

    fn rsq(&mut self, x: u32) -> u32 {
        let x = self.flush(x);
        let fx = self.f(x);
        let q = self.ext(self.f32t, glsl::INVERSE_SQRT, &[fx]);
        let qu = self.u(q);
        let v = self.round0(qu);
        let pinf = self.bk(op::I_EQUAL, x, f24::INF);
        let v = self.selk(pinf, 0, v);
        let z = self.bk(op::I_EQUAL, x, 0);
        let v = self.selk(z, f24::INF, v);
        let neg = self.bk(op::U_GREATER_THAN, x, 0x8000_0000);
        let nan = self.is_nan(x);
        let bad = self.m.emit(op::LOGICAL_OR, self.boolt, &[neg, nan]);
        self.selk(bad, f24::NAN, v)
    }

    fn ex2(&mut self, x: u32) -> u32 {
        let x = self.flush(x);
        let fx = self.f(x);
        let lo = self.m.c_f32((-100f32).to_bits());
        let hi = self.m.c_f32(100f32.to_bits());
        let c = self.ext(self.f32t, glsl::N_CLAMP, &[fx, lo, hi]);
        let q = self.ext(self.f32t, glsl::EXP2, &[c]);
        let qu = self.u(q);
        let v = self.round0(qu);
        let nan = self.is_nan(x);
        self.selk(nan, f24::NAN, v)
    }

    fn lg2(&mut self, x: u32) -> u32 {
        let x = self.flush(x);
        let fx = self.f(x);
        let q = self.ext(self.f32t, glsl::LOG2, &[fx]);
        let qu = self.u(q);
        let v = self.round0(qu);
        let pinf = self.bk(op::I_EQUAL, x, f24::INF);
        let v = self.selk(pinf, f24::INF, v);
        let z = self.bk(op::I_EQUAL, x, 0);
        let v = self.selk(z, f24::INF | 1 << 31, v);
        let neg = self.bk(op::U_GREATER_THAN, x, 0x8000_0000);
        let nan = self.is_nan(x);
        let bad = self.m.emit(op::LOGICAL_OR, self.boolt, &[neg, nan]);
        self.selk(bad, f24::NAN, v)
    }

    fn flr(&mut self, x: u32) -> u32 {
        let x = self.flush(x);
        let fx = self.f(x);
        let q = self.ext(self.f32t, glsl::FLOOR, &[fx]);
        let v = self.u(q);
        let nan = self.is_nan(x);
        self.selk(nan, f24::NAN, v)
    }

    fn neg(&mut self, x: u32) -> u32 {
        let n = self.uk(op::BITWISE_XOR, x, 0x8000_0000);
        let a = self.abs(x);
        let z = self.bk(op::I_EQUAL, a, 0);
        self.selk(z, 0, n)
    }

    fn buffer(&mut self) -> u32 {
        if let Some(v) = self.buf {
            return v;
        }
        let v4 = self.m.t_vec(self.u32t, 4);
        let (len, class) = if self.kat() {
            (KAT_LEN, STORAGE_BUFFER)
        } else {
            (U_LEN, STORAGE_UNIFORM)
        };
        let lenc = self.cu(len);
        let arr = self.m.id();
        inst(&mut self.m.types, op::TYPE_ARRAY, &[arr, v4, lenc]);
        self.m.deco(arr, DECO_ARRAY_STRIDE, &[16]);
        let st = self.m.t_struct_unique(&[arr]);
        self.m.deco(st, DECO_BLOCK, &[]);
        self.m.member_deco(st, 0, DECO_OFFSET, &[0]);
        let pt = self.m.t_ptr(class, st);
        let v = self.m.global(pt, class);
        self.m.deco(v, DECO_DESCRIPTOR_SET, &[0]);
        let b = if self.kat() {
            KAT_BINDING
        } else {
            UNIFORM_BINDING
        };
        self.m.deco(v, DECO_BINDING, &[b]);
        self.interface.push(v);
        self.buf = Some(v);
        v
    }

    fn buf_ptr(&mut self, index: u32, c: u32) -> u32 {
        let var = self.buffer();
        let class = if self.kat() {
            STORAGE_BUFFER
        } else {
            STORAGE_UNIFORM
        };
        let pt = self.m.t_ptr(class, self.u32t);
        let z = self.cu(0);
        let c = self.cu(c);
        self.m.emit(op::ACCESS_CHAIN, pt, &[var, z, index, c])
    }

    /// Uniform array element `index` (an id), component `c`.
    fn uniform(&mut self, index: u32, c: u32) -> u32 {
        let index = if self.kat() {
            self.uk(op::I_ADD, index, KAT_UNIFORMS)
        } else {
            index
        };
        let p = self.buf_ptr(index, c);
        self.ld(p)
    }

    fn uniform_k(&mut self, index: u32, c: u32) -> u32 {
        let i = self.cu(index);
        self.uniform(i, c)
    }

    /// Float uniform `index` (an id), component `c`: the uniform block, or
    /// in the geometry form the copy the gather table may have replaced.
    fn creg(&mut self, index: u32, c: u32) -> u32 {
        if self.gin.is_none() {
            return self.uniform(index, c);
        }
        let i = self.uk(op::I_ADD, index, 16);
        let i = self.uk(op::SHIFT_LEFT_LOGICAL, i, 2);
        let i = self.uk(op::I_ADD, i, c);
        let p = self.gin_ptr(i);
        self.ld(p)
    }

    /// SETEMIT: the vertex slot and flags the next EMIT uses.
    fn setemit(&mut self, vtx: u32, prim: bool, winding: bool) {
        let v = self.cu(vtx & 3);
        self.st(self.emit_vtx, v);
        let p = self.cu(u32::from(prim));
        self.st(self.emit_prim, p);
        let w = self.cu(u32::from(winding));
        self.st(self.emit_inv, w);
    }

    /// EMIT: the output registers to the SETEMIT slot and, with its
    /// primitive flag, one more primitive and its triangle of slots 0, 1,
    /// 2 (0, 2, 1 with the winding flag) to the output at `base` plus the
    /// primitives before it (wrapping), when that is under `capacity`
    /// (the pass's limit; 0 in a counting pass).
    fn emit(&mut self) {
        let prim = self.ld(self.emit_prim);
        let prim = self.bk(op::I_NOT_EQUAL, prim, 0);
        let k = self.oregs.len() as u32;
        let vtx = self.ld(self.emit_vtx);
        let base = self.uk(op::I_MUL, vtx, 4 * k);
        for (j, r) in self.oregs.clone().into_iter().enumerate() {
            for c in 0..4u32 {
                let rv = self.reg(32 + u32::from(r), c);
                let v = self.ld(rv);
                let at = self.uk(op::I_ADD, base, 4 * j as u32 + c);
                let p = self.elem(self.slots, at);
                self.st(p, v);
            }
        }
        let n = self.ld(self.prims);
        let n1 = self.uk(op::I_ADD, n, 1);
        let counted = self.sel(prim, n1, n);
        self.st(self.prims, counted);
        let cap = self.ld(self.capacity);
        let base = self.ld(self.base);
        let tri = self.u2(op::I_ADD, base, n);
        let room = self.b2(op::U_LESS_THAN, tri, cap);
        let go = self.m.emit(op::LOGICAL_AND, self.boolt, &[prim, room]);
        self.when(go, &mut |t| {
            let inv = t.ld(t.emit_inv);
            let inv = t.bk(op::I_NOT_EQUAL, inv, 0);
            let one = t.cu(1);
            let two = t.cu(2);
            let s1 = t.sel(inv, two, one);
            let s2 = t.sel(inv, one, two);
            let s0 = t.cu(0);
            let first = t.uk(op::I_MUL, tri, 3);
            let regs = t.oregs.clone();
            for (j, s) in [s0, s1, s2].into_iter().enumerate() {
                let vtx = t.uk(op::I_ADD, first, j as u32);
                let src = t.uk(op::I_MUL, s, 4 * k);
                for (q, &r) in regs.iter().enumerate() {
                    for c in 0..4u32 {
                        let a = t.uk(op::I_ADD, src, 4 * q as u32 + c);
                        let p = t.elem(t.slots, a);
                        let v = t.ld(p);
                        if t.kat() {
                            let e = t.uk(op::I_ADD, vtx, KAT_EMITS);
                            let p = t.buf_ptr(e, c);
                            t.st(p, v);
                        } else {
                            let d = t.uk(op::I_MUL, vtx, RECORD_WORDS);
                            let d = t.uk(op::I_ADD, d, 4 * u32::from(r) + c);
                            t.sb_store(OUT_BINDING, d, v);
                        }
                    }
                }
            }
        });
    }

    fn kat_store(&mut self, e: u32, c: u32, v: u32) {
        let i = self.cu(e);
        let p = self.buf_ptr(i, c);
        self.st(p, v);
    }

    fn int_uniform(&mut self, n: u32, c: u32) -> u32 {
        let v = self.uniform_k(U_INT + n, c);
        self.uk(op::BITWISE_AND, v, 0xff)
    }

    fn bool_uniform(&mut self, n: u32) -> u32 {
        let v = self.uniform_k(U_BOOL, 0);
        let s = self.uk(op::SHIFT_RIGHT_LOGICAL, v, n);
        let s = self.uk(op::BITWISE_AND, s, 1);
        self.bk(op::I_EQUAL, s, 1)
    }

    /// Component `c` of an operand after its swizzle and negation.
    fn read(&mut self, o: Operand, d: Desc, c: usize) -> u32 {
        let comp = d.swizzle(o.slot, c) as u32;
        let v = match (src_file(o.reg), o.reg) {
            (Some(file), _) => {
                let var = self.reg(file, comp);
                self.ld(var)
            }
            (None, Src::Const(n)) if o.index == Index::None => {
                let i = self.cu(u32::from(n));
                self.creg(i, comp)
            }
            (None, Src::Const(n)) => {
                let off = match o.index {
                    Index::A0x => self.ld(self.a0x),
                    Index::A0y => self.ld(self.a0y),
                    _ => self.ld(self.al),
                };
                let lo = self.cu((-128i32) as u32);
                let hi = self.cu(127);
                let it = self.m.t_i32();
                let offi = self.m.emit(op::BITCAST, it, &[off]);
                let loi = self.m.emit(op::BITCAST, it, &[lo]);
                let hii = self.m.emit(op::BITCAST, it, &[hi]);
                let below = self.b2(op::S_LESS_THAN, offi, loi);
                let above = self.b2(op::S_GREATER_THAN, offi, hii);
                let out = self.m.emit(op::LOGICAL_OR, self.boolt, &[below, above]);
                let off = self.selk(out, 0, off);
                let idx = self.uk(op::I_ADD, off, u32::from(n));
                let idx = self.uk(op::BITWISE_AND, idx, 0x7f);
                let k95 = self.cu(95);
                let safe = self.ext(self.u32t, glsl::U_MIN, &[idx, k95]);
                let v = self.creg(safe, comp);
                let past = self.b2(op::U_GREATER_THAN, idx, k95);
                self.selk(past, f24::ONE, v)
            }
            _ => unreachable!(),
        };
        if d.neg(o.slot) { self.neg(v) } else { v }
    }

    fn write(&mut self, dst: Dst, d: Desc, vals: [Option<u32>; 4]) {
        let file = dst_file(dst);
        for (c, v) in vals.iter().enumerate() {
            if let Some(v) = v
                && d.writes(c)
            {
                let var = self.reg(file, c as u32);
                self.st(var, *v);
            }
        }
    }

    fn dot(&mut self, a: Operand, b: Operand, d: Desc, n: usize, homogeneous: bool) -> u32 {
        let mut acc = None;
        for c in 0..n {
            let x = if homogeneous && c == 3 {
                self.cu(f24::ONE)
            } else {
                self.read(a, d, c)
            };
            let y = self.read(b, d, c);
            let p = self.mul(x, y);
            acc = Some(match acc {
                None => p,
                Some(s) => self.add(s, p),
            });
        }
        acc.expect("a dot product has terms")
    }

    fn arith(&mut self, i: &Inst, d: Desc) -> Result<(), Error> {
        let Kind::Arith { dst, src, .. } = i.kind else {
            unreachable!()
        };
        let s = |k: usize| src[k].expect("operand");
        let each = |t: &mut Tx<'_>, f: &dyn Fn(&mut Tx<'_>, usize) -> u32| {
            let mut v = [None; 4];
            for (c, x) in v.iter_mut().enumerate() {
                if d.writes(c) {
                    *x = Some(f(t, c));
                }
            }
            v
        };
        let vals = match i.op() {
            Op::Add => each(self, &|t, c| {
                let (a, b) = (t.read(s(0), d, c), t.read(s(1), d, c));
                t.add(a, b)
            }),
            Op::Mul => each(self, &|t, c| {
                let (a, b) = (t.read(s(0), d, c), t.read(s(1), d, c));
                t.mul(a, b)
            }),
            Op::Mad | Op::Madi => each(self, &|t, c| {
                let (a, b, e) = (t.read(s(0), d, c), t.read(s(1), d, c), t.read(s(2), d, c));
                let p = t.mul(a, b);
                t.add(p, e)
            }),
            Op::Max => each(self, &|t, c| {
                let (a, b) = (t.read(s(0), d, c), t.read(s(1), d, c));
                t.max(a, b)
            }),
            Op::Min => each(self, &|t, c| {
                let (a, b) = (t.read(s(0), d, c), t.read(s(1), d, c));
                t.min(a, b)
            }),
            Op::Sge | Op::Sgei | Op::Slt | Op::Slti => {
                let o = if matches!(i.op(), Op::Sge | Op::Sgei) {
                    op::F_ORD_GREATER_THAN_EQUAL
                } else {
                    op::F_ORD_LESS_THAN
                };
                each(self, &|t, c| {
                    let (a, b) = (t.read(s(0), d, c), t.read(s(1), d, c));
                    let r = t.fcmp(o, a, b);
                    let z = t.cu(0);
                    t.selk(r, f24::ONE, z)
                })
            }
            Op::Flr => each(self, &|t, c| {
                let a = t.read(s(0), d, c);
                t.flr(a)
            }),
            Op::Mov => each(self, &|t, c| t.read(s(0), d, c)),
            Op::Dp3 | Op::Dp4 | Op::Dph | Op::Dphi => {
                let (n, h) = match i.op() {
                    Op::Dp3 => (3, false),
                    Op::Dp4 => (4, false),
                    _ => (4, true),
                };
                let v = self.dot(s(0), s(1), d, n, h);
                [Some(v); 4]
            }
            Op::Dst | Op::Dsti => {
                let y = if d.writes(1) {
                    let (a, b) = (self.read(s(0), d, 1), self.read(s(1), d, 1));
                    Some(self.mul(a, b))
                } else {
                    None
                };
                [
                    Some(self.cu(f24::ONE)),
                    y,
                    d.writes(2).then(|| self.read(s(0), d, 2)),
                    d.writes(3).then(|| self.read(s(1), d, 3)),
                ]
            }
            Op::Ex2 | Op::Lg2 | Op::Rcp | Op::Rsq => {
                let x = self.read(s(0), d, 0);
                let v = match i.op() {
                    Op::Ex2 => self.ex2(x),
                    Op::Lg2 => self.lg2(x),
                    Op::Rcp => self.rcp(x),
                    _ => self.rsq(x),
                };
                [Some(v); 4]
            }
            Op::Litp => {
                let x = self.read(s(0), d, 0);
                let y = self.read(s(0), d, 1);
                let w = self.read(s(0), d, 3);
                let z = self.cu(0);
                let k = self.cu(LITP_LIMIT);
                let nk = self.cu(LITP_LIMIT | 1 << 31);
                let rx = self.max(x, z);
                let ry = self.min(y, k);
                let ry = self.max(ry, nk);
                let rw = self.max(w, z);
                let vals = [Some(rx), Some(ry), Some(z), Some(rw)];
                let fx = self.fcmp(op::F_ORD_GREATER_THAN_EQUAL, x, z);
                let fw = self.fcmp(op::F_ORD_GREATER_THAN_EQUAL, w, z);
                let fx = self.bool_u(fx);
                let fw = self.bool_u(fw);
                self.write(dst, d, vals);
                self.st(self.cmpx, fx);
                self.st(self.cmpy, fw);
                return Ok(());
            }
            o => return unsupported(format!("{o:?} as arithmetic")),
        };
        self.write(dst, d, vals);
        Ok(())
    }

    fn mova(&mut self, src: Operand, d: Desc) {
        for (c, var) in [(0, self.a0x), (1, self.a0y)] {
            if !d.writes(c) {
                continue;
            }
            let x = self.read(src, d, c);
            let fx = self.f(x);
            let lo = self.m.c_f32((-65536f32).to_bits());
            let hi = self.m.c_f32(65536f32.to_bits());
            let cl = self.ext(self.f32t, glsl::N_CLAMP, &[fx, lo, hi]);
            let it = self.m.t_i32();
            let i = self.m.emit(op::CONVERT_F_TO_S, it, &[cl]);
            let iu = self.m.emit(op::BITCAST, self.u32t, &[i]);
            let nan = self.is_nan(x);
            let v = self.selk(nan, 0, iu);
            self.st(var, v);
        }
    }

    fn cmp(&mut self, src: [Operand; 2], ops: [CmpOp; 2], d: Desc) {
        let mut flags = [0; 2];
        for c in 0..2 {
            let a = self.read(src[0], d, c);
            let b = self.read(src[1], d, c);
            let r = match ops[c] {
                CmpOp::Eq => self.fcmp(op::F_ORD_EQUAL, a, b),
                CmpOp::Ne => self.fcmp(op::F_UNORD_NOT_EQUAL, a, b),
                CmpOp::Lt => self.fcmp(op::F_ORD_LESS_THAN, a, b),
                CmpOp::Le => self.fcmp(op::F_ORD_LESS_THAN_EQUAL, a, b),
                CmpOp::Gt => self.fcmp(op::F_ORD_GREATER_THAN, a, b),
                CmpOp::Ge => self.fcmp(op::F_ORD_GREATER_THAN_EQUAL, a, b),
                CmpOp::Lg => self.fcmp(op::F_ORD_NOT_EQUAL, a, b),
                CmpOp::Or => {
                    let na = self.is_nan(a);
                    let nb = self.is_nan(b);
                    let n = self.m.emit(op::LOGICAL_OR, self.boolt, &[na, nb]);
                    self.not(n)
                }
            };
            flags[c] = self.bool_u(r);
        }
        self.st(self.cmpx, flags[0]);
        self.st(self.cmpy, flags[1]);
    }

    fn cond(&mut self, c: crate::isa::Cond) -> u32 {
        let x = self.ld(self.cmpx);
        let y = self.ld(self.cmpy);
        let a = self.bk(op::I_EQUAL, x, u32::from(c.refx));
        let b = self.bk(op::I_EQUAL, y, u32::from(c.refy));
        match c.op {
            CondOp::Or => self.m.emit(op::LOGICAL_OR, self.boolt, &[a, b]),
            CondOp::And => self.m.emit(op::LOGICAL_AND, self.boolt, &[a, b]),
            CondOp::X => a,
            CondOp::Y => b,
        }
    }

    fn push(&mut self, which: Which, cond: u32, vals: &[u32]) {
        let s = match which {
            Which::If => &self.ifs,
            Which::Call => &self.calls,
            Which::Loop => &self.loops,
        };
        let (head, count, depth, arrays) = (s.head, s.count, s.depth, s.arrays.clone());
        let h = self.ld(head);
        let n = self.ld(count);
        let h1 = self.uk(op::I_ADD, h, 1);
        let h1 = self.uk(op::BITWISE_AND, h1, depth - 1);
        for (k, &v) in vals.iter().enumerate() {
            let p = self.elem(arrays[k], h1);
            let old = self.ld(p);
            let nv = self.sel(cond, v, old);
            self.st(p, nv);
        }
        let hn = self.sel(cond, h1, h);
        self.st(head, hn);
        let n1 = self.uk(op::I_ADD, n, 1);
        let dk = self.cu(depth);
        let n1 = self.ext(self.u32t, glsl::U_MIN, &[n1, dk]);
        let nn = self.sel(cond, n1, n);
        self.st(count, nn);
    }

    /// Pops the top of a stack where `c` holds.
    fn pop_if(&mut self, head: u32, count: u32, depth: u32, h: u32, n: u32, c: u32) {
        let h1 = self.uk(op::I_SUB, h, 1);
        let h1 = self.uk(op::BITWISE_AND, h1, depth - 1);
        let hn = self.sel(c, h1, h);
        self.st(head, hn);
        let n1 = self.uk(op::I_SUB, n, 1);
        let nn = self.sel(c, n1, n);
        self.st(count, nn);
    }

    /// The stack checks after an instruction at `seq - 1` (3dbrew "Control
    /// Flow"): each stack sees `seq`; LOOP then IF then CALL win, then a
    /// jump (`jump`, when no stack popped), then `seq`. A taken call
    /// pushes `(call_end, seq)`.
    fn advance(&mut self, seq: u32, jump: Option<(u32, u32)>, call_end: Option<u32>) {
        let seqc = self.cu(seq);
        let (lh_v, ln_v, ld) = (self.loops.head, self.loops.count, self.loops.depth);
        let la = self.loops.arrays.clone();
        let lh = self.ld(lh_v);
        let ln = self.ld(ln_v);
        let pe = self.elem(la[0], lh);
        let lend = self.ld(pe);
        let ps = self.elem(la[1], lh);
        let lstart = self.ld(ps);
        let pc_ = self.elem(la[2], lh);
        let lcount = self.ld(pc_);
        let pi = self.elem(la[3], lh);
        let linc = self.ld(pi);
        let nz = self.bk(op::U_GREATER_THAN, ln, 0);
        let at = self.b2(op::I_EQUAL, lend, seqc);
        let lm = self.m.emit(op::LOGICAL_AND, self.boolt, &[nz, at]);
        let al = self.ld(self.al);
        let al2 = self.u2(op::I_ADD, al, linc);
        let al2 = self.uk(op::BITWISE_AND, al2, 0xff);
        let aln = self.sel(lm, al2, al);
        self.st(self.al, aln);
        let last = self.bk(op::I_EQUAL, lcount, 0);
        let exit = self.m.emit(op::LOGICAL_AND, self.boolt, &[lm, last]);
        let nl = self.not(last);
        let again = self.m.emit(op::LOGICAL_AND, self.boolt, &[lm, nl]);
        let c1 = self.uk(op::I_SUB, lcount, 1);
        let cn = self.sel(again, c1, lcount);
        self.st(pc_, cn);
        self.pop_if(lh_v, ln_v, ld, lh, ln, exit);
        let lcopy = self.sel(exit, seqc, lstart);

        let (ih_v, in_v, idp) = (self.ifs.head, self.ifs.count, self.ifs.depth);
        let ia = self.ifs.arrays.clone();
        let ih = self.ld(ih_v);
        let inn = self.ld(in_v);
        let pe = self.elem(ia[0], ih);
        let iend = self.ld(pe);
        let pg = self.elem(ia[1], ih);
        let icopy = self.ld(pg);
        let nz = self.bk(op::U_GREATER_THAN, inn, 0);
        let at = self.b2(op::I_EQUAL, iend, seqc);
        let im = self.m.emit(op::LOGICAL_AND, self.boolt, &[nz, at]);
        self.pop_if(ih_v, in_v, idp, ih, inn, im);

        let (ch_v, cn_v, cdp) = (self.calls.head, self.calls.count, self.calls.depth);
        let ca = self.calls.arrays.clone();
        let mut ccopy = seqc;
        let mut cpop = self.m.c_bool(false);
        let mut live = self.m.c_bool(true);
        for k in 0..cdp {
            let ch = self.ld(ch_v);
            let cnn = self.ld(cn_v);
            let pe = self.elem(ca[0], ch);
            let cend = self.ld(pe);
            let pr = self.elem(ca[1], ch);
            let cret = self.ld(pr);
            let nz = self.bk(op::U_GREATER_THAN, cnn, 0);
            let at = self.b2(op::I_EQUAL, cend, ccopy);
            let m = self.m.emit(op::LOGICAL_AND, self.boolt, &[nz, at]);
            let m = self.m.emit(op::LOGICAL_AND, self.boolt, &[m, live]);
            self.pop_if(ch_v, cn_v, cdp, ch, cnn, m);
            if k + 1 < cdp {
                ccopy = self.sel(m, cret, ccopy);
            }
            cpop = self.m.emit(op::LOGICAL_OR, self.boolt, &[cpop, m]);
            live = m;
        }
        let p1 = self.m.emit(op::LOGICAL_OR, self.boolt, &[lm, im]);
        let popped = self.m.emit(op::LOGICAL_OR, self.boolt, &[p1, cpop]);
        let mut next = seqc;
        if let Some((c, target)) = jump {
            let np = self.not(popped);
            let take = self.m.emit(op::LOGICAL_AND, self.boolt, &[c, np]);
            next = self.selk(take, target, next);
            if let Some(end) = call_end {
                let e = self.cu(end);
                self.push(Which::Call, take, &[e, seqc]);
            }
        }
        let next = self.sel(cpop, ccopy, next);
        let next = self.sel(im, icopy, next);
        let next = self.sel(lm, lcopy, next);
        self.st(self.pc, next);
    }

    fn stop(&mut self, how: u32) {
        let z = self.cu(0);
        self.st(self.running, z);
        let h = self.cu(how);
        self.st(self.ended, h);
    }

    fn flow(&mut self, p: &Program, pc: u32, i: &Inst) -> Result<(), Error> {
        let seq = pc + 1;
        match (i.op(), i.kind) {
            (Op::End, _) => self.stop(1),
            (Op::Break, _) => {
                let t = self.m.c_bool(true);
                self.brk(t, seq);
            }
            (Op::Breakc, Kind::Flow { cond, .. }) => {
                let c = self.cond(cond);
                self.brk(c, seq);
            }
            (Op::Call | Op::Callc, Kind::Flow { dst, num, cond }) => {
                let c = if i.op() == Op::Call {
                    self.m.c_bool(true)
                } else {
                    self.cond(cond)
                };
                self.advance(seq, Some((c, dst)), Some(dst + num));
            }
            (Op::Callu, Kind::Bool { dst, num, b }) => {
                let c = self.bool_uniform(b);
                self.advance(seq, Some((c, dst)), Some(dst + num));
            }
            (Op::Ifc | Op::Ifu, Kind::Flow { dst, num, .. } | Kind::Bool { dst, num, .. }) => {
                let c = match i.kind {
                    Kind::Flow { cond, .. } => self.cond(cond),
                    Kind::Bool { b, .. } => self.bool_uniform(b),
                    _ => unreachable!(),
                };
                let (e, g) = (self.cu(dst), self.cu(dst + num));
                self.push(Which::If, c, &[e, g]);
                let nc = self.not(c);
                self.advance(seq, Some((nc, dst)), None);
            }
            (Op::Jmpc, Kind::Flow { dst, cond, .. }) => {
                let c = self.cond(cond);
                self.advance(seq, Some((c, dst)), None);
            }
            (Op::Jmpu, Kind::Bool { dst, num, b }) => {
                let c = self.bool_uniform(b);
                let c = if num & 1 != 0 { self.not(c) } else { c };
                self.advance(seq, Some((c, dst)), None);
            }
            (Op::Loop, Kind::Loop { dst, i: n }) => {
                let x = self.int_uniform(n, 0);
                let y = self.int_uniform(n, 1);
                let z = self.int_uniform(n, 2);
                self.st(self.al, y);
                let yes = self.m.c_bool(true);
                let (e, s) = (self.cu(dst + 1), self.cu(seq));
                self.push(Which::Loop, yes, &[e, s, x, z]);
                self.advance(seq, None, None);
            }
            (Op::Emit | Op::Setemit, _) if !matches!(self.o.form, Form::Kat | Form::Geometry) => {
                self.stop(4);
            }
            (Op::Emit, _) => {
                self.emit();
                self.advance(seq, None, None);
            }
            (Op::Setemit, Kind::Setemit { vtx, prim, winding }) => {
                self.setemit(vtx, prim, winding);
                self.advance(seq, None, None);
            }
            _ => {
                let d = p.desc(i);
                match i.kind {
                    Kind::Arith { .. } => self.arith(i, d)?,
                    Kind::Mova { src, .. } => self.mova(src, d),
                    Kind::Cmp { src, x, y, .. } => self.cmp(src, [x, y], d),
                    Kind::Plain => {}
                    _ => return unsupported(format!("{} at {pc}", i.opcode.name)),
                }
                self.advance(seq, None, None);
            }
        }
        Ok(())
    }

    /// BREAK where `c` holds: the loop entry is popped and the program
    /// continues after the loop; with an empty loop stack the hardware
    /// hangs and relift ends the invocation. Otherwise [`Tx::advance`].
    fn brk(&mut self, c: u32, seq: u32) {
        let (lh_v, ln_v, ld) = (self.loops.head, self.loops.count, self.loops.depth);
        let la0 = self.loops.arrays[0];
        let lh = self.ld(lh_v);
        let ln = self.ld(ln_v);
        let pe = self.elem(la0, lh);
        let lend = self.ld(pe);
        let empty = self.bk(op::I_EQUAL, ln, 0);
        let hang = self.m.emit(op::LOGICAL_AND, self.boolt, &[c, empty]);
        let ne = self.not(empty);
        let take = self.m.emit(op::LOGICAL_AND, self.boolt, &[c, ne]);
        self.pop_if(lh_v, ln_v, ld, lh, ln, take);
        self.advance(seq, None, None);
        let after = self.ld(self.pc);
        let next = self.sel(take, lend, after);
        self.st(self.pc, next);
        let run = self.ld(self.running);
        let z = self.cu(0);
        let rn = self.sel(hang, z, run);
        self.st(self.running, rn);
        let e = self.ld(self.ended);
        let e = self.selk(hang, 3, e);
        self.st(self.ended, e);
    }
}

/// The block starts of `p`: the entry point, every flow target, every
/// address a stack can return to or be checked at, and every instruction
/// after a flow instruction.
fn leaders(insts: &[Inst], main: u32) -> BTreeSet<u32> {
    let mut l = BTreeSet::new();
    l.insert(main);
    for (pc, i) in insts.iter().enumerate() {
        let pc = pc as u32;
        let mut is_flow = true;
        match i.kind {
            Kind::Flow { dst, num, .. } | Kind::Bool { dst, num, .. } => {
                l.insert(dst);
                l.insert(dst + num);
            }
            Kind::Loop { dst, .. } => {
                l.insert(dst + 1);
            }
            _ => is_flow = matches!(i.op(), Op::End | Op::Break | Op::Emit | Op::Setemit),
        }
        if is_flow {
            l.insert(pc + 1);
        }
    }
    let n = insts.len() as u32;
    l.retain(|&x| x < n);
    l
}

fn is_flow(i: &Inst) -> bool {
    matches!(
        i.kind,
        Kind::Flow { .. } | Kind::Bool { .. } | Kind::Loop { .. } | Kind::Setemit { .. }
    ) || matches!(i.op(), Op::End | Op::Break | Op::Emit)
}

/// Translates `p` to a SPIR-V module whose entry point is `main`.
pub fn translate(p: &Program, o: &Options) -> Result<Vec<u32>, Error> {
    translate_with_clip(p, o, None)
}

pub(crate) fn translate_with_clip(
    p: &Program,
    o: &Options,
    clip_plane: Option<[u32; 4]>,
) -> Result<Vec<u32>, Error> {
    let insts = p.decode_all().map_err(Error::Decode)?;
    let mut t = Tx::new(o);
    t.clip_plane = clip_plane;
    let void = t.m.t_void();
    let fnt = t.m.t_fn(void);
    t.main_fn = t.m.id();
    let entry = t.m.id();
    t.m.emit_void(op::FUNCTION, &[void, t.main_fn, 0, fnt]);
    t.m.emit_void(op::LABEL, &[entry]);
    let splice_at = t.m.body.len();
    let mut used_inputs: BTreeSet<u32> = (0..16).filter(|r| o.input_mask >> r & 1 != 0).collect();
    for i in &insts {
        let ops: Vec<Operand> = match i.kind {
            Kind::Arith { src, .. } => src.iter().flatten().copied().collect(),
            Kind::Mova { src, .. } => vec![src],
            Kind::Cmp { src, .. } => src.to_vec(),
            _ => Vec::new(),
        };
        for s in ops {
            if let Src::Input(n) = s.reg {
                used_inputs.insert(u32::from(n));
            }
        }
    }
    let mut index = 0;
    if matches!(o.form, Form::VertexCompute | Form::Geometry) {
        index = t.invocation_index();
        let count = if o.form == Form::Geometry {
            let z = t.cu(0);
            t.sb_load(GATHER_BINDING, z)
        } else {
            let words = t.sb_len(IN_BINDING);
            t.uk(op::U_DIV, words, VERTEX_WORDS)
        };
        let inb = t.b2(op::U_LESS_THAN, index, count);
        let (ret, go) = (t.m.id(), t.m.id());
        t.m.emit_void(op::SELECTION_MERGE, &[go, 0]);
        t.m.emit_void(op::BRANCH_CONDITIONAL, &[inb, go, ret]);
        t.m.emit_void(op::LABEL, &[ret]);
        t.m.emit_void(op::RETURN, &[]);
        t.m.emit_void(op::LABEL, &[go]);
        t.st(t.invocation, index);
    }
    if o.form == Form::Geometry {
        gather(&mut t, index);
    }
    let mut inputs: BTreeMap<u32, u32> = BTreeMap::new();
    for &r in &used_inputs {
        if o.form == Form::Vertex {
            let v4 = t.m.t_vec(t.f32t, 4);
            let pt = t.m.t_ptr(STORAGE_INPUT, v4);
            let v = t.m.global(pt, STORAGE_INPUT);
            t.m.deco(v, DECO_LOCATION, &[r]);
            t.interface.push(v);
            inputs.insert(r, v);
        }
        for c in 0..4 {
            let bits = if o.form == Form::Kat {
                let i = t.cu(r);
                let p = t.buf_ptr(i, c);
                t.ld(p)
            } else if o.form == Form::VertexCompute {
                let at = t.uk(op::I_MUL, index, VERTEX_WORDS);
                let at = t.uk(op::I_ADD, at, 4 * r + c);
                t.sb_load(IN_BINDING, at)
            } else if o.form == Form::Geometry {
                let at = t.cu(4 * r + c);
                let p = t.gin_ptr(at);
                t.ld(p)
            } else {
                let pt = t.m.t_ptr(STORAGE_INPUT, t.f32t);
                let cc = t.cu(c);
                let p = t.m.emit(op::ACCESS_CHAIN, pt, &[inputs[&r], cc]);
                let f = t.m.emit(op::LOAD, t.f32t, &[p]);
                t.u(f)
            };
            let q = t.round0(bits);
            let var = t.reg(r, c);
            t.st(var, q);
        }
    }
    let starts = leaders(&insts, o.main);
    let header = t.m.id();
    let body = t.m.id();
    let cont = t.m.id();
    let merge = t.m.id();
    let sw_merge = t.m.id();
    let dflt = t.m.id();
    t.m.emit_void(op::BRANCH, &[header]);
    t.m.emit_void(op::LABEL, &[header]);
    t.m.emit_void(op::LOOP_MERGE, &[merge, cont, 0]);
    t.m.emit_void(op::BRANCH, &[body]);
    t.m.emit_void(op::LABEL, &[body]);
    let s = t.ld(t.steps);
    let s1 = t.uk(op::I_ADD, s, 1);
    t.st(t.steps, s1);
    let pcv = t.ld(t.pc);
    let labels: Vec<(u32, u32)> = starts.iter().map(|&k| (k, t.m.id())).collect();
    t.m.emit_void(op::SELECTION_MERGE, &[sw_merge, 0]);
    let mut sw = vec![pcv, dflt];
    for &(k, l) in &labels {
        sw.extend([k, l]);
    }
    t.m.emit_void(op::SWITCH, &sw);
    for &(k, l) in &labels {
        t.m.emit_void(op::LABEL, &[l]);
        let mut pc = k;
        loop {
            let i = insts[pc as usize];
            let flow = is_flow(&i);
            let next_leader = starts.contains(&(pc + 1)) || pc + 1 >= insts.len() as u32;
            if flow || next_leader {
                t.flow(p, pc, &i)?;
                break;
            }
            let d = p.desc(&i);
            match i.kind {
                Kind::Arith { .. } => t.arith(&i, d)?,
                Kind::Mova { src, .. } => t.mova(src, d),
                Kind::Cmp { src, x, y, .. } => t.cmp(src, [x, y], d),
                _ => {}
            }
            pc += 1;
        }
        t.m.emit_void(op::BRANCH, &[sw_merge]);
    }
    t.m.emit_void(op::LABEL, &[dflt]);
    t.stop(2);
    t.m.emit_void(op::BRANCH, &[sw_merge]);
    t.m.emit_void(op::LABEL, &[sw_merge]);
    t.m.emit_void(op::BRANCH, &[cont]);
    t.m.emit_void(op::LABEL, &[cont]);
    let run = t.ld(t.running);
    let st = t.ld(t.steps);
    let r = t.bk(op::I_NOT_EQUAL, run, 0);
    let lim = t.bk(op::U_LESS_THAN, st, o.max_steps);
    let go = t.m.emit(op::LOGICAL_AND, t.boolt, &[r, lim]);
    t.m.emit_void(op::BRANCH_CONDITIONAL, &[go, header, merge]);
    t.m.emit_void(op::LABEL, &[merge]);
    if o.form == Form::Kat {
        for r in 0..16 {
            for c in 0..4 {
                let vo = t.reg(32 + r, c);
                let v = t.ld(vo);
                t.kat_store(KAT_OUTPUTS + r, c, v);
                let vr = t.reg(16 + r, c);
                let v = t.ld(vr);
                t.kat_store(KAT_TEMPS + r, c, v);
            }
        }
        for (c, var) in [t.cmpx, t.cmpy, t.a0x, t.a0y].into_iter().enumerate() {
            let v = t.ld(var);
            t.kat_store(KAT_STATE, c as u32, v);
        }
        for (c, var) in [t.al, t.steps, t.ended, t.prims].into_iter().enumerate() {
            let v = t.ld(var);
            t.kat_store(KAT_STATE + 1, c as u32, v);
        }
    } else if o.form == Form::VertexCompute {
        for r in 0..16 {
            for c in 0..4 {
                let vo = t.reg(32 + r, c);
                let v = t.ld(vo);
                let at = t.uk(op::I_MUL, index, RECORD_WORDS);
                let at = t.uk(op::I_ADD, at, 4 * r + c);
                t.sb_store(OUT_BINDING, at, v);
            }
        }
    } else if o.form == Form::Vertex {
        outputs(&mut t)?;
    } else if o.form == Form::Geometry {
        counted(&mut t, index);
    }
    t.m.emit_void(op::RETURN, &[]);
    t.m.emit_void(op::FUNCTION_END, &[]);
    Ok(finish(t, splice_at))
}

/// The word of the gather table holding invocation `index`'s place.
fn place_word(t: &mut Tx<'_>, index: u32) -> u32 {
    let z = t.cu(0);
    let n = t.sb_load(GATHER_BINDING, z);
    let at = t.u2(op::I_ADD, n, index);
    t.uk(op::I_ADD, at, 2)
}

/// A counting pass's end: the primitives invocation `index` emitted at
/// its place word.
fn counted(t: &mut Tx<'_>, index: u32) {
    let one = t.cu(1);
    let pass = t.sb_load(GATHER_BINDING, one);
    let counting = t.bk(op::I_EQUAL, pass, COUNT_PASS);
    t.when(counting, &mut |t| {
        let at = place_word(t, index);
        let n = t.ld(t.prims);
        let end = t.ld(t.ended);
        let complete = t.bk(op::I_EQUAL, end, 1);
        let exhausted = t.bk(op::I_EQUAL, end, 0);
        let aborted = t.cu(u32::MAX);
        let error = t.selk(exhausted, u32::MAX - 1, aborted);
        let count = t.sel(complete, n, error);
        t.sb_store(GATHER_BINDING, at, count);
    });
}

/// The geometry form's inputs: the place and the limit (0 unless a
/// placing pass), the uniforms, then the gather table's entries for
/// invocation `index`.
fn gather(t: &mut Tx<'_>, index: u32) {
    let one = t.cu(1);
    let pass = t.sb_load(GATHER_BINDING, one);
    let placing = t.bk(op::I_EQUAL, pass, PLACED_PASS);
    let at = place_word(t, index);
    let place = t.sb_load(GATHER_BINDING, at);
    let z = t.cu(0);
    let n = t.sb_load(GATHER_BINDING, z);
    let lw = t.uk(op::I_ADD, n, 1);
    let lw = t.u2(op::I_ADD, lw, n);
    let lw = t.uk(op::I_ADD, lw, 1);
    let limit = t.sb_load(GATHER_BINDING, lw);
    let none = t.cu(0);
    let cap = t.sel(placing, limit, none);
    t.st(t.capacity, cap);
    t.st(t.base, place);
    for n in 0..96 {
        for c in 0..4 {
            let v = t.uniform_k(n, c);
            let at = t.cu(4 * (16 + n) + c);
            let p = t.gin_ptr(at);
            t.st(p, v);
        }
    }
    let slot = t.uk(op::I_ADD, index, 2);
    let off = t.sb_load(GATHER_BINDING, slot);
    let n = t.sb_load(GATHER_BINDING, off);
    t.repeat(n, &mut |t, i| {
        let at = t.uk(op::SHIFT_LEFT_LOGICAL, i, 1);
        let at = t.u2(op::I_ADD, at, off);
        let at1 = t.uk(op::I_ADD, at, 1);
        let at2 = t.uk(op::I_ADD, at, 2);
        let target = t.sb_load(GATHER_BINDING, at1);
        let last = t.cu(16 + 95);
        let target = t.ext(t.u32t, glsl::U_MIN, &[target, last]);
        let src = t.sb_load(GATHER_BINDING, at2);
        let hi = t.uk(op::SHIFT_RIGHT_LOGICAL, src, 31);
        let konst = t.bk(op::I_EQUAL, hi, 1);
        let value = t.uk(op::BITWISE_AND, src, 0x7fff_ffff);
        let f = t.m.emit(op::CONVERT_U_TO_F, t.f32t, &[value]);
        let kbits = t.u(f);
        let z = t.cu(0);
        let rec = t.sel(konst, z, src);
        let rec = t.uk(op::SHIFT_LEFT_LOGICAL, rec, 2);
        let dst = t.uk(op::SHIFT_LEFT_LOGICAL, target, 2);
        for c in 0..4 {
            let ra = t.uk(op::I_ADD, rec, c);
            let rv = t.sb_load(IN_BINDING, ra);
            let v = t.sel(konst, kbits, rv);
            let da = t.uk(op::I_ADD, dst, c);
            let p = t.gin_ptr(da);
            t.st(p, v);
        }
    });
}

/// The vertex form's outputs: Position from the position entry, every
/// other semantic at its location, components in mask order.
fn outputs(t: &mut Tx<'_>) -> Result<(), Error> {
    let mut vars: BTreeMap<(bool, u32), (u32, u32)> = BTreeMap::new();
    for out in t.o.outputs.clone() {
        let (key, builtin) = match out.semantic {
            Semantic::Position => ((true, 0), true),
            Semantic::Dummy => ((false, DUMMY_LOCATION + u32::from(out.reg)), false),
            Semantic::Other(n) => return unsupported(format!("output type {n}")),
            s => ((false, u32::from(s.raw())), false),
        };
        let entry = match vars.get(&key) {
            Some(&e) => e,
            None => {
                let v4 = t.m.t_vec(t.f32t, 4);
                let pt = t.m.t_ptr(STORAGE_OUTPUT, v4);
                let v = t.m.global(pt, STORAGE_OUTPUT);
                if builtin {
                    t.m.deco(v, DECO_BUILTIN, &[BUILTIN_POSITION]);
                } else {
                    t.m.deco(v, DECO_LOCATION, &[key.1]);
                }
                t.interface.push(v);
                let z = t.m.c_f32(0);
                for c in 0..4 {
                    let pf = t.m.t_ptr(STORAGE_OUTPUT, t.f32t);
                    let cc = t.cu(c);
                    let p = t.m.emit(op::ACCESS_CHAIN, pf, &[v, cc]);
                    t.m.emit_void(op::STORE, &[p, z]);
                }
                (v, 0)
            }
        };
        let (v, mut next) = entry;
        for c in 0..4u32 {
            if out.mask >> c & 1 == 0 || next >= 4 {
                continue;
            }
            let rv = t.reg(32 + u32::from(out.reg & 15), c);
            let bits = t.ld(rv);
            let f = t.f(bits);
            let pf = t.m.t_ptr(STORAGE_OUTPUT, t.f32t);
            let cc = t.cu(next);
            let p = t.m.emit(op::ACCESS_CHAIN, pf, &[v, cc]);
            t.m.emit_void(op::STORE, &[p, f]);
            next += 1;
        }
        vars.insert(key, (v, next));
    }
    if let Some(&(pos, _)) = vars.get(&(true, 0)) {
        if let Some(plane) = t.clip_plane {
            clip_distance(t, pos, plane);
        }
        depth_map(t, pos);
    }
    Ok(())
}

fn clip_distance(t: &mut Tx<'_>, pos: u32, plane: [u32; 4]) {
    const CLIP_DISTANCE: u32 = 3;
    const CAP_CLIP_DISTANCE: u32 = 32;
    t.m.caps.extend([0x0002_0011, CAP_CLIP_DISTANCE]);
    let len = t.cu(1);
    let ary = t.m.t_array_of(t.f32t, len);
    let pt = t.m.t_ptr(STORAGE_OUTPUT, ary);
    let output = t.m.global(pt, STORAGE_OUTPUT);
    t.m.deco(output, DECO_BUILTIN, &[CLIP_DISTANCE]);
    t.interface.push(output);
    let pf = t.m.t_ptr(STORAGE_OUTPUT, t.f32t);
    let [a, b, c] = std::array::from_fn(|i| {
        let index = t.cu(i as u32);
        let src = t.m.emit(op::ACCESS_CHAIN, pf, &[pos, index]);
        let value = t.m.emit(op::LOAD, t.f32t, &[src]);
        let coefficient = t.m.c_f32(plane[i]);
        t.fop(op::F_MUL, value, coefficient)
    });
    let d = t.m.c_f32(plane[3]);
    let ab = t.fop(op::F_ADD, a, b);
    let abc = t.fop(op::F_ADD, ab, c);
    let distance = t.fop(op::F_ADD, abc, d);
    let index = t.cu(0);
    let dst = t.m.emit(op::ACCESS_CHAIN, pf, &[output, index]);
    t.m.emit_void(op::STORE, &[dst, distance]);
}

/// Rewrites `Position.z` by the depth map in [`UNIFORM_DEPTH`].
fn depth_map(t: &mut Tx<'_>, pos: u32) {
    let pf = t.m.t_ptr(STORAGE_OUTPUT, t.f32t);
    let c2 = t.cu(2);
    let c3 = t.cu(3);
    let pz = t.m.emit(op::ACCESS_CHAIN, pf, &[pos, c2]);
    let pw = t.m.emit(op::ACCESS_CHAIN, pf, &[pos, c3]);
    let z = t.m.emit(op::LOAD, t.f32t, &[pz]);
    let w = t.m.emit(op::LOAD, t.f32t, &[pw]);
    let sb = t.uniform_k(UNIFORM_DEPTH, 0);
    let ob = t.uniform_k(UNIFORM_DEPTH, 1);
    let wb = t.uniform_k(UNIFORM_DEPTH, 2);
    let (s, o) = (t.f(sb), t.f(ob));
    let wbuf = t.bk(op::I_NOT_EQUAL, wb, 0);
    let one = t.m.c_f32(1.0f32.to_bits());
    let k = t.m.emit(op::SELECT, t.f32t, &[wbuf, w, one]);
    let zs = t.fop(op::F_MUL, z, s);
    let ow = t.fop(op::F_MUL, o, w);
    let mapped = t.fop(op::F_ADD, zs, ow);
    let r = t.fop(op::F_MUL, mapped, k);
    t.m.emit_void(op::STORE, &[pz, r]);
}

fn finish(mut t: Tx<'_>, splice_at: usize) -> Vec<u32> {
    let mut pro = std::mem::take(&mut t.prologue);
    for (v, z) in std::mem::take(&mut t.inits) {
        inst(&mut pro, op::STORE, &[v, z]);
    }
    t.m.body.splice(splice_at..splice_at, pro);
    let compute = t.o.form != Form::Vertex;
    let model = if compute { 5 } else { 0 };
    t.m.caps.extend([0x0002_0011, 1]);
    let mut imp = vec![t.glsl];
    imp.extend(str_words("GLSL.std.450"));
    inst(&mut t.m.head, op::EXT_INST_IMPORT, &imp);
    inst(&mut t.m.head, op::MEMORY_MODEL, &[0, 1]);
    let mut ep = vec![model, t.main_fn];
    ep.extend(str_words("main"));
    ep.extend(&t.interface);
    inst(&mut t.m.head, op::ENTRY_POINT, &ep);
    if compute {
        inst(
            &mut t.m.modes,
            op::EXECUTION_MODE,
            &[t.main_fn, 17, 1, 1, 1],
        );
    }
    t.m.finish()
}
