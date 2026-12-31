use relift_gpu_amdgpu::lower::{Options, PixelAot, PixelLimits, Stage, lower_pixel_aot};

const COLOR: u32 = 0xf800_180f;
const END: u32 = 0xbf81_0000;
const LIMITS: PixelLimits = PixelLimits {
    ranges: 0,
    slots: 0,
    fuel: 8,
};

fn launch(addr: u32) -> Options {
    Options {
        color_format: 9,
        float_mode: 0xc0,
        ieee: false,
        dx10_clamp: Some(true),
        ..Options::graphics(Stage::Pixel, 2, addr)
    }
}

fn dump(name: &str, p: &PixelAot) {
    if let Some(dir) = std::env::var_os("PIXSTART_DIR") {
        let bytes: Vec<_> = p.fragment.iter().flat_map(|x| x.to_le_bytes()).collect();
        relift_cache::write_if_changed(
            &std::path::PathBuf::from(dir).join(format!("{name}.spv")),
            &bytes,
        )
        .unwrap();
    }
}

fn refuse(words: &[u32], addr: u32, declared: u32, reason: &str) {
    let err = lower_pixel_aot(words, &launch(addr), declared, LIMITS).unwrap_err();
    assert!(err.to_string().contains(reason), "{err}, expected {reason}");
}

#[test]
fn ancillary_and_coverage() {
    let words = [
        0xd548_0009,
        0x0205_1107,
        0x7e14_0d08,
        COLOR,
        0x0a09_0302,
        END,
    ];
    for (name, wide) in [("narrow", false), ("wide", true)] {
        let mut o = launch(0x7f02);
        o.wave64 = wide;
        let p = lower_pixel_aot(&words, &o, 0, LIMITS).expect("PIX1 ancillary and coverage");
        assert_eq!(p.ps_input_addr, o.ps_input_addr);
        assert_eq!((p.declared, p.flat, p.packed), (0, 0, 0));
        assert!(!p.barycentric);
        dump(name, &p);
    }
}

#[test]
fn suffix_is_not_a_source() {
    for (reg, reason) in [
        (5u8, "live position W"),
        (6, "live front face"),
        (7, "live ancillary"),
    ] {
        refuse(
            &[COLOR, u32::from_le_bytes([reg; 4]), END],
            0x7f02,
            0,
            reason,
        );
    }
    let raw = [0xd548_0009, 0x0205_0107, COLOR, 0x0909_0302, END];
    refuse(&raw, 0x7f02, 0, "live ancillary");
    let covered = [COLOR, 0x0808_0302, END];
    refuse(&covered, 0x3f02, 0, "undefined or wave-dependent operand");
}

#[test]
fn written_ancillary_is_ordinary_data() {
    let words = [
        0x7e08_02ff,
        256,
        0xd548_0009,
        0x0205_1104,
        0x7e14_0d09,
        COLOR,
        0x0a0a_0302,
        END,
    ];
    let p = lower_pixel_aot(&words, &launch(0x2302), 0, LIMITS).unwrap();
    dump("written", &p);
}

#[test]
fn input_layout_near_misses() {
    let words = [COLOR, 0x0302_0302, END];
    for addr in [0x300, 0x30a, 0x382, 0x8302, 0x1_0302] {
        refuse(&words, addr, 0, "unsupported input layout");
    }
    for addr in [0x301, 0x304, 0x306, 0x320, 0x322] {
        refuse(&words, addr, 0, "requires one perspective center pair");
    }
    refuse(&words, 0x2302, 32, "parameter count");
}
#[test]
fn prefetch_matches_nop() {
    for wave64 in [false, true] {
        let mut options = launch(0x7f02);
        options.wave64 = wave64;
        let mut words = [
            0xbf80_0000,
            0xd548_0009,
            0x0205_1107,
            0xbf80_0000,
            0x7e14_0d08,
            COLOR,
            0x0a09_0302,
            END,
        ];
        let expected = lower_pixel_aot(&words, &options, 0, LIMITS).unwrap();
        for count in [0, 1, 2, 3, 7, 15, 31, 65535] {
            words[0] = 0xbfa0_0000 | count;
            words[3] = words[0];
            let actual = lower_pixel_aot(&words, &options, 0, LIMITS).expect("PIX1 prefetch");
            assert_eq!(actual.fragment, expected.fragment);
            assert!(actual.sites.is_empty() && actual.uses.is_empty());
            if count == 1 {
                dump(if wave64 { "hint64" } else { "hint32" }, &actual);
            }
        }
    }
}

#[test]
fn load_replaces_ancillary() {
    let mut words = [
        0x7e14_0280,
        0xdc30_8000,
        0x0400_000a,
        0xbf8c_0000,
        0xd548_0009,
        0x0205_1104,
        0x7e14_0d09,
        COLOR,
        0x0a0a_0302,
        END,
    ];
    let limits = PixelLimits {
        ranges: 1,
        ..LIMITS
    };
    let o = launch(0x2302);
    let p = lower_pixel_aot(&words, &o, 0, limits).unwrap();
    dump("loaded", &p);
    for hint in [0xbf80_0000, 0xbfa0_0001] {
        words[3] = hint;
        let err = lower_pixel_aot(&words, &o, 0, limits).unwrap_err();
        assert!(err.to_string().contains("VM completion"), "{err}");
    }
}

const MIXED: [u32; 14] = [
    0xbefc_0302,
    0x7e18_0280,
    0xd742_000d,
    0x0002_00c0,
    0xd75a_400c,
    0x0436_02c0,
    0xc80e_0402,
    0xd742_000d,
    0x0002_01c0,
    0xd75a_000c,
    0x0436_03c0,
    COLOR,
    0x030c_030c,
    END,
];

#[test]
fn packed_and_first_vertex() {
    let mut o = launch(0x2302);
    o.wave64 = true;
    let p = lower_pixel_aot(&MIXED, &o, 2, LIMITS).unwrap();
    assert_eq!((p.declared, p.flat, p.packed), (2, 2, 3));
    assert_eq!(p.channels, [0x18, 0, 0, 0]);
    assert!(p.barycentric);
    dump("mixed", &p);
    o.dx10_clamp = Some(false);
    let err = lower_pixel_aot(&MIXED, &o, 2, LIMITS).unwrap_err();
    assert!(err.to_string().contains("PIX1 packed clamp"), "{err}");
}

fn packed_at(attr: u32) -> [u32; 14] {
    let mut words = MIXED;
    for k in [3, 5, 8, 10] {
        words[k] |= attr;
    }
    words
}

#[test]
fn dense_triangle_outputs_cover_upper_locations() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::lower_ngg_parameters};

    let mut words = vec![
        0xbefe_04c1,
        0x9390_ff03,
        0x80008,
        0x8713_ff03,
        255,
        0x8f11_8c10,
        0x887c_1311,
        0xbf90_0009,
        0x8192_10c0,
        0x90fe_12c1,
        0xf800_0941,
        0,
        0x8195_13c0,
        0x90fe_15c1,
        0x7e14_0b05,
        0x7e18_02f2,
        0xf800_08cf,
        0x0c0a_0c0a,
    ];
    for attr in 0..16 {
        words.extend([0xf800_020f | attr << 4, 0x0c0a_0c0a]);
    }
    words.push(END);
    let o = Options::graphics(Stage::Geometry, 0, 0);
    let build = |words: &[u32]| {
        let program = Isa::Ps5.decode_all(words).unwrap();
        lower_ngg_parameters(&program, &o, None)
    };
    let (vertex, _) = build(&words).expect("dense PARAM0..15 producer");
    for attr in 0..16 {
        assert!(
            vertex
                .windows(4)
                .any(|w| w[0] == 0x40047 && w[2..] == [30, attr])
        );
    }
    if let Some(dir) = std::env::var_os("PIXSTART_DIR") {
        let bytes: Vec<_> = vertex.iter().flat_map(|x| x.to_le_bytes()).collect();
        relift_cache::write_if_changed(&std::path::PathBuf::from(dir).join("producer.spv"), &bytes)
            .unwrap();
    }
    let last = words.len() - 3;
    words[last] += 1 << 4;
    let err = build(&words).unwrap_err();
    assert!(
        err.to_string().contains("sparse parameter targets"),
        "{err}"
    );
}

#[test]
fn packed_upper_locations() {
    for wave64 in [false, true] {
        let mut o = launch(0x2302);
        o.wave64 = wave64;
        let baseline = lower_pixel_aot(&MIXED, &o, 2, LIMITS).unwrap();
        for attr in 8..16 {
            let mut p = lower_pixel_aot(&packed_at(attr), &o, attr + 1, LIMITS)
                .expect("PIX1 upper packed input");
            assert_eq!(
                (p.declared, p.flat, p.packed),
                (attr + 1, 2, 3 << (2 * attr))
            );
            assert_eq!(p.channels, [0x10, 8 << (4 * (attr - 8)), 0, 0]);
            assert!(p.barycentric);
            if wave64 {
                dump(&format!("param{attr}"), &p);
            }
            let mut at = 5;
            let mut locations = 0;
            while at < p.fragment.len() {
                let word = p.fragment[at];
                if word == 0x40047 && p.fragment[at + 2..at + 4] == [30, attr] {
                    p.fragment[at + 3] = 0;
                    locations += 1;
                }
                at += (word >> 16) as usize;
            }
            assert_eq!(locations, 1);
            assert_eq!(p.fragment, baseline.fragment);
        }
    }
}

#[test]
fn packed_near_misses() {
    for (index, replacement, reason) in [
        (0, 0xbf80_0000, "FP16 interpolation M0"),
        (1, 0x7e00_0280, "PIX1 packed I/J overwritten"),
        (1, 0x7e02_0280, "PIX1 packed I/J overwritten"),
        (3, 0x0002_02c0, "packed FP16 interpolation I/J"),
        (5, 0x0436_03c0, "FP16 P2 needs matching P1"),
        (6, 0xc80e_0002, "mixed FP16/FP32 parameter linkage"),
        (6, 0xc80e_0802, "parameter outside launch"),
        (6, 0xc80e_0400, "parameter delta without smooth linkage"),
    ] {
        let mut bad = MIXED;
        bad[index] = replacement;
        refuse(&bad, 0x2302, 2, reason);
    }
    let mut stale = MIXED;
    stale[2] = 0xd742_0001;
    stale[5] = 0x0406_02c0;
    refuse(&stale, 0x2302, 2, "PIX1 packed I/J overwritten");
    let mut partial = MIXED.to_vec();
    partial.drain(7..11);
    partial.remove(1);
    refuse(&partial, 0x2302, 2, "undefined or wave-dependent operand");
    refuse(
        &packed_at(16),
        0x2302,
        17,
        "packed parameter outside linkage",
    );
    refuse(
        &packed_at(15),
        0x2302,
        15,
        "packed parameter outside linkage",
    );
    let mut mismatch = packed_at(15);
    mismatch[5] ^= 8;
    refuse(&mismatch, 0x2302, 16, "FP16 P2 needs matching P1");
    let mut extra = MIXED;
    extra[2] = 0xd743_000d;
    extra[3] |= 268 << 18;
    refuse(&extra, 0x2302, 2, "PIX1 packed P1LV");
}

#[test]
fn mixed_flat_and_smooth() {
    let mut words = [
        0xbefc_0302,
        0xc824_0400,
        0xc822_0002,
        0xc825_0401,
        COLOR,
        0x0809_0809,
        END,
    ];
    let p = lower_pixel_aot(&words, &launch(2), 2, LIMITS).unwrap();
    assert_eq!(p.channels, [0x11, 0, 0, 0]);
    assert_eq!((p.flat, p.packed), (1, 0));
    dump("flat", &p);
    let mut missing = words;
    missing.swap(1, 2);
    refuse(&missing[1..], 2, 2, "flat P0 primitive");
    words[2] = 0xc822_0402;
    refuse(&words, 2, 2, "mixed modes on one parameter");
    words[2] = 0xc822_0400;
    refuse(&words, 2, 2, "PIX1 requires flat P0");
    let flat = [0xbefc_0302, 0xc822_0002, COLOR, 0x0808_0808, END];
    refuse(&flat, 2, 2, "flat without center");
}

#[test]
fn packed_math_and_checked_mrt() {
    let mut words = MIXED[..11].to_vec();
    words.extend([
        0x7e10_02ff,
        0x3f80_0001,
        0x7e08_4f08,
        0x7e0a_02f0,
        0x7e14_0f02,
        0x3414_1482,
        0xdc30_8000,
        0x0700_000a,
        0xbf8c_0000,
        0xf800_0081,
        5,
        0xf800_1021,
        7,
        0xf800_001f,
        0x0404_0404,
        0xf800_080f,
        0x030c_030c,
        END,
    ]);
    let mut o = launch(0x2302);
    o.wave64 = true;
    o.color_format = 0x199;
    let limits = PixelLimits {
        ranges: 1,
        ..LIMITS
    };
    let p = lower_pixel_aot(&words, &o, 2, limits).expect("PIX1 joined requirements");
    assert_eq!((p.ps_input_addr, p.declared), (0x2302, 2));
    assert_eq!((p.flat, p.packed), (2, 3));
    assert_eq!(p.channels, [0x18, 0, 0, 0]);
    assert!(p.barycentric && p.math_bank, "PIX1 linked bank");
    assert_eq!((p.color_format, p.depth_format), (0x199, 1));
    assert_eq!(p.shader_mask, 0x1ff);
    assert_eq!(p.sites.len(), 1);
    assert_eq!(p.sites[0].kind, 3);
    dump("joined", &p);
    o.dx10_clamp = Some(false);
    let err = lower_pixel_aot(&words, &o, 2, limits).unwrap_err();
    assert!(err.to_string().contains("PIX1 packed clamp"), "{err}");
    o.dx10_clamp = Some(true);
    o.color_format = 0x109;
    let err = lower_pixel_aot(&words, &o, 2, limits).unwrap_err();
    assert!(err.to_string().contains("SPI_SHADER_COL_FORMAT"), "{err}");
}
