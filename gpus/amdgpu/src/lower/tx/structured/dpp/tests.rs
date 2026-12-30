use super::*;
use crate::lower::{Options, Stage};
use relift_gpu_spvi::{Denorm, Env, Memory, group::run_workgroup};

fn dpp8(map: u32) -> u32 {
    (0..8).fold(2, |word, lane| {
        let source = (lane & 4) | (map >> (2 * (lane & 3)) & 3);
        word | source << (8 + lane * 3)
    })
}

#[test]
fn all_local_maps_and_nonlocal_controls() {
    for map in 0..256 {
        assert_eq!(quad8(dpp8(map)).unwrap(), map);
        assert_eq!(quad16(0xff00_0002 | map << 8).unwrap(), map);
        for lane in 0..8 {
            assert!(quad8(dpp8(map) ^ (4 << (8 + 3 * lane))).is_err());
            assert!(quad8(dpp8(map) ^ (1 << (8 + 3 * lane))).is_err());
        }
    }
    for map in 256..512 {
        assert!(quad16(0xff00_0002 | map << 8).is_err());
    }
}

/// With exactly four active invocations and subgroup size four, a constant
/// quad broadcast is a shuffle with the very same operands. SPVI executes
/// the latter. Preserve all source loads, selections, modifiers and stores.
fn run(code: [u32; 2], values: [u32; 4]) -> [u32; 4] {
    let i = Isa::Ps5.decode(&code).unwrap();
    let width = MaskWidth::from_wide(true);
    effect(&i, width).unwrap();
    let mut opt = Options::graphics(Stage::Pixel, 2, 2);
    opt.float_mode = 0xc0;
    opt.ieee = false;
    opt.wave64 = true;
    opt.color_format = 4;
    opt.combined_sampler = true;
    opt.dx10_clamp = Some(false);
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
    let id = t.io_var(1, t.u32t, None, Some(41));
    let lane = t.ld(id);
    let zero = t.cu(0);
    let one = t.cu(1);
    t.set_sreg(126, one);
    let mut value = t.cu(values[0]);
    for k in 1..4 {
        let here = t.testk(op::I_EQUAL, lane, k);
        let other = t.cu(values[k as usize]);
        value = t.sel(here, other, value);
    }
    t.set_vreg(2, zero, value);
    t.set_vreg(0, zero, lane);
    t.set_vreg(3, zero, one);
    emit(&mut t, &i, width, lane).unwrap();
    let result = t.vreg(2, zero);
    t.store_at(lane, result);
    for (r, offset) in [(0, 4), (3, 8)] {
        let register = t.vreg(r, zero);
        let address = t.opk(op::I_ADD, lane, offset);
        t.store_at(address, register);
    }
    t.m.emit_void(op::RETURN, &[]);
    t.m.emit_void(op::FUNCTION_END, &[]);
    let mut words = t.finish(main, splice, false);
    let mut pc = 5;
    let mut broadcasts = 0;
    while pc < words.len() {
        let size = words[pc] >> 16;
        if words[pc] as u16 == 365 {
            assert_eq!(size, 6);
            words[pc] = (size << 16) | 345;
            broadcasts += 1;
        }
        pc += size as usize;
    }
    assert_eq!(broadcasts, if code[1] >> 24 == 0xf0 { 0 } else { 4 });
    let env = Env {
        denorm: Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
        uniforms: [((1, 0), 0x10000), ((1, 1), 0x20000)].into(),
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
    let mem = Memory {
        regions: vec![(0x10000, vec![0x55; 48]), (0x20000, vec![0; 4])],
    };
    let mut done =
        run_workgroup(&words, &env, &Memory::default(), mem, [4, 1, 1], 4, 100_000).unwrap();
    assert!(done.notes.is_empty());
    for n in 0..4 {
        assert_eq!(done.mem.read(0x10010 + n * 4, 4), n);
        assert_eq!(done.mem.read(0x10020 + n * 4, 4), 1);
    }
    std::array::from_fn(|n| done.mem.read(0x10000 + n as u64 * 4, 4) as u32)
}

#[test]
fn interpreted_dpp_sources_and_old_destination() {
    let raw = [0x8000_0000, 0x7fc0_1234, 1, 0xffff_ffff];
    let swapped = [raw[1], raw[0], raw[3], raw[2]];
    for flags in 0..4 {
        assert_eq!(run([0x7e04_02fa, 0xff00_b102 | flags << 18], raw), swapped);
    }
    for selector in [233, 234] {
        assert_eq!(run([0x7e04_0200 | selector, dpp8(0xb1)], raw), swapped);
    }
    assert_eq!(run([0x7e04_02fa, 0xf008_b102], raw), raw);
    let a = [-1.0, 2.0, -4.0, 8.0].map(f32::to_bits);
    assert_eq!(
        run([0x0804_04fa, 0xffb8_b102], a),
        [-3.0, -3.0, -12.0, -12.0].map(f32::to_bits)
    );
    assert_eq!(
        run([0x5604_04fa, 0xff08_b102], a),
        [-3.0, 0.0, -36.0, -24.0].map(f32::to_bits)
    );
    assert_eq!(run([0x4a04_04e9, dpp8(0xaa)], [1, 2, 4, 8]), [5, 6, 8, 12]);
}
