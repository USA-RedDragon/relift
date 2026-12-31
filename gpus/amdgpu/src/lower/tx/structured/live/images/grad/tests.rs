use super::*;
use crate::Isa;
use crate::cfg::{Graph, WaveSize};
use crate::lower::{Options, Stage};

const SAVE: u32 = 0xbe9e_047e;
const WQM: u32 = 0xbefe_0a7e;
const RESTORE: u32 = 0xbefe_041e;
const NOP: u32 = 0xbf80_0000;
const WAIT: u32 = 0xbf8c_0000;

fn program(x: u32, y: u32) -> Vec<u32> {
    vec![
        SAVE,
        WQM,
        0x1008_04ff,
        x,
        0x100a_06ff,
        y,
        0xf080_0f08,
        0x0082_0804,
        WAIT,
        RESTORE,
        0xf800_180f,
        0x0b0a_0908,
        0xbf81_0000,
    ]
}

fn prove(words: &[u32], addr: u32) -> Res<Plan> {
    let graph = Graph::decode(Isa::Ps5, words).unwrap();
    let exits = Exits::prove(&graph, WaveSize::Wave64)?;
    Plan::prove(&graph, &exits, addr)
}

#[test]
fn require_defined_whole_quad() {
    let words = program(0.5f32.to_bits(), 0.25f32.to_bits());
    prove(&words, 0x302).expect("PIX1 gradient proof required");
    let reject = |p: &[u32], addr, why: &str| match prove(p, addr) {
        Err(e) => assert!(e.to_string().contains(why), "{e}: wanted {why}"),
        Ok(_) => panic!("accepted {why}"),
    };
    reject(&words, 2, "position");
    let mut no_wqm = words.clone();
    no_wqm[1] = NOP;
    no_wqm[9] = NOP;
    reject(&no_wqm, 0x302, "switched-off");
    let mut late = words.clone();
    late[1..4].rotate_left(1);
    reject(&late, 0x302, "switched-off");
    let mut early = words.clone();
    early[6..10].rotate_right(1);
    reject(&early, 0x302, "switched-off");
    let mut split = words.clone();
    split.splice(2..2, [0xbf07_8000, 0xbf85_0002]);
    reject(&split, 0x302, "reach");
    split[3] = NOP;
    reject(&split, 0x302, "unproved coordinate producer");
    let mut looped = words.clone();
    looped.splice(9..9, [0xbf07_8000, 0xbf85_fffb]);
    reject(&looped, 0x302, "backedge");
    let mut memory = words.clone();
    memory.splice(2..2, [0xf408_0300, 0xfa00_0000, WAIT]);
    reject(&memory, 0x302, "prior memory");
    let mut prior_image = words.clone();
    prior_image.splice(6..6, [0xf09c_0f08, 0x0082_0c04, WAIT]);
    reject(&prior_image, 0x302, "prior image");
    let mut later = words.clone();
    later.splice(9..9, [0xf080_0f08, 0x0082_0c04, WAIT]);
    reject(&later, 0x302, "later unproved");
    for code in [0xf09c_0f18, 0xf09c_0f28, 0xf0bc_0108] {
        later[9] = code;
        reject(&later, 0x302, "later view class");
    }
    let mut dynamic = words.clone();
    dynamic.splice(2..4, [0x1008_0400]);
    reject(&dynamic, 0x302, "dynamic scale");
    let mut missing = words.clone();
    missing.splice(6..8, [0x7e10_0304, 0x7e12_0305, 0x7e14_0304, 0x7e16_0305]);
    reject(&missing, 0x302, "missing sample");
    for (at, value, why) in [
        (4, 0x100a_04ff, "nonorthogonal"),
        (3, 0.75f32.to_bits(), "scale"),
        (2, 0x1008_00ff, "undefined"),
        (2, 0x0608_04ff, "producer"),
        (6, 0xf084_0f08, "clamp"),
        (6, 0xf094_0f08, "bias"),
        (6, 0xf098_0f08, "clamp"),
        (6, 0xf080_0f18, "view"),
        (6, 0xf080_1f08, "controls"),
        (7, 0x0082_0800, "undefined"),
    ] {
        let mut p = words.clone();
        p[at] = value;
        reject(&p, 0x302, why);
    }
}

fn fixture(x: u32, y: u32) -> Res<Vec<u32>> {
    let plan = prove(&program(x, y), 0x302)?;
    draw(x, y, |t| Ok(plan.capture(t)))
}

pub(super) fn draw<'a>(
    x: u32,
    y: u32,
    capture: impl FnOnce(&mut Tx) -> Res<Slopes<'a>>,
) -> Res<Vec<u32>> {
    let mut o = Options::graphics(Stage::Pixel, 32, 0x302);
    o.float_mode = 0xc0;
    o.ieee = false;
    o.wave64 = true;
    let mut t = Tx::buffers(&o, 1, true);
    t.flush = true;
    let void = t.m.t_void();
    let ty = t.m.t_fn(void);
    let main = t.m.id();
    let entry = t.m.id();
    t.m.emit_void(op::FUNCTION, &[void, main, 0, ty]);
    t.m.emit_void(op::LABEL, &[entry]);
    let splice = t.m.body.len();
    let slopes = capture(&mut t)?;
    let lane = t.cu(0);
    let fault = t.var(0);
    let helper = t.helper_invocation();
    let inactive = t.m.emit(op::LOAD, t.boolt, &[helper]);
    let real = t.not_b(inactive);
    let table = slopes.init(&mut t, fault, 2)?;
    let float = t.m.t_f32();
    let vec4 = t.m.t_vec(float, 4);
    let position = t.io_var(1, vec4, None, Some(15));
    let pos = t.m.emit(op::LOAD, vec4, &[position]);
    let px = t.m.emit(op::COMPOSITE_EXTRACT, float, &[pos, 0]);
    let col = t.un(op::CONVERT_F_TO_U, px);
    let parity = t.opk(op::BITWISE_AND, col, 1);
    let base = t.opk(op::I_MUL, parity, 12);
    for k in 0..12 {
        let index = t.opk(op::I_ADD, base, k);
        let value = t.load_at(index);
        t.set_sreg(8 + k, value);
    }
    for (axis, scale) in [(0, x), (1, y)] {
        let component = t.m.emit(op::COMPOSITE_EXTRACT, float, &[pos, axis]);
        let factor = t.m.c_f32(scale);
        let value = t.m.emit(op::F_MUL, float, &[component, factor]);
        let bits = t.u(value);
        t.set_vreg(4 + axis, lane, bits);
    }
    let sentinel = t.cu(0.5f32.to_bits());
    for reg in 8..12 {
        t.set_vreg(reg, lane, sentinel);
    }
    let prior = t.load_word(24);
    let bits = t.op(op::I_MUL, prior, parity);
    let error = t.ld(fault);
    let clean = t.testk(op::I_EQUAL, error, 0);
    let sticky = t.sel(clean, bits, error);
    t.st(fault, sticky);
    t.when(real, |t| table.emit(t, lane, 1))?;
    let status = super::super::storage(&mut t, 137);
    let ptr = t.m.emit(op::ACCESS_CHAIN, t.pword, &[status, lane, lane]);
    let bits = t.ld(fault);
    t.atomic(op::ATOMIC_OR, ptr, bits);
    let out = t.io_var(3, vec4, Some(0), None);
    let rgba = [8, 9, 10, 11].map(|r| {
        let value = t.vreg(r, lane);
        t.m.bitcast(float, value)
    });
    let color = t.m.emit(op::COMPOSITE_CONSTRUCT, vec4, &rgba);
    t.m.emit_void(op::STORE, &[out, color]);
    t.m.emit_void(op::RETURN, &[]);
    t.m.emit_void(op::FUNCTION_END, &[]);
    Ok(t.finish(main, splice, false))
}

#[test]
fn split_sample_controls() {
    use crate::Decode;

    for mask in 1u32..=15 {
        for (word, tail, coords) in [(0xf080_0009, 0, [4, 5]), (0xf080_000b, 9, [4, 9])] {
            let sample = Isa::Ps5
                .decode(&[word | mask << 8, 0x0082_0804, tail])
                .unwrap();
            assert_eq!(sample.op().opcode, 160);
            let (_, reads, writes) = operands(&sample, true).expect("split sample controls");
            assert_eq!(reads, coords);
            assert_eq!(writes, 8..8 + mask.count_ones());
            assert!(super::super::access(&sample).is_err());
            let mut mismatched = sample;
            mismatched.raw[0] &= !1;
            assert!(operands(&mismatched, true).is_err());
            let mut slc = sample;
            slc.raw[0] |= 1 << 25;
            assert!(operands(&slc, true).is_err());
        }
    }
    for (w, z) in [
        (0xf094_0709, 0x0082_0804),
        (0xf080_0f29, 0x0082_0804),
        (0xf080_0f09, 0x4082_0804),
        (0xf080_0f09, 0x0042_0804),
    ] {
        let other = Isa::Ps5.decode(&[w, z]).unwrap();
        assert!(operands(&other, true).is_err());
    }
}

#[test]
fn before_any_branch() {
    let small = 0.125f32.to_bits();
    for (mip, step) in [0.125f32, 0.25, 0.5, 1.0].into_iter().enumerate() {
        for (name, x, y) in [("x", step.to_bits(), small), ("y", small, step.to_bits())] {
            let mut words = program(x, y);
            words[6] = 0xf080_0f09;
            let plan = prove(&words, 0x302).unwrap();
            let module = draw(x, y, |t| Ok(plan.capture(t))).unwrap();
            assert_eq!(module, fixture(x, y).unwrap());
            let mut body = &module[5..];
            let mut branched = false;
            let mut gradients = Vec::new();
            let mut samples = 0;
            let mut switches = 0;
            while !body.is_empty() {
                let (i, rest) = body.split_at((body[0] >> 16) as usize);
                match i[0] as u16 {
                    207 | 208 => {
                        assert!(!branched);
                        gradients.push(i[2]);
                    }
                    op::BRANCH_CONDITIONAL | op::BRANCH => branched = true,
                    op::SWITCH => {
                        branched = true;
                        switches += 1;
                    }
                    op::IMAGE_SAMPLE_IMPLICIT_LOD => panic!("divergent implicit sample"),
                    op::IMAGE_SAMPLE_EXPLICIT_LOD => {
                        assert_eq!(switches, 1);
                        assert_eq!(i[5], 4, "explicit Grad required");
                        assert_eq!(&i[6..], gradients.as_slice());
                        samples += 1;
                    }
                    _ => (),
                }
                body = rest;
            }
            assert_eq!((gradients.len(), switches, samples), (2, 1, 2));
            if let Some(dir) = std::env::var_os("PIXGRAD_DIR") {
                let bytes: Vec<_> = module.into_iter().flat_map(u32::to_le_bytes).collect();
                relift_cache::write_if_changed(
                    &std::path::PathBuf::from(dir).join(format!("{name}{mip}.spv")),
                    &bytes,
                )
                .unwrap();
            }
        }
    }
}
