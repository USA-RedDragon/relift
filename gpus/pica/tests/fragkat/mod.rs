//! The fragment stage's known-answer runner: the compute form on
//! relift-gpu-spvi, checked against `frag::eval`, and `spirv-val`.

#![allow(dead_code)]

use relift_gpu_pica::frag::{
    self, Config, Inputs, KAT_BINDING, KAT_DATA, KAT_IN_DEPTH, KAT_IN_PRIMARY, KAT_IN_QUAT,
    KAT_IN_UV, KAT_IN_VIEW, KAT_LEN, KAT_OUT_BUFFERS, KAT_OUT_COLOR, KAT_OUT_LIGHT, KAT_OUT_STAGES,
    KAT_OUT_STATE, Outputs,
};
use relift_gpu_spvi::{Denorm, Env, Memory, Module, Run};
use std::collections::HashMap;

const IO: u64 = 0x10_0000;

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

pub fn env() -> Env {
    Env {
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
    }
}

pub fn module(c: &Config) -> Module {
    let spv = frag::kat(c).expect("kat form");
    spirv_val(&spv);
    Module::parse(&spv)
}

pub fn run_module(m: &Module, data: &[u32], inp: &Inputs) -> Outputs {
    let mut io = vec![0u8; KAT_LEN as usize * 16];
    let mut put = |e: u32, k: usize, v: u32| {
        let a = 16 * e as usize + 4 * k;
        io[a..a + 4].copy_from_slice(&v.to_le_bytes());
    };
    for (n, c) in inp.colors.iter().enumerate() {
        for (k, &v) in c.iter().enumerate() {
            put(KAT_IN_PRIMARY + n as u32, k, u32::from(v));
        }
    }
    put(KAT_IN_DEPTH, 0, inp.depth.to_bits());
    for (k, v) in inp.quat.iter().enumerate() {
        put(KAT_IN_QUAT, k, v.to_bits());
    }
    for (k, v) in inp.view.iter().enumerate() {
        put(KAT_IN_VIEW, k, v.to_bits());
    }
    for (k, v) in inp.uv.iter().enumerate() {
        put(KAT_IN_UV, k, v.to_bits());
    }
    for (i, &w) in data.iter().enumerate() {
        put(KAT_DATA + i as u32 / 4, i % 4, w);
    }
    let env = env();
    let mut run = Run::new(
        m,
        &env,
        Memory {
            regions: vec![(IO, io)],
        },
    );
    run.main();
    let mut rd = |e: u32| -> [u32; 4] {
        core::array::from_fn(|k| run.mem.read(IO + 16 * u64::from(e) + 4 * k as u64, 4) as u32)
    };
    let b = |v: [u32; 4]| v.map(|x| x as u8);
    let st = rd(KAT_OUT_STATE);
    Outputs {
        color: b(rd(KAT_OUT_COLOR)),
        killed: st[0] != 0,
        fog: st[1] as u8,
        stages: core::array::from_fn(|i| b(rd(KAT_OUT_STAGES + i as u32))),
        buffers: core::array::from_fn(|i| b(rd(KAT_OUT_BUFFERS + i as u32))),
        light: core::array::from_fn(|i| b(rd(KAT_OUT_LIGHT + i as u32))),
    }
}

/// Runs the compute form and checks it against `frag::eval`.
pub fn run(c: &Config, data: &[u32], inp: &Inputs) -> Outputs {
    let m = module(c);
    let o = run_module(&m, data, inp);
    assert_eq!(o, frag::eval(c, data, inp), "SPIR-V and eval differ");
    o
}
