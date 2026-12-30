use relift_gpu_amdgpu::lower::{CheckedSite, Options, Stage, lower_pixel_checked};

const LOAD: [u32; 3] = [0xf400_0100, 0xfa00_0000, 0xbf8c_c07f];
const COPY: u32 = 0x7e08_0204;
const FIRST: u32 = 0x7e14_0504;
const FROM_FIRST: u32 = 0x7e0c_020a;
const TAIL: [u32; 7] = [
    0xf400_0200,
    0xfa00_0004,
    0xbf8c_c07f,
    0x7e10_0208,
    0xf800_180f,
    0x0806_0806,
    0xbf81_0000,
];

fn compile(body: &[u32], wide: bool, retire: bool) -> Result<(Vec<u32>, Vec<CheckedSite>), String> {
    let mut options = Options::graphics(Stage::Pixel, 2, 0x302);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = wide;
    options.color_format = 9;
    let mut code = [LOAD.as_slice(), body, &TAIL].concat();
    if retire {
        let branch = 0xbf88_0000 | code.len() as u32;
        code = [
            &[0x7c22_04ff, 1.0f32.to_bits(), branch][..],
            &code,
            &[0xf800_1890, 0, 0xbf81_0000],
        ]
        .concat();
    }
    lower_pixel_checked(&code, &options).map_err(|e| e.to_string())
}

fn capture(name: &str, body: &[u32], wide: bool, retire: bool) {
    let (module, sites) = compile(body, wide, retire).unwrap_or_else(|e| panic!("{name}: {e}"));
    assert_eq!(
        sites,
        [0, 4].map(|offset| CheckedSite {
            root: 0,
            offset,
            words: 1,
        })
    );
    if let Some(dir) = std::env::var_os("CHECKED_DRAW_DIR") {
        let path = std::path::PathBuf::from(dir).join(format!("{name}.spv"));
        let bytes = module
            .iter()
            .flat_map(|w| w.to_le_bytes())
            .collect::<Vec<_>>();
        relift_cache::write_if_changed(&path, &bytes).unwrap();
    }
}

#[test]
fn equal_loaded() {
    capture("loaded", &[COPY, FIRST, FROM_FIRST], true, false);
}

#[test]
fn equal_survivors() {
    capture(
        "survivors",
        &[COPY, 0x7e0a_0304, FIRST + 1, FROM_FIRST],
        false,
        true,
    );
}

#[test]
fn equal_join() {
    let body = [
        COPY,
        0xbf02_8004,
        0xbf84_0001,
        0x7e08_02f2,
        FIRST,
        FROM_FIRST,
    ];
    capture("join", &body, true, false);
}

#[test]
fn equal_select() {
    let body = [
        COPY,
        0x7c09_00f9,
        0x8686_0004,
        0x0208_0880,
        FIRST,
        FROM_FIRST,
    ];
    capture("select", &body, true, false);
}

#[test]
fn equal_literal() {
    capture(
        "literal",
        &[0x7e08_02ff, 0x3f80_0000, FIRST, FROM_FIRST],
        false,
        false,
    );
}

fn refused(body: &[u32], why: &str) {
    let err = compile(&[body, &[FROM_FIRST]].concat(), true, false).unwrap_err();
    assert!(err.contains(why), "{why}: {err}");
}

#[test]
fn one_pixel_differs() {
    let vary = 0x7c02_04f2;
    let restrict = 0xbe86_246a;
    let restore = 0xbefe_0406;
    let prefix = [COPY, vary, restrict, 0x7e08_0280, restore];
    capture(
        "witness",
        &[prefix.as_slice(), &[0x7e0c_0304]].concat(),
        true,
        false,
    );
    refused(
        &[prefix.as_slice(), &[FIRST]].concat(),
        "first lane varying",
    );
    refused(
        &[COPY, vary, restrict, FIRST, restore],
        "first lane reduced",
    );
    refused(&[0x7e14_0502], "first lane varying");
    refused(&[COPY, vary, 0x0208_0880, FIRST], "first lane varying");
    refused(
        &[COPY, 0xbf02_8004, 0xbf84_0001, 0x7e08_0302, FIRST],
        "first lane varying",
    );
}

#[test]
fn refused_origins() {
    refused(&[0xc82a_0602, 0x7e14_050a], "first lane flat");
    refused(
        &[0xe030_0010, 0x1402_0a14, 0x7e14_050a],
        "first lane vector load",
    );
    refused(&[COPY, FIRST, 0xbf85_fffe], "first lane partition");
}

#[test]
fn scalar_effects() {
    refused(&[COPY, 0x7e00_0504], "overwritten root");
    refused(&[COPY, 0x7e04_0504], "first lane destination");
    refused(&[COPY, 0x7ed4_0504], "first lane destination");
    refused(&[COPY, 0xd582_000a, 0x0000_0104], "first lane encoding");
    refused(&[COPY, 0x7e14_0505], "first lane undefined");
    refused(
        &[COPY, 0xf400_0280, 0xfa00_0008, FIRST],
        "first lane pending",
    );
    refused(
        &[COPY, 0xbe86_047e, 0x7e0e_0504, 0xbefe_0406],
        "undefined saved mask",
    );
}
