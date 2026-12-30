use super::super::super::{Tx, op};
use super::super::arithmetic;
use super::{PREFIX, SAMPLE, TAIL, check};
use crate::lower::{LOGEXP_WORDS, Options, PS5_RSQ_TABLE_WORDS, Stage};
use crate::{Decode, Isa};
use relift_gpu_spvi::{Denorm, Env, Memory, Module, Run, io_key};

fn coefficients() -> Vec<u8> {
    let logexp = include_str!(concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../runtime/guests/orbis/logexp_table.inc"
    ));
    let rsq = include_str!(concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../runtime/guests/orbis/rsq_table.inc"
    ));
    let mut words: Vec<u32> = logexp
        .split_whitespace()
        .map(|w| w.trim_end_matches(',').parse().unwrap())
        .collect();
    assert_eq!(words.len(), LOGEXP_WORDS as usize);
    words.extend(
        rsq.lines()
            .skip(1)
            .flat_map(str::split_whitespace)
            .map(|w| {
                u32::from_str_radix(w.trim_start_matches("0x").trim_end_matches("u,"), 16).unwrap()
            }),
    );
    assert_eq!(words.len(), (LOGEXP_WORDS + PS5_RSQ_TABLE_WORDS) as usize);
    words.into_iter().flat_map(u32::to_le_bytes).collect()
}

fn evaluate(code: &[u32], a: u32, b: u32, table: &[u8]) -> u32 {
    let i = Isa::Ps5.decode(code).unwrap();
    assert_eq!(i.words(), code.len());
    if i.encoding().name != "VOP1_VOP_SDWA" {
        assert_eq!(arithmetic(&i).unwrap().0, 2);
    }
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
    t.snapshot_rcp = true;
    t.pixel_sqrt = i.name() == "V_SQRT_F32";
    t.pixel_rsq = i.name() == "V_RSQ_F32";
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
    for (reg, bits) in [(2, a), (3, b)] {
        let val = t.cu(bits);
        t.set_vreg(reg, lane, val);
    }
    t.inst(&i).unwrap();
    let result = t.vreg(2, lane);
    let out = t.io_var(3, t.u32t, Some(0), None);
    t.m.emit_void(op::STORE, &[out, result]);
    t.m.emit_void(op::RETURN, &[]);
    t.m.emit_void(op::FUNCTION_END, &[]);
    let words = t.finish(main, splice, false);
    super::capture(&words);
    let module = Module::parse(&words);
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
        subgroup_size: 1,
        fold_identity: false,
    };
    let mem = Memory {
        regions: vec![
            (0x10000, vec![0; 256]),
            (0x20000, vec![0; 4]),
            (0x30000, table.to_vec()),
            (0x80000, vec![0x55; 4]),
        ],
    };
    let mut runner = Run::new(&module, &env, mem);
    runner.main();
    runner.mem.read(0x80000, 4) as u32
}

mod unary_sdwa;

#[test]
fn sampled_arithmetic_exact_words() {
    let table = coefficients();
    let cases: &[(&[u32], u32, u32, u32)] = &[
        (&[0x7e040b03], 0x00000000, 0xfffffffe, 0xc0000000),
        (&[0x7e040d03], 0x00000000, 0x00000003, 0x40400000),
        (&[0x7e040f03], 0x00000000, 0x7fc01234, 0x00000000),
        (&[0x7e040f03], 0x00000000, 0x7f800000, 0xffffffff),
        (&[0x7e040f03], 0x00000000, 0xbf800000, 0x00000000),
        (&[0x7e041103], 0x00000000, 0xff800000, 0x80000000),
        (&[0x7e041103], 0x00000000, 0x7f800000, 0x7fffffff),
        (&[0x7e041103], 0x00000000, 0x7fc01234, 0x00000000),
        (&[0x7e041103], 0x00000000, 0xbfc00000, 0xffffffff),
        (&[0x7e044103], 0x00000000, 0xb3000000, 0x3f7fffff),
        (&[0x7e044b03], 0x00000000, 0x3f000000, 0x3fb504f3),
        (&[0x7e044f03], 0x00000000, 0x3f800001, 0x3438aa3b),
        (&[0x7e045503], 0x00000000, 0x40000000, 0x3f000000),
        (&[0x7e045d03], 0x00000000, 0x40000000, 0x3f3504f3),
        (&[0x7e046703], 0x00000000, 0x40000000, 0x3fb504f3),
        (&[0x2c040702], 0x00000021, 0x80000000, 0x40000000),
        (&[0x30040702], 0x00000021, 0x80000000, 0xc0000000),
        (&[0x34040702], 0x00000021, 0x00000003, 0x00000006),
        (&[0x36040702], 0x00000003, 0x00000005, 0x00000001),
        (&[0x38040702], 0x00000003, 0x00000005, 0x00000007),
        (&[0x3a040702], 0x00000003, 0x00000005, 0x00000006),
        (&[0x4a040702], 0xffffffff, 0x00000001, 0x00000000),
        (&[0x4c040702], 0x00000000, 0x00000001, 0xffffffff),
        (&[0x4e040702], 0x00000000, 0x00000001, 0x00000001),
        (&[0x3e040703], 0xbf800000, 0x3f800800, 0x3a000000),
        (&[0x56040703], 0xbf800000, 0x3f800800, 0x3a000400),
        (
            &[0xd51f0002, 0x00020703],
            0xbf800000,
            0x3f800800,
            0x3a000000,
        ),
        (
            &[0xd52b0002, 0x00020703],
            0xbf800000,
            0x3f800800,
            0x3a000400,
        ),
        (
            &[0xd5410002, 0x040a0703],
            0xbf800000,
            0x3f800800,
            0x3a000000,
        ),
        (
            &[0xd54b0002, 0x040a0703],
            0xbf800000,
            0x3f800800,
            0x3a000400,
        ),
        (
            &[0x40040702, 0x40400000],
            0x40000000,
            0x40800000,
            0x41200000,
        ),
        (
            &[0x42040702, 0x40400000],
            0x40000000,
            0x40800000,
            0x41300000,
        ),
        (
            &[0x58040702, 0x40400000],
            0x40000000,
            0x40800000,
            0x41200000,
        ),
        (
            &[0x5a040702, 0x40400000],
            0x40000000,
            0x40800000,
            0x41300000,
        ),
        (
            &[0xd76f0002, 0x040a0703],
            0x00000001,
            0x00000002,
            0x00000009,
        ),
        (
            &[0xd7710002, 0x040a0703],
            0x00000001,
            0x00000002,
            0x00000003,
        ),
    ];
    for &(op, a, b, expected) in cases {
        let body = [&PREFIX[..], op, &SAMPLE, &TAIL].concat();
        check(&body, &[[0, 8]]).unwrap();
        assert_eq!(evaluate(op, a, b, &table), expected, "{op:x?} {a:x} {b:x}");
    }
    let bad = [0xd5410802, 0x140a0703];
    let body = [&PREFIX[..], &bad, &SAMPLE, &TAIL].concat();
    assert!(check(&body, &[[0, 8]]).is_err_and(|e| {
        e.to_string()
            .contains("image helper writer ENC_VOP3 V_MAD_F32")
    }));
}
