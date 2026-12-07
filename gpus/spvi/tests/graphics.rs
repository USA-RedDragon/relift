//! A fragment program's built-in inputs (FragCoord) come from
//! `Env::io` like its located inputs, so a test runs one pixel. The
//! program is `data/fragcoord.frag`, compiled with
//! `glslc --target-env=vulkan1.2 -O fragcoord.frag -o fragcoord.spv`.

use std::collections::HashMap;

use relift_gpu_spvi::{Denorm, Env, Memory, Module, Run, io_key};

const SPV: &[u8] = include_bytes!("data/fragcoord.spv");

#[test]
fn frag_coord_reads_its_io_slot() {
    let words: Vec<u32> = SPV
        .chunks(4)
        .map(|c| u32::from_le_bytes([c[0], c[1], c[2], c[3]]))
        .collect();
    let m = Module::parse(&words);
    let (fc_at, out_at) = (0x1_0000u64, 0x2_0000u64);
    let fc: Vec<u8> = [12.5f32, 7.5, 0.25, 1.0]
        .iter()
        .flat_map(|v| v.to_le_bytes())
        .collect();
    let mut io = HashMap::new();
    io.insert(io_key(1, 15, true), fc_at);
    io.insert(io_key(3, 0, false), out_at);
    let env = Env {
        denorm: Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
        uniforms: HashMap::new(),
        arrays: HashMap::new(),
        images: HashMap::new(),
        log_stores: false,
        local_id: [0; 3],
        group_id: [0; 3],
        local_index: 0,
        subgroup_size: 32,
        fold_identity: false,
        io,
    };
    let mut run = Run::new(
        &m,
        &env,
        Memory {
            regions: vec![(fc_at, fc), (out_at, vec![0; 16])],
        },
    );
    run.main();
    let o: Vec<f32> = (0..4)
        .map(|k| f32::from_bits(run.mem.read(out_at + 4 * k, 4) as u32))
        .collect();
    assert_eq!(o, [25.0, 15.0, 0.25, 1.0]);
}
