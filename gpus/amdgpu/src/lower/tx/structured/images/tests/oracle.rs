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

fn trig_module(vertex: bool, wide: bool) -> Vec<u32> {
    let stage = if vertex { Stage::Vertex } else { Stage::Pixel };
    let mut opt = Options::graphics(stage, 0, 0);
    opt.float_mode = 0xc0;
    opt.ieee = false;
    opt.wave64 = wide;
    opt.color_format = if vertex { 0 } else { 4 };
    let mut t = Tx::new(&opt);
    t.gfx_trig = true;
    t.flush = true;
    t.projected_masks = true;
    let void = t.m.t_void();
    let ty = t.m.t_fn(void);
    let main = t.m.id();
    let entry = t.m.id();
    t.m.emit_void(op::FUNCTION, &[void, main, 0, ty]);
    t.m.emit_void(op::LABEL, &[entry]);
    let splice = t.m.body.len();
    let float = t.m.t_f32();
    let vec4 = t.m.t_vec(float, 4);
    let x = if vertex {
        let index = t.io_var(1, t.i32t, None, Some(42));
        let index = t.m.emit(op::LOAD, t.i32t, &[index]);
        t.m.bitcast(t.u32t, index)
    } else {
        let position = t.io_var(1, vec4, None, Some(15));
        let pos = t.m.emit(op::LOAD, vec4, &[position]);
        let x = t.m.emit(op::COMPOSITE_EXTRACT, float, &[pos, 0]);
        let x = t.un(op::CONVERT_F_TO_U, x);
        t.opk(op::BITWISE_AND, x, 31)
    };
    let first = t.opk(op::I_MUL, x, 3);
    let shadow = if vertex {
        0
    } else {
        let id = t.readonly_words(1, 7, 128);
        t.tables.insert("shadow", id);
        id
    };
    let [raw, sine, cosine] = [0, 1, 2].map(|k| {
        let index = t.opk(op::I_ADD, first, k);
        if vertex {
            t.load_at(index)
        } else {
            t.ps5_table_word(shadow, index)
        }
    });
    let one = t.cu(1);
    let lane = t.cu(0);
    t.set_sreg(126, one);
    t.set_vreg(3, lane, raw);
    let [red, green] = [(0x7e04_6b03, sine), (0x7e04_6d03, cosine)].map(|(word, expected)| {
        let i = Isa::Ps5.decode(&[word]).unwrap();
        t.inst(&i).unwrap();
        let result = t.vreg(2, lane);
        t.test(op::I_EQUAL, result, expected)
    });
    let (out, components) = if vertex {
        let out = t.io_var(3, vec4, None, Some(0));
        let valid = t.and_b(red, green);
        let next = t.opk(op::I_ADD, x, 1);
        let next = t.opk(op::U_MOD, next, 3);
        let id = t.sel(valid, x, next);
        let [x, y] = [1, 2].map(|k| {
            let high = t.testk(op::I_EQUAL, id, k);
            t.selk(high, 0x4040_0000, 0xbf80_0000)
        });
        (out, [x, y, t.cu(0), t.cu(0x3f80_0000)])
    } else {
        let out = t.io_var(3, vec4, Some(0), None);
        let r = t.selk(red, 0x3f80_0000, 0);
        let g = t.selk(green, 0x3f80_0000, 0);
        (out, [r, g, r, g])
    };
    let components = components.map(|bits| t.m.bitcast(float, bits));
    let color = t.m.emit(op::COMPOSITE_CONSTRUCT, vec4, &components);
    t.m.emit_void(op::STORE, &[out, color]);
    t.m.emit_void(op::RETURN, &[]);
    t.m.emit_void(op::FUNCTION_END, &[]);
    t.finish(main, splice, false)
}

#[test]
fn gfx1036_trig_fragment() {
    use std::fmt::Write;
    let mut fixture = String::new();
    for (vertex, name) in [(false, "trig_frag"), (true, "trig_vert")] {
        let words = trig_module(vertex, true);
        assert_eq!(words, trig_module(vertex, false));
        let mut inst = &words[5..];
        let mut helper = false;
        let mut costs = Vec::new();
        let mut calls = 0;
        let mut counts = [0; 4];
        while let Some(&header) = inst.first() {
            let opcode = header & 65535;
            if opcode == 54 {
                helper = inst[3] == 2;
                counts = [0; 4];
            } else if opcode == 57 {
                calls += 1;
            } else if helper {
                match opcode {
                    56 => costs.push(counts),
                    55 | 248 | 254 => {}
                    61 => counts[0] += 1,
                    65 => counts[1] += 1,
                    169 => counts[2] += 1,
                    _ => counts[3] += 1,
                }
            }
            inst = &inst[(header >> 16) as usize..];
        }
        assert_eq!(calls, 2);
        assert_eq!(costs.len(), 2);
        assert!(costs.iter().all(|c| c[..2] == [8, 8]));
        eprintln!("{name} wave32=wave64 SPIR-V SIN,COS [loads,access,select,other] {costs:?}");
        writeln!(fixture, "static const uint32_t {name}[] = {{").unwrap();
        for row in words.chunks(8) {
            for word in row {
                write!(fixture, "0x{word:08x},").unwrap();
            }
            fixture.push('\n');
        }
        fixture.push_str("};\n");
    }
    let file = concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../runtime/guests/orbis/tests/trig_frag.inc"
    );
    assert_eq!(std::fs::read_to_string(file).unwrap(), fixture);
}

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
