use super::*;
use crate::Isa;
use crate::cfg::WaveSize;
use crate::lower::Stage;

const SAVE: u32 = 0xbe9e_047e;
const WQM: u32 = 0xbefe_0a7e;
const RESTORE: u32 = 0xbefe_041e;
const NOP: u32 = 0xbf80_0000;
const WAIT: u32 = 0xbf8c_0000;
const M0: u32 = 0xbefc_0320;

fn program() -> Vec<u32> {
    vec![
        SAVE,
        M0,
        WQM,
        0xc810_0000,
        0xc814_0100,
        0xc811_0001,
        0xc815_0101,
        0xf080_0f08,
        0x0082_0804,
        WAIT,
        RESTORE,
        0xf800_180f,
        0x0b0a_0908,
        0xbf81_0000,
    ]
}

fn prove(words: &[u32], addr: u32, links: u32) -> Res<Plan> {
    let graph = Graph::decode(Isa::Ps5, words).unwrap();
    let exits = Exits::prove(&graph, WaveSize::Wave64)?;
    let options = Options::graphics(Stage::Pixel, 32, addr);
    let inputs = SampledInputs {
        channels: [links, 0, 0, 0],
        flat: 0,
        packed: 0,
    };
    Plan::prove(&graph, &exits, &options, &inputs)
}

#[test]
fn linked_center() {
    let words = program();
    prove(&words, 2, 3).expect("PIX1 UV proof required");
    let mut prefix = words.clone();
    prefix.splice(1..1, [0xf408_0300, 0xfa00_0000, WAIT]);
    prove(&prefix, 0x7302, 3).expect("independent scalar read");
    let mut copies = words.clone();
    copies.splice(7..7, [0x7e0c_0304, 0x7e08_0306, 0x7e0a_02f2]);
    let plan = prove(&copies, 0x302, 3).expect("register and inline");
    assert_eq!(plan.uv, [Value::Param(0), Value::Bits(1.0f32.to_bits())]);
    let reject = |p: &[u32], addr, links, why: &str| match prove(p, addr, links) {
        Err(e) => assert!(e.to_string().contains(why), "{e}: wanted {why}"),
        Ok(_) => panic!("accepted {why}"),
    };
    reject(&words, 1, 3, "launch");
    reject(&words, 2, 1, "link");
    for (index, word, why) in [
        (1, NOP, "primitive"),
        (3, 0xc810_0001, "I/J"),
        (3, 0xc800_0000, "I/J"),
        (5, 0xc811_0101, "pair"),
        (5, NOP, "coordinate"),
        (5, 0x7e08_0200, "source"),
        (5, 0x7e08_0305, "copy"),
        (5, 0x0608_0300, "producer"),
        (7, 0xf094_0f08, "opcode"),
        (8, 0x0082_0800, "coordinate"),
    ] {
        let mut p = words.clone();
        p[index] = word;
        reject(&p, 2, 3, why);
    }
    copies[8] = 0x7e08_0280;
    reject(&copies, 2, 3, "no interpolated");
    let mut late = words.clone();
    late.swap(2, 3);
    reject(&late, 2, 3, "producer outside");
    let mut early = words.clone();
    early[7..11].rotate_right(1);
    reject(&early, 2, 3, "sample outside");
    let mut split = words.clone();
    split.splice(3..3, [0xbf07_8000, 0xbf85_0002]);
    reject(&split, 2, 3, "reach");
    let mut looped = words.clone();
    looped.splice(10..10, [0xbf07_8000, 0xbf85_fffb]);
    reject(&looped, 2, 3, "backedge");
    let mut later = words.clone();
    later.splice(10..10, [0xf080_0f08, 0x0082_0c04, WAIT]);
    reject(&later, 2, 3, "later");
    for code in [0xf09c_0f18, 0xf09c_0f28, 0xf0bc_0108] {
        later[10] = code;
        reject(&later, 2, 3, "later view class");
    }
    let mut missing = words.clone();
    missing.splice(7..9, [0x7e10_0304, 0x7e12_0305, 0x7e14_0304, 0x7e16_0305]);
    reject(&missing, 2, 3, "missing sample");
}

#[test]
fn entry_gradients() {
    let plan = prove(&program(), 2, 3).unwrap();
    let options = Options::graphics(Stage::Pixel, 32, 2);
    let mut invalid = Tx::buffers(&options, 1, true);
    invalid.flat_params = 1;
    assert!(
        plan.capture(&mut invalid)
            .is_err_and(|e| e.to_string().contains("entry layout"))
    );
    for (name, x, y) in [
        ("linked", 0.25f32, 0.125f32),
        ("small", 0.125, 0.125),
        ("reverse", -0.25, 0.125),
        ("vertical", 0.125, -0.5),
        ("last", -1.0, -0.125),
        ("below", 0.15625, 0.125),
        ("above", 0.203125, 0.125),
    ] {
        let module = super::super::tests::draw(x.to_bits(), y.to_bits(), |t| {
            if name == "linked" {
                let (slopes, ij) = plan.capture(t)?;
                assert_ne!(ij[0], ij[1]);
                return Ok(slopes);
            }
            let float = t.m.t_f32();
            let vec4 = t.m.t_vec(float, 4);
            let var = t.io_var(1, vec4, None, Some(15));
            let pos = t.m.emit(op::LOAD, vec4, &[var]);
            let ij = [(0, 0.0625f32), (1, 0.125)].map(|(axis, scale)| {
                let component = t.m.emit(op::COMPOSITE_EXTRACT, float, &[pos, axis]);
                let factor = t.m.c_f32(scale.to_bits());
                let weight = t.m.emit(op::F_MUL, float, &[component, factor]);
                t.u(weight)
            });
            Ok(plan.evaluate(t, ij, |t, key, sel| {
                let delta = match (key, sel) {
                    (0, 1) => x * 16.0,
                    (1, 2) => y * 8.0,
                    _ => 0.0,
                };
                t.cu(delta.to_bits())
            }))
        })
        .unwrap();
        let mut body = &module[5..];
        let mut branches = false;
        let mut gradients = Vec::new();
        let mut samples = 0;
        let mut linked = false;
        let mut vertex = false;
        while !body.is_empty() {
            let (i, rest) = body.split_at((body[0] >> 16) as usize);
            match i[0] as u16 {
                71 if i[2..] == [11, 5286] => linked = true,
                71 if i[2] == 5285 => vertex = true,
                207 | 208 => {
                    assert!(!branches);
                    gradients.push(i[2]);
                }
                op::BRANCH_CONDITIONAL | op::BRANCH | op::SWITCH => branches = true,
                op::IMAGE_SAMPLE_IMPLICIT_LOD => panic!("divergent implicit sample"),
                op::IMAGE_SAMPLE_EXPLICIT_LOD => {
                    assert!(branches);
                    assert_eq!(i[5], 4);
                    assert_eq!(&i[6..], gradients.as_slice());
                    samples += 1;
                }
                _ => (),
            }
            body = rest;
        }
        assert_eq!((gradients.len(), samples), (2, 2));
        assert_eq!((linked, vertex), (name == "linked", name == "linked"));
        if let Some(dir) = std::env::var_os("PIXUV_DIR") {
            let bytes: Vec<_> = module.into_iter().flat_map(u32::to_le_bytes).collect();
            relift_cache::write_if_changed(
                &std::path::PathBuf::from(dir).join(format!("{name}.spv")),
                &bytes,
            )
            .unwrap();
        }
    }
}
