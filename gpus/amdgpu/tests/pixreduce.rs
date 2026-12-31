use relift_gpu_amdgpu::lower::{Options, PixelAot, PixelLimits, Stage, lower_pixel_aot};

fn compile(words: &[u32], wave64: bool) -> Result<PixelAot, String> {
    let launch = Options {
        color_format: 9,
        float_mode: 0xc0,
        ieee: false,
        dx10_clamp: Some(true),
        wave64,
        ..Options::graphics(Stage::Pixel, 2, 0x302)
    };
    let limits = PixelLimits {
        ranges: u32::from(words.contains(&0xf408_0600)),
        slots: 0,
        fuel: 8,
    };
    lower_pixel_aot(words, &launch, 0, limits).map_err(|e| e.to_string())
}

fn capture(wave64: bool, dst: u32) -> Vec<u32> {
    let (reduce, restore) = if wave64 {
        (0x8a80_6a7e, 0xbefe_0400)
    } else {
        (0x8a00_6a7e, 0xbefe_0300)
    };
    vec![
        0x7c02_04f2,
        reduce | dst << 16,
        0xbf84_0004,
        restore | dst,
        0xf800_180f,
        0x0203_0302,
        0xbf81_0000,
        0xf800_1890,
        0,
        0xbf81_0000,
    ]
}

#[test]
fn capture_reaches_color() {
    for (wide, dst, name) in [
        (true, 0, "wave64"),
        (false, 0, "wave32"),
        (false, 106, "vcc32"),
        (true, 106, "vcc64"),
    ] {
        let p = compile(&capture(wide, dst), wide).expect("PIX1 entry reduction");
        assert_eq!(p.shader_mask, 15);
        if let Some(dir) = std::env::var_os("PIXREDUCE_DIR") {
            let bytes: Vec<_> = p.fragment.iter().flat_map(|x| x.to_le_bytes()).collect();
            relift_cache::write_if_changed(
                &std::path::PathBuf::from(dir).join(format!("{name}.spv")),
                &bytes,
            )
            .unwrap();
        }
    }
}

fn reject(p: &[u32], wide: bool, expected: &str) {
    let why = compile(p, wide).unwrap_err();
    assert!(why.contains(expected), "{why}: expected {expected}");
}

#[test]
fn unrelated_scc_and_lane_spills_are_not_reductions() {
    for wide in [false, true] {
        let mut p = capture(wide, 24);
        p.insert(2, 0xbf06_8081);
        reject(&p, wide, "exit condition lacks reduction");
        let mut p = capture(wide, 24);
        p.splice(2..2, [0xd761_000a, 0x0001_0081]);
        p.insert(0, 0x7e14_0280);
        reject(&p, wide, "exit condition lacks reduction");
    }
}

#[test]
fn capture_requires_stable_defined_mask_and_no_bypass() {
    for wide in [false, true] {
        let mut p = capture(wide, 24);
        p[0] = 0xbf80_0000;
        reject(&p, wide, "PIX1 reduction mask");
        let mut p = capture(wide, 24);
        p[3] ^= 2;
        reject(&p, wide, "PIX1 exact restore");
        let mut p = capture(wide, 24);
        p[2] += 1;
        p.insert(3, 0xbe98_0380);
        reject(&p, wide, "coverage alias");
        let mut p = capture(wide, 24);
        p.splice(1..1, [0xbf06_8081, 0xbf84_0002]);
        reject(&p, wide, "PIX1 coverage bypass");
        let mut p = capture(wide, 0);
        p[2] += 1;
        p.insert(3, 0x7e08_0200);
        reject(&p, wide, "undefined or wave-dependent operand");
    }
    let mut p = capture(true, 24);
    p[2] += 1;
    p.insert(3, 0xbe99_0380);
    reject(&p, true, "coverage alias");
    assert!(compile(&capture(true, 25), true).is_err());
    reject(&capture(true, 24), false, "exit condition lacks reduction");
}

#[test]
fn no_pending_capture_or_unwitnessed_work() {
    for wide in [false, true] {
        let mut p = capture(wide, 24);
        p.splice(0..0, [0xf408_0600, 0xfa00_0000]);
        reject(&p, wide, "entry reduction overlap or phase");
        let mut p = capture(wide, 24);
        p[2] += 3;
        p.splice(3..3, [0xf408_0600, 0xfa00_0000, 0xbf8c_c07f]);
        reject(&p, wide, "issue before entry reduction restore");
        let mut p = capture(wide, 24);
        p[2] += 2;
        p.splice(4..4, [0xbf06_8081, 0xbf85_fffe]);
        reject(&p, wide, "loop after entry reduction exit");
    }
}
