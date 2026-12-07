//! Shared helpers: an encoder for R700 microcode (§10 field layouts), a
//! runner for KAT translations on the SPIR-V interpreter, and spirv-val.

#![allow(dead_code)]

use relift_gpu_r700::translate::{KAT_BINDING, Options, Stage};
use relift_gpu_r700::{FlowMode, FlowPath, decode, flow_path, translate_with};
use relift_gpu_spvi::{Denorm, Env, Memory, Module, Run};
use std::collections::HashMap;

pub const ONE: u32 = 0x3f80_0000;
pub const HALF: u32 = 0x3f00_0000;
pub const TWO: u32 = 0x4000_0000;
pub const INF: u32 = 0x7f80_0000;
pub const NINF: u32 = 0xff80_0000;
pub const NAN: u32 = 0x7fc0_0000;
pub const MAX: u32 = 0x7f7f_ffff;

/// ALU source selects (§10.2).
pub const LIT: u32 = 253;
pub const PV: u32 = 254;
pub const PS: u32 = 255;
pub const C0: u32 = 256;
pub const KC0: u32 = 128;

#[derive(Clone, Copy, Default)]
pub struct S {
    pub sel: u32,
    pub chan: u32,
    pub neg: bool,
    pub abs: bool,
}

pub fn r(gpr: u32, chan: u32) -> S {
    S {
        sel: gpr,
        chan,
        ..S::default()
    }
}

pub fn k(sel: u32, chan: u32) -> S {
    S {
        sel,
        chan,
        ..S::default()
    }
}

/// One ALU slot.
#[derive(Clone, Copy, Default)]
pub struct A {
    pub op3: bool,
    pub inst: u32,
    pub src: [S; 3],
    pub dst: u32,
    pub elem: u32,
    pub write: bool,
    pub omod: u32,
    pub clamp: bool,
    pub last: bool,
    /// PRED_SEL (0 off, 2 zero, 3 one), UPDATE_PRED, UPDATE_EXEC_MASK.
    pub pred_sel: u32,
    pub update_pred: bool,
    pub update_exec: bool,
    /// INDEX_MODE, SRC*_REL, DST_REL.
    pub index_mode: u32,
    pub src_rel: [bool; 3],
    pub dst_rel: bool,
}

pub fn op2(inst: u32, dst: u32, elem: u32, s0: S, s1: S) -> A {
    A {
        inst,
        src: [s0, s1, S::default()],
        dst,
        elem,
        write: true,
        ..A::default()
    }
}

pub fn op3(inst: u32, dst: u32, elem: u32, s0: S, s1: S, s2: S) -> A {
    A {
        op3: true,
        inst,
        src: [s0, s1, s2],
        dst,
        elem,
        write: true,
        ..A::default()
    }
}

impl A {
    pub fn last(mut self) -> A {
        self.last = true;
        self
    }
    pub fn nowrite(mut self) -> A {
        self.write = false;
        self
    }
    pub fn omod(mut self, o: u32) -> A {
        self.omod = o;
        self
    }
    pub fn clamp(mut self) -> A {
        self.clamp = true;
        self
    }
    /// Predicated on the predicate bit being `one` (PRED_SEL_ONE) or zero.
    pub fn pred(mut self, one: bool) -> A {
        self.pred_sel = if one { 3 } else { 2 };
        self
    }
    /// Sets UPDATE_PRED.
    pub fn upd_pred(mut self) -> A {
        self.update_pred = true;
        self
    }
    /// Sets UPDATE_EXEC_MASK.
    pub fn upd_exec(mut self) -> A {
        self.update_exec = true;
        self
    }
    /// Source `k` relative to the loop index (INDEX_LOOP).
    pub fn src_al(mut self, k: usize) -> A {
        self.index_mode = 4;
        self.src_rel[k] = true;
        self
    }
    /// The destination relative to the loop index (INDEX_LOOP).
    pub fn dst_al(mut self) -> A {
        self.index_mode = 4;
        self.dst_rel = true;
        self
    }
    pub fn words(&self) -> [u32; 2] {
        let s = &self.src;
        let r = self.src_rel;
        let w0 = s[0].sel
            | u32::from(r[0]) << 9
            | s[0].chan << 10
            | u32::from(s[0].neg) << 12
            | s[1].sel << 13
            | u32::from(r[1]) << 22
            | s[1].chan << 23
            | u32::from(s[1].neg) << 25
            | self.index_mode << 26
            | self.pred_sel << 29
            | u32::from(self.last) << 31;
        let tail = self.dst << 21
            | u32::from(self.dst_rel) << 28
            | self.elem << 29
            | u32::from(self.clamp) << 31;
        let w1 = if self.op3 {
            s[2].sel
                | u32::from(r[2]) << 9
                | s[2].chan << 10
                | u32::from(s[2].neg) << 12
                | self.inst << 13
                | tail
        } else {
            u32::from(s[0].abs)
                | u32::from(s[1].abs) << 1
                | u32::from(self.update_exec) << 2
                | u32::from(self.update_pred) << 3
                | u32::from(self.write) << 4
                | self.omod << 5
                | self.inst << 7
                | tail
        };
        [w0, w1]
    }
}

/// A CF program item.
pub enum Cf {
    /// An ALU clause: groups of slots (the last slot of each group is
    /// marked LAST here) plus each group's literal words.
    Alu(Vec<(Vec<A>, Vec<u32>)>),
    /// An ALU clause started by CF_ALU_INST `inst` (9 ALU_PUSH_BEFORE,
    /// 10 ALU_POP_AFTER, 11 ALU_POP2_AFTER, 13 ALU_CONTINUE, 14 ALU_BREAK).
    AluAs(u32, Vec<(Vec<A>, Vec<u32>)>),
    /// A plain CF instruction (CF_INST).
    Plain(u32),
    /// A CF_WORD[0,1] instruction with its fields (§10.1).
    Flow(F),
    /// EXP_DONE (or EXP when not last) of `gpr` to type/base.
    Exp {
        ty: u32,
        base: u32,
        gpr: u32,
        swizzle: u32,
        burst: u32,
    },
}

/// CF_WORD[0,1] fields of a flow-control instruction (§10.1).
#[derive(Clone, Copy, Default)]
pub struct F {
    pub inst: u32,
    pub addr: u32,
    pub pop: u32,
    /// COND: 0 ACTIVE, 1 FALSE, 2 BOOL, 3 NOT_BOOL.
    pub cond: u32,
    pub cf_const: u32,
    pub call_count: u32,
}

/// A flow-control instruction `inst` to `addr`.
pub fn fl(inst: u32, addr: u32) -> Cf {
    Cf::Flow(F {
        inst,
        addr,
        ..F::default()
    })
}

/// [`fl`] popping `pop` entries.
pub fn fl_pop(inst: u32, addr: u32, pop: u32) -> Cf {
    Cf::Flow(F {
        inst,
        addr,
        pop,
        ..F::default()
    })
}

/// Lays out a program: CF instructions first, then the ALU clauses, as
/// the GX2 compiler does; the last CF instruction ends the program.
pub fn assemble(cf: &[Cf]) -> Vec<u32> {
    assemble_eop(cf, cf.len() - 1)
}

/// [`assemble`] with END_OF_PROGRAM on CF instruction `eop` (subroutines
/// may follow it).
pub fn assemble_eop(cf: &[Cf], eop_at: usize) -> Vec<u32> {
    let mut clauses: Vec<u32> = Vec::new();
    let mut cfw: Vec<u32> = Vec::new();
    // Clause slots start after the CF program, rounded up to 2 slots.
    let start = (cf.len() as u32).div_ceil(2) * 2;
    for (i, c) in cf.iter().enumerate() {
        let eop = u32::from(i == eop_at);
        let (inst, groups) = match c {
            Cf::Alu(g) => (8, Some(g)),
            Cf::AluAs(inst, g) => (*inst, Some(g)),
            _ => (0, None),
        };
        if let Some(groups) = groups {
            let addr = start + clauses.len() as u32 / 2;
            let before = clauses.len();
            for (slots, lits) in groups {
                let n = slots.len();
                for (j, a) in slots.iter().enumerate() {
                    let mut a = *a;
                    a.last = j == n - 1;
                    clauses.extend(a.words());
                }
                clauses.extend(lits);
            }
            let count = (clauses.len() - before) as u32 / 2;
            cfw.push(addr);
            cfw.push((count - 1) << 18 | inst << 26 | 1 << 31);
            assert_eq!(eop, 0, "an ALU clause cannot end the program");
            continue;
        }
        match c {
            Cf::Alu(_) | Cf::AluAs(..) => unreachable!(),
            Cf::Flow(f) => {
                cfw.push(f.addr);
                cfw.push(
                    f.pop
                        | f.cf_const << 3
                        | f.cond << 8
                        | f.call_count << 13
                        | eop << 21
                        | f.inst << 23
                        | 1 << 31,
                );
            }
            Cf::Plain(inst) => {
                cfw.push(0);
                cfw.push(inst << 23 | eop << 21 | 1 << 31);
            }
            Cf::Exp {
                ty,
                base,
                gpr,
                swizzle,
                burst,
            } => {
                cfw.push(base | ty << 13 | gpr << 15);
                let inst = if eop == 1 { 40 } else { 39 };
                cfw.push(swizzle | burst << 17 | eop << 21 | inst << 23 | 1 << 31);
            }
        }
    }
    while cfw.len() < 2 * start as usize {
        cfw.extend([0, 0]);
    }
    cfw.extend(clauses);
    cfw
}

pub const XYZW: u32 = 0x688;

pub fn kat_options(stage: Stage) -> Options {
    Options {
        stage,
        num_gprs: 16,
        clause_temps: 4,
        vtx_semantics: Vec::new(),
        param_semantics: (0..40).collect(),
        ps_inputs: Vec::new(),
        kat: true,
        fetch: None,
        set: 0,
        locations: None,
        color_exports: Default::default(),
        raw_exports: None,
    }
}

const IO: u64 = 0x10_0000;
const CFILE: u64 = 0x20_0000;
const KCACHE: u64 = 0x30_0000;
const FCONST: u64 = 0x40_0000;
const FBUF0: u64 = 0x50_0000;
const FLOW: u64 = 0x60_0000;

/// The KAT buffer and constant memory a run starts from.
#[derive(Clone, Default)]
pub struct Inputs {
    /// (element, 4 words) of the KAT buffer's input half.
    pub io: Vec<(u32, [u32; 4])>,
    pub cfile: Vec<(u32, [u32; 4])>,
    /// kcache bank 0 constants.
    pub kc0: Vec<(u32, [u32; 4])>,
    /// Fetch constants (elements of binding 30).
    pub fetch_consts: Vec<(u32, [u32; 4])>,
    /// Bytes of fetch buffer slot 0 (binding 32).
    pub fetch0: Vec<u8>,
    /// Flow constants (elements of binding 31).
    pub flow: Vec<(u32, [u32; 4])>,
}

/// Translates `words` in KAT form, validates it, runs it on the
/// interpreter and returns the KAT buffer's 128 elements.
pub fn run(words: &[u32], o: &Options, inp: &Inputs) -> Vec<[u32; 4]> {
    let p = decode(words).expect("decode");
    run_program(&p, o, inp)
}

/// [`run`] of a decoded program. A program the translator lowers to
/// structured flow control is also run through the dispatch loop, and the
/// two must give the same KAT buffer. With `RELIFT_R700_PATHS=1` each
/// program's path and a hash of its CF words go to stderr as `r700-path`
/// lines (run the tests with `--nocapture` to see them).
pub fn run_program(p: &relift_gpu_r700::Program, o: &Options, inp: &Inputs) -> Vec<[u32; 4]> {
    let path = flow_path(p);
    record_path(p, path);
    let out = run_mode(p, o, inp, FlowMode::Auto);
    if path == FlowPath::Structured {
        assert!(
            !has_switch(&translate_with(p, o, FlowMode::Auto).unwrap()),
            "a structured module has no dispatch switch"
        );
        let d = run_mode(p, o, inp, FlowMode::Dispatch);
        assert_eq!(out, d, "structured and dispatch forms differ");
    }
    out
}

/// Whether a SPIR-V module holds an OpSwitch (the dispatch loop's).
pub fn has_switch(spv: &[u32]) -> bool {
    let mut i = 5;
    while i < spv.len() {
        let (n, op) = ((spv[i] >> 16) as usize, spv[i] & 0xffff);
        if op == 251 {
            return true;
        }
        i += n.max(1);
    }
    false
}

/// Prints `path` and a hash of `p`'s CF words when `RELIFT_R700_PATHS` is
/// set.
pub fn record_path(p: &relift_gpu_r700::Program, path: FlowPath) {
    if std::env::var_os("RELIFT_R700_PATHS").is_none() {
        return;
    }
    let mut h: u64 = 0xcbf2_9ce4_8422_2325;
    for c in &p.cf {
        for w in c.words {
            h = (h ^ u64::from(w)).wrapping_mul(0x100_0000_01b3);
        }
    }
    eprintln!("r700-path {path:?} {h:016x}");
}

/// [`run`] for many inputs: one translation (validated once), one run of
/// it per input.
pub fn run_batch(words: &[u32], o: &Options, inps: &[Inputs]) -> Vec<Vec<[u32; 4]>> {
    let p = decode(words).expect("decode");
    let spv = translate_with(&p, o, FlowMode::Auto).expect("translate");
    spirv_val(&spv);
    let m = Module::parse(&spv);
    inps.iter().map(|i| run_module(&m, i)).collect()
}

fn run_mode(
    p: &relift_gpu_r700::Program,
    o: &Options,
    inp: &Inputs,
    mode: FlowMode,
) -> Vec<[u32; 4]> {
    let spv = translate_with(p, o, mode).expect("translate");
    spirv_val(&spv);
    let m = Module::parse(&spv);
    run_module(&m, inp)
}

fn run_module(m: &Module, inp: &Inputs) -> Vec<[u32; 4]> {
    let mut io = vec![0u8; 128 * 16];
    for (e, v) in &inp.io {
        for (c, w) in v.iter().enumerate() {
            let a = 16 * *e as usize + 4 * c;
            io[a..a + 4].copy_from_slice(&w.to_le_bytes());
        }
    }
    let fill = |n: usize, xs: &[(u32, [u32; 4])]| {
        let mut b = vec![0u8; n * 16];
        for (e, v) in xs {
            for (c, w) in v.iter().enumerate() {
                let a = 16 * *e as usize + 4 * c;
                b[a..a + 4].copy_from_slice(&w.to_le_bytes());
            }
        }
        b
    };
    let mem = Memory {
        regions: vec![
            (IO, io),
            (CFILE, fill(256, &inp.cfile)),
            (KCACHE, fill(4096, &inp.kc0)),
            (FCONST, fill(34, &inp.fetch_consts)),
            (FLOW, fill(9, &inp.flow)),
            (FBUF0, {
                let mut b = inp.fetch0.clone();
                b.resize(b.len().div_ceil(4) * 4 + 4, 0);
                b
            }),
        ],
    };
    let env = Env {
        denorm: Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
        uniforms: HashMap::from([
            ((0, KAT_BINDING), IO),
            ((0, 0), CFILE),
            ((0, 1), KCACHE),
            ((0, 30), FCONST),
            ((0, 31), FLOW),
            ((0, 32), FBUF0),
        ]),
        arrays: HashMap::new(),
        io: HashMap::new(),
        images: HashMap::new(),
        log_stores: false,
        local_id: [0; 3],
        group_id: [0; 3],
        local_index: 0,
        subgroup_size: 1,
        fold_identity: false,
    };
    let mut r = Run::new(m, &env, mem);
    r.main();
    (0..128)
        .map(|e| {
            let mut v = [0u32; 4];
            for (c, w) in v.iter_mut().enumerate() {
                *w = r.mem.read(IO + 16 * e + 4 * c as u64, 4) as u32;
            }
            v
        })
        .collect()
}

/// Runs `spirv-val` on a module when the tool is installed; a module it
/// rejects fails the test.
pub fn spirv_val(words: &[u32]) {
    use std::io::Write;
    let Ok(mut child) = relift_proc::command("spirv-val")
        .args(["--target-env", "vulkan1.2", "-"])
        .stdin(std::process::Stdio::piped())
        .stdout(std::process::Stdio::piped())
        .stderr(std::process::Stdio::piped())
        .spawn()
    else {
        eprintln!("spirv-val not installed: modules not validated");
        return;
    };
    let bytes: Vec<u8> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
    child
        .stdin
        .take()
        .expect("stdin")
        .write_all(&bytes)
        .expect("write to spirv-val");
    let out = child.wait_with_output().expect("spirv-val");
    assert!(
        out.status.success(),
        "spirv-val: {}{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
}
