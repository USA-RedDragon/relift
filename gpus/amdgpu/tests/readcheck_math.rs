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
    let mut split = code;
    split[5] = 0xf408_1a00;
    split[10] = 0xf400_0635;
    split[11] = 0xd000_0004;
    for (mov, expected) in [
        (0xbeea_0304, [[0, 4], [1, 3 << 16]]),
        (0xbeeb_0305, [[1, 2 << 16], [0, 5]]),
    ] {
        split[8] = mov;
        split[9] = 0xbf80_0000;
        let (_, table) =
            CheckedSite::lower_image_math(&split, &options, &pairs).expect("split scalar writer");
        assert_eq!(base_rows(&table), expected);
    }
}

const PAIR: [u32; 3] = [0xf404_1a80, 0xfa00_0000, WAIT];
const FOUR: [u32; 3] = [0xf408_1a00, 0xfa00_0000, WAIT];
const LO: [u32; 3] = [0xf400_1a80, 0xfa00_0008, WAIT];
const HI: [u32; 3] = [0xf400_1ac0, 0xfa00_000c, WAIT];
const VIA: [u32; 3] = [0xf400_0235, 0xfa00_0004, WAIT];

fn split(body: &[u32]) -> Vec<u32> {
    [body, &VIA, &LAST[3..]].concat()
}

fn base_rows(table: &[u32]) -> [[u32; 2]; 2] {
    let end = 6 + table[2] as usize * 6;
    let ids = table[end - 3];
    [ids & 65535, ids >> 16].map(|id| {
        let row = end + (id as usize - 1) * 2;
        [table[row], table[row + 1]]
    })
}

#[test]
fn checked_math_partial_load() {
    for (first, replace, expected) in [
        (PAIR, LO, [[1, 1], [1, 1 << 16]]),
        (PAIR, HI, [[1, 0], [1, 1]]),
        (FOUR, HI, [[1, 2 << 16], [1, 1]]),
        (
            FOUR,
            [0xf420_1a80, 0xfa00_0000, WAIT],
            [[1, 1], [1, 3 << 16]],
        ),
    ] {
        let words = split(&[first, replace].concat());
        assert!(CheckedSite::lower_roots(&words, &options()).is_err());
        let (_, table) = CheckedSite::lower_math(&words, &options()).expect("split load");
        assert_eq!(base_rows(&table), expected);
    }
    let words = split(&PAIR);
    let old = CheckedSite::lower_roots(&words, &options()).unwrap().0;
    assert_eq!(CheckedSite::lower_math(&words, &options()).unwrap().0, old);
}

#[test]
fn checked_math_partial_paths() {
    let branch = [0xbf02_8004, 0xbf85_0003];
    let body = [&PAIR[..], &branch, &HI].concat();
    let low_offset = [0xf400_0200, 0xd400_0004, WAIT];
    let stable = [&body[..], &low_offset, &LAST[3..]].concat();
    CheckedSite::lower_math(&stable, &options()).expect("same low on both paths");
    let refuse = |words: &[u32], reason: &str| {
        let error = CheckedSite::lower_math(words, &options()).unwrap_err();
        assert!(error.to_string().contains(reason), "{reason}: {error}");
    };
    refuse(&split(&body), "checked math join");
    refuse(&split(&HI), "checked math unavailable");
    refuse(&split(&[&PAIR[..], &HI[..2]].concat()), "LGKM completion");
    refuse(&split(&[&PAIR[..], &[0x7c02_04f2]].concat()), "wave writer");
    let init = [0xbe8a_0385];
    let latch = [0x808a_810a, 0xbf07_820a, 0xbf85_fff7];
    let looped = |load: [u32; 3]| [&PAIR[..], &init, &load, &HI, &latch, &LAST[3..]].concat();
    refuse(&looped(VIA), "checked math recurrence");
    CheckedSite::lower_math(&looped(low_offset), &options()).expect("loop-invariant low");
}
