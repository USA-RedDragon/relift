use relift_gpu_amdgpu::lower::{CheckedSite, Options, Stage, lower_pixel_checked};

const BEFORE: [u32; 4] = [0xf400_0100, 0xfa00_0000, 0xbf8c_c07f, 0x7e08_0280];
const INSIDE: [u32; 4] = [0xf400_0140, 0xfa00_0004, 0xbf8c_c07f, 0x7e08_0205];
const AFTER: [u32; 7] = [
    0xf400_0200,
    0xfa00_0008,
    0xbf8c_c07f,
    0x7e10_0208,
    0xf800_180f,
    0x0804_0804,
    0xbf81_0000,
];
const GT: [u32; 2] = [0x7c09_00f9, 0x8686_0004];
const LT: [u32; 2] = [0x7c03_00f9, 0x8686_0004];
const SAVE: u32 = 0xbe86_047e;
const RESTORE: u32 = 0xbefe_0406;
const RESTRICT: u32 = 0xbe86_246a;
const VARY: u32 = 0x7c02_04f2;
const SET: u32 = 0x7e08_02f2;

fn compile(body: &[u32]) -> Result<(Vec<u32>, Vec<CheckedSite>), String> {
    with_width(body, true, None)
}

fn with_width(
    body: &[u32],
    wide: bool,
    cutoff: Option<f32>,
) -> Result<(Vec<u32>, Vec<CheckedSite>), String> {
    let mut options = Options::graphics(Stage::Pixel, 2, 0x302);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = wide;
    options.color_format = 9;
    let mut code = [BEFORE.as_slice(), body, &AFTER].concat();
    if let Some(k) = cutoff {
        let branch = 0xbf88_0000 | code.len() as u32;
        code = [
            &[0x7c22_04ff, k.to_bits(), branch][..],
            &code,
            &[0xf800_1890, 0, 0xbf81_0000],
        ]
        .concat();
    }
    lower_pixel_checked(&code, &options).map_err(|e| e.to_string())
}

fn capture(name: &str, body: &[u32]) {
    let (module, sites) = compile(body).unwrap_or_else(|e| panic!("{name}: {e}"));
    assert_eq!(
        sites,
        [0, 4, 8].map(|offset| CheckedSite {
            root: 0,
            offset,
            words: 1,
        })
    );
    save(name, &module);
}

fn save(name: &str, module: &[u32]) {
    if let Some(dir) = std::env::var_os("CHECKED_DRAW_DIR") {
        let path = std::path::PathBuf::from(dir).join(format!("{name}.spv"));
        let bytes = module
            .iter()
            .flat_map(|w| w.to_le_bytes())
            .collect::<Vec<_>>();
        relift_cache::write_if_changed(&path, &bytes).unwrap();
    }
}

fn uniform(name: &str, prefix: &[u32], branch: u32, suffix: &[u32]) {
    capture(name, &[prefix, &[branch | 4], &INSIDE, suffix].concat());
}

#[test]
fn checked_vccz() {
    uniform("vccz", &GT, 0xbf86_0000, &[]);
}

#[test]
fn checked_vccnz() {
    uniform("vccnz", &LT, 0xbf87_0000, &[]);
}

#[test]
fn checked_quad() {
    uniform("quad", &[GT[0], GT[1], 0xbe86_2d6a], 0xbf84_0000, &[]);
}

#[test]
fn checked_packed_vote() {
    uniform(
        "packed_vote",
        &[GT[0], GT[1], 0xbeea_2d6a],
        0xbf86_0000,
        &[],
    );
}

#[test]
fn checked_copy() {
    uniform("copy", &[GT[0], 0x8686_8604, 0xbeea_0406], 0xbf86_0000, &[]);
}

#[test]
fn checked_execz() {
    uniform("execz", &[], 0xbf88_0000, &[]);
}

#[test]
fn checked_select() {
    uniform("select", &[0xbf02_8004, 0x85ea_807e], 0xbf86_0000, &[]);
}

#[test]
fn checked_and() {
    uniform("and", &[GT[0], GT[1], 0x87ea_7e6a], 0xbf86_0000, &[]);
}

#[test]
fn checked_andn2() {
    uniform(
        "andn2",
        &[SAVE, LT[0], LT[1], 0x8afe_6a7e],
        0xbf88_0000,
        &[RESTORE],
    );
}

#[test]
fn checked_saveexec() {
    uniform(
        "saveexec",
        &[GT[0], GT[1], RESTRICT],
        0xbf88_0000,
        &[RESTORE],
    );
}

fn varying(name: &str, arm: &[u32]) {
    let branch = 0xbf84_0000 | (3 + arm.len() as u32);
    capture(
        name,
        &[&[0xbf02_8004, branch][..], &INSIDE[..3], arm].concat(),
    );
}

#[test]
fn checked_cmpx() {
    varying("cmpx", &[SAVE, 0x7c22_04f2, SET, RESTORE]);
}

#[test]
fn checked_whole_cmpx() {
    varying(
        "whole_cmpx",
        &[SAVE, 0xbefe_0a7e, 0x7c22_04f2, 0xbf88_0001, SET, RESTORE],
    );
}

#[test]
fn checked_empty_z() {
    varying("empty_z", &[VARY, RESTRICT, 0xbf86_0001, SET, RESTORE]);
}

#[test]
fn checked_empty_nz() {
    varying(
        "empty_nz",
        &[VARY, RESTRICT, SET, 0xbf87_0001, 0x7e08_0280, RESTORE],
    );
}

#[test]
fn checked_branch_rejections() {
    for (body, why) in [
        (&[VARY, 0xbf86_0001, SET][..], "S_CBRANCH_VCCZ"),
        (&[VARY, 0xbf87_0001, SET], "S_CBRANCH_VCCNZ"),
        (&[VARY, RESTRICT, 0xbf86_0001, RESTORE], "S_CBRANCH_VCCZ"),
        (
            &[VARY, RESTRICT, 0xbf88_0001, 0xbe88_0380, RESTORE],
            "S_CBRANCH_EXECZ",
        ),
        (
            &[VARY, RESTRICT, 0xbf84_0001, SET, RESTORE],
            "undefined SCC",
        ),
        (&[VARY, 0xbe86_2d6a, 0xbe88_0306], "wave-dependent"),
        (&[SAVE, 0xbe87_0380, 0x87ea_7e06], "S_AND_B64"),
        (&[0x85ea_807e], "S_CSELECT_B64"),
        (&[VARY, RESTRICT, 0xbefe_0a7e, RESTORE], "WQM"),
        (&[VARY, RESTRICT, SET], "coverage"),
        (&[0xbf86_0001, SET], "S_CBRANCH_VCCZ"),
        (&[GT[0], 0x8686_8004], "overwritten root"),
        (&[VARY, 0xbeea_2d6a, 0xbf86_0001, SET], "S_CBRANCH_VCCZ"),
        (
            &[GT[0], GT[1], 0xbeea_2d6a, RESTRICT, RESTORE],
            "S_AND_SAVEEXEC_B64",
        ),
        (
            &[
                GT[0],
                GT[1],
                0xbf02_8004,
                0xbf84_0001,
                VARY,
                0xbf86_0001,
                SET,
            ],
            "S_CBRANCH_VCCZ",
        ),
    ] {
        let err = compile(body).unwrap_err();
        assert!(err.contains(why), "{why}: {err}");
    }
    for (branch, why) in [
        (0xbf86_0004, "S_CBRANCH_VCCZ"),
        (0xbf87_0004, "S_CBRANCH_VCCNZ"),
    ] {
        let body = [&[VARY, RESTRICT, branch][..], &INSIDE, &[RESTORE]].concat();
        let err = compile(&body).unwrap_err();
        assert!(err.contains(why), "{why}: {err}");
    }
}

fn fork(name: &str, body: &[u32]) {
    let mut options = Options::graphics(Stage::Pixel, 2, 0x302);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = true;
    options.color_format = 9;
    let words = [&[0x7e08_0280, 0x7e10_02f2][..], body, &AFTER[4..]].concat();
    let (module, sites) =
        CheckedSite::lower_catalog(&words, &options).unwrap_or_else(|e| panic!("{name}: {e}"));
    assert_eq!(
        sites,
        [CheckedSite {
            root: 0,
            offset: 4,
            words: 1,
        }]
    );
    save(name, &module);
}

#[test]
fn fork_execz() {
    for (name, setup) in [
        ("fork_cmpx", [SAVE, 0x7c22_04f2]),
        ("fork_execz", [VARY, RESTRICT]),
    ] {
        let body = [&setup[..], &[0xbf88_0004], &INSIDE, &[RESTORE]].concat();
        fork(name, &body);
        capture(&format!("surround_{name}"), &body);
    }
}

#[test]
fn fork_vccz() {
    let body = [&[VARY, 0xbf86_0006, RESTRICT][..], &INSIDE, &[RESTORE]].concat();
    fork("fork_vccz", &body);
    capture("surround_fork_vccz", &body);
}

#[test]
fn fork_vccz_requires_immediate_narrowing_and_unobservable_save() {
    let branch = 0xbf86_0006;
    let body = |prefix: &[u32], tail: &[u32]| [prefix, &INSIDE, tail].concat();
    refused(
        &body(&[VARY, 0xbf80_0000, branch, RESTRICT], &[RESTORE]),
        "VCC definition",
    );
    refused(
        &body(&[VARY, branch + 1, SET, RESTRICT], &[RESTORE]),
        "VCC narrowing",
    );
    refused(
        &body(&[VARY, branch, 0xbe84_246a], &[0xbefe_0404]),
        "fresh save",
    );
    refused(
        &body(&[VARY, branch, RESTRICT], &[0xbefe_0408]),
        "VCC restore",
    );
    refused(
        &body(&[VARY, branch, RESTRICT], &[RESTORE, 0xbf84_0001, SET]),
        "undefined SCC",
    );
    refused(
        &body(&[VARY, branch, RESTRICT], &[RESTORE, RESTORE]),
        "undefined saved mask",
    );
    refused(
        &body(&[VARY, 0xbf87_0006, RESTRICT], &[RESTORE]),
        "S_CBRANCH_VCCNZ",
    );
}

#[test]
fn fork_execz_requires_real_issue_wait_and_local_scalar() {
    let branch = 0xbf88_0004;
    let body = |prefix: &[u32], arm: &[u32], suffix: &[u32]| {
        [prefix, &[branch], arm, &[RESTORE], suffix].concat()
    };
    let entry = [VARY, RESTRICT];
    refused(
        &body(&[SAVE, 0xbefe_0a7e, 0x7c22_04f2], &INSIDE, &[]),
        "helper participation",
    );
    refused(&body(&entry, &INSIDE, &[0x7e08_0205]), "wave-dependent");
    let mut arm = INSIDE;
    arm[2] = 0xbf80_0000;
    refused(&body(&entry, &arm, &[]), "undrained");
    arm = INSIDE;
    arm[0] = BEFORE[0];
    refused(&body(&entry, &arm, &[]), "fresh scalar");
    arm[0] = 0xf400_01c0;
    refused(&body(&entry, &arm, &[]), "fresh scalar");
    arm = INSIDE;
    arm[3] = 0xbe88_0380;
    refused(&body(&entry, &arm, &[]), "arm effect");
    refused(
        &body(&[0xbf02_8004, 0xbf84_0003, VARY, RESTRICT], &INSIDE, &[]),
        "side entry",
    );
}

#[test]
fn checked_scc_and() {
    uniform("scc_and", &[GT[0], GT[1], 0x8786_6a7e], 0xbf84_0000, &[]);
}

#[test]
fn checked_scc_andn2() {
    uniform("scc_andn2", &[LT[0], LT[1], 0x8a86_6a7e], 0xbf84_0000, &[]);
}

#[test]
fn checked_alternatives() {
    let body = [
        &[GT[0], GT[1], 0xbf86_0005][..],
        &INSIDE,
        &[
            0xbf82_0004,
            0xf400_0140,
            0xfa00_000c,
            0xbf8c_c07f,
            0x7e08_0205,
        ],
    ]
    .concat();
    for (name, wide, threshold) in [
        ("alternatives", true, 1.0),
        ("alternatives32", false, 1.0),
        ("retired", true, 8.0),
    ] {
        let (module, sites) =
            with_width(&body, wide, Some(threshold)).unwrap_or_else(|e| panic!("{name}: {e}"));
        assert_eq!(
            sites,
            [0, 4, 12, 8].map(|offset| CheckedSite {
                root: 0,
                offset,
                words: 1
            })
        );
        save(name, &module);
    }
}

#[test]
fn ordinary_both_widths() {
    let words = [
        0xbe86_0385,
        0x0604_04f2,
        0x8086_8106,
        0xbf07_8206,
        0xbf85_fffc,
        0xf800_180f,
        0x0202_0202,
        0xbf81_0000,
    ];
    let mut options = Options::graphics(Stage::Pixel, 0, 0x302);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.color_format = 9;
    for (name, wide) in [("ordinary32", false), ("ordinary64", true)] {
        options.wave64 = wide;
        let module = relift_gpu_amdgpu::lower::lower_pixel_loop(&words, &options).unwrap();
        save(name, &module);
    }
}

fn refused(body: &[u32], why: &str) {
    let err = compile(body).unwrap_err();
    assert!(err.contains(why), "{why}: {err}");
}

#[test]
fn reduced_exec_and_one_path_scalar_are_not_uniform() {
    refused(
        &[VARY, RESTRICT, GT[0], GT[1], 0xbf86_0001, SET, RESTORE],
        "S_CBRANCH_VCCZ",
    );
    refused(
        &[
            0xbf02_8004,
            0xbf84_0001,
            0xbe86_0304,
            GT[0],
            0x8686_0006,
            0xbf86_0001,
            SET,
        ],
        "wave-dependent",
    );
}

#[test]
fn vcc_half_carry_and_second_compare_break_the_vote() {
    for (word, why) in [
        (0xbeea_0380, "S_MOV_B32"),
        (0xbeeb_0380, "S_MOV_B32"),
        (0x5014_0702, "V_ADD_CO_CI_U32"),
        (VARY, "S_CBRANCH_VCCZ"),
    ] {
        refused(&[GT[0], GT[1], word, 0xbf86_0001, SET], why);
    }
}

#[test]
fn varying_arm_refuses_read_wait_scalar_export_and_lane() {
    for (arm, why) in [
        (INSIDE.as_slice(), "S_CBRANCH_VCCZ"),
        (&[0xbf8c_c07f], "S_CBRANCH_VCCZ"),
        (&[0xbe88_0380], "S_CBRANCH_VCCZ"),
        (
            &[0xf800_180f, 0x0404_0404],
            "checked incompatible export paths",
        ),
        (&[0x7e14_0502], "S_CBRANCH_VCCZ"),
    ] {
        let branch = 0xbf86_0000 | arm.len() as u32;
        refused(
            &[&[VARY, RESTRICT, branch][..], arm, &[RESTORE]].concat(),
            why,
        );
    }
}

#[test]
fn backward_votes_stop_before_progress() {
    for (branch, why) in [
        (0xbf86_fffe, "backward S_CBRANCH_VCCZ"),
        (0xbf87_fffe, "backward S_CBRANCH_VCCNZ"),
        (0xbf88_fffe, "backward S_CBRANCH_EXECZ"),
    ] {
        refused(&[GT[0], GT[1], 0xbf80_0000, branch], why);
    }
}

#[test]
fn varying_and_andn2_do_not_define_scalar_scc() {
    for word in [0x8786_6a7e, 0x8a86_6a7e] {
        refused(&[VARY, word, 0xbf84_0001, SET], "undefined SCC");
    }
}

#[test]
fn wave32_rejects_wave64_mask_operations() {
    for (word, why) in [
        (0x87ea_7e6a, "S_AND_B64"),
        (0x8afe_6a7e, "S_ANDN2_B64"),
        (0x85ea_807e, "S_CSELECT_B64"),
        (0xbe86_2d6a, "S_QUADMASK_B64"),
        (RESTRICT, "S_AND_SAVEEXEC_B64"),
    ] {
        let err = with_width(&[VARY, word], false, None).unwrap_err();
        assert!(err.contains(why), "{why}: {err}");
    }
}

#[test]
fn checked_color_or_disabled() {
    let mut options = Options::graphics(Stage::Pixel, 2, 0x302);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = true;
    options.color_format = 9;
    let mut words = [
        BEFORE.as_slice(),
        &GT,
        &[0xbf86_000a],
        &INSIDE,
        &[0xf800_180f, 0x0404_0404],
        &AFTER[..3],
        &[0xbf81_0000, 0xbefe_0480, 0xf800_1800, 0, 0xbf81_0000],
    ]
    .concat();
    let (module, sites) =
        lower_pixel_checked(&words, &options).unwrap_or_else(|e| panic!("color_or_disabled: {e}"));
    assert_eq!(sites.len(), 3);
    save("color_or_disabled", &module);
    let bypass = [
        BEFORE.as_slice(),
        &GT,
        &[0xbf86_0001, 0xbefe_0480, 0xf800_1800, 0, 0xbf81_0000],
    ]
    .concat();
    let err = lower_pixel_checked(&bypass, &options)
        .unwrap_err()
        .to_string();
    assert!(err.contains("bypasses EXEC clear"), "{err}");
    words[4] = VARY;
    words[5] = 0xbf80_0000;
    let err = lower_pixel_checked(&words, &options)
        .unwrap_err()
        .to_string();
    assert!(err.contains("S_CBRANCH_VCCZ"), "{err}");
}

#[test]
fn done_does_not_license_a_later_vote() {
    let mut options = Options::graphics(Stage::Pixel, 2, 0x302);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = true;
    options.color_format = 9;
    let words = [
        BEFORE.as_slice(),
        &[0xf800_180f, 0x0404_0404, 0x7c22_04f2, 0xbf88_0003],
        &AFTER[..3],
        &[0xbf81_0000],
    ]
    .concat();
    let err = lower_pixel_checked(&words, &options)
        .unwrap_err()
        .to_string();
    assert!(err.contains("S_CBRANCH_EXECZ"), "{err}");
}
