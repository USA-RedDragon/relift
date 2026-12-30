use super::{FrozenLoad, Options, Stage, Tx, lower_pixel_images, op};
use crate::{Decode, Isa};
use relift_gpu_spvi::{Denorm, Env, Memory, Module, Run, io_key};

mod compare_alias;
mod cube;
mod loop_forms;
mod mac_clamp;
mod mask_or;
mod primitive;
mod scalar_vectors;

const PREFIX: [u32; 9] = [
    0xf40c0200, 0xfa000000, 0xf4080400, 0xfa000020, 0xbf8cc07f, 0xbe9e047e, 0xbefe0a7e, 0x7e040280,
    0x7e060280,
];
const TAIL: [u32; 9] = [
    0xf0800f09, 0x00820402, 0xbf8c0000, 0xbefe041e, 0x5e100b04, 0x5e120f06, 0xf8001c0f, 0x00000908,
    0xbf810000,
];
const LT: u32 = 0x7c020702;
const SELECT: u32 = 0x02040702;

fn options() -> Options {
    let mut options = Options::graphics(Stage::Pixel, 2, 2);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = true;
    options.color_format = 4;
    options.combined_sampler = true;
    options.dx10_clamp = Some(false);
    options
}

fn sample(parts: &[&[u32]]) -> Result<Vec<u32>, String> {
    sample_wave(parts, true)
}

fn sample_wave(parts: &[&[u32]], wide: bool) -> Result<Vec<u32>, String> {
    let mut opt = options();
    opt.wave64 = wide;
    let loads = [
        FrozenLoad {
            site: 0,
            dst: 8,
            words: 8,
            offset: 0,
            guarded: false,
        },
        FrozenLoad {
            site: 1,
            dst: 16,
            words: 4,
            offset: 8,
            guarded: false,
        },
    ];
    lower_pixel_images(&parts.concat(), &opt, &loads, &[[0, 8]]).map_err(|e| e.to_string())
}

#[test]
fn sampled_mask_controls_coordinate() {
    sample(&[&PREFIX, &[LT, SELECT], &TAIL]).expect("helper comparison and select");
    for bad in [&[SELECT][..], &[LT, 0x02040704], &[0x7c020704, SELECT]] {
        assert!(sample(&[&PREFIX, bad, &TAIL]).is_err());
    }
    let early = [&PREFIX[..6], &[0x7e040280], &PREFIX[6..7], &PREFIX[8..]];
    assert!(
        sample(&[&early.concat(), &[LT, SELECT], &TAIL])
            .is_err_and(|e| e.contains("coverage helper cohort"))
    );
    let mut saved = PREFIX;
    saved[5] = 0xbeea047e;
    let mut restore = TAIL;
    restore[3] = 0xbefe046a;
    assert!(
        sample(&[&saved, &[LT, SELECT], &restore])
            .is_err_and(|e| e.contains("saved pair clobbered"))
    );
}

#[test]
fn sampled_packed_quad_observers() {
    for (wide, quad) in [(false, 0xbe982c6a), (true, 0xbe982d6a), (true, 0xbe982c6a)] {
        let mut prefix = PREFIX;
        let mut tail = TAIL;
        if !wide {
            prefix[5] = 0xbe9e037e;
            prefix[6] = 0xbefe097e;
            tail[3] = 0xbefe031e;
        }
        let run = |body: &[u32]| sample_wave(&[&prefix, &tail[..3], body, &tail[3..]], wide);
        run(&[LT, quad]).expect("unobserved packed result");
        let saved = quad + (6 << 16);
        let exec = quad + (102 << 16);
        assert!(run(&[LT, saved]).is_err(), "saved coverage alias");
        assert!(run(&[LT, exec]).is_err(), "EXEC alias");
        let branch = [LT, quad, 0xbf840001, 0x7e080280];
        assert!(run(&branch).is_err(), "SCC branch");
        assert!(run(&[LT, quad, 0x7e080218]).is_err(), "s24 to export");
    }
}

fn eval(code: &[u32], a: u32, b: u32) -> u32 {
    eval_wave(code, a, b, true, 1)
}

fn eval_wave(code: &[u32], a: u32, b: u32, wide: bool, subgroup_size: u32) -> u32 {
    let mut opt = options();
    opt.wave64 = wide;
    let mut t = Tx::new(&opt);
    t.flush = true;
    t.projected_masks = true;
    t.combined_sampler = true;
    t.planes = true;
    t.snapshot_rcp = true;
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
    if wide {
        t.set_sreg(127, lane);
        t.set_sreg(107, lane);
    }
    for (reg, bits) in [(2, a), (3, b)] {
        let val = t.cu(bits);
        t.set_vreg(reg, lane, val);
    }
    let mut rest = code;
    while !rest.is_empty() {
        let i = Isa::Ps5.decode(rest).unwrap();
        t.inst(&i).unwrap();
        rest = &rest[i.words()..];
    }
    let result = t.vreg(2, lane);
    let out = t.io_var(3, t.u32t, Some(0), None);
    t.m.emit_void(op::STORE, &[out, result]);
    t.m.emit_void(op::RETURN, &[]);
    t.m.emit_void(op::FUNCTION_END, &[]);
    let module = Module::parse(&t.finish(main, splice, false));
    let env = Env {
        denorm: Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
        uniforms: [((1, 0), 0x10000), ((1, 1), 0x20000), ((1, 2), 0x30000)].into(),
        arrays: Default::default(),
        io: [(io_key(3, 0, false), 0x80000)].into(),
        images: Default::default(),
        log_stores: false,
        local_id: [0; 3],
        group_id: [0; 3],
        local_index: 0,
        subgroup_size,
        fold_identity: false,
    };
    let mem = Memory {
        regions: vec![
            (0x10000, vec![0; 256]),
            (0x20000, vec![0; 4]),
            (0x30000, vec![0; 4]),
            (0x80000, vec![0x55; 4]),
        ],
    };
    let mut runner = Run::new(&module, &env, mem);
    runner.main();
    runner.mem.read(0x80000, 4) as u32
}

#[test]
fn sampled_mask_exact_words() {
    for (a, b, want) in [
        (0x3f000000, 0x3f800000, 0x3f800000),
        (0x3f800000, 0x3f000000, 0x3f800000),
        (0x80000000, 0, 0x80000000),
        (0x7fc01234, 0x3f800000, 0x7fc01234),
    ] {
        assert_eq!(eval(&[LT, SELECT], a, b), want);
    }
}

#[test]
fn sampled_predicate_encodings() {
    for (base, len, a, b, truth) in [
        (0, 16, 0xbf800000, 0x3f800000, 0xaaaa_u32),
        (128, 8, u32::MAX, 1, 0xaa),
        (192, 8, u32::MAX, 1, 0xf0),
        (200, 8, 0xbc00, 0x3c00, 0xaa),
        (232, 8, 0xbc00, 0x3c00, 0xaa),
        (136, 1, 0x7fc12345, 2, 1),
        (143, 1, 0x7e01, 2, 1),
    ] {
        for cond in 0..len {
            let opcode = base + cond;
            let expected = if truth >> cond & 1 != 0 { b } else { a };
            let e32 = 0x7c000702 | opcode << 17;
            let e64 = 0xd4000018 | opcode << 16;
            for code in [
                &[e32, SELECT][..],
                &[e64, 0x20702, 0xd5010002, 0x00620702],
                &[e32 & !511 | 249, 0x06060002, 0x020406f9, 0x06060602],
            ] {
                sample(&[&PREFIX, code, &TAIL]).unwrap_or_else(|e| panic!("{opcode}: {e}"));
                assert_eq!(eval(code, a, b), expected, "{code:x?}");
            }
            let masked = [e32 | 1 << 21, 0x7e040303];
            sample(&[&PREFIX, &TAIL[..3], &masked, &TAIL[3..]]).expect("masked overwrite");
            assert_eq!(eval(&masked, a, b), expected, "CMPX {opcode}");
            assert!(sample(&[&PREFIX, &masked, &TAIL]).is_err());
        }
    }
}

#[test]
fn sampled_predicate_aliases_and_modifiers() {
    let sdwa = [LT, 0x020406f9, 0x06061002];
    assert_eq!(eval(&sdwa, 0x3f000010, 0x3f8000ff), 0x3f0000ff);
    sample(&[&PREFIX, &sdwa, &TAIL]).unwrap();
    let negate = [0xd401006a, 0x20020702, SELECT];
    assert_eq!(eval(&negate, 0x40000000, 0x3f800000), 0x3f800000);
    sample(&[&PREFIX, &negate, &TAIL]).unwrap();
    let literal = [0x7c0206ff, 0x3f000000, SELECT];
    sample(&[&PREFIX, &literal, &TAIL]).unwrap();
    assert_eq!(eval(&literal, 0x40000000, 0x3f800000), 0x3f800000);
    for code in [
        &[LT, 0x020806f9, 0x06061002][..],
        &[LT, 0xd5010002, 0x00620702],
        &[0xd401001e, 0x20702, SELECT],
        &[0xd4010018, 0x20702, SELECT],
        &[0x7c0206f9, 0x06069802, 0x02040718],
        &[0x7c020702, 0x0204066a],
        &[0x7c220702, 0x7e080303],
    ] {
        assert!(sample(&[&PREFIX, code, &TAIL]).is_err(), "{code:x?}");
    }
}

fn word_family(cases: &[(u32, usize, u32)], a: u32, b: u32) {
    for &(opcode, arity, expected) in cases {
        let src = [0x102, 0x20702, 0x20e0702][arity - 1];
        let code = [0xd4000002 | opcode << 16, src];
        sample(&[&PREFIX, &code, &TAIL]).unwrap_or_else(|e| panic!("word family {opcode}: {e}"));
        assert_eq!(eval(&code, a, b), expected, "opcode {opcode}");
        let missing = [code[0], src & !511 | 260];
        assert!(sample(&[&PREFIX, &missing, &TAIL]).is_err());
    }
}

#[test]
fn sampled_bit_fields() {
    let cases = [
        (328, 3, 0x00000006),
        (329, 3, 0xfffffffe),
        (330, 3, 0x00000002),
        (334, 3, 0x20000000),
        (335, 3, 0x00001900),
        (376, 3, 0x80000018),
        (836, 3, 0x02020200),
        (837, 3, 0x8000001e),
        (838, 3, 0x00000067),
        (839, 3, 0x000000d8),
        (879, 3, 0x00000067),
        (881, 3, 0x00000003),
        (882, 3, 0x8000001b),
        (278, 2, 0x00000000),
        (280, 2, 0x00000000),
        (282, 2, 0x04000000),
        (283, 2, 0x00000000),
        (284, 2, 0x8000001b),
        (285, 2, 0x8000001b),
        (286, 2, 0x7fffffe4),
        (867, 2, 0x07fffffc),
        (868, 2, 0x00000006),
        (439, 1, 0x7fffffe6),
        (440, 1, 0x98000001),
        (441, 1, 0x00000000),
        (442, 1, 0x00000000),
        (443, 1, 0x00000001),
    ];
    word_family(&cases, 0x80000019, 2);
    let sdwa = [0x340406f9, 0x06061002];
    sample(&[&PREFIX, &sdwa, &TAIL]).unwrap();
    assert_eq!(eval(&sdwa, 0x12340002, 7), 0x1234001c);
    let uninitialized = [0x340806f9, sdwa[1]];
    assert!(sample(&[&PREFIX, &uninitialized, &TAIL]).is_err());
    let literal = [0x360406ff, 0xff0000ff];
    sample(&[&PREFIX, &literal, &TAIL]).unwrap();
    assert_eq!(eval(&literal, 0, 0x12345678), 0x12000078);
}

#[test]
fn sampled_half_math() {
    for (op, src, result) in [
        (306, 0x20702, 0x4200),
        (307, 0x20702, 0xbc00),
        (308, 0x20702, 0x3c00),
        (309, 0x20702, 0x4000),
        (310, 0x20702, 0x4200),
        (313, 0x20702, 0x4000),
        (314, 0x20702, 0x3c00),
        (475, 0x102, 0x3c00),
        (476, 0x102, 0x3c00),
        (477, 0x102, 0x3c00),
        (478, 0x102, 0x3c00),
        (843, 0x40a0702, 0x4200),
        (849, 0x40a0702, 0x3c00),
        (852, 0x40a0702, 0x4000),
        (855, 0x40a0702, 0x3c00),
    ] {
        let code = [0xd4000002 | op << 16, src];
        sample(&[&PREFIX, &code, &TAIL]).unwrap_or_else(|e| panic!("half {op}: {e}"));
        assert_eq!(eval(&code, 0xa5a53c00, 0x4000), 0xa5a50000 | result, "{op}");
        let absent = [code[0] + 2, src];
        assert!(sample(&[&PREFIX, &absent, &TAIL]).is_err());
    }
    for (code, result) in [
        ([0x6e040702, 0x4000], 0x4400),
        ([0x70040702, 0x4000], 0x4400),
        ([0xcc0e0002, 0x40a0702], 0x42004200),
        ([0xcc0f0002, 0x20702], 0x42004200),
        ([0xcc100002, 0x20702], 0x40004000),
        ([0xcc110002, 0x20702], 0x3c003c00),
        ([0xcc120002, 0x20702], 0x40004000),
        ([0xcc200002, 0x1c0a0702], 0x40000000),
        ([0xd5328002, 0x20702], 0x3c00),
        ([0xd5320002, 0x8020702], 0x4200),
        ([0xd74b4002, 0x40a0702], 0x42003c00),
    ] {
        sample(&[&PREFIX, &code, &TAIL]).unwrap();
        assert_eq!(eval(&code, 0x3c00, 0x4000), result, "{code:x?}");
    }
    for op in [0xcc210002, 0xcc220002] {
        assert!(sample(&[&PREFIX, &[op, 0x1c0a0702], &TAIL]).is_err());
    }
}

#[test]
fn sampled_integer_words() {
    let cases = [
        (265, 2, 0x00000032),
        (266, 2, 0x00000000),
        (267, 2, 0x00000032),
        (268, 2, 0x00000000),
        (273, 2, 0x80000019),
        (274, 2, 0x00000002),
        (275, 2, 0x00000002),
        (276, 2, 0x80000019),
        (293, 2, 0x8000001b),
        (294, 2, 0x80000017),
        (295, 2, 0x7fffffe9),
        (322, 3, 0x00000035),
        (323, 3, 0x00000035),
        (333, 3, 0x4000000e),
        (338, 3, 0x80000019),
        (339, 3, 0x00000002),
        (341, 3, 0x00000003),
        (342, 3, 0x80000019),
        (344, 3, 0x00000002),
        (345, 3, 0x00000003),
        (346, 3, 0x0000009a),
        (347, 3, 0x00970003),
        (348, 3, 0x0000801a),
        (349, 3, 0x8000001a),
        (361, 2, 0x00000032),
        (362, 2, 0x00000001),
        (364, 2, 0xffffffff),
        (369, 3, 0x0000001a),
        (771, 2, 0x8000001b),
        (772, 2, 0x80000017),
        (773, 2, 0x80000032),
        (775, 2, 0x80000000),
        (776, 2, 0x80000000),
        (777, 2, 0x80000019),
        (778, 2, 0x80000019),
        (779, 2, 0x80000002),
        (780, 2, 0x80000002),
        (781, 2, 0x8000001b),
        (782, 2, 0x80000017),
        (788, 2, 0x80000400),
        (832, 3, 0x80000035),
        (850, 3, 0x80000002),
        (851, 3, 0x80000002),
        (853, 3, 0x80000019),
        (854, 3, 0x80000019),
        (856, 3, 0x80000003),
        (857, 3, 0x80000003),
        (862, 3, 0x80000035),
        (877, 3, 0x8000001e),
        (883, 3, 0x00000035),
        (885, 3, 0x00000035),
        (886, 2, 0x80000017),
        (895, 2, 0x8000001b),
    ];
    word_family(&cases, 0x80000019, 2);
    let saturate = [0xd5258002, 0x20702];
    sample(&[&PREFIX, &saturate, &TAIL]).unwrap();
    assert_eq!(eval(&saturate, u32::MAX, 2), u32::MAX);
    let hi = [0xd7034002, 0x20702];
    sample(&[&PREFIX, &hi, &TAIL]).unwrap();
    assert_eq!(eval(&hi, 0xaabb0002, 2), 0x00040002);
    assert!(sample(&[&PREFIX, &[hi[0] + 2, hi[1]], &TAIL]).is_err());
}

#[test]
fn sampled_pack_words() {
    for (op, a, b, expected) in [
        (401, 0x08040201, 0, 0x3f800000),
        (402, 0x08040201, 0, 0x40000000),
        (403, 0x08040201, 0, 0x40800000),
        (404, 0x08040201, 0, 0x41000000),
        (389, 2, 0, 0x40000000),
        (390, 2, 0, 0x40000000),
        (391, 0x40000000, 0, 2),
        (392, 0x40000000, 0, 2),
        (394, 0x40000000, 0, 0x40004000),
        (395, 0xa5a54000, 0, 0x40000000),
        (396, 0x3fe00000, 0, 2),
        (397, 0x3fe00000, 0, 1),
        (464, 0xa5a50002, 0, 0xa5a54000),
        (465, 0xa5a5fffe, 0, 0xa5a5c000),
        (466, 0xa5a54000, 0, 0xa5a50002),
        (467, 0xa5a5c000, 0, 0xa5a5fffe),
        (483, 0xa5a53c00, 0, 0xa5a57fff),
        (484, 0xa5a53c00, 0, 0xa5a5ffff),
        (785, 0xa5a53c00, 0x4000, 0x40003c00),
        (786, 0x3c00, 0x3800, 0x40007fff),
        (787, 0x3c00, 0x3800, 0x8000ffff),
        (872, 0x3f800000, 0x3f000000, 0x40007fff),
        (873, 0x3f800000, 0x3f000000, 0x8000ffff),
        (874, 0x12345678, 3, 0x0003ffff),
        (875, 0x12345678, 3, 0x00037fff),
        (303, 0x3f800000, 0x40000000, 0x40003c00),
    ] {
        let src = if op == 303 || op >= 785 {
            0x20702
        } else {
            0x102
        };
        let code = [0xd4000002 | op << 16, src];
        sample(&[&PREFIX, &code, &TAIL]).unwrap_or_else(|e| panic!("pack {op}: {e}"));
        assert_eq!(eval(&code, a, b), expected, "{op}");
    }
    let literal = [0x5e0406ff, 0x3f800000];
    sample(&[&PREFIX, &literal, &TAIL]).unwrap();
    assert_eq!(eval(&literal, 0, 0x40000000), 0x40003c00);
    assert!(sample(&[&PREFIX, &[0xd58a0004, 0x102], &TAIL]).is_err());
}

#[test]
fn sampled_wave32_predicate_words() {
    let mut narrow = PREFIX;
    narrow[5] = 0xbe9f037e;
    narrow[6] = 0xbefe091f;
    let mut tail = TAIL;
    tail[3] = 0xbefe031f;
    for (wide, start, end, save) in [
        (false, narrow, tail, 0xbe983c6a),
        (true, PREFIX, TAIL, 0xbe98246a),
    ] {
        let mut idempotent = start;
        idempotent[5] = if wide { 0xbe9e247e } else { 0xbe9f3c7e };
        sample_wave(&[&idempotent, &end], wide).expect("AND_SAVEEXEC with EXEC");
        let mut vcc = start;
        vcc[5] = if wide { 0xbeea047e } else { 0xbeea037e };
        vcc[6] = if wide { 0xbefe0a6a } else { 0xbefe096a };
        let mut restore = end;
        restore[3] = if wide { 0xbefe046a } else { 0xbefe036a };
        sample_wave(&[&vcc, &restore], wide).expect("save in VCC");
        assert!(sample_wave(&[&vcc, &[LT], &restore], wide).is_err());
        let launch = |body: &[u32]| sample_wave(&[&start, &end[..3], body, &end[3..]], wide);
        for body in [
            &[LT, SELECT][..],
            &[0x7c0206f9, 0x06060002, SELECT],
            &[0xd4010018, 0x20702, 0xd5010002, 0x00620702],
            &[LT | 1 << 21, 0x7e040303],
            &[LT, save, 0x7e040303],
        ] {
            launch(body).expect("sampled wave masks");
            for subgroup in [1, 32, 64] {
                for (a, b) in [(0x3f000000, 0x3f800000), (0x3f800000, 0x3f000000)] {
                    assert_eq!(eval_wave(body, a, b, wide, subgroup), 0x3f800000);
                }
            }
        }
        let odd = [0xd4010019, 0x20702, 0xd5010002, 0x00660702];
        assert_eq!(launch(&odd).is_ok(), !wide);
        for body in [
            &[LT, save ^ 0x1800, 0x7e040303][..],
            &[LT, save, 0x7e040218],
            &[LT, save, 0x7e040303, 0x7e040303],
            &[LT, save | 1, 0x7e040303],
            &[0xd4010019, 0x20702, 0xd5010002, 0x00620702],
            &[0xd401006b, 0x20702, 0xd5010002, 0x01ae0702],
            &[0xd401007f, 0x20702, 0xd5010002, 0x01fe0702],
        ] {
            assert!(launch(body).is_err(), "{wide}: {body:x?}");
        }
    }
}

#[test]
fn sampled_float_modifiers() {
    for (op, src, result) in [
        (259, 0x20702, 0x40c00000),
        (260, 0x20702, 0xc0000000),
        (261, 0x20702, 0x40000000),
        (264, 0x20702, 0x41000000),
        (271, 0x20702, 0x40000000),
        (272, 0x20702, 0x40800000),
        (287, 0x20702, 0x40c00000),
        (299, 0x20702, 0x40c00000),
        (321, 0x40a0702, 0x40c00000),
        (331, 0x40a0702, 0x40c00000),
        (337, 0x40a0702, 0xc0000000),
        (340, 0x40a0702, 0x40800000),
        (343, 0x40a0702, 0x40000000),
    ] {
        let code = [0xd4000102 | op << 16, src];
        sample(&[&PREFIX, &code, &TAIL]).unwrap_or_else(|e| panic!("float {op}: {e}"));
        assert_eq!(eval(&code, 0xc0000000, 0x40800000), result, "{op}");
    }
    for (code, result) in [
        (&[0x100406ff, 0x40000000][..], 0x41000000),
        (&[0xd5570002, 0x03fe0702, 0x40400000], 0x40400000),
        (&[0xd5410002, 0x03fe0702, 0x40400000], 0x41300000),
        (&[0xd54b0002, 0x03fe0702, 0x40400000], 0x41300000),
        (&[0xd5418002, 0x040a0702], 0x3f800000),
        (&[0xd51f0002, 0x08020702], 0x41a00000),
        (&[0xd5030002, 0x40020702], 0xc0000000),
        (&[0x40040702, 0x40400000], 0x41200000),
        (&[0x42040702, 0x40400000], 0x41300000),
        (&[0x58040702, 0x40400000], 0x41200000),
        (&[0x5a040702, 0x40400000], 0x41300000),
    ] {
        sample(&[&PREFIX, code, &TAIL]).unwrap();
        assert_eq!(eval(code, 0x40000000, 0x40800000), result, "{code:x?}");
    }
    for code in [
        [0xd51f0104, 0x20702],
        [0xd5410802, 0x140a0702],
        [0xd5038002, 0x20702],
    ] {
        assert!(sample(&[&PREFIX, &code, &TAIL]).is_err());
    }
}

#[test]
fn sampled_unary_reads_only_defined_sources() {
    for (opcode, expected) in [
        (33, -1.0f32),
        (34, -1.0),
        (35, -2.0),
        (36, -2.0),
        (42, -0.5),
    ] {
        let plain = [0x7e04_0102 | opcode << 9];
        let extended = [0xd580_0102 | opcode << 16, 0x2000_0102];
        let x = if opcode == 42 { -2.0f32 } else { -1.5 };
        for code in [&plain[..], &extended[..]] {
            sample(&[&PREFIX, code, &TAIL]).expect("defined unary helper");
            assert_eq!(eval(code, x.to_bits(), 0), expected.to_bits());
        }
        for z in [0x104, 0x302, 0x4000_0102, 0x0400_0102] {
            assert!(sample(&[&PREFIX, &[extended[0], z], &TAIL]).is_err());
        }
    }
    assert_eq!(eval(&[0x7e04_4902], 0x8000_0001, 0), 0x8000_0000);
    assert_eq!(eval(&[0x7e04_4902], 0x7fc1_2345, 0), 0x7fc1_2345);
}

#[test]
fn sampled_half_scale_edges() {
    let add = [0x0604_06f9, 0x0606_c602];
    for (x, expected) in [
        (0x8080_0000, 0x8000_0000),
        (0x0080_0000, 0),
        (0x00ff_ffff, 0),
        (0x80ff_ffff, 0x8000_0000),
        (0x0100_0000, 0x0080_0000),
        (0, 0),
        (0x8000_0000, 0),
        (0x7f80_0000, 0x7f80_0000),
        (0xff80_0000, 0xff80_0000),
        (0x7f80_0001, 0x7f80_0001),
        (0xffc0_1234, 0xffc0_1234),
    ] {
        for wide in [false, true] {
            let result = eval_wave(&add, x, 0x8000_0000, wide, 1);
            assert_eq!(result, expected, "half scale {x:08x} wide={wide}");
        }
    }
    for wide in [false, true] {
        let mut prefix = PREFIX;
        let mut tail = TAIL;
        if !wide {
            prefix[5] = 0xbe9e037e;
            prefix[6] = 0xbefe097e;
            tail[3] = 0xbefe031e;
        }
        sample_wave(&[&prefix, &add, &tail], wide).unwrap();
        for (word, expected) in [(0xd541_0002, 0x8000_0000), (0xd541_8002, 0)] {
            let mad = [word, 0x1c0a_0702];
            sample_wave(&[&prefix, &mad, &tail], wide).unwrap();
            assert_eq!(eval_wave(&mad, 0x8080_0000, 0, wide, 1), expected);
            assert_eq!(eval_wave(&mad, 0x00ff_ffff, 0, wide, 1), 0);
        }
    }
}

#[test]
fn sampled_ternary_scale_before_clamp() {
    for (w, z, x, y, expected) in [
        (
            0xd541_0002,
            0x1c0a_0702,
            0x4000_0000,
            0x4080_0000,
            0x40a0_0000,
        ),
        (
            0xd541_8002,
            0x1c0a_0702,
            0x3e80_0000,
            0x4080_0000,
            0x3f20_0000,
        ),
        (
            0xd54b_0002,
            0x1c0a_0702,
            0x4000_0000,
            0x4080_0000,
            0x40a0_0000,
        ),
        (
            0xd54b_8002,
            0x1c0a_0702,
            0x3e80_0000,
            0x4080_0000,
            0x3f20_0000,
        ),
        (
            0xd541_0002,
            0x140a_0702,
            0x4000_0000,
            0x4080_0000,
            0x4220_0000,
        ),
        (
            0xd541_0002,
            0x140a_0703,
            0x4000_0000,
            0x4080_0000,
            0x4290_0000,
        ),
        (
            0xd557_0002,
            0x0c0a_0702,
            0x3e80_0000,
            0x4080_0000,
            0x3f00_0000,
        ),
        (0xd557_0002, 0x1c0a_0702, 0x0080_0000, 0x4080_0000, 0),
        (0xd557_0002, 0x1c0a_0702, 0x00ff_ffff, 0x4080_0000, 0),
        (0xd557_0002, 0x1c0a_0702, 0x8000_0000, 0x8000_0000, 0),
        (
            0xd557_0002,
            0x140a_0702,
            0x7f00_0000,
            0x4080_0000,
            0x7f80_0000,
        ),
    ] {
        let code = [w, z];
        sample(&[&PREFIX, &code, &TAIL]).expect("power-of-two scale before clamp");
        assert_eq!(eval(&code, x, y), expected);
    }
}

#[test]
fn sampled_ternary_clamp_tracks_all_sources() {
    for (op, expected) in [
        (321, 0x3f80_0000),
        (331, 0x3f80_0000),
        (337, 0),
        (340, 0x3f80_0000),
        (343, 0x3f00_0000),
    ] {
        let w = 0xd400_8102 | op << 16;
        let code = [w, 0x040a_0702];
        sample(&[&PREFIX, &code, &TAIL]).expect("clamp after modified ternary");
        assert_eq!(eval(&code, 0xbf00_0000, 0x4080_0000), expected);
        let missing = [w, 0x0426_0702];
        let error = sample(&[&PREFIX, &missing, &TAIL]).unwrap_err();
        assert!(error.contains("undefined helper input"), "{error}");
        for invalid in [[w | 0x800, code[1]], [w | 0x4000, code[1] | 0x0800_0000]] {
            assert!(sample(&[&PREFIX, &invalid, &TAIL]).is_err());
        }
    }
    let stale = [&PREFIX[..6], &[0x7e12_0280], &PREFIX[6..]].concat();
    assert!(sample(&[&stale, &[0xd541_8102, 0x0426_0702], &TAIL]).is_err());
    let negated = [0xd541_8102, 0x440a_0702];
    sample(&[&PREFIX, &negated, &TAIL]).unwrap();
    assert_eq!(eval(&negated, 0xbf00_0000, 0x4080_0000), 0);
}

#[test]
fn sampled_scalar_data_not_ballots() {
    const READ: u32 = 0x7e040214;
    for (words, result) in [
        (&[0x8f148283][..], 12),
        (&[0x92148283], 28),
        (&[0xb014fffe], 0xfffffffe),
        (&[0xbe9404ff, 0x87654321], 0x87654321),
        (&[0xbe9404ff, 0x87654321, 0xbe940315], 0),
        (&[0x93148283], 6),
        (&[0x87148283], 2),
        (&[0x88148483], 7),
        (&[0x9394ff8a, 0x20001], 1),
        (&[0x9414ff8e, 0x20001], u32::MAX),
        (&[0xbf0d8182, 0x85148483], 3),
        (&[0xbf0c8182, 0x85148483], 4),
        (&[0xb0140003, 0xb8140007], 21),
        (&[0xbeea0383, 0x9314826a], 6),
    ] {
        let code = [words, &[READ]].concat();
        sample(&[&PREFIX, &code, &TAIL]).unwrap_or_else(|e| panic!("scalar {words:x?}: {e}"));
        assert_eq!(eval(&code, 0, 0), result, "{words:x?}");
    }
    for code in [
        &[0x8f148217][..],
        &[0xb8140007],
        &[0x85148483],
        &[0xbe880382],
        &[0xbe900382],
        &[0xbe9f0382],
        &[LT, 0x9314826a],
        &[LT, 0xbeeb0382, SELECT],
        &[0xbeea0481, SELECT],
        &[0xbeea0382, LT, 0x7e04026a],
        &[0xbf0d816a],
        &[0xb0140001, 0x931482fb],
    ] {
        assert!(sample(&[&PREFIX, code, &TAIL]).is_err(), "{code:x?}");
    }
    assert!(sample(&[&PREFIX[..4], &[0xbe940308], &PREFIX[4..], &TAIL]).is_err());
}

#[test]
fn sampled_frozen_vcc_requires_distinct_live_ranges() {
    let loads = [
        FrozenLoad {
            site: 0,
            dst: 8,
            words: 8,
            offset: 0,
            guarded: false,
        },
        FrozenLoad {
            site: 1,
            dst: 16,
            words: 4,
            offset: 8,
            guarded: false,
        },
        FrozenLoad {
            site: 2,
            dst: 106,
            words: 2,
            offset: 12,
            guarded: false,
        },
    ];
    let check = |early: &[u32], body: &[u32]| {
        let words = [
            &PREFIX[..4],
            &[0xf4041a80, 0xfa000030],
            early,
            &PREFIX[4..],
            body,
            &TAIL,
        ]
        .concat();
        lower_pixel_images(&words, &options(), &loads, &[[0, 8]])
    };
    check(&[], &[0x7e04026a, 0x7e06026b, LT, SELECT]).expect("waited VCC data then predicate");
    assert!(check(&[0xbe94036a], &[]).is_err());
    assert!(check(&[LT], &[]).is_err());
    assert!(check(&[], &[SELECT]).is_err());
    assert!(check(&[], &[LT, 0x7e04026b]).is_err());
}
#[test]
fn saved_pixel_liveness_survives_helper_samples() {
    for wide in [true, false] {
        let mut start = PREFIX;
        let mut end = TAIL;
        let reduce = if wide {
            0x8a9e6a1e
        } else {
            start[5] = 0xbe9e037e;
            start[6] = 0xbefe091e;
            end[3] = 0xbefe031e;
            0x8a1e6a1e
        };
        let launch = |body: &[u32]| sample_wave(&[&start, body, &end], wide);
        let module = launch(&[LT, reduce, LT, reduce]).expect("saved live mask reduction");
        let mut body = &module[5..];
        let mut operations = Vec::new();
        while !body.is_empty() {
            let code = body[0] as u16;
            if matches!(code, op::IMAGE_SAMPLE_IMPLICIT_LOD | op::KILL) {
                operations.push(code);
            }
            body = &body[(body[0] >> 16) as usize..];
        }
        assert_eq!(operations, [op::IMAGE_SAMPLE_IMPLICIT_LOD, op::KILL]);
        for bad in [
            &[reduce][..],
            &[LT, reduce ^ 1],
            &[LT, reduce ^ 0x800000],
            &[LT, reduce, 0x85148483],
            &[LT, reduce, 0x7e04021e],
            &[LT, 0xbeea0380, reduce],
        ] {
            assert!(launch(bad).is_err(), "{wide} {bad:x?}");
        }
    }
}
