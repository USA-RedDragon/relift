use relift_gpu_amdgpu::Isa;
use relift_gpu_amdgpu::cfg::Graph;
use relift_gpu_amdgpu::lower::Options;
use relift_gpu_amdgpu::lower::Register::{Scalar, Vector};
use relift_gpu_amdgpu::lower::fast_aot::access;
use relift_gpu_amdgpu::lower::fast_graph::OrdinaryGraph;
use relift_gpu_amdgpu::lower::fast_wait::prove;
use std::path::PathBuf;

const WAIT: u32 = 0xbf8c_0000;
const END: u32 = 0xbf81_0000;
const LZ: u32 = 0xf09c_0700;
const SAMPLE: u32 = (6 << 21) | (4 << 16);

#[test]
fn third_operand_is_waited() {
    let site = [0xf09c_012a, SAMPLE, 0x0703];
    let words = [site[0], site[1], site[2], WAIT, END];
    let graph = Graph::decode(Isa::Ps5, &words).unwrap();
    let ordinary = OrdinaryGraph::compare(&words, &graph).unwrap();
    Options::fast_image_audit(&[&site]).unwrap();
    let row = &access(&ordinary, 9).unwrap()[0];
    let expected = (16..28)
        .map(Scalar)
        .chain([Scalar(126), Scalar(127), Vector(0), Vector(3), Vector(7)])
        .collect();
    assert_eq!(row.read, expected);
    prove(&ordinary).unwrap();
    let hazard = [
        0xf000_0100,
        0x0004_0701,
        site[0],
        site[1],
        site[2],
        WAIT,
        END,
    ];
    let graph = Graph::decode(Isa::Ps5, &hazard).unwrap();
    let ordinary = OrdinaryGraph::compare(&hazard, &graph).unwrap();
    assert_eq!(prove(&ordinary), Err("vmRead"));
}

fn save(name: &str, words: &[u32]) {
    if let Some(dir) = std::env::var_os("RELIFT_DIM_CASES") {
        let data: Vec<_> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
        relift_cache::write_if_changed(&PathBuf::from(dir).join(name), &data).unwrap();
    }
}

const START: usize = 48 + 32 + 8 * 66;
const LENGTH: usize = START + 2 + 4 * 12;
const ACTIVE: u64 = 0x8000_00ff_0000_00ff;

#[derive(Clone, Copy)]
struct Case {
    name: &'static str,
    dim: u32,
    class: u32,
    op: u32,
}

impl Case {
    fn run(self, mode: &str) {
        let Self {
            name,
            dim,
            class,
            op,
        } = self;
        let fetch = op == 0;
        let cube = dim == 3;
        let slices = if cube {
            12
        } else if dim < 2 {
            1
        } else {
            3
        };
        let gather = op == 71;
        let stride = if dim == 0 { 2 } else { 4 };
        let first = if dim == 5 {
            4
        } else if cube {
            6
        } else {
            0
        };
        let mut rec = [0u32; 12];
        rec[0] = 0x100;
        rec[1] = (56 << 20) | (1 << 30);
        rec[2] = if dim == 0 { 0x8000_0000 } else { 0x8000_4000 };
        rec[3] = ((8 + dim) << 28) | 0xfac | if cube { 5 << 20 } else { 0 };
        rec[4] = (first << 16) | (first + slices - 1);
        if !fetch {
            rec[8] = if cube {
                (3 << 27) | 18
            } else if dim == 0 {
                (1 << 27) | 18
            } else {
                (1 << 27) | 146
            };
        }
        match mode {
            "wrong" => rec[3] ^= 1 << 28,
            "sampler" => rec[11] = 1,
            "slices" => rec[4] |= 1 << 31,
            "mips" => rec[3] |= 1 << 16,
            "filters" => rec[10] = 1 << 20,
            _ => (),
        }
        let mask: u32 = if gather || fetch || dim == 5 || dim == 0 {
            1
        } else {
            7
        };
        let w = 0xf000_0000 | (mask << 8) | (op << 18) | (dim << 3);
        let z = if fetch { 4 << 16 } else { SAMPLE };
        let site = match name {
            "array_lz" => vec![w | 2, z, 0x0701],
            "gather" => vec![w | 2, z, 1],
            "plane_l" => vec![w | 2, z, 0x0201],
            _ => vec![w, z],
        };
        let module = Options::fast_image_audit(&[&site]).unwrap();
        save(&format!("{name}.spv"), &module);
        let mut entry = [0; LENGTH];
        entry[34..38].copy_from_slice(&[0x1000, 0, 96, 7]);
        entry[42..48].copy_from_slice(&[1, LENGTH as u32, 1, 7, 0xc0, 8]);
        entry[48] = 127;
        entry[51] = ACTIVE as u32;
        entry[52] = (ACTIVE >> 32) as u32;
        entry[56..58].fill(127);
        entry[58..65].copy_from_slice(&[0, 1, 2, 4, 5, 6, 7]);
        entry[69] = 0x1000;
        entry[START..START + 2].copy_from_slice(&[1, 1 << class]);
        entry[START + 26..START + 38].copy_from_slice(&rec);
        let bad = mode != "ok";
        let mut expected = [0; 7696];
        expected[0] = u32::from(bad) << 10;
        expected[2] = u32::from(!bad);
        let color = |index: u32| -> u32 {
            if gather {
                return if index == 1 { 255 } else { 0 };
            }
            let tag = if fetch || dim == 0 || dim == 5 {
                u32::from((index / stride == 2) ^ index.is_multiple_of(stride))
            } else {
                ((index / 4) ^ ((index % 4) << 2)) + 1
            };
            (0..4).fold(0, |word: u32, k: u32| {
                word | (((tag >> k & 1) * 255) << (8 * k))
            })
        };
        for lane in 0..64 {
            let x = lane as u32 & 1;
            let y = if dim == 0 { 0 } else { lane as u32 >> 1 & 1 };
            let layer = if dim < 2 {
                0
            } else if cube {
                [0, 5, 6, 11, 1, 4, 7, 10][lane % 8]
            } else {
                [0, 2, 1, 0, 2, 1, 0, 2][lane % 8]
            };
            let mut regs = [0xabcd_1234; 8];
            if fetch {
                regs[..3].copy_from_slice(&[x, y, if lane == 63 { slices } else { layer }]);
            } else {
                let norm = |v: u32| (v as f32 * 0.5 + if cube { 1.25 } else { 0.25 }).to_bits();
                let z = match dim {
                    2 => [0.125f32, 0.5, 0.875][layer as usize],
                    3 => (layer + 2 * (layer / 6)) as f32,
                    _ => layer as f32,
                };
                regs[..4].copy_from_slice(&[norm(x), norm(y), z.to_bits(), 0.5f32.to_bits()]);
                if gather {
                    regs[0] = if x == 0 { 0.5f32 } else { 1.0f32 }.to_bits();
                    regs[1] = if y == 0 { 0.5f32 } else { 0.0f32 }.to_bits();
                }
                if dim == 5 {
                    regs[7] = regs[2];
                    regs[2] = 0.0f32.to_bits();
                }
                if dim == 1 && op == 36 {
                    regs[2] = if x == 0 { -1.0f32 } else { 2.5f32 }.to_bits();
                }
                let last = match (dim, op) {
                    (0, _) => 0,
                    (1, 71) => 1,
                    (3, 36) => 3,
                    (5, _) => 7,
                    _ => 2,
                };
                if ACTIVE & (1 << lane) == 0 || mode == "nonfinite" && lane == 63 {
                    regs[last] = f32::NAN.to_bits();
                }
                if mode == "fraction" && lane == 63 {
                    regs[last] = 0.5f32.to_bits();
                }
                if mode == "hole" && lane == 63 {
                    regs[2] = 6.0f32.to_bits();
                }
            }
            for (row, &value) in entry[80..START]
                .as_chunks_mut::<66>()
                .0
                .iter_mut()
                .zip(&regs)
            {
                row[..2].fill(u32::MAX);
                row[2 + lane] = value;
            }
            if !bad && ACTIVE & (1 << lane) != 0 {
                if gather {
                    for (dst, index) in
                        regs.iter_mut()
                            .zip([x + 2 * (1 - y), 1 + 2 * (1 - y), 1, x])
                    {
                        *dst = if index == 1 { 1.0f32.to_bits() } else { 0 };
                    }
                } else {
                    let pixel = if fetch && lane == 63 {
                        0
                    } else {
                        color(layer * stride + y * 2 + x)
                    };
                    for (dst, byte) in regs[..mask.count_ones() as usize]
                        .iter_mut()
                        .zip(pixel.to_le_bytes())
                    {
                        *dst = if byte == 0 { 0 } else { 1.0f32.to_bits() };
                    }
                }
            }
            for (r, value) in regs.into_iter().enumerate() {
                expected[16 + r * 64 + lane] = value;
            }
        }
        let mut data = vec![LENGTH as u32, 24, 901, 7696];
        data.extend(entry);
        data.extend(rec);
        data.resize(data.len() + 12 + 901 + 7696, 0);
        for j in 0..4 {
            data.extend((0..stride * slices).map(|k| if j == 2 { color(k) } else { 0xffff_ffff }));
        }
        save(&format!("{name}-{mode}.in"), &data);
        save(&format!("{name}-{mode}.want"), &expected);
    }
}

#[test]
fn typed_edge_fixtures() {
    for (name, dim, class, op) in [
        ("volume", 2, 3, 0),
        ("volume_lz", 2, 4, 39),
        ("cube", 3, 5, 39),
        ("line", 0, 6, 39),
        ("plane_l", 1, 8, 36),
        ("cube_l", 3, 5, 36),
        ("gather", 1, 8, 71),
        ("array_lz", 5, 7, 39),
    ] {
        let case = Case {
            name,
            dim,
            class,
            op,
        };
        for mode in ["ok", "wrong", "slices"] {
            case.run(mode);
        }
        if op != 0 {
            case.run("nonfinite");
            case.run("sampler");
        }
        if op == 36 || op == 71 {
            case.run("mips");
            case.run("filters");
        }
        if dim == 3 {
            case.run("hole");
        }
        if dim == 5 {
            case.run("fraction");
        }
    }
}

#[test]
fn typed_neighbors() {
    for (w, z, why) in [
        (LZ | 4 << 3, SAMPLE, "FAST sample DIM"),
        (LZ | 6 << 3, SAMPLE, "FAST sample DIM"),
        (LZ | 5 << 3, SAMPLE | 1 << 30, "FAST sample A16"),
        (0xf000_0f18, 4 << 16, "FAST LOAD dimension"),
        (0xf000_0f28, 4 << 16, "FAST LOAD dimension"),
        (0xf000_0f10, (4 << 16) | 254, "FAST image operands"),
        (0xf090_0728, SAMPLE, "FAST sample DIM"),
        (0xf090_0308, SAMPLE | (1 << 31), "FAST typed sample D16"),
        (0xf11c_0308, SAMPLE, "FAST gather component"),
        (0xf11c_0128, SAMPLE, "FAST gather DIM"),
        (0xf020_0f28, 4 << 16, "FAST image opcode"),
    ] {
        let err = Options::fast_image_audit(&[&[w, z]])
            .unwrap_err()
            .to_string();
        assert!(err.contains(why), "{err}");
    }
}
