//! Known answers for the lowering: hand-assembled gfx1030 wave32 programs
//! lowered in the known-answer form and run on `relift-gpu-spvi`. Each
//! expected value comes from the pseudo-code on the instruction's page of
//! AMD's RDNA 2 ISA reference (chapter 12), written as a Rust reference
//! model in the test or as a constant the page's functional examples give.

mod cfg;
mod checked_reads;
mod cmpx;
mod common;
mod cos;
mod coverage;
mod fast_emit;
mod fma_mix;
mod gfx7;
mod graphics;
mod image;
mod lds;
mod live;
mod logexp;
mod packed_half;
mod projection;
mod ps5;
mod rsq;
mod salu;
mod sdwa;
mod smem;
mod typed;
mod valu;
mod vertex_batch;
mod vmem;
mod wave_forms;
mod wave_half;
mod wave_math;

#[test]
fn float_controls_follow_the_emitted_types() {
    use common::*;
    use relift_gpu_nv::spirv::op;

    for (program, float) in [
        (prog(&[vop2(3, 5, v(2), 3)]), true),
        (prog(&[vop1(7, 6, v(2))]), true),
        (
            prog(&[vop1(1, 4, 242), global(28, 0, 2, 4, NULL, 0)]),
            false,
        ),
    ] {
        let module = lower_with(&program, &options()).unwrap();
        spirv_val(&module);
        let mut words = &module[5..];
        let mut caps = Vec::new();
        let mut modes = Vec::new();
        while !words.is_empty() {
            let (ins, rest) = words.split_at((words[0] >> 16) as usize);
            match ins[0] as u16 {
                op::CAPABILITY if matches!(ins[1], 4464 | 4466 | 4467) => caps.push(ins[1]),
                op::EXECUTION_MODE if matches!(ins[2], 4459 | 4461 | 4462) => {
                    assert_eq!(ins[3], 32);
                    modes.push(ins[2]);
                }
                _ => {}
            }
            words = rest;
        }
        if float {
            assert_eq!(caps, [4464, 4466, 4467]);
            assert_eq!(modes, [4459, 4461, 4462]);
        } else {
            assert!(caps.is_empty(), "integer program requested {caps:?}");
            assert!(modes.is_empty());
        }
    }
}
