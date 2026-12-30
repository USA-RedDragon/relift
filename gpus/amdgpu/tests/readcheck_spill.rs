use relift_gpu_amdgpu::lower::{CheckedSite, Options, Stage, lower_pixel_checked};

const LGKM: u32 = 0xbf8c_c07f;
const VM: u32 = 0xbf8c_3f70;
const BEFORE: [u32; 3] = [0xf400_0100, 0xfa00_0000, LGKM];
const BETWEEN: [u32; 3] = [0xf400_0140, 0xfa00_0004, LGKM];
const AFTER: [u32; 3] = [0xf400_0180, 0xfa00_0008, LGKM];
const END: [u32; 3] = [0xf800_180f, 0x0b0a_0908, 0xbf81_0000];
const ZERO: u32 = 0xbefc_0380;
const WRITE: u32 = 0xdac0_0000;
const READ: u32 = 0xdac4_0000;

fn compile(words: &[u32], wide: bool) -> Result<(Vec<u32>, Vec<CheckedSite>), String> {
    let mut options = Options::graphics(Stage::Pixel, 2, 0x302);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = wide;
    options.color_format = 9;
    lower_pixel_checked(words, &options).map_err(|e| e.to_string())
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

fn capture(name: &str, words: &[u32], expected: &[(u32, u32)]) {
    for (wide, width) in [(false, 32), (true, 64)] {
        let (module, sites) = compile(words, wide).unwrap_or_else(|err| panic!("{name}: {err}"));
        let sites = sites
            .into_iter()
            .map(|site| {
                assert_eq!(site.root, 0);
                (site.offset, site.words)
            })
            .collect::<Vec<_>>();
        assert_eq!(sites, expected);
        save(&format!("{name}_{width}"), &module);
    }
}

fn slots() -> Vec<u32> {
    [
        BEFORE.as_slice(),
        &[ZERO, 0x7e0a_0204, 0xbf06_8004, 0xbf85_0004],
        &[WRITE, 0x200, LGKM, 0xbf82_0003, WRITE, 0x300, LGKM],
        &[WRITE | 256, 0x500, LGKM, 0x7e0a_0280],
        &BETWEEN,
        &[READ, 0x0800_0000, LGKM, READ | 256, 0x0900_0000, LGKM],
        &AFTER,
        &[0x0610_10f1, 0x7e14_0205, 0x7e16_0206],
        &END,
    ]
    .concat()
}

#[test]
fn checked_addtid() {
    capture("addtid", &slots(), &[(0, 1), (4, 1), (8, 1)]);
}

fn global(op: u32, count: usize) -> Vec<u32> {
    let mut words = [
        BEFORE.as_slice(),
        &[0x7e18_0284, op | 12, 0x0800_000c, VM],
        &BETWEEN,
        &[0x7e18_0200, 0x7e1a_0201, 0xdc30_8020, 0x107d_000c, VM],
        &AFTER,
    ]
    .concat();
    for (n, src) in [0x110, 5, 6].into_iter().enumerate().skip(count - 1) {
        words.push((0x7e12_0200 + ((n as u32) << 17)) | src);
    }
    words.extend(END);
    words
}

#[test]
fn checked_global1() {
    capture(
        "global1",
        &global(0xdc30_8000, 1),
        &[(0, 1), (16, 1), (4, 1), (32, 1), (8, 1)],
    );
}

#[test]
fn checked_global2() {
    capture(
        "global2",
        &global(0xdc34_8000, 2),
        &[(0, 1), (16, 2), (4, 1), (32, 1), (8, 1)],
    );
}

#[test]
fn checked_global3() {
    capture(
        "global3",
        &global(0xdc3c_8000, 3),
        &[(0, 1), (16, 2), (24, 1), (4, 1), (32, 1), (8, 1)],
    );
}

#[test]
fn checked_global4() {
    capture(
        "global4",
        &global(0xdc38_8000, 4),
        &[(0, 1), (16, 4), (4, 1), (32, 1), (8, 1)],
    );
}

fn reject(words: &[u32], why: &str) {
    for wide in [false, true] {
        let err = compile(words, wide).unwrap_err();
        assert!(err.contains(why), "{why}: {err}");
    }
}

#[test]
fn addtid_rejections() {
    for (index, bad, why) in [
        (3, 0xbf80_0000, "undefined M0"),
        (3, 0xbefc_0302, "changing M0"),
        (6, 0xbf85_0007, "undefined slot"),
        (7, WRITE | 512, "undefined slot"),
        (7, WRITE | 1, "controls or range"),
        (7, WRITE | 0xfffc, "controls or range"),
        (8, 0x3000, "undefined or wave-dependent"),
        (9, VM, "needs LGKM drain"),
        (14, WRITE | 4, "cross-lane alias"),
        (21, READ | 512, "undefined slot"),
        (23, VM, "needs LGKM drain"),
    ] {
        let mut code = slots();
        code[index] = bad;
        reject(&code, why);
    }
    let mut code = slots();
    code[14] = WRITE | 128;
    code[24] = READ | 128;
    compile(&code, false).unwrap();
    assert!(
        compile(&code, true)
            .unwrap_err()
            .contains("cross-lane alias")
    );
}

#[test]
fn global_rejections() {
    for (index, bad, why) in [
        (3, 0x7e18_0302, "dynamic index"),
        (3, 0x7e18_0281, "offset range"),
        (4, 0xdc31_800c, "controls or range"),
        (4, 0xdc30_880c, "controls or range"),
        (5, 0x0804_000c, "late or unaligned root"),
        (5, 0x0800_000d, "varying or indirect"),
        (11, 0x7e1a_0204, "split pointer"),
        (13, 0x107d_00ff, "address span"),
        (14, LGKM, "VM completion"),
    ] {
        let mut code = global(0xdc30_8000, 1);
        code[index] = bad;
        reject(&code, why);
    }
    let mut code = global(0xdc30_8000, 1);
    code.splice(3..3, [0xbf06_8004, 0xbf85_0001]);
    reject(&code, "varying or indirect");
    let mut code = global(0xdc30_8000, 1);
    code.insert(3, 0xbe80_0380);
    reject(&code, "overwritten root");
}
