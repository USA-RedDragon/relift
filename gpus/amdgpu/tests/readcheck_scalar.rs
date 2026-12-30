use relift_gpu_amdgpu::lower::{CheckedSite, Options, Stage, lower_pixel_checked};

const LOAD: [u32; 3] = [0xf400_0100, 0xfa00_3ffc, 0xbf8c_c07f];
const END: [u32; 5] = [
    0x8508_80f2,
    0x7e08_0208,
    0xf800_180f,
    0x0404_0404,
    0xbf81_0000,
];

fn compile(words: &[u32], wide: bool) -> Result<Vec<u32>, String> {
    let mut options = Options::graphics(Stage::Pixel, 2, 0x302);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = wide;
    options.color_format = 9;
    let (module, sites) = lower_pixel_checked(words, &options).map_err(|e| e.to_string())?;
    assert_eq!(
        sites,
        [CheckedSite {
            root: 0,
            offset: 0x3ffc,
            words: 1,
        }]
    );
    Ok(module)
}

fn capture(name: &str, words: &[u32], wide: bool) {
    let module = compile(words, wide).unwrap_or_else(|e| panic!("{name}: {e}"));
    if let Some(dir) = std::env::var_os("CHECKED_DRAW_DIR") {
        let path = std::path::PathBuf::from(dir).join(format!("{name}.spv"));
        let bytes = module
            .iter()
            .flat_map(|w| w.to_le_bytes())
            .collect::<Vec<_>>();
        relift_cache::write_if_changed(&path, &bytes).unwrap();
    }
}

fn scalar(name: &str, body: &[u32]) {
    capture(name, &[LOAD.as_slice(), body, &END].concat(), true);
}

#[test]
fn checked_move() {
    scalar("move", &[0xb005_ffff, 0xbe86_0404, 0xbf06_c107]);
}

#[test]
fn checked_shift() {
    scalar(
        "shift",
        &[
            0x8f04_a104,
            0xb005_0000,
            0x8f86_a004,
            0x8508_8007,
            0xbf06_8608,
        ],
    );
}

#[test]
fn checked_logic() {
    scalar(
        "logic",
        &[0x8705_8104, 0x8986_0404, 0x8508_0580, 0xbf06_8108],
    );
}

#[test]
fn checked_field() {
    scalar(
        "field",
        &[
            0x9205_8104,
            0x9286_a005,
            0x9488_ff06,
            0x0004_0020,
            0xbf06_8f08,
        ],
    );
}

#[test]
fn checked_multiply() {
    scalar(
        "multiply",
        &[
            0xbf06_8304,
            0x9306_8404,
            0xb806_fffe,
            0x8508_8006,
            0xbf06_ff08,
            0xffff_ffe8,
        ],
    );
}

#[test]
fn checked_scalar_rejections() {
    for (bad, reason) in [
        (0xbe80_0480, "overwritten root"),
        (0xbe86_0404, "undefined or wave-dependent operand"),
        (0xbe87_0481, "S_MOV_B64"),
        (0xbeea_0481, "S_MOV_B64"),
        (0x8508_8004, "undefined SCC"),
        (0x8706_817e, "S_AND_B32"),
    ] {
        let words = [LOAD.as_slice(), &[bad], &END].concat();
        let err = compile(&words, true).unwrap_err();
        assert!(err.contains(reason), "{reason}: {err}");
    }
    let words = [&LOAD[..2], &[0xbe84_0481, LOAD[2]], &END].concat();
    assert!(compile(&words, true).unwrap_err().contains("pending"));
}
