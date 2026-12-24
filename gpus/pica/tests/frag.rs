//! Known answers for the fragment stage: the compute form of the combiner,
//! fog and alpha-test SPIR-V run on relift-gpu-spvi, with expected values
//! worked by hand from the formulas in README.md ("Fragment stage");
//! random states against `frag::eval`; and `spirv-val` on fragment forms.

use relift_gpu_pica::frag::{
    self, Config, DATA_BUFFER, DATA_CONST, DATA_FOG_COLOR, DATA_FOG_LUT, DATA_LEN, DATA_PARAMS,
    Inputs, KAT_BINDING, KAT_DATA, KAT_IN_DEPTH, KAT_IN_PRIMARY, KAT_LEN, KAT_OUT_BUFFERS,
    KAT_OUT_COLOR, KAT_OUT_STAGES, KAT_OUT_STATE, Outputs, Stage, func, src,
};
use relift_gpu_spvi::{Denorm, Env, Memory, Module, Run};
use std::collections::HashMap;

const IO: u64 = 0x10_0000;

fn spirv_val(words: &[u32]) {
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

fn env() -> Env {
    Env {
        denorm: Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
        uniforms: HashMap::from([((0, KAT_BINDING), IO)]),
        arrays: HashMap::new(),
        io: HashMap::new(),
        images: HashMap::new(),
        log_stores: false,
        local_id: [0; 3],
        group_id: [0; 3],
        local_index: 0,
        subgroup_size: 1,
        fold_identity: false,
    }
}

fn module(c: &Config) -> Module {
    let spv = frag::kat(c).expect("kat form");
    spirv_val(&spv);
    Module::parse(&spv)
}

fn run_module(m: &Module, data: &[u32], inp: &Inputs) -> Outputs {
    let mut io = vec![0u8; KAT_LEN as usize * 16];
    let mut put = |e: u32, k: usize, v: u32| {
        let a = 16 * e as usize + 4 * k;
        io[a..a + 4].copy_from_slice(&v.to_le_bytes());
    };
    for (n, c) in inp.colors.iter().enumerate() {
        for (k, &v) in c.iter().enumerate() {
            put(KAT_IN_PRIMARY + n as u32, k, u32::from(v));
        }
    }
    put(KAT_IN_DEPTH, 0, inp.depth.to_bits());
    for (i, &w) in data.iter().enumerate() {
        put(KAT_DATA + i as u32 / 4, i % 4, w);
    }
    let env = env();
    let mut run = Run::new(
        m,
        &env,
        Memory {
            regions: vec![(IO, io)],
        },
    );
    run.main();
    let mut rd = |e: u32| -> [u32; 4] {
        core::array::from_fn(|k| run.mem.read(IO + 16 * u64::from(e) + 4 * k as u64, 4) as u32)
    };
    let b = |v: [u32; 4]| v.map(|x| x as u8);
    let st = rd(KAT_OUT_STATE);
    Outputs {
        color: b(rd(KAT_OUT_COLOR)),
        killed: st[0] != 0,
        fog: st[1] as u8,
        stages: core::array::from_fn(|i| b(rd(KAT_OUT_STAGES + i as u32))),
        buffers: core::array::from_fn(|i| b(rd(KAT_OUT_BUFFERS + i as u32))),
    }
}

/// Runs the compute form and checks it against `frag::eval`.
fn run(c: &Config, data: &[u32], inp: &Inputs) -> Outputs {
    let m = module(c);
    let o = run_module(&m, data, inp);
    assert_eq!(o, frag::eval(c, data, inp), "SPIR-V and eval differ");
    o
}

/// A stage that passes the previous stage through.
fn pass() -> Stage {
    Stage {
        rgb_src: [src::PREVIOUS; 3],
        alpha_src: [src::PREVIOUS; 3],
        ..Stage::default()
    }
}

fn single(s: Stage) -> Config {
    let mut c = Config {
        stages: [pass(); 6],
        ..Config::default()
    };
    c.stages[0] = s;
    c
}

fn stage(srcs: [u8; 3], f: u8) -> Stage {
    Stage {
        rgb_src: srcs,
        alpha_src: srcs,
        rgb_func: f,
        alpha_func: f,
        ..Stage::default()
    }
}

fn data() -> Vec<u32> {
    vec![0; 4 * DATA_LEN as usize]
}

fn set(d: &mut [u32], e: u32, v: [u32; 4]) {
    d[4 * e as usize..4 * e as usize + 4].copy_from_slice(&v);
}

fn inputs(primary: [u8; 4], tex0: [u8; 4], tex1: [u8; 4]) -> Inputs {
    let mut i = Inputs::default();
    i.colors[0] = primary;
    i.colors[3] = tex0;
    i.colors[4] = tex1;
    i
}

const P: u8 = src::PRIMARY;
const T0: u8 = src::TEX0;
const T1: u8 = src::TEX1;

fn op(f: u8, a: [u8; 4], b: [u8; 4], c: [u8; 4]) -> [u8; 4] {
    let cfg = single(stage([P, T0, T1], f));
    run(&cfg, &data(), &inputs(a, b, c)).color
}

/// REPLACE: a.
#[test]
fn replace() {
    assert_eq!(
        op(func::REPLACE, [10, 20, 30, 40], [1, 2, 3, 4], [0; 4]),
        [10, 20, 30, 40]
    );
}

/// MODULATE: (a b + 127) / 255. 200·128 = 25600 → 25727/255 = 100;
/// 100·51 = 5100 → 5227/255 = 20; 255·255 → 255; 128·255 → 32767/255 =
/// 128.
#[test]
fn modulate() {
    assert_eq!(
        op(
            func::MODULATE,
            [200, 100, 255, 128],
            [128, 51, 255, 255],
            [0; 4]
        ),
        [100, 20, 255, 128]
    );
}

/// ADD: a + b clamped: 300 → 255, 30, 255, 0 + 0.
#[test]
fn add() {
    assert_eq!(
        op(func::ADD, [200, 10, 128, 0], [100, 20, 127, 0], [0; 4]),
        [255, 30, 255, 0]
    );
}

/// ADD_SIGNED: a + b − 128 clamped: 172, 0 (from −98), 128, 255 (from
/// 382).
#[test]
fn add_signed() {
    assert_eq!(
        op(
            func::ADD_SIGNED,
            [200, 10, 128, 255],
            [100, 20, 128, 255],
            [0; 4]
        ),
        [172, 0, 128, 255]
    );
}

/// INTERPOLATE: (a c + b (255 − c) + 127) / 255. a 200, b 100, c 64:
/// 12800 + 19100 + 127 = 32027 → 125; c 255 gives a, c 0 gives b; a 0,
/// b 255, c 1: 254·255 + 127 = 64897 → 254.
#[test]
fn interpolate() {
    assert_eq!(
        op(
            func::INTERPOLATE,
            [200, 200, 200, 0],
            [100, 100, 100, 255],
            [64, 255, 0, 1]
        ),
        [125, 200, 100, 254]
    );
}

/// SUBTRACT: a − b clamped at 0.
#[test]
fn subtract() {
    assert_eq!(
        op(func::SUBTRACT, [200, 10, 255, 5], [100, 20, 0, 5], [0; 4]),
        [100, 0, 255, 0]
    );
}

/// MULTIPLY_ADD: (a b + 127) / 255 + c: 100·128 → 50, + 50 = 100;
/// 255·255 → 255, + 10 → 255; 0 + 7 = 7; 128·128 = 16384 → 64, + 0.
#[test]
fn multiply_add() {
    assert_eq!(
        op(
            func::MULTIPLY_ADD,
            [100, 255, 0, 128],
            [128, 255, 9, 128],
            [50, 10, 7, 0]
        ),
        [100, 255, 7, 64]
    );
}

/// ADD_MULTIPLY: (min(a + b, 255) c + 127) / 255: 300 → 255, ·128 →
/// 32767/255 = 128; 80·128 = 10240 → 10367/255 = 40; 255·255 → 255;
/// 0.
#[test]
fn add_multiply() {
    assert_eq!(
        op(
            func::ADD_MULTIPLY,
            [200, 50, 255, 1],
            [100, 30, 0, 1],
            [128, 128, 255, 0]
        ),
        [128, 40, 255, 0]
    );
}

/// DOT3_RGB: Σ (2a − 255)(2b − 255) / 255, rounded, clamped, to r, g and
/// b. a (255, 128, 0), b (191, 128, 128): 255·127 + 1·1 + (−255)·1 =
/// 32131 → 32258/255 = 126. The alpha combiner runs on its own (here
/// REPLACE, 9). DOT3_RGBA writes 126 to alpha as well. a = b = (255, 255,
/// 255): 3·65025 → 765 → 255. a (0, 0, 0), b (255, 255, 255): negative
/// → 0.
#[test]
fn dot3() {
    let mut s = stage([P, T0, T1], func::DOT3_RGB);
    s.alpha_func = func::REPLACE;
    let d = data();
    let i = inputs([255, 128, 0, 9], [191, 128, 128, 0], [0; 4]);
    assert_eq!(run(&single(s), &d, &i).color, [126, 126, 126, 9]);
    s.rgb_func = func::DOT3_RGBA;
    assert_eq!(run(&single(s), &d, &i).color, [126, 126, 126, 126]);
    let i = inputs([255; 4], [255; 4], [0; 4]);
    assert_eq!(run(&single(s), &d, &i).color, [255; 4]);
    let i = inputs([0; 4], [255; 4], [0; 4]);
    assert_eq!(run(&single(s), &d, &i).color, [0; 4]);
}

/// Scale 2x and 4x multiply the result before the clamp; 3 is taken as
/// 1x. MODULATE 100·128 = 50: 1x 50, 2x 100, 4x 200, "3" 50; ADD 100 +
/// 100 at 2x is 400 → 255; SUBTRACT 10 − 20 at 4x stays 0.
#[test]
fn scale() {
    let i = inputs([100, 100, 10, 100], [128, 100, 20, 128], [0; 4]);
    let d = data();
    for (sc, want) in [(0, 50), (1, 100), (2, 200), (3, 50)] {
        let mut s = stage([P, T0, T1], func::MODULATE);
        s.rgb_scale = sc;
        s.alpha_scale = sc;
        assert_eq!(run(&single(s), &d, &i).color[0], want, "scale {sc}");
    }
    let mut s = stage([P, T0, T1], func::ADD);
    s.rgb_scale = 1;
    assert_eq!(run(&single(s), &d, &i).color[1], 255);
    let mut s = stage([P, T0, T1], func::SUBTRACT);
    s.rgb_scale = 2;
    assert_eq!(run(&single(s), &d, &i).color[2], 0);
}

/// The RGB operands of source (10, 20, 30, 40) and the alpha operands.
#[test]
fn operands() {
    let i = inputs([10, 20, 30, 40], [0; 4], [0; 4]);
    let d = data();
    let rgb = [
        (0, [10, 20, 30]),
        (1, [245, 235, 225]),
        (2, [40, 40, 40]),
        (3, [215, 215, 215]),
        (4, [10, 10, 10]),
        (5, [245, 245, 245]),
        (8, [20, 20, 20]),
        (9, [235, 235, 235]),
        (12, [30, 30, 30]),
        (13, [225, 225, 225]),
    ];
    for (o, want) in rgb {
        let mut s = stage([P, P, P], func::REPLACE);
        s.rgb_op[0] = o;
        let c = run(&single(s), &d, &i).color;
        assert_eq!([c[0], c[1], c[2]], want, "rgb operand {o}");
    }
    let alpha = [40, 215, 10, 245, 20, 235, 30, 225];
    for (o, want) in alpha.into_iter().enumerate() {
        let mut s = stage([P, P, P], func::REPLACE);
        s.alpha_op[0] = o as u8;
        assert_eq!(run(&single(s), &d, &i).color[3], want, "alpha operand {o}");
    }
}

/// Every source: the inputs, the constant colour of the reading stage,
/// and unknown ids (7..12) as zero.
#[test]
fn sources() {
    let mut i = Inputs::default();
    for (n, col) in i.colors.iter_mut().enumerate() {
        let b = n as u8 * 10;
        *col = [b + 1, b + 2, b + 3, b + 4];
    }
    let mut d = data();
    for n in 0..6 {
        set(&mut d, DATA_CONST + n, [100 + n, 110 + n, 120 + n, 130 + n]);
    }
    for id in 0..7u8 {
        let s = stage([id, P, P], func::REPLACE);
        assert_eq!(
            run(&single(s), &d, &i).color,
            i.colors[id as usize],
            "source {id}"
        );
    }
    assert_eq!(
        run(&single(stage([src::CONSTANT, P, P], func::REPLACE)), &d, &i).color,
        [100, 110, 120, 130]
    );
    let mut c = single(stage([P, P, P], func::REPLACE));
    c.stages[3] = stage([src::CONSTANT, P, P], func::REPLACE);
    assert_eq!(run(&c, &d, &i).color, [103, 113, 123, 133]);
    for id in 7..13u8 {
        let s = stage([id, P, P], func::REPLACE);
        assert_eq!(run(&single(s), &d, &i).color, [0; 4], "source {id}");
    }
}

/// Stage 0 (3dbrew): Previous gives the stage's third source, zero when
/// that is Previous too; Previous buffer gives zero.
#[test]
fn first_stage_previous() {
    let i = inputs([10, 20, 30, 40], [50, 60, 70, 80], [90, 100, 110, 120]);
    let mut d = data();
    set(&mut d, DATA_BUFFER, [1, 2, 3, 4]);
    let s = stage([src::PREVIOUS, P, T1], func::REPLACE);
    assert_eq!(run(&single(s), &d, &i).color, [90, 100, 110, 120]);
    let s = stage([T0, src::PREVIOUS, src::PREVIOUS], func::ADD);
    assert_eq!(run(&single(s), &d, &i).color, [50, 60, 70, 80]);
    let s = stage([src::PREVIOUS_BUFFER, P, P], func::REPLACE);
    assert_eq!(run(&single(s), &d, &i).color, [0; 4]);
}

/// The combiner buffer starts as TEXENV_BUFFER_COLOR (100, 110, 120,
/// 130). Stage 0 writes its RGB (constant (1, 2, 3, 4)) to it, not its
/// alpha; stage 1 (primary) updates nothing; stage 2 adds the buffer to
/// tex0 and writes both; stage 3 writes alpha only; stage 4 (bit 4 does
/// not exist) cannot write; stage 5 reads the buffer as stage 3 left it.
#[test]
fn combiner_buffer() {
    let i = inputs([10, 20, 30, 40], [5, 5, 5, 5], [0; 4]);
    let mut d = data();
    set(&mut d, DATA_BUFFER, [100, 110, 120, 130]);
    set(&mut d, DATA_CONST, [1, 2, 3, 4]);
    set(&mut d, DATA_CONST + 3, [7, 7, 7, 9]);
    set(&mut d, DATA_CONST + 4, [200, 200, 200, 200]);
    let mut c = Config::default();
    c.stages[0] = stage([src::CONSTANT, P, P], func::REPLACE);
    c.stages[1] = stage([P, P, P], func::REPLACE);
    c.stages[2] = stage([src::PREVIOUS_BUFFER, T0, P], func::ADD);
    c.stages[3] = stage([src::CONSTANT, P, P], func::REPLACE);
    c.stages[4] = stage([src::CONSTANT, P, P], func::REPLACE);
    c.stages[5] = stage([src::PREVIOUS_BUFFER, P, P], func::REPLACE);
    c.rgb_update = 0b0101;
    c.alpha_update = 0b1100;
    let o = run(&c, &d, &i);
    assert_eq!(o.buffers[0], [1, 2, 3, 130]);
    assert_eq!(o.buffers[1], [1, 2, 3, 130]);
    assert_eq!(o.stages[2], [6, 7, 8, 135]);
    assert_eq!(o.buffers[2], [6, 7, 8, 135]);
    assert_eq!(o.buffers[3], [6, 7, 8, 9]);
    assert_eq!(o.buffers[4], [6, 7, 8, 9]);
    assert_eq!(o.color, [6, 7, 8, 9]);
}

/// A chain over all six stages: each adds tex0 (5) to the previous.
#[test]
fn six_stages() {
    let i = inputs([10, 20, 30, 40], [5, 5, 5, 5], [0; 4]);
    let mut c = Config::default();
    c.stages[0] = stage([P, P, P], func::REPLACE);
    for s in c.stages.iter_mut().skip(1) {
        *s = stage([src::PREVIOUS, T0, P], func::ADD);
    }
    let o = run(&c, &data(), &i);
    assert_eq!(o.color, [35, 45, 55, 65]);
    assert_eq!(o.stages[2], [20, 30, 40, 50]);
}

fn fog_cfg(mode: u8, z_flip: bool) -> Config {
    let mut c = single(stage([P, P, P], func::REPLACE));
    c.fog_mode = mode;
    c.z_flip = z_flip;
    c
}

/// Linear fog: slope −1.0 (0xF800), offset 1.0 (0x0800). Depth 0.25 → f
/// = 0.75 → round(191.25) = 191; colour 200 over fog colour 0: (191·200 +
/// 127) / 255 = 150; colour 0 over fog 100: (64·100 + 127) / 255 = 25;
/// colour 255 over fog 50: (191·255 + 64·50 + 127) / 255 = 204;
/// alpha unchanged. Z flip of depth 0.75 gives the same. Depth −1 → f =
/// 2 → clamped to 255.
#[test]
fn fog_linear() {
    let mut d = data();
    set(&mut d, DATA_PARAMS, [0, 0xf800, 0x0800, 0]);
    set(&mut d, DATA_FOG_COLOR, [0, 100, 50, 0]);
    let mut i = inputs([200, 0, 255, 77], [0; 4], [0; 4]);
    i.depth = 0.25;
    let o = run(&fog_cfg(1, false), &d, &i);
    assert_eq!(o.fog, 191);
    assert_eq!(o.color, [150, 25, 204, 77]);
    i.depth = 0.75;
    assert_eq!(run(&fog_cfg(1, true), &d, &i).color, [150, 25, 204, 77]);
    i.depth = -1.0;
    let o = run(&fog_cfg(1, false), &d, &i);
    assert_eq!((o.fog, o.color), (255, [200, 0, 255, 77]));
}

fn lut_entry(value: u32, diff: i32) -> u32 {
    value << 13 | (diff as u32 & 0x1fff)
}

/// Table fog: entry 64 value 1024 (0.5) and difference +512; depth
/// 64.5/128 → 1024 + 512·0.5 = 1280 → 0.625 → round(159.375) = 159;
/// colour 200 over fog 40: (159·200 + 96·40 + 127) / 255 = 140. Entry 10
/// value 2047, difference −2047, depth 10.25/128 → 1535.25/2048 → 191.
/// Depth 1.0 reads entry 127 with fraction 1 (value + difference).
#[test]
fn fog_table() {
    let mut d = data();
    let mut put = |i: u32, e: u32| d[(4 * DATA_FOG_LUT + i) as usize] = e;
    put(64, lut_entry(1024, 512));
    put(10, lut_entry(2047, -2047));
    put(127, lut_entry(1000, 1048));
    set(&mut d, DATA_FOG_COLOR, [40, 40, 40, 0]);
    let mut i = inputs([200, 200, 200, 1], [0; 4], [0; 4]);
    i.depth = 64.5 / 128.0;
    let o = run(&fog_cfg(5, false), &d, &i);
    assert_eq!((o.fog, o.color), (159, [140, 140, 140, 1]));
    i.depth = 1.0 - 64.5 / 128.0;
    assert_eq!(run(&fog_cfg(5, true), &d, &i).fog, 159);
    i.depth = 10.25 / 128.0;
    assert_eq!(run(&fog_cfg(5, false), &d, &i).fog, 191);
    i.depth = 1.0;
    assert_eq!(run(&fog_cfg(5, false), &d, &i).fog, 255);
    i.depth = 0.0;
    assert_eq!(run(&fog_cfg(5, false), &d, &i).fog, 0);
    assert_eq!(run(&fog_cfg(3, false), &d, &i).fog, 255);
}

/// The alpha test against reference 128 for alphas 127, 128 and 129.
#[test]
fn alpha_test() {
    let mut d = data();
    set(&mut d, DATA_PARAMS, [128, 0, 0, 0]);
    let want: [[bool; 3]; 8] = [
        [false, false, false],
        [true, true, true],
        [false, true, false],
        [true, false, true],
        [true, false, false],
        [true, true, false],
        [false, false, true],
        [false, true, true],
    ];
    for (f, w) in want.into_iter().enumerate() {
        let mut c = single(stage([P, P, P], func::REPLACE));
        c.alpha_test = Some(f as u8);
        let m = module(&c);
        for (k, a) in [127u8, 128, 129].into_iter().enumerate() {
            let i = inputs([1, 2, 3, a], [0; 4], [0; 4]);
            let o = run_module(&m, &d, &i);
            assert_eq!(o, frag::eval(&c, &d, &i));
            assert_eq!(!o.killed, w[k], "function {f} alpha {a}");
        }
    }
    let c = single(stage([P, P, P], func::REPLACE));
    assert!(!run(&c, &d, &inputs([0; 4], [0; 4], [0; 4])).killed);
}

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }
    fn below(&mut self, n: u64) -> u8 {
        (self.next() % n) as u8
    }
    fn pick(&mut self, from: &[u8]) -> u8 {
        from[self.next() as usize % from.len()]
    }
}

const SOURCES: [u8; 12] = [0, 1, 2, 3, 4, 5, 6, 9, 13, 14, 15, 15];

/// Random states (every source, operand, operation and scale, defined or
/// not, buffer masks, fog and alpha test) run on the SPIR-V and compared
/// with `frag::eval` on random inputs.
#[test]
fn random_states() {
    let mut r = Rng(0x5eed_1234_abcd_0001);
    for _ in 0..60 {
        let mut c = Config::default();
        for s in c.stages.iter_mut() {
            for k in 0..3 {
                s.rgb_src[k] = r.pick(&SOURCES);
                s.alpha_src[k] = r.pick(&SOURCES);
                s.rgb_op[k] = r.below(16);
                s.alpha_op[k] = r.below(8);
            }
            s.rgb_func = r.below(11);
            s.alpha_func = r.below(11);
            s.rgb_scale = r.below(4);
            s.alpha_scale = r.below(4);
        }
        c.rgb_update = r.below(16);
        c.alpha_update = r.below(16);
        c.fog_mode = r.pick(&[0, 1, 5, 2]);
        c.z_flip = r.below(2) != 0;
        c.alpha_test = r.pick(&[0, 1]).eq(&1).then(|| r.below(8));
        let mut d = data();
        for w in d.iter_mut() {
            *w = r.below(256).into();
        }
        for i in 0..128 {
            d[(4 * DATA_FOG_LUT + i) as usize] = (r.next() & 0xff_ffff) as u32;
        }
        d[(4 * DATA_PARAMS + 1) as usize] = (r.next() & 0xffff) as u32;
        d[(4 * DATA_PARAMS + 2) as usize] = (r.next() & 0xffff) as u32;
        let m = module(&c);
        for _ in 0..4 {
            let mut i = Inputs::default();
            for col in i.colors.iter_mut() {
                *col = r.next().to_le_bytes()[..4].try_into().unwrap();
            }
            i.depth = (r.next() % 1200) as f32 / 1000.0 - 0.1;
            let o = run_module(&m, &d, &i);
            assert_eq!(o, frag::eval(&c, &d, &i), "{c:?}");
        }
    }
}

/// Fragment forms validate; lighting, gas, the procedural texture and
/// non-2D unit 0 are refused.
#[test]
fn fragment_forms() {
    let mut c = Config::default();
    c.stages[0] = stage([P, T0, T1], func::INTERPOLATE);
    c.stages[1] = stage(
        [src::PREVIOUS, src::TEX2, src::CONSTANT],
        func::MULTIPLY_ADD,
    );
    c.stages[2] = stage([src::PREVIOUS_BUFFER, src::PREVIOUS, P], func::DOT3_RGBA);
    c.tex_enabled = [true, true, true, false];
    c.rgb_update = 3;
    for (fog, at) in [(0, None), (1, Some(6)), (5, Some(0))] {
        c.fog_mode = fog;
        c.alpha_test = at;
        spirv_val(&frag::shader(&c).expect("fragment form"));
    }
    c.tex2_uses_coord1 = true;
    c.tex_enabled = [false; 4];
    spirv_val(&frag::shader(&c).expect("fragment form"));
    let refused = |c: &Config| frag::shader(c).is_err() && frag::kat(c).is_ok();
    let mut l = c;
    l.lighting = true;
    l.stages[3] = stage([src::FRAG_PRIMARY, P, P], func::REPLACE);
    assert!(refused(&l));
    let mut l = c;
    l.lighting = true;
    assert!(frag::shader(&l).is_ok());
    let mut g = c;
    g.fog_mode = 7;
    assert!(frag::shader(&g).is_err() && frag::kat(&g).is_err());
    let mut p = c;
    p.tex_enabled[3] = true;
    p.stages[4] = stage([src::TEX3, P, P], func::REPLACE);
    assert!(refused(&p));
    let mut cube = c;
    cube.tex_enabled[0] = true;
    cube.tex0_kind = 1;
    cube.stages[4] = stage([T0, P, P], func::REPLACE);
    assert!(refused(&cube));
}
