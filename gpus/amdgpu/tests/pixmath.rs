use relift_gpu_amdgpu::lower::{
    GFX_TRIG_WORDS, Options, PixelAot, PixelLimits, Stage, lower_pixel_aot,
};

const LIMITS: PixelLimits = PixelLimits {
    ranges: 0,
    slots: 0,
    fuel: 8,
};
const EXPORT: [u32; 3] = [0xf800_180f, 0x0706_0504, 0xbf81_0000];
const SPLAT: [u32; 3] = [0xf800_180f, 0x0404_0404, 0xbf81_0000];

fn options(wide: bool) -> Options {
    Options {
        color_format: 9,
        float_mode: 0xc0,
        ieee: false,
        wave64: wide,
        dx10_clamp: Some(true),
        ..Options::graphics(Stage::Pixel, 2, 2)
    }
}

fn module(body: &[u32], wide: bool, bank: bool) -> PixelAot {
    let p = lower_pixel_aot(body, &options(wide), 0, LIMITS).expect("PIX1 arithmetic");
    assert_eq!(p.math_bank, bank, "PIX1 math bank requirement");
    let mut words = &p.fragment[5..];
    let mut bindings = Vec::new();
    let mut arrays = Vec::new();
    let mut lengths = Vec::new();
    let mut decorations = Vec::new();
    while !words.is_empty() {
        let (op, next) = words.split_at((words[0] >> 16) as usize);
        match op[0] & 65535 {
            71 => {
                decorations.push(&op[1..]);
                if op[2] == 33 {
                    bindings.push(op[3]);
                }
            }
            43 if op.len() == 4 && op[3] == GFX_TRIG_WORDS => lengths.push(op[2]),
            28 => arrays.push(op[3]),
            _ => (),
        }
        words = next;
    }
    bindings.sort_unstable();
    if bank {
        assert_eq!(bindings, [0, 1, 2, 137]);
        let id = decorations.iter().find(|d| d[1..] == [33, 2]).unwrap()[0];
        assert!(decorations.contains(&&[id, 34, 1][..]));
        assert!(decorations.contains(&&[id, 24][..]));
        assert_eq!(
            arrays.iter().filter(|n| lengths.contains(n)).count(),
            1,
            "PIX1 full bank length"
        );
    } else {
        assert_eq!(bindings, [0, 1, 137]);
    }
    p
}

fn draw(name: &str, body: &[u32], bank: bool) {
    for wide in [false, true] {
        let p = module(&[body, &EXPORT].concat(), wide, bank);
        if let Some(dir) = std::env::var_os("PIXMATH_DIR") {
            let bytes: Vec<_> = p.fragment.iter().flat_map(|x| x.to_le_bytes()).collect();
            let file = format!("{name}-{}.spv", if wide { 64 } else { 32 });
            relift_cache::write_if_changed(&std::path::PathBuf::from(dir).join(file), &bytes)
                .unwrap();
        }
    }
}

#[test]
fn bank_order() {
    draw(
        "bank",
        &[
            0x7e04_02ff,
            0x3f80_0001,
            0x7e06_02ff,
            0x3e00_0000,
            0x7e08_4f02,
            0x7e10_02f0,
            0x7e0a_4b08,
            0x7e0c_02f3,
            0xbf07_8000,
            0xbf85_0001,
            0x7e0c_6b03,
            0x7e0e_6d03,
        ],
        true,
    );
}

#[test]
fn roots_and_private_arrays() {
    draw(
        "roots",
        &[
            0x7e04_02f4,
            0x7e08_5d02,
            0x7e0a_6702,
            0x7e0c_5502,
            0x7e0e_5cf9,
            0x0026_0602,
        ],
        true,
    );
    draw(
        "private",
        &[
            0x7e04_02ff,
            1,
            0x7e06_02f4,
            0x7e08_5502,
            0x7e0a_6703,
            0x7e0c_54f9,
            0x0036_0603,
            0x7e0e_66f9,
            0x0026_0603,
        ],
        false,
    );
}

#[test]
fn modifiers_and_halves() {
    draw(
        "scale",
        &[
            0x7e04_02f0,
            0x7e06_02f4,
            0x1008_06f9,
            0x0606_e602,
            0x100a_06f9,
            0x0606_6602,
            0xd54b_8006,
            0x1c0a_0702,
            0x7e0e_4ef9,
            0x0026_0603,
        ],
        true,
    );
    draw(
        "half",
        &[
            0x7e04_02ff,
            0x3380_0000,
            0x7e06_02f4,
            0xd58a_4008,
            0x0000_0102,
            0x7e08_16f9,
            0x0005_0608,
            0x7e10_14f9,
            0x0006_1403,
            0x7e0a_1708,
            0xd58b_0806,
            0x0000_0108,
            0x7e0e_16f9,
            0x0034_0608,
        ],
        false,
    );
}

fn refused(body: &[u32], reason: &str) {
    let e = lower_pixel_aot(&[body, &SPLAT].concat(), &options(true), 0, LIMITS).unwrap_err();
    assert!(e.to_string().contains(reason), "{reason}: {e}");
}

#[test]
fn inputs_and_controls() {
    for op in [37u32, 39, 42, 46, 51, 53, 54] {
        refused(&[0x7e08_0102 | op << 9], "undefined");
    }
    for (bits, reason) in [
        (0x000e_0602, "SEXT"),
        (0x0003_0602, "byte"),
        (0x0004_0602, "width"),
        (0x0006_1402, "partial"),
        (0x0006_2602, "CLAMP"),
        (0x0006_4602, "OMOD"),
        (0x0046_0602, "reserved"),
        (0x0086_067e, "scalar source"),
    ] {
        refused(&[0x7e04_02f4, 0x7e08_4ef9, bits], reason);
    }
    refused(&[0x7e08_6af9, 0x0006_0602], "PIX1 math form");
    refused(&[0x7e08_5cf4], "PIX1 math form");
    refused(&[0x7e04_02f4, 0xd58a_4008, 0x102, 0x7e08_1708], "undefined");
    refused(&[0x7e04_02f4, 0xd58a_4008, 0x102, 0x7e08_5508], "undefined");
    refused(&[0x7e04_02f4, 0x7e08_14f9, 0x0006_0402], "narrow");
    let words = [0x7e04_02f4, 0x7e08_4f02, SPLAT[0], SPLAT[1], SPLAT[2]];
    let mut o = options(true);
    o.ieee = true;
    assert!(lower_pixel_aot(&words, &o, 0, LIMITS).is_err());
}

#[test]
fn reduced_and_pending_writes() {
    let restricted = [
        0x7e04_02f4,
        0x7c02_04f2,
        0xbe86_246a,
        0xd58a_4008,
        0x0000_0102,
        0xbefe_0406,
        0x7e08_16f9,
        0x0005_0608,
    ];
    refused(&restricted, "PIX1 undefined SDWA half");
    let defined = [&[0x7e10_0280], &restricted[..], &SPLAT].concat();
    module(&defined, true, false);
    let limits = PixelLimits {
        ranges: 1,
        ..LIMITS
    };
    let mut words = [
        0x7e14_0280,
        0xdc30_8000,
        0x0400_000a,
        0xbf8c_0000,
        0x7e08_4f04,
        SPLAT[0],
        SPLAT[1],
        SPLAT[2],
    ];
    lower_pixel_aot(&words, &options(false), 0, limits).unwrap();
    words[3] = 0xbf80_0000;
    let e = lower_pixel_aot(&words, &options(false), 0, limits).unwrap_err();
    assert!(e.to_string().contains("VM completion"), "{e}");
    let scalar = [
        0xf408_0300,
        0xfa00_0000,
        0x7e08_4ef9,
        0x0086_060c,
        0xbf8c_0000,
        SPLAT[0],
        SPLAT[1],
        SPLAT[2],
    ];
    let e = lower_pixel_aot(&scalar, &options(false), 0, limits).unwrap_err();
    assert!(e.to_string().contains("LGKM completion"), "{e}");
}
