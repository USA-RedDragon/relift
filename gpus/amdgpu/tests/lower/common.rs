//! Shared helpers for the lowering's known answers: encoders for the
//! gfx1030 formats the tests use (field layouts from the crate's table),
//! a wave state, and a runner that decodes, lowers in the known-answer
//! form, validates with `spirv-val` when it is installed and runs the
//! module on `relift-gpu-spvi`, as `gpus/r700/tests/common` does.

use relift_gpu_amdgpu::lower::{
    KAT_BINDING, KAT_FAULT, KAT_MEMORY, KAT_MEMORY_BYTES, KAT_SCC, KAT_SGPR, KAT_VGPR, KAT_WORDS,
    Lower, LowerError, Options,
};
use relift_gpu_amdgpu::{Decode, Isa};
use relift_gpu_spvi::{Denorm, Env, Memory, Module, Run};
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
        }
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

fn run_module(m: &Module, w: &Wave) -> Wave {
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
    let bytes: Vec<u8> = words.iter().flat_map(|x| x.to_le_bytes()).collect();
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
