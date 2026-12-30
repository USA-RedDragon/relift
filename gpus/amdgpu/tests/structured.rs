use relift_gpu_amdgpu::lower::{Options, Stage, lower_pixel_loop};
use relift_gpu_nv::spirv::op;

fn compile(words: &[u32], input: u32) -> Result<Vec<u32>, String> {
    let mut options = Options::graphics(Stage::Pixel, 0, input);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.color_format = 9;
    options.wave64 = true;
    lower_pixel_loop(words, &options).map_err(|e| e.to_string())
}

fn check(name: &str, spv: Vec<u32>) {
    let mut ops = Vec::new();
    let mut body = &spv[5..];
    while let Some(&word) = body.first() {
        ops.push(word as u16);
        body = &body[(word >> 16) as usize..];
    }
    assert_eq!(
        ops.iter().filter(|&&o| o == op::LOOP_MERGE).count(),
        match name {
            "pair" => 2,
            "partition" | "copy" | "relative" => 0,
            _ => 1,
        }
    );
    if !matches!(name, "partition" | "copy" | "relative") {
        assert!(ops.contains(&op::SELECTION_MERGE));
    }
    assert!(!ops.contains(&op::SWITCH));
    if let Some(dir) = std::env::var_os("LOOP_DRAW_DIR") {
        let path = std::path::PathBuf::from(dir).join(format!("{name}.spv"));
        relift_cache::write_if_changed(
            &path,
            &spv.iter().flat_map(|w| w.to_le_bytes()).collect::<Vec<_>>(),
        )
        .unwrap();
    }
}

#[test]
fn packed_mrt_loop_exports_require_a_single_entry_tail() {
    let mut words = [
        0xbe86_0385,
        0x0604_04f2,
        0x8086_8106,
        0xbf07_8206,
        0xbf85_fffc,
        0x5e08_0702,
        0x5e0a_0503,
        0xf800_140f,
        0xffff_0504,
        0xf800_0c1f,
        0xffff_0405,
        0xbf81_0000,
    ];
    let mut options = Options::graphics(Stage::Pixel, 0, 0x302);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.color_format = 0x44;
    options.wave64 = true;
    let lower = |w: &[u32]| lower_pixel_loop(w, &options);
    check("packed_mrt", lower(&words).expect("packed MRT loop"));
    let mut bypass = words.to_vec();
    bypass.insert(7, 0xbf85_0002);
    assert!(lower(&bypass).is_err());
    words[10] = 0xffff_0305;
    assert!(lower(&words).is_err());
    words[9] = 0xf800_0811;
    words[10] = 2;
    options.color_format = 0x14;
    check(
        "mixed_mrt",
        lower_pixel_loop(&words, &options).expect("mixed MRT loop"),
    );
}

#[test]
fn structured_loop_launch_names_the_failed_field() {
    let mut options = Options::graphics(Stage::Pixel, 0, 0);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.color_format = 4;
    let check = |o: &Options, expected: &str| {
        let err = lower_pixel_loop(&[], o).unwrap_err().to_string();
        assert!(err.contains(expected), "{err}");
    };
    options.user_sgprs = 33;
    check(&options, "USER_SGPR=33");
    options.user_sgprs = 0;
    options.color_format = 1;
    check(&options, "SPI_SHADER_COL_FORMAT=0x1");
    options.color_format = 4;
    options.float_mode = 0;
    check(&options, "FLOAT_MODE=0x0");
    options.float_mode = 0xc0;
    options.ps_input_addr = 0x702;
    check(&options, "SPI_PS_INPUT_ADDR=0x702");
}

#[test]
fn packed_loop_export_requires_both_pairs_on_every_path() {
    let mut words = [
        0xbe86_0385,
        0x0604_04f2,
        0x8086_8106,
        0xbf07_8206,
        0xbf85_fffc,
        0x5e08_0702,
        0x5e0a_0503,
        0xf800_1c0f,
        0xffff_0504,
        0xbf81_0000,
    ];
    let mut options = Options::graphics(Stage::Pixel, 0, 0x302);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.color_format = 4;
    options.wave64 = true;
    let lower = |w: &[u32]| lower_pixel_loop(w, &options);
    check("packed", lower(&words).expect("packed loop MRT0"));
    assert!(compile(&words, 0x302).is_err());
    for (index, bad) in [
        (5, 0x5e08_070b),
        (6, 0x7e0a_0302),
        (7, 0xf800_180f),
        (7, 0xf800_1c03),
        (7, 0xf800_1c1f),
        (8, 0xffff_0304),
    ] {
        let old = std::mem::replace(&mut words[index], bad);
        assert!(lower(&words).is_err());
        words[index] = old;
    }
    let mut branch = words.to_vec();
    branch.splice(6..6, [0x7e0a_0302, 0xbf85_0001]);
    assert!(lower(&branch).is_err());
    let mut masked = words.to_vec();
    masked.insert(7, 0x7c28_0503);
    assert!(lower(&masked).is_err());
}

#[test]
fn sdwa_reads_before_writing_and_preserves_only_defined_bits() {
    let mut words = [
        0x7e04_02ff,
        0x3f80_1234,
        0x7e06_02ff,
        0x4000_4040,
        0x7e04_02f9,
        0x0004_1503,
        0x7e08_02f9,
        0x0004_0503,
        0xbe87_03f2,
        0xbe86_0385,
        0x0608_08f9,
        0x0686_0607,
        0x8086_8106,
        0xbf07_8206,
        0xbf85_fffb,
        0xf800_180f,
        0x0304_0202,
        0xbf81_0000,
    ];
    check("sdwa", compile(&words, 0).expect("structured SDWA"));
    for (index, bad, reason) in [
        (7, 0x0004_1503, "undefined SDWA preserve"),
        (7, 0x0004_1d03, "SDWA modifiers"),
        (7, 0x0007_0503, "SDWA modifiers"),
        (11, 0x0686_0608, "undefined or wave-dependent operand"),
        (11, 0x0686_06ff, "SDWA scalar"),
        (11, 0x0686_4607, "SDWA modifiers"),
    ] {
        let old = std::mem::replace(&mut words[index], bad);
        let error = compile(&words, 0).unwrap_err();
        assert!(error.contains(reason), "{error}");
        words[index] = old;
    }
    let mut bypass = words.to_vec();
    bypass.splice(0..0, [0xbf06_8080, 0xbf85_0002]);
    let error = compile(&bypass, 0).unwrap_err();
    assert!(error.contains("undefined SDWA preserve"), "{error}");
    let mut masked = words.to_vec();
    masked.insert(6, 0xbefe_0408);
    masked.splice(4..4, [0xbe88_047e, 0x7c28_0702]);
    check("sdwa_masked", compile(&masked, 0).unwrap());
    masked[6] = 0x7e08_02f9;
    let error = compile(&masked, 0).unwrap_err();
    assert!(error.contains("undefined SDWA preserve"), "{error}");
}

#[test]
fn uniform_pretest_and_nonzero_limit() {
    for (name, count) in [("zero", 0), ("one", 1), ("many", 17)] {
        let words = [
            0x7e04_02f0,
            0xbe86_0382 + count.max(1),
            if count == 0 { 0xbf06_8306 } else { 0xbf06_8206 },
            0xbf85_0004,
            0x0604_04f2,
            0x8086_8106,
            0xbf07_8206,
            0xbf85_fffc,
            0xf800_180f,
            0x0202_0202,
            0xbf81_0000,
        ];
        check(name, compile(&words, 0).unwrap());
    }
}

#[test]
fn varying_retirement_and_scalar_work_under_empty_exec() {
    let mut words = [
        0x7e04_02f0,
        0xbe86_03a0,
        0xbe88_047e,
        0x7c08_0500,
        0xbe8a_046a,
        0x7c28_0500,
        0xbf88_0004,
        0x0604_04f2,
        0x8086_8106,
        0xbf07_8006,
        0xbf85_fffa,
        0xbefe_0408,
        0xf800_180f,
        0x0202_0202,
        0xbf81_0000,
    ];
    check("varying", compile(&words, 0x100).unwrap());
    words[6] = 0xbf80_0000;
    let mut active = words.to_vec();
    active.splice(
        12..12,
        [
            0x7c08_0102,
            0xbeea_040a,
            0x0204_04f0,
            0xbf06_8006,
            0xbf85_0001,
            0x7e04_0280,
        ],
    );
    check("inactive", compile(&active, 0x100).unwrap());
    for (index, replacement) in [
        (2, 0xbf80_0000),
        (4, 0xbf80_0000),
        (11, 0xbefe_040a),
        (8, 0x8086_8006),
    ] {
        let mut bad = active.clone();
        bad[index] = replacement;
        assert!(compile(&bad, 0x100).is_err());
    }
    words[6] = 0xbf88_0004;
    let mut escaped = words.to_vec();
    escaped.insert(12, 0x7e04_0206);
    assert!(compile(&escaped, 0x100).is_err());
    words[13] = 0x0303_0303;
    assert!(compile(&words, 0x100).is_err());
}

#[test]
fn interpolated_input_crosses_the_loop_back_edge() {
    let words = [
        0xbefc_0300,
        0xc808_0000,
        0xc809_0001,
        0xbe86_0385,
        0x0604_04f2,
        0x8086_8106,
        0xbf07_8206,
        0xbf85_fffc,
        0xf800_180f,
        0x0202_0202,
        0xbf81_0000,
    ];
    check("center", compile(&words, 2).unwrap());
}

#[test]
fn sequential_loops_carry_raster_input_and_preserve_the_other_component() {
    let words = [
        0xbe86_0385,
        0x0604_04f2,
        0x8086_8106,
        0xbf07_8206,
        0xbf85_fffc,
        0xbe87_0384,
        0x0604_04f2,
        0x8087_8107,
        0xbf07_8207,
        0xbf85_fffc,
        0xf800_180f,
        0x0302_0302,
        0xbf81_0000,
    ];
    check("pair", compile(&words, 0x302).unwrap());
    assert!(compile(&words, 2).is_err());
    let mut bad = words;
    bad[7] = 0x8087_8007;
    assert!(compile(&bad, 0x302).unwrap_err().contains("progress"));
}

#[test]
fn refuses_wrong_rank_budget_and_incomplete_joins() {
    let mut words = [
        0xbe86_03ff,
        100_000,
        0x7e00_0206,
        0x8086_8106,
        0xbf07_8206,
        0xbf85_fffc,
        0xf800_180f,
        0,
        0xbf81_0000,
    ];
    assert!(compile(&words, 0).unwrap_err().contains("budget"));
    words[1] = 1;
    assert!(compile(&words, 0).unwrap_err().contains("progress"));
    words[1] = 5;
    assert!(compile(&words, 0).is_ok());
    words[2] = 0x7e14_0502;
    assert!(compile(&words, 0).unwrap_err().contains("first lane"));
    words[2] = 0x7e00_0207;
    assert!(compile(&words, 0).is_err());
}

#[test]
fn key_body_projection() {
    let mut words = [
        0xbe8e047e, 0x7e140502, 0x7d84040a, 0xbe8c246a, 0xbe92030a, 0x06080612, 0x8afe7e0c,
        0xbf89fff9, 0xbefe040e, 0xf800180f, 0x04040404, 0xbf810000,
    ];
    check("copy", compile(&words, 0x302).expect("key copy projection"));
    words[4] = 0xbefc030a;
    words[5] = 0x7e088702;
    assert!(
        compile(&words, 0x302)
            .unwrap_err()
            .contains("relative index")
    );
    let mut fixed = vec![0x7e0a0281];
    fixed.extend(words);
    fixed[2] = 0x7e140505;
    fixed[3] = 0x7d840a0a;
    check(
        "relative",
        compile(&fixed, 0x302).expect("relative key projection"),
    );
    fixed[6] = 0x7e0887ff;
    assert!(
        compile(&fixed, 0x302)
            .unwrap_err()
            .contains("relative index")
    );
    fixed[6] = 0x7e088708;
    assert!(compile(&fixed, 0x302).unwrap_err().contains("undefined"));
}

#[test]
fn saved_first_key_runs_once_per_pixel() {
    let words = [
        0xbe8e047e, 0x7e140502, 0x7d84040a, 0xbe8c246a, 0x0608060a, 0x8afe7e0c, 0xbf89fffa,
        0xbefe040e, 0xf800180f, 0x04040404, 0xbf810000,
    ];
    check(
        "partition",
        compile(&words, 0x302).expect("first-key projection"),
    );
    for (at, replacement) in [
        (0, 0xbe8e0408),
        (2, 0x7d84060a),
        (3, 0xbe8c2408),
        (4, 0x0604060a),
        (5, 0x8afe7e0a),
        (7, 0xbefe040c),
        (9, 0x05050505),
    ] {
        let mut bad = words;
        bad[at] = replacement;
        assert!(compile(&bad, 0x302).is_err(), "{at}");
    }
}
