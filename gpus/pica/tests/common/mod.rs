//! Shared helpers: an encoder for PICA200 programs (3dbrew's field
//! layouts), a runner for the known-answer translation on the SPIR-V
//! interpreter, picasso and spirv-val.

#![allow(dead_code)]

use relift_gpu_pica::translate::{
    COUNT_PASS, GATHER_BINDING, IN_BINDING, KAT_BINDING, KAT_EMIT_CAP, KAT_EMITS, KAT_LEN,
    KAT_OUTPUTS, KAT_STATE, KAT_TEMPS, KAT_UNIFORMS, OUT_BINDING, Options, RECORD_WORDS,
    UNIFORM_BINDING, UNIFORM_LEN,
};
use relift_gpu_pica::{Program, translate};
use relift_gpu_spvi::{Denorm, Env, Memory, Module, Run};
use std::collections::HashMap;
use std::path::PathBuf;

pub const ONE: u32 = 0x3f80_0000;
pub const TWO: u32 = 0x4000_0000;
pub const HALF: u32 = 0x3f00_0000;
pub const INF: u32 = 0x7f80_0000;
pub const NINF: u32 = 0xff80_0000;
pub const NAN: u32 = 0x7fc0_0000;

pub fn fb(x: f32) -> u32 {
    x.to_bits()
}

/// A source operand: SRC-space register, index register, swizzle,
/// negation.
#[derive(Clone, Copy)]
pub struct S {
    pub raw: u32,
    pub idx: u32,
    pub sw: [u32; 4],
    pub neg: bool,
}

fn s(raw: u32) -> S {
    S {
        raw,
        idx: 0,
        sw: [0, 1, 2, 3],
        neg: false,
    }
}

pub fn v(n: u32) -> S {
    s(n)
}
pub fn r(n: u32) -> S {
    s(0x10 + n)
}
pub fn c(n: u32) -> S {
    s(0x20 + n)
}

impl S {
    /// A swizzle as picasso spells it (a short one repeats its last
    /// component).
    pub fn sw(mut self, t: &str) -> S {
        let mut last = 0;
        for (i, s) in self.sw.iter_mut().enumerate() {
            if let Some(ch) = t.chars().nth(i) {
                last = "xyzw".find(ch).expect("component") as u32;
            }
            *s = last;
        }
        self
    }
    pub fn neg(mut self) -> S {
        self.neg = !self.neg;
        self
    }
    /// Relative to a0.x (1), a0.y (2) or aL (3).
    pub fn idx(mut self, i: u32) -> S {
        self.idx = i;
        self
    }
    fn bits(self) -> u32 {
        let sel = self.sw[0] << 6 | self.sw[1] << 4 | self.sw[2] << 2 | self.sw[3];
        u32::from(self.neg) | sel << 1
    }
}

/// Destination registers.
pub fn o(n: u32) -> u32 {
    n
}
pub fn rd(n: u32) -> u32 {
    0x10 + n
}

pub fn mask(t: &str) -> u32 {
    t.chars()
        .map(|ch| 8 >> "xyzw".find(ch).expect("component"))
        .sum()
}

/// A program being assembled.
#[derive(Default, Clone)]
pub struct Asm {
    pub code: Vec<u32>,
    pub descs: Vec<u32>,
}

pub const ADD: u32 = 0x00;
pub const DP3: u32 = 0x01;
pub const DP4: u32 = 0x02;
pub const DPH: u32 = 0x03;
pub const DST: u32 = 0x04;
pub const EX2: u32 = 0x05;
pub const LG2: u32 = 0x06;
pub const LITP: u32 = 0x07;
pub const MUL: u32 = 0x08;
pub const SGE: u32 = 0x09;
pub const SLT: u32 = 0x0A;
pub const FLR: u32 = 0x0B;
pub const MAX: u32 = 0x0C;
pub const MIN: u32 = 0x0D;
pub const RCP: u32 = 0x0E;
pub const RSQ: u32 = 0x0F;
pub const MOVA: u32 = 0x12;
pub const MOV: u32 = 0x13;
pub const DPHI: u32 = 0x18;
pub const DSTI: u32 = 0x19;
pub const SGEI: u32 = 0x1A;
pub const SLTI: u32 = 0x1B;
pub const BREAK: u32 = 0x20;
pub const NOP: u32 = 0x21;
pub const END: u32 = 0x22;
pub const BREAKC: u32 = 0x23;
pub const CALL: u32 = 0x24;
pub const CALLC: u32 = 0x25;
pub const CALLU: u32 = 0x26;
pub const IFU: u32 = 0x27;
pub const IFC: u32 = 0x28;
pub const LOOP: u32 = 0x29;
pub const EMIT: u32 = 0x2A;
pub const SETEMIT: u32 = 0x2B;
pub const JMPC: u32 = 0x2C;
pub const JMPU: u32 = 0x2D;

/// A format 2 condition: CONDOP (0 OR, 1 AND, 2 X, 3 Y), REFX, REFY.
#[derive(Clone, Copy)]
pub struct Cond(pub u32, pub bool, pub bool);

pub const X: Cond = Cond(2, true, true);
pub const NX: Cond = Cond(2, false, false);
pub const Y: Cond = Cond(3, true, true);

impl Asm {
    pub fn pc(&self) -> u32 {
        self.code.len() as u32
    }

    fn desc(&mut self, d: u32) -> u32 {
        if let Some(i) = self.descs.iter().position(|&x| x == d) {
            return i as u32;
        }
        self.descs.push(d);
        self.descs.len() as u32 - 1
    }

    fn desc_of(&mut self, m: u32, a: S, b: Option<S>, cc: Option<S>) -> u32 {
        let d = m
            | a.bits() << 4
            | b.map_or(0, |b| b.bits() << 13)
            | cc.map_or(0, |cc| cc.bits() << 22);
        self.desc(d)
    }

    /// Format 1: `op dst.mask, a, b` (a wide, b narrow).
    pub fn f1(&mut self, op: u32, dst: u32, m: &str, a: S, b: S) -> &mut Self {
        let d = self.desc_of(mask(m), a, Some(b), None);
        self.code
            .push(op << 26 | d | b.raw << 7 | a.raw << 12 | a.idx << 19 | dst << 21);
        self
    }

    /// Format 1i: `op dst.mask, a, b` (a narrow, b wide).
    pub fn f1i(&mut self, op: u32, dst: u32, m: &str, a: S, b: S) -> &mut Self {
        let d = self.desc_of(mask(m), a, Some(b), None);
        self.code
            .push(op << 26 | d | b.raw << 7 | a.raw << 14 | b.idx << 19 | dst << 21);
        self
    }

    /// Format 1u: `op dst.mask, a`.
    pub fn f1u(&mut self, op: u32, dst: u32, m: &str, a: S) -> &mut Self {
        let d = self.desc_of(mask(m), a, None, None);
        self.code
            .push(op << 26 | d | a.raw << 12 | a.idx << 19 | dst << 21);
        self
    }

    /// MOVA `a0.<m>, a`.
    pub fn mova(&mut self, m: &str, a: S) -> &mut Self {
        self.f1u(MOVA, 0, m, a)
    }

    /// CMP `a, x, y, b`.
    pub fn cmp(&mut self, a: S, x: u32, y: u32, b: S) -> &mut Self {
        let d = self.desc_of(0, a, Some(b), None);
        self.code
            .push(0x2E << 26 | d | b.raw << 7 | a.raw << 12 | a.idx << 19 | y << 21 | x << 24);
        self
    }

    /// MAD `dst.m, a, b, cc` with b wide (format 5).
    pub fn mad(&mut self, dst: u32, m: &str, a: S, b: S, cc: S) -> &mut Self {
        let d = self.desc_of(mask(m), a, Some(b), Some(cc));
        assert!(d < 32, "MAD descriptor past 31");
        self.code.push(
            0x38 << 26 | d | cc.raw << 5 | b.raw << 10 | a.raw << 17 | b.idx << 22 | dst << 24,
        );
        self
    }

    /// MADI `dst.m, a, b, cc` with cc wide (format 5i).
    pub fn madi(&mut self, dst: u32, m: &str, a: S, b: S, cc: S) -> &mut Self {
        let d = self.desc_of(mask(m), a, Some(b), Some(cc));
        assert!(d < 32, "MADI descriptor past 31");
        self.code.push(
            0x30 << 26 | d | cc.raw << 5 | b.raw << 12 | a.raw << 17 | cc.idx << 22 | dst << 24,
        );
        self
    }

    pub fn plain(&mut self, op: u32) -> &mut Self {
        self.code.push(op << 26);
        self
    }

    /// Format 2.
    pub fn f2(&mut self, op: u32, cond: Cond, dst: u32, num: u32) -> &mut Self {
        self.code.push(
            op << 26
                | num
                | dst << 10
                | cond.0 << 22
                | u32::from(cond.2) << 24
                | u32::from(cond.1) << 25,
        );
        self
    }

    /// Format 3 (CALLU, IFU, JMPU, LOOP).
    pub fn f3(&mut self, op: u32, id: u32, dst: u32, num: u32) -> &mut Self {
        self.code.push(op << 26 | num | dst << 10 | id << 22);
        self
    }

    pub fn setemit(&mut self, vtx: u32, prim: bool, winding: bool) -> &mut Self {
        self.code
            .push(SETEMIT << 26 | u32::from(winding) << 22 | u32::from(prim) << 23 | vtx << 24);
        self
    }

    /// Replaces the DST/NUM fields of the word at `at`.
    pub fn patch(&mut self, at: u32, dst: u32, num: u32) -> &mut Self {
        let w = &mut self.code[at as usize];
        *w = *w & !0x3f_ffff | dst << 10 | num;
        self
    }

    pub fn program(&self) -> Program {
        Program::new(self.code.clone(), self.descs.clone())
    }
}

/// What a run starts from.
#[derive(Clone, Default)]
pub struct Inputs {
    pub v: Vec<(u32, [u32; 4])>,
    pub c: Vec<(u32, [u32; 4])>,
    pub i: Vec<(u32, [u32; 4])>,
    pub b: u32,
}

/// What a run leaves.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Out {
    pub o: Vec<[u32; 4]>,
    pub r: Vec<[u32; 4]>,
    pub cmp: (bool, bool),
    pub a0: (i32, i32),
    pub al: u32,
    pub steps: u32,
    /// 1 END, 2 pc outside the program, 3 BREAK on an empty loop stack,
    /// 0 step limit.
    pub ended: u32,
    /// Primitives EMIT made, and the o0 of each one's vertices (at most
    /// `KAT_EMIT_CAP`).
    pub prims: u32,
    pub tris: Vec<[[u32; 4]; 3]>,
}

const IO: u64 = 0x10_0000;

pub fn module(p: &Program, main: u32) -> Vec<u32> {
    let spv = translate(p, &Options::kat(main)).expect("translate");
    spirv_val(&spv);
    spv
}

/// Translates, validates and runs `a` from word 0.
pub fn run(a: &Asm, inp: &Inputs) -> Out {
    let spv = module(&a.program(), 0);
    let m = Module::parse(&spv);
    run_module(&m, inp)
}

/// One translation, one run per input.
pub fn run_batch(a: &Asm, inps: &[Inputs]) -> Vec<Out> {
    let spv = module(&a.program(), 0);
    let m = Module::parse(&spv);
    inps.iter().map(|i| run_module(&m, i)).collect()
}

pub fn run_module(m: &Module, inp: &Inputs) -> Out {
    let mut io = vec![0u8; KAT_LEN as usize * 16];
    let mut put = |e: u32, v: [u32; 4]| {
        for (k, w) in v.iter().enumerate() {
            let a = 16 * e as usize + 4 * k;
            io[a..a + 4].copy_from_slice(&w.to_le_bytes());
        }
    };
    for &(n, x) in &inp.v {
        put(n, x);
    }
    for &(n, x) in &inp.c {
        put(KAT_UNIFORMS + n, x);
    }
    for &(n, x) in &inp.i {
        put(KAT_UNIFORMS + 96 + n, x);
    }
    put(KAT_UNIFORMS + 100, [inp.b, 0, 0, 0]);
    let env = Env {
        denorm: Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
        uniforms: HashMap::from([((0, KAT_BINDING), IO)]),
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
    let mut run = Run::new(
        m,
        &env,
        Memory {
            regions: vec![(IO, io)],
        },
    );
    run.main();
    let mut rd = |e: u32| -> [u32; 4] {
        let mut v = [0u32; 4];
        for (k, w) in v.iter_mut().enumerate() {
            *w = run.mem.read(IO + 16 * u64::from(e) + 4 * k as u64, 4) as u32;
        }
        v
    };
    let st = rd(KAT_STATE);
    let st2 = rd(KAT_STATE + 1);
    Out {
        o: (0..16).map(|n| rd(KAT_OUTPUTS + n)).collect(),
        r: (0..16).map(|n| rd(KAT_TEMPS + n)).collect(),
        cmp: (st[0] != 0, st[1] != 0),
        a0: (st[2] as i32, st[3] as i32),
        al: st2[0],
        steps: st2[1],
        ended: st2[2],
        prims: st2[3],
        tris: (0..st2[3].min(KAT_EMIT_CAP))
            .map(|t| std::array::from_fn(|k| rd(KAT_EMITS + 3 * t + k as u32)))
            .collect(),
    }
}

/// Runs `spirv-val` when installed; a module it rejects fails the test.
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

/// Where picasso (devkitPro's shader assembler) is looked for, in order:
/// `$RELIFT_PICASSO`, `$DEVKITPRO/tools/bin/picasso`, then
/// `/opt/devkitpro/tools/bin/picasso`, each with what it came from.
pub fn picasso_candidates() -> Vec<(String, Option<PathBuf>)> {
    vec![
        (
            "$RELIFT_PICASSO".into(),
            std::env::var_os("RELIFT_PICASSO").map(PathBuf::from),
        ),
        (
            "$DEVKITPRO/tools/bin/picasso".into(),
            std::env::var_os("DEVKITPRO").map(|d| PathBuf::from(d).join("tools/bin/picasso")),
        ),
        (
            "the default".into(),
            Some(PathBuf::from("/opt/devkitpro/tools/bin/picasso")),
        ),
    ]
}

/// The first candidate that is a file, or an error naming every one.
pub fn find_picasso(cands: &[(String, Option<PathBuf>)]) -> Result<PathBuf, String> {
    if let Some(p) = cands
        .iter()
        .filter_map(|(_, p)| p.as_ref())
        .find(|p| p.is_file())
    {
        return Ok(p.clone());
    }
    let tried: Vec<String> = cands
        .iter()
        .map(|(what, p)| match p {
            Some(p) => format!("{what} = {}", p.display()),
            None => format!("{what} (unset)"),
        })
        .collect();
    Err(format!(
        "picasso not found (devkitPro's shader assembler; set RELIFT_PICASSO or DEVKITPRO); searched: {}",
        tried.join(", ")
    ))
}

/// picasso, or a panic naming every path searched: the tests that need it
/// fail rather than pass without checking.
pub fn picasso() -> PathBuf {
    find_picasso(&picasso_candidates()).unwrap_or_else(|e| panic!("{e}"))
}

/// Assembles picasso source `text` (`-n`: no padding NOPs when `no_nop`)
/// and returns the SHBIN bytes, or the assembler's message.
pub fn assemble(name: &str, text: &str, no_nop: bool) -> Result<Vec<u8>, String> {
    let exe = picasso();
    static SEQ: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
    let n = SEQ.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR"))
        .join("pica")
        .join(format!("{}-{n}", std::process::id()));
    std::fs::create_dir_all(&dir).expect("tmp dir");
    let src = dir.join(format!("{name}.v.pica"));
    let out = dir.join(format!("{name}.shbin"));
    relift_cache::write_if_changed(&src, text.as_bytes()).expect("write source");
    let mut cmd = relift_proc::command(&exe);
    if no_nop {
        cmd.arg("-n");
    }
    let res = cmd
        .arg("-o")
        .arg(&out)
        .arg(&src)
        .output()
        .expect("run picasso");
    if !res.status.success() {
        return Err(format!(
            "{}{}",
            String::from_utf8_lossy(&res.stdout),
            String::from_utf8_lossy(&res.stderr)
        ));
    }
    let bytes = std::fs::read(&out).expect("read shbin");
    let _ = std::fs::remove_dir_all(&dir);
    Ok(bytes)
}

/// The fixture sources in `tests/fixtures`, by name.
pub fn fixtures() -> Vec<(String, String)> {
    let dir = concat!(env!("CARGO_MANIFEST_DIR"), "/tests/fixtures");
    let mut out: Vec<(String, String)> = std::fs::read_dir(dir)
        .expect("fixtures")
        .map(|e| e.expect("entry").path())
        .filter(|p| p.to_string_lossy().ends_with(".v.pica"))
        .map(|p| {
            let name = p
                .file_name()
                .unwrap()
                .to_string_lossy()
                .trim_end_matches(".v.pica")
                .to_string();
            (name, std::fs::read_to_string(&p).expect("read fixture"))
        })
        .collect();
    out.sort();
    out
}

pub const UNI: u64 = 0x1_0000;
pub const INB: u64 = 0x10_0000;
pub const OUTB: u64 = 0x20_0000;
pub const GATH: u64 = 0x30_0000;

pub fn words(w: &[u32]) -> Vec<u8> {
    w.iter().flat_map(|x| x.to_le_bytes()).collect()
}

/// Runs the geometry form of `p` entered at `main` for each invocation of `gather` over
/// `records` (16 registers each), returning the output words and the table as the pass
/// left it (a counting pass writes its counts there).
pub fn run_geometry(
    p: &Program,
    main: u32,
    outputs: &[relift_gpu_pica::shbin::Output],
    uniforms: &[(u32, [u32; 4])],
    records: &[[[u32; 4]; 16]],
    gather: &[u32],
) -> (Vec<u32>, Vec<u32>) {
    let o = Options {
        form: relift_gpu_pica::translate::Form::Geometry,
        stage: relift_gpu_pica::shbin::Stage::Geometry,
        main,
        outputs: outputs.to_vec(),
        input_mask: 0,
        max_steps: 1 << 12,
    };
    let spv = translate(p, &o).expect("translate");
    spirv_val(&spv);
    let m = Module::parse(&spv);
    let mut u = vec![0u32; 4 * UNIFORM_LEN as usize];
    for &(n, v) in uniforms {
        u[4 * n as usize..4 * n as usize + 4].copy_from_slice(&v);
    }
    let rec: Vec<u32> = records.iter().flatten().flatten().copied().collect();
    let n = gather[0];
    let tris = match gather[1] {
        COUNT_PASS => 1,
        _ => gather[2 + 2 * n as usize],
    };
    let mut out = words(&vec![0u32; (3 * tris * RECORD_WORDS) as usize]);
    let mut table = words(gather);
    for i in 0..n {
        let env = Env {
            denorm: Denorm::Preserve,
            canonical_nan: false,
            mul_zero_positive: false,
            uniforms: HashMap::from([
                ((0, UNIFORM_BINDING), UNI),
                ((0, IN_BINDING), INB),
                ((0, OUT_BINDING), OUTB),
                ((0, GATHER_BINDING), GATH),
            ]),
            arrays: HashMap::new(),
            io: HashMap::new(),
            images: HashMap::new(),
            log_stores: false,
            local_id: [0; 3],
            group_id: [i, 0, 0],
            local_index: 0,
            subgroup_size: 1,
            fold_identity: false,
        };
        let mut run = Run::new(
            &m,
            &env,
            Memory {
                regions: vec![
                    (UNI, words(&u)),
                    (INB, words(&rec)),
                    (OUTB, out.clone()),
                    (GATH, table.clone()),
                ],
            },
        );
        run.main();
        out = (0..out.len() as u64)
            .map(|k| run.mem.read(OUTB + k, 1) as u8)
            .collect();
        table = (0..table.len() as u64)
            .map(|k| run.mem.read(GATH + k, 1) as u8)
            .collect();
    }
    let back = |b: &[u8]| -> Vec<u32> {
        b.as_chunks::<4>()
            .0
            .iter()
            .map(|w| u32::from_le_bytes(*w))
            .collect()
    };
    (back(&out), back(&table))
}
