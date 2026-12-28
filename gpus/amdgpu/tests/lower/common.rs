//! Shared helpers for the lowering's known answers: encoders for the
//! gfx1030 formats the tests use (field layouts from the crate's table),
//! a wave state, and a runner that decodes, lowers in the known-answer
//! form, validates with `spirv-val` when it is installed and runs the
//! module on `relift-gpu-spvi`, as `gpus/r700/tests/common` does.

use relift_gpu_amdgpu::lower::{ABI_BINDING, ABI_WORDS, MEMORY_BINDING};
use relift_gpu_amdgpu::lower::{
    KAT_BINDING, KAT_DONE, KAT_EXPORT, KAT_EXPORTED, KAT_FAULT, KAT_MEMORY, KAT_MEMORY_BYTES,
    KAT_PARAM, KAT_SCC, KAT_SGPR, KAT_VALID, KAT_VGPR, KAT_WORDS, Lower, LowerError, Options,
};
use relift_gpu_amdgpu::{Decode, Isa};
use relift_gpu_spvi::{Denorm, Env, Memory, Module, Run, io_key};
use std::collections::HashMap;

pub const VCC_LO: u32 = 106;
pub const VCC_HI: u32 = 107;
pub const M0: u32 = 124;
pub const NULL: u32 = 125;
pub const EXEC_LO: u32 = 126;
pub const EXEC_HI: u32 = 127;
pub const LIT: u32 = 255;
pub const VCCZ: u32 = 251;
pub const EXECZ: u32 = 252;
pub const SCC: u32 = 253;

/// The 9-bit source code of `v[n]`.
pub const fn v(n: u32) -> u32 {
    256 + n
}

/// The inline constant code of an integer in -16..=64.
pub const fn int(i: i32) -> u32 {
    if i >= 0 {
        128 + i as u32
    } else {
        (192 - i) as u32
    }
}

pub fn sop2(op: u32, sdst: u32, s0: u32, s1: u32) -> Vec<u32> {
    vec![0x8000_0000 | op << 23 | sdst << 16 | s1 << 8 | s0]
}

pub fn sop1(op: u32, sdst: u32, s0: u32) -> Vec<u32> {
    vec![0xbe80_0000 | sdst << 16 | op << 8 | s0]
}

pub fn sopk(op: u32, sdst: u32, simm: u16) -> Vec<u32> {
    vec![0xb000_0000 | op << 23 | sdst << 16 | u32::from(simm)]
}

pub fn sopc(op: u32, s0: u32, s1: u32) -> Vec<u32> {
    vec![0xbf00_0000 | op << 16 | s1 << 8 | s0]
}

pub fn sopp(op: u32, simm: i16) -> Vec<u32> {
    vec![0xbf80_0000 | op << 16 | u32::from(simm as u16)]
}

pub fn vop1(op: u32, vdst: u32, src0: u32) -> Vec<u32> {
    vec![0x7e00_0000 | vdst << 17 | op << 9 | src0]
}

pub fn vop2(op: u32, vdst: u32, src0: u32, vsrc1: u32) -> Vec<u32> {
    vec![op << 25 | vdst << 17 | vsrc1 << 9 | src0]
}

pub fn vopc(op: u32, src0: u32, vsrc1: u32) -> Vec<u32> {
    vec![0x7c00_0000 | op << 17 | vsrc1 << 9 | src0]
}

/// A VOP3 instruction: `abs` and `neg` per source (bit k for source k).
pub fn vop3m(op: u32, vdst: u32, src: [u32; 3], abs: u32, neg: u32, omod: u32) -> Vec<u32> {
    vec![
        0xd400_0000 | op << 16 | abs << 8 | vdst,
        src[0] | src[1] << 9 | src[2] << 18 | omod << 27 | neg << 29,
    ]
}

pub fn vop3(op: u32, vdst: u32, src: [u32; 3]) -> Vec<u32> {
    vop3m(op, vdst, src, 0, 0, 0)
}

/// A VOP3 instruction with a scalar destination (VOP3B: carry-out).
pub fn vop3b(op: u32, vdst: u32, sdst: u32, src: [u32; 3]) -> Vec<u32> {
    vec![
        0xd400_0000 | op << 16 | sdst << 8 | vdst,
        src[0] | src[1] << 9 | src[2] << 18,
    ]
}

/// A MUBUF instruction: `srsrc` in SGPR quads, OFFEN set.
pub fn mubuf(op: u32, vdata: u32, vaddr: u32, srsrc: u32, soffset: u32, offset: u32) -> Vec<u32> {
    vec![
        0xe000_0000 | (op & 0x7f) << 18 | (op >> 7) << 25 | 1 << 12 | offset,
        vaddr | vdata << 8 | srsrc << 16 | soffset << 24,
    ]
}

/// A GLOBAL instruction: `saddr` NULL for a 64-bit VGPR address.
pub fn global(op: u32, vdst: u32, addr: u32, data: u32, saddr: u32, offset: i32) -> Vec<u32> {
    vec![
        0xdc00_8000 | op << 18 | (offset as u32 & 0xfff),
        addr | data << 8 | saddr << 16 | vdst << 24,
    ]
}

/// IDXEN for [`mubuf_x`].
pub const IDXEN: u32 = 2;
/// A MUBUF instruction with `en` holding [`IDXEN`] and OFFEN (1).
pub fn mubuf_x(
    op: u32,
    vdata: u32,
    vaddr: u32,
    srsrc: u32,
    soffset: u32,
    offset: u32,
    en: u32,
) -> Vec<u32> {
    vec![
        0xe000_0000 | (op & 0x7f) << 18 | (op >> 7) << 25 | en << 12 | offset,
        vaddr | vdata << 8 | srsrc << 16 | soffset << 24,
    ]
}

/// An SMEM instruction: `sbase` is the SGPR pair (or quad) number
/// divided by two, `offset` a signed 21-bit byte offset.
pub fn smem(op: u32, sdata: u32, sbase: u32, soffset: u32, offset: i32) -> Vec<u32> {
    vec![
        0xf400_0000 | op << 18 | sdata << 6 | sbase,
        (offset as u32 & 0x1f_ffff) | soffset << 25,
    ]
}

/// An EXP instruction: `en` enables VSRC0..3.
pub fn exp(tgt: u32, en: u32, done: bool, vm: bool, src: [u32; 4]) -> Vec<u32> {
    vec![
        0xf800_0000 | u32::from(vm) << 12 | u32::from(done) << 11 | tgt << 4 | en,
        src[0] | src[1] << 8 | src[2] << 16 | src[3] << 24,
    ]
}

/// A VINTRP instruction (0 P1, 1 P2, 2 MOV).
pub fn vintrp(op: u32, vdst: u32, vsrc: u32, attr: u32, chan: u32) -> Vec<u32> {
    vec![0xc800_0000 | vdst << 18 | op << 16 | attr << 10 | chan << 8 | vsrc]
}

/// A MIMG instruction (no NSA): `regs` are VADDR, VDATA, and SRSRC and
/// SSAMP in SGPR quads.
pub fn mimg(op: u32, dim: u32, dmask: u32, unorm: bool, regs: [u32; 4]) -> Vec<u32> {
    let [vaddr, vdata, srsrc, ssamp] = regs;
    vec![
        0xf000_0000 | (op & 0x7f) << 18 | op >> 7 | u32::from(unorm) << 12 | dmask << 8 | dim << 3,
        vaddr | vdata << 8 | srsrc << 16 | ssamp << 21,
    ]
}

pub fn endpgm() -> Vec<u32> {
    sopp(1, 0)
}

/// The words of `parts` followed by S_ENDPGM.
pub fn prog(parts: &[Vec<u32>]) -> Vec<u32> {
    let mut w: Vec<u32> = parts.iter().flatten().copied().collect();
    w.extend(endpgm());
    w
}

/// The registers, SCC, memory window and fault bits of one wave.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Wave {
    pub s: [u32; 128],
    pub scc: bool,
    pub v: Vec<[u32; 32]>,
    pub mem: Vec<u32>,
    pub fault: u32,
    /// Export target `t` component `c` lane `l` at `(4 * t + c) * 32 + l`.
    pub exp: Vec<u32>,
    pub exported: [u32; 64],
    pub valid: u32,
    pub done: u32,
    /// The interpolation parameters ([`KAT_PARAM`] onwards).
    pub param: Vec<u32>,
}

impl Wave {
    /// Every register zero but `EXEC_LO`, which enables all 32 lanes, and
    /// `v[n]` lane `l` set to `n << 16 | l`, so a lane left alone shows.
    pub fn new() -> Wave {
        let mut s = [0; 128];
        s[EXEC_LO as usize] = u32::MAX;
        Wave {
            s,
            scc: false,
            v: (0..256u32)
                .map(|n| core::array::from_fn(|l| n << 16 | l as u32))
                .collect(),
            mem: vec![0; (KAT_MEMORY_BYTES / 4) as usize],
            fault: 0,
            exp: vec![0; 64 * 4 * 32],
            exported: [0; 64],
            valid: 0,
            done: 0,
            param: vec![0; (KAT_WORDS - KAT_PARAM) as usize],
        }
    }

    /// Lane `l` of component `c` of export target `t`.
    pub fn exp_at(&self, t: u32, c: u32, l: u32) -> u32 {
        self.exp[((4 * t + c) * 32 + l) as usize]
    }

    /// Sets `P0`, `P10` and `P20` of primitive `p`, attribute `a`,
    /// channel `c`.
    pub fn set_param(&mut self, p: u32, a: u32, c: u32, v: [u32; 3]) {
        let at = (((p * 33 + a) * 4 + c) * 3) as usize;
        self.param[at..at + 3].copy_from_slice(&v);
    }

    /// All 32 lanes of `v[n]` set to `x`.
    pub fn splat(&mut self, n: usize, x: u32) {
        self.v[n] = [x; 32];
    }
}

pub fn options() -> Options {
    Options::known_answer_compute()
}

/// The SPIR-V of `words` in the known-answer form with `o`.
pub fn lower_with(words: &[u32], o: &Options) -> Result<Vec<u32>, LowerError> {
    let p = Isa::Gfx10_3.decode_all(words).expect("decode");
    Isa::Gfx10_3.lower(&p, o)
}

/// Lowers `words` with [`options`], runs the module from `w` and returns
/// the wave it ends with.
pub fn run(words: &[u32], w: &Wave) -> Wave {
    run_with(words, w, &options())
}

pub fn run_with(words: &[u32], w: &Wave, o: &Options) -> Wave {
    let spv = lower_with(words, o).expect("lower");
    spirv_val(&spv);
    let m = Module::parse(&spv);
    run_module(&m, w)
}

const IO: u64 = 0x10_0000;

pub fn env() -> Env {
    Env {
        denorm: Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
        uniforms: HashMap::new(),
        arrays: HashMap::new(),
        io: HashMap::new(),
        images: HashMap::new(),
        log_stores: false,
        local_id: [0; 3],
        group_id: [0; 3],
        local_index: 0,
        subgroup_size: 1,
        fold_identity: false,
    }
}

/// One invocation of a graphics-form program: its ABI buffer, memory
/// window and inputs, by `relift_gpu_spvi::io_key`.
pub struct Invocation {
    pub abi: [u32; ABI_WORDS as usize],
    pub mem: Vec<u32>,
    pub inputs: Vec<((u32, u32), Vec<u32>)>,
    /// The outputs to read back, with how many words each has.
    pub outputs: Vec<((u32, u32), usize)>,
}

/// What a graphics-form invocation left: its outputs in the order asked
/// (each starts as `0xdead_beef`), the ABI buffer and the memory window.
pub struct Ran {
    pub outputs: Vec<Vec<u32>>,
    pub abi: Vec<u32>,
    pub mem: Vec<u32>,
}

/// Lowers `words` in the graphics form with `o`, checks the module with
/// `spirv-val` and runs one invocation.
pub fn run_graphics(words: &[u32], o: &Options, inv: &Invocation) -> Ran {
    run_invocation(words, o, inv, [0; 3], 0)
}

pub fn run_invocation(
    words: &[u32],
    o: &Options,
    inv: &Invocation,
    group: [u32; 3],
    index: u32,
) -> Ran {
    let spv = lower_with(words, o).expect("lower");
    spirv_val(&spv);
    execute_module(&spv, o, inv, group, index)
}

pub fn execute_module(
    spv: &[u32],
    o: &Options,
    inv: &Invocation,
    group: [u32; 3],
    index: u32,
) -> Ran {
    execute_bound(spv, o, inv, group, index, &[])
}

pub fn execute_bound(
    spv: &[u32],
    o: &Options,
    inv: &Invocation,
    group: [u32; 3],
    index: u32,
    guest: &[u32],
) -> Ran {
    let m = Module::parse(spv);
    let bytes = |w: &[u32]| -> Vec<u8> { w.iter().flat_map(|x| x.to_le_bytes()).collect() };
    let abi_at = 0x1_0000u64;
    let mem_at = 0x10_0000u64;
    let mut env = env();
    env.group_id = group;
    env.local_index = index;
    let set = u32::from(o.stage == relift_gpu_amdgpu::lower::Stage::Pixel);
    env.uniforms.insert((set, ABI_BINDING), abi_at);
    env.uniforms.insert((set, MEMORY_BINDING), mem_at);
    if o.stage == relift_gpu_amdgpu::lower::Stage::Vertex && o.workgroup.is_some() {
        env.uniforms.insert((set, 2), mem_at);
        env.uniforms.insert(
            (set, relift_gpu_amdgpu::lower::WAVE_LAUNCH_BINDING),
            0x20_0000,
        );
    }
    let mut regions = vec![(abi_at, bytes(&inv.abi)), (mem_at, bytes(&inv.mem))];
    if !guest.is_empty() {
        env.uniforms.insert((set, MEMORY_BINDING), 0x20_0000);
        regions.push((0x20_0000, bytes(guest)));
    }
    let mut at = 0x100_0000u64;
    for (key, data) in &inv.inputs {
        env.io.insert(*key, at);
        regions.push((at, bytes(data)));
        at += 0x1_0000;
    }
    let mut outs = Vec::new();
    for (key, n) in &inv.outputs {
        env.io.insert(*key, at);
        regions.push((at, bytes(&vec![0xdead_beef; *n])));
        outs.push((at, *n));
        at += 0x1_0000;
    }
    let mut r = Run::new(&m, &env, Memory { regions });
    r.main();
    let mut read = |a: u64, n: usize| -> Vec<u32> {
        (0..n as u64)
            .map(|k| r.mem.read(a + 4 * k, 4) as u32)
            .collect()
    };
    Ran {
        outputs: outs.iter().map(|&(a, n)| read(a, n)).collect(),
        abi: read(abi_at, ABI_WORDS as usize),
        mem: read(mem_at, inv.mem.len()),
    }
}

/// The `io_key` of output location `l`.
pub fn out_loc(l: u32) -> (u32, u32) {
    io_key(3, l, false)
}

/// The `io_key` of input location `l`.
pub fn in_loc(l: u32) -> (u32, u32) {
    io_key(1, l, false)
}

/// The `io_key` of built-in `b` of storage class `class`.
pub fn builtin(class: u32, b: u32) -> (u32, u32) {
    io_key(class, b, true)
}

pub fn run_module(m: &Module, w: &Wave) -> Wave {
    let mut words = vec![0u32; KAT_WORDS as usize];
    words[KAT_SGPR as usize..KAT_SGPR as usize + 128].copy_from_slice(&w.s);
    words[KAT_SCC as usize] = u32::from(w.scc);
    words[KAT_FAULT as usize] = w.fault;
    for (n, lanes) in w.v.iter().enumerate() {
        let at = KAT_VGPR as usize + 32 * n;
        words[at..at + 32].copy_from_slice(lanes);
    }
    let at = KAT_MEMORY as usize;
    words[at..at + w.mem.len()].copy_from_slice(&w.mem);
    words[KAT_VALID as usize] = w.valid;
    words[KAT_DONE as usize] = w.done;
    let at = KAT_EXPORT as usize;
    words[at..at + w.exp.len()].copy_from_slice(&w.exp);
    let at = KAT_EXPORTED as usize;
    words[at..at + 64].copy_from_slice(&w.exported);
    let at = KAT_PARAM as usize;
    words[at..at + w.param.len()].copy_from_slice(&w.param);
    let bytes: Vec<u8> = words.iter().flat_map(|x| x.to_le_bytes()).collect();
    let mut env = env();
    env.uniforms.insert((0, KAT_BINDING), IO);
    let mut r = Run::new(
        m,
        &env,
        Memory {
            regions: vec![(IO, bytes)],
        },
    );
    r.main();
    let mut word = |k: u32| r.mem.read(IO + 4 * u64::from(k), 4) as u32;
    let mut out = w.clone();
    for c in 0..128 {
        out.s[c as usize] = word(KAT_SGPR + c);
    }
    out.s[KAT_SCC as usize] = w.s[KAT_SCC as usize];
    out.scc = word(KAT_SCC) != 0;
    out.fault = word(KAT_FAULT);
    for n in 0..256u32 {
        for l in 0..32u32 {
            out.v[n as usize][l as usize] = word(KAT_VGPR + 32 * n + l);
        }
    }
    for k in 0..KAT_MEMORY_BYTES / 4 {
        out.mem[k as usize] = word(KAT_MEMORY + k);
    }
    out.valid = word(KAT_VALID);
    out.done = word(KAT_DONE);
    for k in 0..64 * 4 * 32 {
        out.exp[k as usize] = word(KAT_EXPORT + k);
    }
    for k in 0..64 {
        out.exported[k as usize] = word(KAT_EXPORTED + k);
    }
    out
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

/// The crate's disassembly of the first instruction of `words`.
pub fn dis(words: &[u32]) -> String {
    let i = Isa::Gfx10_3.decode(words).expect("decode");
    relift_gpu_amdgpu::disassemble(&i, &relift_gpu_amdgpu::Options { wave64: false })
}
