use super::{Tx, op, pixel_mask_flow};
use crate::lower::{Options, Stage};
use crate::{Decode, Isa};
use relift_gpu_spvi::{Denorm, Env, Memory, group::run_workgroup};

/// The interpreter implements shuffle but not quad broadcast. With exactly
/// four active invocations and indices 0..3 they read the same operand.
fn quad_oracle(wide: bool, quad: bool) -> Vec<u32> {
    let mut opt = Options::graphics(Stage::Pixel, 2, 2);
    opt.wave64 = wide;
    opt.float_mode = 0xc0;
    opt.ieee = false;
    opt.combined_sampler = true;
    opt.color_format = 4;
    let mut t = Tx::new(&opt);
    t.flush = true;
    t.projected_masks = true;
    t.combined_sampler = true;
    t.planes = true;
    let void = t.m.t_void();
    let ty = t.m.t_fn(void);
    let main = t.m.id();
    let entry = t.m.id();
    t.m.emit_void(op::FUNCTION, &[void, main, 0, ty]);
    t.m.emit_void(op::LABEL, &[entry]);
    let splice = t.m.body.len();
    let local = t.io_var(1, t.u32t, None, Some(29));
    let index = t.ld(local);
    let a = t.load_at(index);
    let zero = t.cu(0);
    let one = t.cu(1);
    let half = t.cu(0x3f00_0000);
    t.set_sreg(126, one);
    if wide {
        t.set_sreg(127, zero);
        t.set_sreg(107, zero);
    }
    t.set_vreg(2, zero, a);
    t.set_vreg(3, zero, half);
    let wqm = if wide { 0xbeea_0a6a } else { 0xbeea_096a };
    let not = if wide { 0xbeea_086a } else { 0xbeea_076a };
    let mut words = vec![0x7c02_0702];
    if quad {
        words.push(wqm);
    }
    words.extend([not, 0x0204_0702]);
    let program = Isa::Ps5.decode_all(&words).unwrap();
    let flow = pixel_mask_flow(&program, wide);
    for (i, step) in program.iter().zip(flow) {
        if let Some(step) = step {
            step.emit(&mut t);
        } else {
            t.inst(i).unwrap();
        }
    }
    let value = t.vreg(2, zero);
    t.store_at(index, value);
    t.m.emit_void(op::RETURN, &[]);
    t.m.emit_void(op::FUNCTION_END, &[]);
    let mut module = t.finish(main, splice, false);
    let mut pos = 5;
    let mut broadcasts = 0;
    while pos < module.len() {
        if module[pos] == 0x0006_016d {
            module[pos] = 0x0006_0159;
            broadcasts += 1;
        }
        pos += (module[pos] >> 16) as usize;
    }
    assert_eq!(broadcasts, if quad { 4 } else { 0 });
    module
}

#[test]
fn sampled_mask_data_exact_quad_colors() {
    let env = Env {
        denorm: Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
        uniforms: [((1, 0), 0x10000), ((1, 1), 0x20000), ((1, 2), 0x30000)].into(),
        arrays: Default::default(),
        io: Default::default(),
        images: Default::default(),
        log_stores: false,
        local_id: [0; 3],
        group_id: [0; 3],
        local_index: 0,
        subgroup_size: 4,
        fold_identity: false,
    };
    for wide in [false, true] {
        for quad in [false, true] {
            let module = quad_oracle(wide, quad);
            for mask in 0..16 {
                let mut bytes = vec![0; 256];
                let colors = [0, 1, 2, 3].map(|lane| {
                    let base = if mask & (1 << lane) != 0 {
                        0x3e80_0000u32
                    } else {
                        0x3f80_0000
                    };
                    let color = base + lane as u32;
                    bytes[4 * lane..4 * lane + 4].copy_from_slice(&color.to_le_bytes());
                    color
                });
                let mem = Memory {
                    regions: vec![(0x10000, bytes)],
                };
                let uniform = Memory { regions: vec![] };
                let mut done =
                    run_workgroup(&module, &env, &uniform, mem, [4, 1, 1], 4, 100000).unwrap();
                for (lane, color) in colors.into_iter().enumerate() {
                    let any = if quad {
                        mask != 0
                    } else {
                        mask & (1 << lane) != 0
                    };
                    let expected = if any { color } else { 0x3f00_0000 };
                    assert_eq!(done.mem.read(0x10000 + 4 * lane as u64, 4) as u32, expected);
                }
            }
        }
    }
}
