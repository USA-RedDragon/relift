use relift_gpu_amdgpu::lower::{CheckedRead, CheckedSite, Options, Stage, lower_pixel_checked};

const WAIT: u32 = 0xbf8c_c07f;
const END: [u32; 4] = [0x7e10_0208, 0xf800_180f, 0x0808_0808, 0xbf81_0000];
const FIRST: [u32; 3] = [0xf408_0300, 0xfa00_0000, WAIT];
const LAST: [u32; 3] = [0xf400_0207, 0x1800_0004, WAIT];

fn launch(users: u32) -> Options {
    let mut options = Options::graphics(Stage::Pixel, users, 0x302);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = true;
    options.color_format = 9;
    options
}

fn save(name: &str, module: &[u32], reads: &[CheckedRead]) {
    if let Some(dir) = std::env::var_os("CHECKED_ROOT_DIR") {
        let dir = std::path::PathBuf::from(dir);
        let data = reads.iter().flat_map(|r| {
            let (p, w) = r.source.unwrap_or_default();
            let (d, j) = r.delta.unwrap_or_default();
            [
                r.site.root,
                r.site.offset,
                r.site.words,
                p,
                w,
                r.offset_register.unwrap_or(125),
                d,
                j,
            ]
        });
        for (suffix, words) in [("spv", module.to_vec()), ("sites", data.collect())] {
            let bytes = words
                .iter()
                .flat_map(|w| w.to_le_bytes())
                .collect::<Vec<_>>();
            relift_cache::write_if_changed(&dir.join(format!("{name}.{suffix}")), &bytes).unwrap();
        }
    }
}

fn chain(n: u32) -> Vec<u32> {
    let mut code = FIRST.to_vec();
    for _ in 2..n {
        code.extend([0xf408_0307, 0xfa00_0000, WAIT]);
    }
    code.extend(LAST);
    code.extend(END);
    code
}

#[test]
fn prior_pointer_and_delta() {
    for n in [2, 6, 32] {
        let code = chain(n);
        assert!(lower_pixel_checked(&code, &launch(6)).is_err());
        let (module, reads) = CheckedSite::lower_roots(&code, &launch(6)).expect("chain");
        assert_eq!(reads.len(), n as usize);
        assert_eq!(reads[0].source, None);
        for (j, read) in reads.iter().enumerate().skip(1) {
            assert_eq!(read.source, Some((j as u32, 2)));
        }
        let last = reads.last().unwrap();
        assert_eq!(last.offset_register, Some(12));
        assert_eq!(last.delta, Some((n - 1, 0)));
        assert_eq!(last.site.offset, 4);
        save(&format!("chain{n}"), &module, &reads);
    }
    reject(&chain(33), "batch run limit");
}

#[test]
fn launch_pairs_and_skipped_request() {
    for (name, prefix) in [
        ("single", &[][..]),
        ("pairs", &[0xf400_0240, 0xfa00_0000][..]),
        (
            "skip",
            &[0xbf02_8004, 0xbf85_0003, 0xf400_0240, 0xfa00_0000, WAIT][..],
        ),
    ] {
        let code = [prefix, &[0xf400_0201, 0x0800_0004, WAIT], &END].concat();
        let (module, reads) = CheckedSite::lower_roots(&code, &launch(6)).unwrap();
        let last = reads.last().unwrap();
        assert_eq!(last.site.root, 2);
        assert_eq!(last.offset_register, Some(4));
        assert_eq!(last.delta, None);
        if !prefix.is_empty() {
            assert_eq!(reads[0].site.root, 0);
        }
        save(name, &module, &reads);
    }
}

#[test]
fn large_pointer_table() {
    let mut code = Vec::new();
    for _ in 0..12 {
        for j in 0..24 {
            code.extend([0xf400_0800 + (j << 6), 0xfa00_0000 + j * 4]);
        }
        code.push(WAIT);
    }
    code.extend(chain(2));
    let (module, reads) = CheckedSite::lower_roots(&code, &launch(6)).unwrap();
    assert_eq!(reads.last().unwrap().source, Some((289, 2)));
    save("large", &module, &reads);
}

fn reject(code: &[u32], reason: &str) {
    let error = CheckedSite::lower_roots(code, &launch(6)).unwrap_err();
    assert!(error.to_string().contains(reason), "{reason}: {error}");
}

#[test]
fn unproved_sources() {
    let mut code = chain(2);
    code[4] |= 1 << 20;
    reject(&code, "negative immediate");
    reject(&[&LAST[..], &END].concat(), "base unavailable");
    let mut code = chain(2);
    code[2] = 0xbf80_0000;
    reject(&code, "LGKM completion");
    let code = [&FIRST[..], &[0xbe8f_0380], &LAST, &END].concat();
    reject(&code, "base computed or split");
    let code = [&FIRST[..], &[0xbe8c_0380], &LAST, &END].concat();
    reject(&code, "offset computed or split");
    let code = [&[0xbf02_8004, 0xbf85_0003][..], &FIRST, &LAST, &END].concat();
    reject(&code, "base");
}

#[test]
fn image_pointer() {
    let mut options = launch(20);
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
    let (module, reads) = CheckedSite::lower_image_roots(&code, &options, &[], &pairs).unwrap();
    assert_eq!(reads[1].source, Some((1, 2)));
    assert_eq!(reads[1].delta, Some((1, 0)));
    save("image", &module, &reads);
}
