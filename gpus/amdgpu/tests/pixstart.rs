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
    words[3] = 0xbf80_0000;
    let err = lower_pixel_aot(&words, &o, 0, limits).unwrap_err();
    assert!(err.to_string().contains("VM completion"), "{err}");
}
