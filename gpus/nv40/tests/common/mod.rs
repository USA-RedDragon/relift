//! What the tests share: running a known-answer translation on the SPIR-V
//! interpreter and validating modules with `spirv-val` when installed.

#![allow(dead_code)]

use relift_gpu_nv40::translate::{KAT_BINDING, KAT_LEN};
use relift_gpu_spvi::{Denorm, Env, Memory, Module, Run};
use std::collections::HashMap;

const IO: u64 = 0x1_0000;
const CONSTS: u64 = 0x10_0000;

/// Runs a known-answer module with `io` (elements) and `consts` (vertex
/// constants or fragment constant slots); returns the buffer.
pub fn run(spv: &[u32], io: &[(u32, [f32; 4])], consts: &[(u32, [f32; 4])]) -> Vec<[u32; 4]> {
    spirv_val(spv);
    let m = Module::parse(spv);
    let fill = |n: usize, xs: &[(u32, [f32; 4])]| {
        let mut b = vec![0u8; n * 16];
        for (e, v) in xs {
            for (c, w) in v.iter().enumerate() {
                let a = 16 * *e as usize + 4 * c;
                b[a..a + 4].copy_from_slice(&w.to_bits().to_le_bytes());
            }
        }
        b
    };
    let mem = Memory {
        regions: vec![
            (IO, fill(KAT_LEN as usize, io)),
            (CONSTS, fill(512, consts)),
        ],
    };
    let env = Env {
        denorm: Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
        uniforms: HashMap::from([((0, KAT_BINDING), IO), ((0, 0), CONSTS), ((0, 1), CONSTS)]),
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
    let mut r = Run::new(&m, &env, mem);
    r.main();
    (0..u64::from(KAT_LEN))
        .map(|e| core::array::from_fn(|c| r.mem.read(IO + 16 * e + 4 * c as u64, 4) as u32))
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

/// The bits of four floats.
pub fn bits(v: [f32; 4]) -> [u32; 4] {
    v.map(f32::to_bits)
}
