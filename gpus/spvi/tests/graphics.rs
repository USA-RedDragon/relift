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
    let env = environment(io);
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
fn environment(io: HashMap<(u32, u32), u64>) -> Env {
    Env {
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
    }
}

fn fragment(decls: &[u32], body: &[u32]) -> Vec<u32> {
    let mut w = vec![0x07230203, 0x10400, 0, 32, 0];
    w.extend([0x20011, 1, 0x3000e, 0, 1]);
    w.extend([0x6000f, 4, 6, 0x6e69616d, 0, 5, 0x30010, 6, 7]);
    w.extend([0x40047, 5, 33, 0, 0x40047, 5, 34, 0, 0x40047, 8, 1, 0]);
    w.extend([0x30047, 20, 2, 0x50048, 20, 0, 35, 0]);
    w.extend([0x20013, 1, 0x30021, 2, 1, 0x40015, 3, 32, 0]);
    w.extend([
        0x3001e, 20, 3, 0x40020, 4, 12, 20, 0x40020, 21, 12, 3, 0x4003b, 4, 5, 12, 0x4002b, 3, 22,
        0,
    ]);
    w.extend([0x40032, 3, 8, 2, 0x4002b, 3, 9, 3]);
    w.extend(decls);
    w.extend([0x50036, 1, 6, 0, 2, 0x200f8, 7]);
    w.extend([0x50041, 21, 24, 5, 22]);
    w.extend(body);
    w.extend([0x100fd, 0x10038]);
    w
}

fn outputs(w: &[u32]) -> [u64; 2] {
    let m = Module::parse(w);
    let mut env = environment(HashMap::new());
    env.uniforms.insert((0, 0), 65536);
    let memory = || Memory {
        regions: vec![(65536, vec![0; 4])],
    };
    let mut compiled = Run::new(&m, &env, memory());
    let mut reference = relift_gpu_spvi::reference::Run::new(&m, &env, memory());
    compiled.main();
    reference.main();
    [compiled.mem.read(65536, 4), reference.mem.read(65536, 4)]
}

#[test]
fn derived_specialization_constant_is_a_register_operand() {
    let mut w = fragment(&[0x60034, 3, 10, 132, 8, 9], &[0x3003e, 24, 10]);
    assert!(relift_gpu_spvi::specialize(&mut w, 0, 7));
    assert_eq!(outputs(&w), [21, 21]);
}

#[test]
fn loop_phis_swap_in_parallel() {
    let w = fragment(
        &[0x20014, 10, 0x30029, 10, 11, 0x3002a, 10, 12],
        &[
            0x200f9, 13, 0x200f8, 13, 0x700f5, 3, 14, 8, 7, 15, 17, 0x700f5, 3, 15, 9, 7, 14, 17,
            0x700f5, 10, 16, 11, 7, 12, 17, 0x400f6, 18, 17, 0, 0x400fa, 16, 17, 18, 0x200f8, 17,
            0x200f9, 13, 0x200f8, 18, 0x3003e, 24, 15,
        ],
    );
    assert_eq!(outputs(&w), [2, 2]);
}

#[test]
fn switch_compares_both_literal_words() {
    for (high, expected) in [(1, 2), (2, 3), (3, 0)] {
        let mut w = fragment(
            &[0x40015, 10, 64, 0, 0x5002b, 10, 11, 7, high],
            &[
                0x300f7, 14, 0, 0x900fb, 11, 14, 7, 1, 12, 7, 2, 13, 0x200f8, 12, 0x3003e, 24, 8,
                0x200f9, 14, 0x200f8, 13, 0x3003e, 24, 9, 0x200f9, 14, 0x200f8, 14,
            ],
        );
        w.splice(5..5, [0x20011, 11]);
        assert_eq!(outputs(&w), [expected, expected]);
    }
}
