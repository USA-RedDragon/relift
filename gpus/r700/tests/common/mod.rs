//! Shared helpers: an encoder for R700 microcode (§10 field layouts), a
//! runner for KAT translations on the SPIR-V interpreter, and spirv-val.

#![allow(dead_code)]

use relift_gpu_r700::translate::{KAT_BINDING, Options, Stage};
use relift_gpu_r700::{decode, translate};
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
    pub fn words(&self) -> [u32; 2] {
        let s = &self.src;
        let w0 = s[0].sel
            | s[0].chan << 10
            | u32::from(s[0].neg) << 12
            | s[1].sel << 13
            | s[1].chan << 23
            | u32::from(s[1].neg) << 25
            | u32::from(self.last) << 31;
        let tail = self.dst << 21 | self.elem << 29 | u32::from(self.clamp) << 31;
        let w1 = if self.op3 {
            s[2].sel | s[2].chan << 10 | u32::from(s[2].neg) << 12 | self.inst << 13 | tail
        } else {
            u32::from(s[0].abs)
                | u32::from(s[1].abs) << 1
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
    /// A plain CF instruction (CF_INST).
    Plain(u32),
    /// EXP_DONE (or EXP when not last) of `gpr` to type/base.
    Exp {
        ty: u32,
        base: u32,
        gpr: u32,
        swizzle: u32,
        burst: u32,
    },
}

/// Lays out a program: CF instructions first, then the ALU clauses, as
/// the GX2 compiler does; the last CF instruction ends the program.
pub fn assemble(cf: &[Cf]) -> Vec<u32> {
    let mut clauses: Vec<u32> = Vec::new();
    let mut cfw: Vec<u32> = Vec::new();
    // Clause slots start after the CF program, rounded up to 2 slots.
    let start = (cf.len() as u32).div_ceil(2) * 2;
    for (i, c) in cf.iter().enumerate() {
        let eop = u32::from(i == cf.len() - 1);
        match c {
            Cf::Alu(groups) => {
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
                cfw.push((count - 1) << 18 | 8 << 26 | 1 << 31);
                assert_eq!(eop, 0, "an ALU clause cannot end the program");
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
    }
}

const IO: u64 = 0x10_0000;
const CFILE: u64 = 0x20_0000;
const KCACHE: u64 = 0x30_0000;
const FCONST: u64 = 0x40_0000;
const FBUF0: u64 = 0x50_0000;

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
}

/// Translates `words` in KAT form, validates it, runs it on the
/// interpreter and returns the KAT buffer's 128 elements.
pub fn run(words: &[u32], o: &Options, inp: &Inputs) -> Vec<[u32; 4]> {
    let p = decode(words).expect("decode");
    run_program(&p, o, inp)
}

/// [`run`] of a decoded program.
pub fn run_program(p: &relift_gpu_r700::Program, o: &Options, inp: &Inputs) -> Vec<[u32; 4]> {
    let p = p.clone();
    let spv = translate(&p, o).expect("translate");
    spirv_val(&spv);
    let m = Module::parse(&spv);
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
            ((0, 32), FBUF0),
        ]),
        arrays: HashMap::new(),
        images: HashMap::new(),
        log_stores: false,
        local_id: [0; 3],
        group_id: [0; 3],
        local_index: 0,
        subgroup_size: 1,
        fold_identity: false,
    };
    let mut r = Run::new(&m, &env, mem);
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
