use super::super::super::{Tx, op};
use crate::lower::{Options, Stage};
use crate::{Decode, Isa};
use relift_gpu_spvi::{Denorm, Env, Memory, Module, Run, io_key};

/// Three per-vertex W values contain (1,4), (3,8), (5,12). I=1/4 and
/// J=1/2 give (3.5,9); replacing P0 by (2,6) gives (4.5,11). Write the
/// low component high and vice versa, then observe the entire word.
fn evaluate(attr: u32, lv: bool) -> (u32, u32) {
    let mut options = Options::graphics(Stage::Pixel, 2, 2);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = true;
    options.combined_sampler = true;
    options.dx10_clamp = Some(true);
    let mut t = Tx::new(&options);
    t.flush = true;
    t.projected_masks = true;
    t.combined_sampler = true;
    t.planes = true;
    t.snapshot_rcp = true;
    t.flat_params = 2;
    let void = t.m.t_void();
    let ty = t.m.t_fn(void);
    let main = t.m.id();
    let entry = t.m.id();
    t.m.emit_void(op::FUNCTION, &[void, main, 0, ty]);
    t.m.emit_void(op::LABEL, &[entry]);
    let splice = t.m.body.len();
    let one = t.cu(1);
    let lane = t.cu(0);
    t.set_sreg(126, one);
    t.set_sreg(127, lane);
    for (reg, bits) in [
        (0, 0x3e800000),
        (1, 0x3f000000),
        (10, 0x46004000),
        (12, 0xdeadbeef),
    ] {
        let value = t.cu(bits);
        t.set_vreg(reg, lane, value);
    }
    let (p1, extra) = if lv {
        (0xd743000d, 266 << 18)
    } else {
        (0xd742000d, 0)
    };
    for half in [0, 1] {
        let parameter = attr | 0xc0 | half << 8;
        let first = [p1, extra | 0x20000 | parameter];
        let second = [0xd75a000c | (1 - half) << 14, 0x04360200 | parameter];
        for words in [first, second] {
            let i = Isa::Ps5.decode(&words).unwrap();
            t.interpolate_half(&i).unwrap();
        }
    }
    t.vintrp(&Isa::Ps5.decode(&[0xc80e0402]).unwrap()).unwrap();
    for (loc, reg) in [(0, 12), (1, 3)] {
        let result = t.vreg(reg, lane);
        let out = t.io_var(3, t.u32t, Some(loc), None);
        t.m.emit_void(op::STORE, &[out, result]);
    }
    t.m.emit_void(op::RETURN, &[]);
    t.m.emit_void(op::FUNCTION_END, &[]);
    let module = Module::parse(&t.finish(main, splice, false));
    let env = Env {
        denorm: Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
        uniforms: [((1, 0), 0x10000), ((1, 1), 0x20000), ((1, 2), 0x30000)].into(),
        arrays: Default::default(),
        io: [
            (io_key(1, attr, false), 0x40000),
            (io_key(1, 1, false), 0x50000),
            (io_key(3, 0, false), 0x80000),
            (io_key(3, 1, false), 0x80004),
        ]
        .into(),
        images: Default::default(),
        log_stores: false,
        local_id: [0; 3],
        group_id: [0; 3],
        local_index: 0,
        subgroup_size: 1,
        fold_identity: false,
    };
    let mut vertices = vec![0u8; 48];
    for (v, bits) in [0x44003c00u32, 0x48004200, 0x4a004500]
        .into_iter()
        .enumerate()
    {
        vertices[16 * v + 12..16 * v + 16].copy_from_slice(&bits.to_le_bytes());
    }
    let mut flat = vec![0; 16];
    flat[..4].copy_from_slice(&0x7fa12345u32.to_le_bytes());
    let mem = Memory {
        regions: vec![
            (0x10000, vec![0; 256]),
            (0x20000, vec![0; 4]),
            (0x30000, vec![0; 4]),
            (0x40000, vertices),
            (0x50000, flat),
            (0x80000, vec![0x55; 8]),
        ],
    };
    let mut runner = Run::new(&module, &env, mem);
    runner.main();
    (
        runner.mem.read(0x80000, 4) as u32,
        runner.mem.read(0x80004, 4) as u32,
    )
}

#[test]
fn sampled_parameter_exact_halves_and_flat_payload() {
    for attr in [7, 8, 15] {
        assert_eq!(evaluate(attr, false), (0x43004880, 0x7fa12345));
        assert_eq!(evaluate(attr, true), (0x44804980, 0x7fa12345));
    }
}
