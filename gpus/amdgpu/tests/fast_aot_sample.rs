use relift_gpu_amdgpu::Isa;
use relift_gpu_amdgpu::cfg::{Graph, WaveSize};
use relift_gpu_amdgpu::lower::Options;
use relift_gpu_amdgpu::lower::Register::{Scalar, Vector};
use relift_gpu_amdgpu::lower::fast_aot::{Contract, Controls, access};
use relift_gpu_amdgpu::lower::fast_body::emit;
use relift_gpu_amdgpu::lower::fast_graph::OrdinaryGraph;
use relift_gpu_amdgpu::lower::fast_ready::{Verdict, analyze};
use relift_gpu_amdgpu::lower::fast_wait::prove;
use relift_gpu_nv::spirv::{inst, op};
use std::path::PathBuf;

const END: u32 = 0xbf81_0000;
const VM0: u32 = 0xbf8c_3f70;
const LG0: u32 = 0xbf8c_c07f;
const LZ: u32 = 0xf09c_0708;
const XY: u32 = (6 << 21) | (4 << 16);
const USERS: [u8; 9] = [0, 1, 2, 4, 5, 6, 7, 8, 9];

fn graph(words: &[u32]) -> OrdinaryGraph<'_> {
    let decoded = Graph::decode(Isa::Ps5, words).unwrap();
    OrdinaryGraph::compare(words, &decoded).unwrap()
}

fn controls() -> Controls {
    launch(false)
}

fn launch(unit: bool) -> Controls {
    let sh = [
        (0xc8, 0),
        (0xc9, 0),
        (0x8a, 0x002c0007),
        (0x8b, (u32::from(!unit) << 19) | 18),
    ]
    .into();
    let ctx = [
        (0x1b1, 128),
        (0x1c3, 4),
        (0x207, 0),
        (0x1c2, 1),
        (0x2d3, if unit { 1 } else { 128 }),
        (0x2e4, 0),
    ]
    .into();
    if unit {
        Controls::unit_from_tables(2, WaveSize::Wave64, &sh, &ctx).unwrap()
    } else {
        Controls::from_tables(2, WaveSize::Wave64, &sh, &ctx).unwrap()
    }
}

fn program(site: &[u32]) -> Vec<u32> {
    let mut code = vec![
        0xbefe0481, 0xd8340000, 0x00000504, LG0, 0xbf8a0000, 0xd8d80000, 0x06000004, LG0,
        0xf40c0400, 0xfa000000, 0xf4080600, 0xfa000020, LG0,
    ];
    code.extend(site);
    code.extend([
        VM0, 0x887c0802, 0xbf900009, 0xf8000941, 7, 0xf80008cf, 0x03020100, END,
    ]);
    code
}

#[test]
fn sample_body() {
    let words = program(&[LZ, XY]);
    let contract = Contract::check(graph(&words), controls()).unwrap();
    prove(contract.graph()).unwrap();
    for waves in [1, 2] {
        let result = emit(&contract, waves, &USERS, false).unwrap();
        assert_eq!(result.images, 4);
        fixture(&format!("body{waves}.spv"), &result.compute);
    }
}

#[test]
fn query_line_load_and_2d_sample_share_one_wave() {
    let words = program(&[
        0xf40c0800, 0xfa000040, LG0, 0xf0380100, 0x00080c0e, 0xf0000f00, 0x0008080d, LZ, XY,
    ]);
    let contract = Contract::check(graph(&words), controls()).unwrap();
    let result = emit(&contract, 1, &USERS, false).unwrap();
    assert_eq!(result.images, 5);
    fixture("combined.spv", &result.compute);
}

#[test]
fn sample_reads_waited_samplers_and_snapshots_xy_before_writes() {
    for mask in [1u32, 2, 3, 4, 7, 15] {
        let words = [(LZ & !0xf00) | mask << 8, XY, VM0, END];
        let g = graph(&words);
        let row = &access(&g, 9).unwrap()[0];
        let expected = (16..28)
            .map(Scalar)
            .chain([Scalar(126), Scalar(127), Vector(0), Vector(1)])
            .collect();
        assert_eq!(row.read, expected);
        assert_eq!(row.write, (0..mask.count_ones()).map(Vector).collect());
        let uses = analyze(&g, 9).unwrap();
        for s in 24..28 {
            assert!(
                uses.iter().any(|a| a.word == 0
                    && a.register == Scalar(s)
                    && a.verdict == Verdict::Entry(1))
            );
        }
        prove(&g).unwrap();
    }
    for mask in [3, 7] {
        let words = [(LZ & !0xf00) | mask << 8 | 2, XY, 3, VM0, END];
        let g = graph(&words);
        let row = &access(&g, 9).unwrap()[0];
        assert!(row.read.contains(&Vector(3)));
        assert!(!row.read.contains(&Vector(1)));
        assert!(
            analyze(&g, 9)
                .unwrap()
                .iter()
                .any(|a| a.register == Vector(3))
        );
        prove(&g).unwrap();
    }
    for reg in 24..28 {
        let load = 0xf4000000 | (reg << 6);
        assert_eq!(
            prove(&graph(&[load, 0xfa000000, LZ, XY, LG0, VM0, END])),
            Err("scalarRead")
        );
    }
    assert_eq!(
        prove(&graph(&[LZ, XY, 0x7e140302, VM0, END])),
        Err("vmRead")
    );
    prove(&graph(&[LZ, XY, END])).unwrap();
}

#[test]
fn sample_refusals_agree() {
    for (w, z, why) in [
        (0xf0800708, XY, "FAST image"),
        (LZ | 6 << 3, XY, "DIM"),
        (LZ & !0xf00, XY, "DMASK"),
        (LZ | 0x1000, XY, "UNORM"),
        (LZ, XY | 1 << 31, "D16"),
        (LZ, XY | 1 << 30, "A16"),
        ((LZ & !0x600) | 2, XY, "operands"),
        (LZ | 2, XY, "operands"),
        (LZ, XY | 31 << 21, "descriptor span"),
        (LZ, XY | 31 << 16, "descriptor span"),
        (LZ, XY ^ (2 << 21), "descriptor overlap"),
        (LZ, XY | 0xfe00, "destination span"),
        (LZ, XY | 255, "operands"),
        (LZ | 0x2000, XY, "operands"),
        (LZ, XY | 1 << 26, "operands"),
    ] {
        let mut site = vec![w, z];
        if w & 6 != 0 {
            site.push(0x103);
        }
        let code = program(&site);
        let error = Contract::check(graph(&code), controls()).unwrap_err();
        assert!(error.contains(why), "{why}: {error}");
        site.extend([VM0, END]);
        let g = graph(&site);
        assert!(access(&g, 9).is_err(), "{why}");
        assert!(analyze(&g, 9).is_err(), "{why}");
        assert!(prove(&g).is_err(), "{why}");
    }
}

fn fixture(name: &str, words: &[u32]) {
    if let Some(dir) = std::env::var_os("RELIFT_SAMPLE_FIXTURES") {
        let path = PathBuf::from(dir).join(name);
        let bytes: Vec<_> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
        relift_cache::write_if_changed(&path, &bytes).unwrap();
    }
}

/// The counter is private to the test module, one invocation, scratch[12].
/// Increment it at the actual sample, not at the store of the result: a
/// failed descriptor must suppress every sample, even if outputs are dead.
fn instrument(module: &[u32], sites: usize) -> Vec<u32> {
    let mut out = module[..5].to_vec();
    let mut next = module[3];
    let mut scratch = None;
    let mut uint = None;
    let mut pointer = None;
    let mut zero = None;
    let mut one = None;
    let mut slot = None;
    let mut n = 0;
    let mut words = &module[5..];
    while let Some(&word) = words.first() {
        let (i, rest) = words.split_at((word >> 16) as usize);
        words = rest;
        match word as u16 {
            op::DECORATE if i[2] == 33 && i[3] == 3 => assert!(scratch.replace(i[1]).is_none()),
            op::TYPE_INT if i[2] == 32 && i[3] == 0 => uint = Some(i[1]),
            op::TYPE_POINTER if i[2] == 12 && Some(i[3]) == uint => pointer = Some(i[1]),
            op::CONSTANT if Some(i[1]) == uint => match i[3] {
                0 => zero = Some(i[2]),
                1 => one = Some(i[2]),
                12 => slot = Some(i[2]),
                _ => {}
            },
            op::FUNCTION if slot.is_none() => {
                inst(&mut out, op::CONSTANT, &[uint.unwrap(), next, 12]);
                slot = Some(next);
                next += 1;
            }
            _ => {}
        }
        out.extend_from_slice(i);
        if word as u16 == op::IMAGE_SAMPLE_EXPLICIT_LOD {
            assert_eq!(i[5], 2);
            let ty = uint.unwrap();
            inst(
                &mut out,
                op::ACCESS_CHAIN,
                &[
                    pointer.unwrap(),
                    next,
                    scratch.unwrap(),
                    zero.unwrap(),
                    slot.unwrap(),
                ],
            );
            inst(&mut out, op::LOAD, &[ty, next + 1, next]);
            inst(&mut out, op::I_ADD, &[ty, next + 2, next + 1, one.unwrap()]);
            inst(&mut out, op::STORE, &[next, next + 2]);
            next += 3;
            n += 1;
        }
    }
    assert_eq!(n, 4 * sites);
    out[3] = next;
    out
}

const ACTIVE: u64 = (1 << 63) | (1 << 32) | (1 << 31) | 1;
const T: [u32; 8] = [
    0x100,
    (56 << 20) | (1 << 30),
    0x80004000,
    0x90000fac,
    1,
    0,
    0,
    0,
];
const NEAREST: [u32; 4] = [1 << 27, 0, 0, 0];
const LINEAR: [u32; 4] = [0, 0, 5 << 20, 0];
const EDGE: u32 = 2 | (2 << 3);
const RED: [f32; 4] = [1.0, 0.0, 0.0, 1.0];
const GREEN: [f32; 4] = [0.0, 1.0, 0.0, 1.0];
const BLUE: [f32; 4] = [0.0, 0.0, 1.0, 1.0];
const REPEAT_NEAREST: [[f32; 4]; 4] = [GREEN, RED, RED, RED];
/// Half of 128 is exact both as a byte and after conversion to float.
/// The midpoint of 0 and 255 would depend on internal filter precision.
const HIGH: f32 = 128.0 / 255.0;
const HALF: f32 = 64.0 / 255.0;
const REPEAT_LINEAR: [[f32; 4]; 4] = [
    [0.0, HIGH, 0.0, 1.0],
    [HALF, HALF, 0.0, 1.0],
    [HALF, 0.0, HALF, 1.0],
    [HIGH, 0.0, 0.0, 1.0],
];
const CLAMP: [[f32; 4]; 4] = [RED, GREEN, BLUE, BLUE];
const LANES: [usize; 4] = [0, 31, 32, 63];

struct Case {
    exec: u64,
    live: [[u32; 4]; 2],
    table: [[u32; 4]; 2],
    expected: Option<[[[f32; 4]; 4]; 2]>,
}

fn record(s: [u32; 4]) -> [u32; 12] {
    let mut data = [0; 12];
    data[..8].copy_from_slice(&T);
    data[8..].copy_from_slice(&s);
    data
}

impl Case {
    fn save(self, name: &str) {
        self.save_results(name, None);
    }

    fn save_results(self, name: &str, packed: Option<u32>) {
        const START: usize = 48 + 32 + 8 * 66;
        const LENGTH: usize = START + 2 + 4 * 12;
        let mut entry = [0; LENGTH];
        entry[34..38].copy_from_slice(&[0x1000, 0, 96, 7]);
        entry[42..48].copy_from_slice(&[1, LENGTH as u32, 1, 7, 0xc0, 8]);
        entry[48] = 127;
        entry[51] = self.exec as u32;
        entry[52] = (self.exec >> 32) as u32;
        entry[56..58].fill(127);
        entry[58..65].copy_from_slice(&[0, 1, 2, 4, 5, 6, 7]);
        entry[69] = 0x1000;
        let mut scratch = [0; 7696];
        let coords = [[-0.25f32, 0.25], [1.0, 0.25], [0.25, 1.0], [0.25, 0.25]];
        for reg in 0..8 {
            let row = 80 + reg * 66;
            entry[row..row + 2].fill(u32::MAX);
            let cells = &mut entry[row + 2..row + 66];
            for (lane, v) in cells.iter_mut().enumerate() {
                *v = 0xabcd0000 | (reg * 64 + lane) as u32;
            }
            if matches!(reg, 0 | 1 | 3) {
                for (lane, xy) in LANES.into_iter().zip(coords) {
                    cells[lane] = xy[reg.min(1)].to_bits();
                }
            }
            if reg == 3 {
                cells[63] = 0.75f32.to_bits();
            }
            if reg == 1 {
                cells[3] = f32::NAN.to_bits();
                if name == "nonfinite" {
                    cells[63] = f32::INFINITY.to_bits();
                }
            }
            scratch[16 + reg * 64..16 + (reg + 1) * 64].copy_from_slice(cells);
        }
        entry[START..START + 2].copy_from_slice(&[1, 4]);
        entry[START + 2..START + 14].copy_from_slice(&record(self.table[0]));
        entry[START + 14..START + 26].copy_from_slice(&record(self.table[1]));
        let guest = self.live.map(record);
        let mut data = vec![LENGTH as u32, 24, 901, 7696];
        data.extend(entry);
        data.extend_from_slice(guest.as_flattened());
        data.extend([0xcafe; 901]);
        data.extend([0; 7696]);
        let texels = if name == "reversed" {
            [0xff000080, 0xff008000, 0xff800000, 0xffffffff]
        } else {
            [0xff0000ff, 0xff00ff00, 0xffff0000, 0xffffffff]
        };
        for _ in 0..4 {
            data.extend(texels);
        }
        fixture(&format!("{name}.in"), &data);
        if let Some([first, second]) = self.expected {
            scratch[2] = 1;
            for ((lane, rgba), rgb) in LANES.into_iter().zip(first).zip(second) {
                if self.exec & (1u64 << lane) == 0 {
                    continue;
                }
                if let Some(mask) = packed {
                    let half = |v: f32| match v {
                        0.0 => 0u32,
                        1.0 => 0x3c00,
                        _ => panic!("non-endpoint sample"),
                    };
                    let pair = |lo: f32, hi: f32| half(lo) | (half(hi) << 16);
                    scratch[16 + 6 * 64 + lane] = pair(rgba[0], rgba[1]);
                    scratch[16 + 7 * 64 + lane] = pair(rgba[2], rgba[3]);
                    let mut values = rgb
                        .into_iter()
                        .enumerate()
                        .filter_map(|(k, v): (usize, f32)| (mask & (1u32 << k) != 0).then_some(v));
                    scratch[16 + lane] = pair(values.next().unwrap(), values.next().unwrap());
                    assert!(values.next().is_none());
                    continue;
                }
                for (channel, v) in rgba.into_iter().enumerate() {
                    scratch[16 + (4 + channel) * 64 + lane] = v.to_bits();
                }
                for (channel, v) in rgb.into_iter().take(3).enumerate() {
                    scratch[16 + channel * 64 + lane] = v.to_bits();
                }
            }
        } else {
            scratch[0] = 1 << 10;
        }
        fixture(&format!("{name}.want"), &scratch);
        if self.expected.is_some() {
            scratch[12] = 2 * self.exec.count_ones();
        }
        fixture(&format!("{name}.count"), &scratch);
    }
}

#[test]
fn sample_transactions() {
    let rgba = [LZ | 0x800, XY | 0x400];
    let rgb = [LZ | 2, XY, 3];
    let module = Options::fast_image_audit(&[&rgba, &rgb]).unwrap();
    fixture("normal.spv", &module);
    fixture("trace.spv", &instrument(&module, 2));
    let mut point_edge = NEAREST;
    point_edge[0] |= EDGE;
    let mut linear_edge = LINEAR;
    linear_edge[0] |= EDGE;
    let pair = [NEAREST, linear_edge];
    Case {
        exec: ACTIVE,
        live: pair,
        table: pair,
        expected: Some([REPEAT_NEAREST, CLAMP]),
    }
    .save("two");
    Case {
        exec: ACTIVE,
        live: [LINEAR, point_edge],
        table: [point_edge, LINEAR],
        expected: Some([
            REPEAT_LINEAR,
            CLAMP.map(|[r, g, b, a]| [r * HIGH, g * HIGH, b * HIGH, a]),
        ]),
    }
    .save("reversed");
    Case {
        exec: 0,
        live: [LINEAR; 2],
        table: pair,
        expected: Some([CLAMP, CLAMP]),
    }
    .save("empty");
    Case {
        exec: 1 << 63,
        live: [LINEAR; 2],
        table: pair,
        expected: None,
    }
    .save("solo");
    Case {
        exec: ACTIVE,
        live: pair,
        table: pair,
        expected: None,
    }
    .save("nonfinite");
    Case {
        exec: ACTIVE,
        live: pair,
        table: [NEAREST; 2],
        expected: None,
    }
    .save("duplicate");
    for (k, bit) in [EDGE, 1 << 12, 1 << 26, 1].into_iter().enumerate() {
        let mut table = pair;
        table[0][k] ^= bit;
        Case {
            exec: ACTIVE,
            live: pair,
            table,
            expected: None,
        }
        .save(&format!("miss{k}"));
    }
    for (name, word, bits) in [
        ("border", 0, 6),
        ("border_color", 3, 1 << 30),
        ("unnormalized", 0, 1 << 15),
        ("reduction", 0, 1 << 29),
        ("aniso", 0, 1 << 9),
        ("compare", 0, 1 << 12),
        ("bias", 2, 1),
        ("min_lod", 1, 1),
        ("mip", 2, 3 << 26),
        ("mixed", 2, 1 << 20),
        ("trunc", 0, 1 << 27),
        ("axis_y", 0, 3 << 3),
        ("axis_z", 0, 3 << 6),
        ("reserved", 2, 1 << 31),
    ] {
        let mut live = pair;
        live[0][word] ^= bits;
        Case {
            exec: ACTIVE,
            live,
            table: live,
            expected: None,
        }
        .save(name);
    }
}

const RG: u32 = LZ & !0x400;
const RGBA: u32 = LZ | 0x800;
const PACKED: u32 = XY | 1 << 31;

#[test]
fn packed_unit_body() {
    let mut words = program(&[RGBA | 2, PACKED, 3]);
    words.drain(1..8);
    let contract = Contract::check(graph(&words), launch(true)).expect("packed sample contract");
    prove(contract.graph()).unwrap();
    for waves in [1, 2] {
        let result = emit(&contract, waves, &USERS, false).unwrap();
        assert_eq!(result.images, 4);
        fixture(&format!("packed{waves}.spv"), &result.compute);
    }
}

#[test]
fn packed_results_cover_only_complete_pairs() {
    for (word, width) in [(RG, 1), (RGBA, 2)] {
        let site = [word, PACKED, VM0, END];
        let g = graph(&site);
        let row = &access(&g, 9).unwrap()[0];
        assert_eq!(row.write, (0..width).map(Vector).collect());
        assert!(row.read.contains(&Vector(1)));
        analyze(&g, 9).unwrap();
        let read = |v: u32| prove(&graph(&[word, PACKED, 0x7e140300 | v, VM0, END]));
        assert_eq!(read(width - 1), Err("vmRead"));
        read(width).unwrap();
        let last = [word, PACKED | ((256 - width) << 8), VM0, END];
        assert!(
            access(&graph(&last), 9).unwrap()[0]
                .write
                .contains(&Vector(255))
        );
    }
    for (w, z, why) in [
        (RG & !0x200, PACKED, "D16"),
        (LZ, PACKED, "D16"),
        (RGBA, PACKED | 0xff00, "destination span"),
        (RG, PACKED | 1 << 30, "A16"),
    ] {
        let words = program(&[w, z]);
        let reason = Contract::check(graph(&words), controls()).unwrap_err();
        assert!(reason.contains(why), "{reason}");
        let site = [w, z, VM0, END];
        let g = graph(&site);
        assert!(access(&g, 9).is_err());
        assert!(analyze(&g, 9).is_err());
        assert!(prove(&g).is_err());
    }
}

#[test]
fn packed_transactions() {
    let rgba = [RGBA, PACKED | 0x600];
    let rg = [RG | 2, PACKED, 3];
    let module = Options::fast_image_audit(&[&rgba, &rg]).unwrap();
    fixture("packed.spv", &module);
    fixture("packed_trace.spv", &instrument(&module, 2));
    let mut linear_edge = LINEAR;
    linear_edge[0] |= EDGE;
    let pair = [NEAREST, linear_edge];
    Case {
        exec: ACTIVE,
        live: pair,
        table: pair,
        expected: Some([REPEAT_NEAREST, CLAMP]),
    }
    .save_results("packed", Some(3));
    Case {
        exec: ACTIVE,
        live: pair,
        table: [LINEAR; 2],
        expected: None,
    }
    .save_results("packed_miss", Some(3));
}

#[test]
fn packed_noncontiguous_coordinates_and_channel_pairs() {
    let mut linear_edge = LINEAR;
    linear_edge[0] |= EDGE;
    let pair = [NEAREST, linear_edge];
    let rgba = [RGBA | 2, PACKED | 0x600, 3];
    for mask in [3u32, 5, 6, 9, 10, 12] {
        let word = (LZ & !0xf00) | (mask << 8);
        let second = [word | 2, PACKED, 3];
        for site in [&[word, PACKED][..], &second] {
            let mut words = site.to_vec();
            words.extend([VM0, END]);
            let g = graph(&words);
            let row = &access(&g, 9).unwrap()[0];
            assert_eq!(row.write, [Vector(0)].into_iter().collect());
            assert_eq!(row.read.contains(&Vector(3)), site.len() == 3);
            assert_eq!(row.read.contains(&Vector(1)), site.len() == 2);
            analyze(&g, 9).unwrap();
            prove(&g).unwrap();
        }
        let module = Options::fast_image_audit(&[&rgba, &second]).unwrap();
        let name = format!("pair{mask}");
        fixture(&format!("{name}.spv"), &module);
        Case {
            exec: ACTIVE,
            live: pair,
            table: pair,
            expected: Some([[GREEN, RED, RED, BLUE], CLAMP]),
        }
        .save_results(&name, Some(mask));
    }
    let dirty = [RGBA | 2, PACKED, 0x103];
    assert!(
        Options::fast_image_audit(&[&dirty])
            .unwrap_err()
            .to_string()
            .contains("operands")
    );
}
#[test]
fn packed_scope_keeps_independent_stops() {
    let code = [0xbe901f00, END];
    let decoded = Graph::decode(Isa::Ps5, &code).unwrap();
    assert_eq!(
        OrdinaryGraph::compare(&code, &decoded).unwrap_err(),
        "FAST graph register control"
    );
    for mask in [1, 3, 15] {
        let mut words = program(&[RG, PACKED]);
        let pos = words.len() - 3;
        words.splice(pos..pos, [0xf80000d0 | mask, 0x03020100]);
        assert_eq!(
            Contract::check(graph(&words), controls()).unwrap_err(),
            "FAST POS0"
        );
    }
    for word in [0xf0800708, 0xf1000108] {
        let words = program(&[word, XY]);
        assert_eq!(
            Contract::check(graph(&words), controls()).unwrap_err(),
            "FAST image"
        );
    }
    for (scale, neg) in [(3u32, 5u32), (1, 1)] {
        let src = 256 | (257 << 9) | (258 << 18) | (scale << 27) | (neg << 29);
        let words = program(&[0xd5410003, src]);
        let contract = Contract::check(graph(&words), controls()).unwrap();
        for waves in [1, 2] {
            let result = emit(&contract, waves, &USERS, false).unwrap();
            assert_eq!(result.original, words.as_slice());
            assert_eq!(result.waves, waves);
        }
        let bad = program(&[0xd5410803, src]);
        let reason = Contract::check(graph(&bad), controls()).unwrap_err();
        assert!(
            reason.contains("V_MAD_F32") && reason.contains("OP_SEL"),
            "{reason}"
        );
    }
}

#[test]
fn typed_view_host_contract() {
    let words = program(&[0xf09c_012a, XY, 0x0201]);
    let contract = Contract::check(graph(&words), controls()).unwrap();
    prove(contract.graph()).unwrap();
    let result = emit(&contract, 1, &USERS, false).unwrap();
    assert_eq!(result.images, 1 << 7);
    assert_eq!(
        result.require_image_classes(7).unwrap_err(),
        "FAST unsupported image view class 7"
    );
    result.require_image_classes(1 << 7).unwrap();
}

#[test]
fn typed_result_width_and_level() {
    for (word, tail, count, width) in [
        (0xf09c_0e0a, 3, 2, 3),
        (0xf09c_090a, 3, 2, 2),
        (0xf09c_0c2a, 0x0703, 3, 2),
        (0xf090_020a, 0x0703, 3, 1),
        (0xf11c_010a, 3, 2, 4),
    ] {
        let words = [word, XY, tail, VM0, END];
        let g = graph(&words);
        let row = &access(&g, 9).unwrap()[0];
        let mut expected: std::collections::BTreeSet<_> = (16..28).map(Scalar).collect();
        expected.extend([Scalar(126), Scalar(127), Vector(0), Vector(3)]);
        if count == 3 {
            expected.insert(Vector(7));
        }
        assert_eq!(row.read, expected);
        assert_eq!(row.write, (0..width).map(Vector).collect());
        analyze(&g, 9).unwrap();
        prove(&g).unwrap();
        let hazard = [word, XY, tail, 0x7e14_0300 | (width - 1), VM0, END];
        assert_eq!(prove(&graph(&hazard)), Err("vmRead"));
    }
    let comparison = program(&[0xf0bc_0108, XY]);
    assert_eq!(
        Contract::check(graph(&comparison), controls()).unwrap_err(),
        "FAST comparison depth view"
    );
}
