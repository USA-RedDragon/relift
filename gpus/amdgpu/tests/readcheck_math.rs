use relift_gpu_amdgpu::lower::{CheckedSite, Options, Stage};

const WAIT: u32 = 0xbf8c_c07f;
const FIRST: [u32; 3] = [0xf408_0300, 0xfa00_0000, WAIT];
const LAST: [u32; 7] = [
    0xf400_0207,
    0x1800_0004,
    WAIT,
    0x7e10_0208,
    0xf800_180f,
    0x0808_0808,
    0xbf81_0000,
];
const ARITH: [u32; 5] = [
    0x800e_840e,
    0x820f_800f,
    0x870c_870c,
    0x8f0c_820c,
    0x930c_830c,
];

fn options() -> Options {
    let mut o = Options::graphics(Stage::Pixel, 6, 0x302);
    o.float_mode = 0xc0;
    o.ieee = false;
    o.wave64 = true;
    o.color_format = 9;
    o
}

fn code(body: &[u32]) -> Vec<u32> {
    [FIRST.as_slice(), body, &LAST].concat()
}

#[test]
fn checked_math_chain() {
    let words = code(&ARITH);
    assert!(CheckedSite::lower_roots(&words, &options()).is_err());
    let (module, plan) = CheckedSite::lower_math(&words, &options()).expect("computed address");
    assert_eq!(plan[2], 2);
    let direct = code(&[]);
    let (old, _) = CheckedSite::lower_roots(&direct, &options()).unwrap();
    assert_eq!(CheckedSite::lower_math(&direct, &options()).unwrap().0, old);
    assert_ne!(module, old);
    if let Some(dir) = std::env::var_os("CHECKED_DRAW_DIR") {
        for (name, data) in [
            ("math.spv", module),
            ("math.code", words),
            ("math.table", plan),
        ] {
            let bytes = data
                .into_iter()
                .flat_map(u32::to_le_bytes)
                .collect::<Vec<_>>();
            relift_cache::write_if_changed(&std::path::PathBuf::from(&dir).join(name), &bytes)
                .unwrap();
        }
    }
}

fn reject(body: &[u32], reason: &str) {
    let error = CheckedSite::lower_math(&code(body), &options()).unwrap_err();
    assert!(error.to_string().contains(reason), "{reason}: {error}");
}

#[test]
fn checked_math_near_misses() {
    reject(&[0xbf02_8004, 0x850c_040c], "select");
    reject(&[0x870e_840e, 0x820f_800f], "carry");
    reject(&[0x820f_800f], "unavailable");
    reject(&[0x800e_840e; 33], "depth");
    let mut words = code(&ARITH);
    words[2] = 0xbf80_0000;
    let error = CheckedSite::lower_math(&words, &options()).unwrap_err();
    assert!(error.to_string().contains("LGKM completion"), "{error}");
}

#[test]
fn checked_math_join() {
    let mut arm = [0x800c_8404, 0xbf02_8004, 0xbf85_0001, 0x800c_8404];
    CheckedSite::lower_math(&code(&arm), &options()).expect("equal reaching expressions");
    arm[3] = 0x800c_8804;
    reject(&arm, "join");
}

#[test]
fn checked_math_image() {
    let mut options = options();
    options.user_sgprs = 20;
    options.ps_live_inputs = Some(0x300);
    options.combined_sampler = true;
    let code = [
        0xbe9e_047e,
        0xbefe_0a7e,
        0xf09c_0f08,
        0x0082_0402,
        0xbf8c_0000,
        0xf408_0500,
        0xfa00_0000,
        WAIT,
        0x8016_8416,
        0x8217_8017,
        0xf400_060b,
        0x2800_0004,
        WAIT,
        0xf080_0f08,
        0x0082_0802,
        0xbf8c_0000,
        0xbefe_041e,
        0x7e18_0218,
        0xf800_180f,
        0x0b0c_0a04,
        0xbf81_0000,
    ];
    let pairs = [[(1 << 30) | 8, (1 << 30) | 16]; 2];
    let (_, table) = CheckedSite::lower_image_math(&code, &options, &pairs).unwrap();
    assert_eq!(table[2], 2);
}
