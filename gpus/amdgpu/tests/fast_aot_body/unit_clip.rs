use super::*;
use relift_gpu_amdgpu::lower::fast_body::Pixel;
use relift_gpu_amdgpu::lower::fast_body::unit_clip::{Device, UnitClip};
use relift_gpu_nv::spirv::{Module, str_words};

const DEVICE: Device = Device {
    shader_clip_distance: true,
    max_clip_distances: 1,
    max_combined_clip_and_cull_distances: 1,
    max_vertex_output_components: 5,
};
const NO_INPUTS: Pixel<'static> = Pixel {
    channels: [0; 4],
    flat: 0,
    controls: &[],
    provoking_last: false,
};
const ENABLED: u32 = 0x00400001;

fn program_with_clip() -> Vec<u32> {
    let mut words = CODE.to_vec();
    let pos = words.iter().position(|&x| x == POS).unwrap();
    words[pos] = 0xf80000cf;
    words.splice(pos + 2..pos + 2, [0xf80008d1, 0xffffff04]);
    words
}

fn profile(format: u32, control: u32) -> Controls {
    let sh = [(0xc8, 0), (0xc9, 0), (0x8a, 0x002c0007), (0x8b, 18)].into();
    let ctx = [
        (0x1b1, 128),
        (0x1c3, format),
        (0x207, control),
        (0x1c2, 1),
        (0x2d3, 1),
        (0x2e4, 0),
    ]
    .into();
    Controls::unit_from_tables(2, WaveSize::Wave64, &sh, &ctx).unwrap()
}

#[test]
fn unit_clip_controls() {
    let good = program_with_clip();
    let reject = |words: &[u32], controls, why: &str| {
        let err = UnitClip::check(graph(words), controls).err();
        assert_eq!(err.as_deref(), Some(why), "{why}");
    };
    for (control, why) in [
        (0, "FAST unit clip disabled"),
        (1, "FAST unit clip disabled"),
        (0x400000, "FAST unit clip disabled"),
        (0x400002, "FAST unit clip slot"),
        (0x400080, "FAST unit clip slot"),
        (0x400003, "FAST unit clip multiple"),
        (0x40000f, "FAST unit clip multiple"),
        (0x400101, "FAST unit clip cull"),
        (0x408001, "FAST unit clip cull"),
        (0x600001, "FAST unit clip control"),
        (0x80000000 | ENABLED, "FAST unit clip control"),
    ] {
        reject(&good, profile(0x44, control), why);
    }
    reject(&good, profile(4, ENABLED), "FAST unit clip format");
    reject(&good, controls(), "FAST unit clip domain");
    let valid = profile(0x44, ENABLED);
    reject(CODE, valid, "FAST unit clip missing");
    let mut image = good.clone();
    image.splice(
        ..0,
        [
            ONE,
            0xf40c0400,
            0xfa000000,
            0xf4080600,
            0xfa000020,
            LG0,
            0xf09c0708,
            (6 << 21) | (4 << 16),
            VM0,
        ],
    );
    reject(&image, valid, "FAST unit clip profile");
    let site = good.len() - 3;
    let mut words = good;
    for mask in [0, 2, 3, 8, 15] {
        words[site] = 0xf80008d0 | mask;
        reject(&words, valid, "FAST unit clip mask");
    }
    reject(&words, profile(0x44, 0x40000f), "FAST unit clip multiple");
    words[site] = 0xf80008e1;
    reject(&words, valid, "FAST unit clip target");
    words[site] = 0xf80000d1;
    reject(&words, valid, "FAST POS1");
    words[site] = 0xf80008d1;
    words.splice(site..site, [0xf80008d1, 4]);
    reject(&words, valid, "FAST unit clip extra export");
}

#[test]
fn unit_clip_host() {
    let words = program_with_clip();
    let clip = UnitClip::check(graph(&words), profile(0x44, ENABLED)).unwrap();
    let reject = |device, why: &str| {
        let err = clip.emit(1, &USERS, NO_INPUTS, device).err();
        assert_eq!(err.as_deref(), Some(why), "{why}");
    };
    reject(
        Device {
            shader_clip_distance: false,
            ..DEVICE
        },
        "FAST unit shaderClipDistance",
    );
    reject(
        Device {
            max_clip_distances: 0,
            ..DEVICE
        },
        "FAST unit maxClipDistances",
    );
    reject(
        Device {
            max_combined_clip_and_cull_distances: 0,
            ..DEVICE
        },
        "FAST unit maxCombinedClipAndCullDistances",
    );
    reject(
        Device {
            max_vertex_output_components: 4,
            ..DEVICE
        },
        "FAST maxVertexOutputComponents",
    );
    for (ps, why) in [
        (
            Pixel {
                channels: [1, 0, 0, 0],
                ..NO_INPUTS
            },
            "PARAM0 undeclared input",
        ),
        (
            Pixel {
                controls: &[0],
                ..NO_INPUTS
            },
            "missing PARAM link",
        ),
        (
            Pixel {
                flat: 1,
                ..NO_INPUTS
            },
            "PARAM0 undeclared input",
        ),
        (
            Pixel {
                provoking_last: true,
                ..NO_INPUTS
            },
            "last provoking vertex",
        ),
    ] {
        let err = clip.emit(1, &USERS, ps, DEVICE).unwrap_err();
        assert!(err.contains(why), "{err}");
    }
}

/// Ordinary procedural vertex shader. No worker, record or reader access.
fn ordinary(distance: [f32; 3]) -> Vec<u32> {
    let mut m = Module::new();
    inst(&mut m.caps, op::CAPABILITY, &[1]);
    inst(&mut m.caps, op::CAPABILITY, &[32]);
    inst(&mut m.head, op::MEMORY_MODEL, &[0, 1]);
    let i = m.t_i32();
    let b = m.t_bool();
    let f = m.t_f32();
    let vec4 = m.t_vec(f, 4);
    let ty = m.t_array(f, 1);
    let input = m.t_ptr(1, i);
    let index = m.global(input, 1);
    m.deco(index, 11, &[42]);
    let output = m.t_ptr(3, vec4);
    let pos = m.global(output, 3);
    m.deco(pos, 11, &[0]);
    let plane = m.t_ptr(3, ty);
    let clip = m.global(plane, 3);
    m.deco(clip, 11, &[3]);
    let main = m.id();
    let mut entry = vec![0, main];
    entry.extend(str_words("main"));
    entry.extend([index, pos, clip]);
    inst(&mut m.head, op::ENTRY_POINT, &entry);
    let void = m.t_void();
    let signature = m.t_fn(void);
    let label = m.id();
    m.emit_void(op::FUNCTION, &[void, main, 0, signature]);
    m.emit_void(op::LABEL, &[label]);
    let id = m.emit(op::LOAD, i, &[index]);
    let [second, third] = [1, 2].map(|k| {
        let which = m.c_i32(k);
        m.emit(op::I_EQUAL, b, &[id, which])
    });
    let [lo, zero, z, hi] = [-1.0_f32, 0.0, 0.25, 1.0].map(|v| m.c_f32(v.to_bits()));
    let x = m.emit(op::SELECT, f, &[second, zero, lo]);
    let y = m.emit(op::SELECT, f, &[third, hi, lo]);
    let xyzw = m.emit(op::COMPOSITE_CONSTRUCT, vec4, &[x, y, z, hi]);
    m.emit_void(op::STORE, &[pos, xyzw]);
    let [a, b, c] = distance.map(|v| m.c_f32(v.to_bits()));
    let d = m.emit(op::SELECT, f, &[second, b, a]);
    let d = m.emit(op::SELECT, f, &[third, c, d]);
    let value = m.emit(op::COMPOSITE_CONSTRUCT, ty, &[d]);
    m.emit_void(op::STORE, &[clip, value]);
    m.emit_void(op::RETURN, &[]);
    m.emit_void(op::FUNCTION_END, &[]);
    m.finish()
}

/// The no-input red catalog form from the independent pair fixture.
fn fragment() -> Vec<u32> {
    use relift_gpu_amdgpu::Decode;
    use relift_gpu_amdgpu::lower::{Lower, Options, Stage};
    let code = [
        0x7e0002f2, 0x7e020280, 0x7e0402f2, 0xf800180f, 0x02010100, END,
    ];
    let mut options = Options::graphics(Stage::Pixel, 0, 0);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.color_format = 9;
    let program = Isa::Ps5.decode_all(&code).unwrap();
    Isa::Ps5.lower(&program, &options).unwrap()
}

#[test]
fn unit_clip_triangle() {
    let words = program_with_clip();
    let clip = UnitClip::check(graph(&words), profile(0x44, ENABLED)).unwrap();
    let m = clip.emit(1, &USERS, NO_INPUTS, DEVICE).unwrap();
    let peer = clip.emit(2, &USERS, NO_INPUTS, DEVICE).unwrap();
    assert_eq!(m.reader, peer.reader);
    assert_ne!(m.compute, peer.compute);
    assert_eq!(m.slot_key, UNIT);
    assert_eq!(peer.slot_key, UNIT);
    assert_eq!(m.rows, peer.rows);
    assert!(!m.rows.iter().any(|&(reg, _)| reg == 255));
    let key = [2, 1, 0, 0, 0, 0, 0, 0, 0];
    assert_eq!(m.link_key, Some(key));
    assert_eq!(peer.link_key, Some(key));
    assert_eq!(m.publication_words, 910 + 512);
    fixture("unit_clip", "frag", &fragment());
    fixture("unit_clip", "reader", &m.reader);
    fixture("unit_clip", "spv", &m.compute);
    fixture("unit_peer", "spv", &peer.compute);
    for (name, distance) in [
        ("inside", [1.0_f32; 3]),
        ("outside", [-1.0; 3]),
        ("crossing", [-1.0, -1.0, 1.0]),
    ] {
        let mut input = inputs(&m, Request::Exact);
        let row = m.rows.iter().position(|&(reg, _)| reg == 4).unwrap();
        let start = 48 + 32 + 66 * row + 2;
        input[0][start..start + 3].copy_from_slice(&distance.map(f32::to_bits));
        let mut output = input[2].clone();
        let mut scratch = input[3].clone();
        scratch[2] = 1;
        scratch[4] = 1;
        scratch[6] = 3;
        scratch[8] = 1;
        scratch[11] = 1;
        scratch[16..18].copy_from_slice(&[1, INDEX]);
        output[512..515].copy_from_slice(&[0, 1, 2]);
        output[896..901].copy_from_slice(&[3, 1, 0, 0, 0]);
        output[901..910].copy_from_slice(&key);
        for (lane, d) in distance.map(f32::to_bits).into_iter().enumerate() {
            let pos = 656 + 5 * lane;
            scratch[pos] = 15;
            scratch[pos + 1..pos + 5].copy_from_slice(&position(lane));
            scratch[pos + 640..pos + 642].copy_from_slice(&[1, d]);
            output[4 * lane..4 * lane + 4].copy_from_slice(&position(lane));
            output[910 + 4 * lane] = d;
        }
        let done = run(&m.compute, &input, 1, None);
        for (binding, expect) in [&input[0], &input[1], &output, &scratch]
            .into_iter()
            .enumerate()
        {
            assert_eq!(
                done.mem.regions[binding].1,
                bytes(expect),
                "{name} {binding}"
            );
        }
        for (ext, data) in [
            ("abi", &input[0]),
            ("mem", &input[1]),
            ("in", &input[3]),
            ("want", &scratch),
            ("pub", &output),
        ] {
            fixture(name, ext, data);
        }
        fixture(name, "ordinary", &ordinary(distance));
    }
}
