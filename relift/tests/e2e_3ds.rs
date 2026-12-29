//! End to end for the Nintendo 3DS guest: a 3DSX built at test time from
//! hand-encoded ARM words (no SDK) goes through `relift import`, `relift
//! build` (discovery, lifting, the C emitter, clang and the runtime's 3DS
//! kernel) and runs headless. The program takes the square root of 16 on
//! the VFP (`vcvt`, `vsqrt`, `vcvt` back in the kernel's default FPSCR),
//! writes the digit into a line in its data segment, prints the line with
//! `svcOutputDebugString` and ends with `svcExitProcess`. The test checks
//! the line on the debug output, the exit status and that nothing was left
//! unlifted and that no stop report was written. The image is shorter
//! than an NCCH header, so the import also covers short files. Skipped
//! with a note when clang is not on `PATH`.

mod tiny;

use relift_3ds_formats::synth::{X3dsxSpec, x3dsx};

const LINE: &[u8] = b"relift 3ds e2e: sqrt 16 = ?\n";

fn program() -> Vec<u8> {
    let digit = LINE.iter().position(|&b| b == b'?').expect("a ? to fill") as u32;
    let len = LINE.len() as u32;
    let code = vec![
        0xE3A0_4601,
        0xE384_4A01,
        0xE3A0_0010,
        0xEE00_0A10,
        0xEEB8_0AC0,
        0xEEB1_0AC0,
        0xEEBD_0AC0,
        0xEE10_0A10,
        0xE280_0030,
        0xE5C4_0000 | digit,
        0xE1A0_0004,
        0xE3A0_1000 | len,
        0xEF00_003D,
        0xEF00_0003,
        0xEAFF_FFFE,
    ];
    let mut bytes = LINE.to_vec();
    bytes.resize(LINE.len().next_multiple_of(4), 0);
    let data = bytes
        .chunks(4)
        .map(|w| u32::from_le_bytes(w.try_into().expect("a word")))
        .collect();
    x3dsx(&X3dsxSpec {
        code,
        data,
        ..Default::default()
    })
}

#[test]
fn a_synthetic_3dsx_prints_through_the_kernel_and_exits() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-3ds-debug");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join("sample.3dsx");
    relift_cache::write_if_changed(&image, &program()).expect("the 3DSX is writable");
    let cache = root.join("cache").display().to_string();
    let image = image.display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", &image]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{err}");
    assert!(err.contains("Nintendo 3DS"), "{err}");
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{err}");
    assert!(err.contains(", 0 not lifted"), "{err}");
    let host = root.join("cache/projects/sample/build/host");
    let reports = root.join("reports");
    let out = relift_proc::command(host.join(format!("sample{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--debug-out", "-"])
        .env("RELIFT_REPORT_DIR", &reports)
        .output()
        .expect("the program runs");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let err = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(0), "{stdout}{err}");
    assert_eq!(stdout, "relift 3ds e2e: sqrt 16 = 4\n", "{err}");
    let left = std::fs::read_dir(&reports).map_or(0, Iterator::count);
    assert_eq!(left, 0, "{err}");
}

/// ARM words for the GSP program: each request goes into the command
/// buffer (TLS + 0x80, in r7) word by word and to the session in r6.
#[derive(Default)]
struct Arm(Vec<u32>);

impl Arm {
    fn mov32(&mut self, rd: u32, v: u32) {
        self.0.push(0xE3A0_0000 | rd << 12 | (v & 0xFF));
        for k in 1..4u32 {
            let b = (v >> (8 * k)) & 0xFF;
            if b != 0 {
                self.0
                    .push(0xE380_0000 | rd << 16 | rd << 12 | (16 - 4 * k) << 8 | b);
            }
        }
    }

    fn request(&mut self, session: u32, words: &[u32]) {
        for (i, &w) in words.iter().enumerate() {
            self.mov32(0, w);
            self.0.push(0xE587_0000 | (4 * i as u32));
        }
        self.0.push(0xE1A0_0000 | session);
        self.0.push(0xEF00_0032);
    }
}

const DATA: u32 = 0x0010_1000;

const PRODUCT_CODE: &[u8; 16] = b"CTR-P-TEST\0tail!";
const PRODUCT_ID: u64 = 0x0004_0000_10ab_cd00;
const PRODUCT_DATA: u32 = 0x0010_2000;

fn product_info_cxi() -> Vec<u8> {
    use relift_3ds_formats::synth::{ExHeaderSpec, NcchSpec, ncch};
    let mut a = Arm::default();
    a.mov32(0, PRODUCT_DATA + 8);
    a.mov32(1, 6);
    a.0.push(0xEF00_003D);
    a.0.extend([0xEE1D_4F70, 0xE284_7080]);
    a.mov32(1, PRODUCT_DATA);
    a.0.extend([0xEF00_002D, 0xE1A0_5001]);
    a.request(
        5,
        &[
            0x0005_0100,
            u32::from_le_bytes(*b"fs:U"),
            u32::from_le_bytes(*b"SER\0"),
            7,
            0,
        ],
    );
    a.0.push(0xE597_600C);
    a.mov32(1, 0xFFFF_8001);
    a.0.push(0xEF00_0035);
    a.mov32(0, 0x082e_0040);
    a.0.extend([0xE587_0000, 0xE587_1004, 0xE1A0_0006, 0xEF00_0032]);
    a.0.push(0xE1A0_0007);
    a.mov32(1, 28);
    a.0.extend([0xEF00_003D, 0xEF00_0003, 0xEAFF_FFFE]);
    let mut code: Vec<u8> = a.0.into_iter().flat_map(u32::to_le_bytes).collect();
    let text_len = u32::try_from(code.len()).expect("short fixture code");
    code.resize(0x2000, 0);
    let data = b"srv:\0\0\0\0ready\n";
    code.extend_from_slice(data);
    let mut image = ncch(&NcchSpec {
        exheader: Some(ExHeaderSpec {
            program_id: PRODUCT_ID,
            text: (0x0010_0000, text_len),
            rodata: (0x0010_1000, 4),
            data: (PRODUCT_DATA, data.len() as u32),
            ..Default::default()
        }),
        code,
        ..Default::default()
    });
    image[0x110..0x112].copy_from_slice(b"ZX");
    image[0x118..0x120].copy_from_slice(&PRODUCT_ID.to_le_bytes());
    image[0x150..0x160].copy_from_slice(PRODUCT_CODE);
    image
}

#[test]
fn fs_product_identity_survives_cxi_import_and_guest_dispatch() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-3ds-product-info");
    let project = root.join("metadata");
    std::fs::create_dir_all(&project).expect("project directory");
    let image = root.join("metadata.cxi");
    relift_cache::write_if_changed(&image, &product_info_cxi()).expect("authored CXI");
    let cache = root.join("cache");
    let cache_arg = cache.to_str().expect("cache path");
    let imported = tiny::relift(
        &project,
        &[
            "--cache-dir",
            cache_arg,
            "import",
            image.to_str().expect("image path"),
        ],
    );
    assert!(
        imported.status.success(),
        "{}",
        String::from_utf8_lossy(&imported.stderr)
    );
    let built = tiny::relift(&project, &["--cache-dir", cache_arg, "-j", "4", "build"]);
    assert!(
        built.status.success(),
        "{}",
        String::from_utf8_lossy(&built.stderr)
    );
    let host = cache.join("projects/metadata/build/host");
    let out = relift_proc::command(host.join(format!("metadata{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--debug-out", "-"])
        .env("RELIFT_REPORT_DIR", root.join("reports"))
        .output()
        .expect("the imported CXI runs");
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(out.stdout.starts_with(b"ready\n"), "{err}");
    assert_eq!(out.status.code(), Some(0), "{err}");
    let mut expected = b"ready\n".to_vec();
    expected.extend(0x082e_0180u32.to_le_bytes());
    expected.extend(0u32.to_le_bytes());
    expected.extend_from_slice(PRODUCT_CODE);
    expected.extend_from_slice(b"ZX\x03\0");
    assert_eq!(out.stdout, expected, "{err}");
    let source = std::fs::read_to_string(host.join("c/program.c")).expect("generated program.c");
    assert!(source.contains(".program_id = UINT64_C(0x0004000010abcd00)"));
}

fn launch_model_fixture(
    name: &str,
    image: &[u8],
    extension: &str,
    model: Option<&str>,
) -> (std::path::PathBuf, std::path::PathBuf) {
    let root = tiny::scratch(name);
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("project directory");
    let path = root.join(format!("sample.{extension}"));
    relift_cache::write_if_changed(&path, image).expect("fixture image");
    let cache = root.join("cache");
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            cache.to_str().unwrap(),
            "import",
            path.to_str().unwrap(),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    if let Some(model) = model {
        let manifest = project.join("relift.toml");
        let old = std::fs::read_to_string(&manifest).expect("project manifest");
        assert!(old.contains("[game]\n"));
        let selected = old.replacen("[game]\n", &format!("[game]\nmodel = {model:?}\n"), 1);
        relift_cache::write_if_changed(&manifest, selected.as_bytes()).expect("model selection");
    }
    (project, cache)
}

fn check_launch_model_refusal(
    name: &str,
    image: &[u8],
    extension: &str,
    model: Option<&str>,
    message: &str,
) {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (project, cache) = launch_model_fixture(name, image, extension, model);
    model_build(&project, &cache, false);
    let out = model_run(&cache);
    let err = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(1), "{err}");
    assert!(err.contains(message), "{err}");
    assert!(
        out.stdout.is_empty(),
        "guest code ran before launch refusal"
    );
}

fn model_build(project: &std::path::Path, cache: &std::path::Path, verbose: bool) -> String {
    let mut args = vec!["--cache-dir", cache.to_str().unwrap(), "-j", "4"];
    if verbose {
        args.push("-v");
    }
    args.push("build");
    let out = tiny::relift(project, &args);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    String::from_utf8_lossy(&out.stderr).into_owned()
}

fn model_run(cache: &std::path::Path) -> std::process::Output {
    let host = cache.join("projects/sample/build/host");
    relift_proc::command(host.join(format!("sample{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--debug-out", "-"])
        .output()
        .expect("ordinary generated executable runs")
}

fn model_cxi(platform: u8, icon: Option<Vec<u8>>) -> Vec<u8> {
    use relift_3ds_formats::synth::{ExHeaderSpec, NcchSpec, ncch};
    let mut a = Arm::default();
    a.0.extend([0xEE1D_4F70, 0xE284_7080]);
    a.mov32(1, PRODUCT_DATA);
    a.0.extend([0xEF00_002D, 0xE1A0_5001]);
    a.mov32(8, PRODUCT_DATA + 8);
    for (i, (name, cmd)) in [(*b"APT:U\0\0\0", 0x0102_0000), (*b"ptm:sysm", 0x040a_0000)]
        .into_iter()
        .enumerate()
    {
        let lo = u32::from_le_bytes(name[..4].try_into().unwrap());
        let hi = u32::from_le_bytes(name[4..].try_into().unwrap());
        let len = if i == 0 { 5 } else { 8 };
        a.request(5, &[0x0005_0100, lo, hi, len, 0]);
        a.0.push(0xE597_600C);
        a.request(6, &[cmd, u32::MAX, u32::MAX]);
        for j in 0..3u32 {
            a.0.push(0xE597_1000 | (4 * j));
            a.0.push(0xE588_1000 | (12 * i as u32 + 4 * j));
        }
    }
    a.0.extend([
        0xE1A0_0008,
        0xE3A0_1018,
        0xEF00_003D,
        0xEF00_0003,
        0xEAFF_FFFE,
    ]);
    let mut code: Vec<u8> = a.0.into_iter().flat_map(u32::to_le_bytes).collect();
    let text_len = u32::try_from(code.len()).expect("short fixture code");
    code.resize(0x2000, 0);
    code.extend_from_slice(b"srv:\0\0\0\0");
    code.resize(0x2020, 0);
    let mut image = ncch(&NcchSpec {
        exheader: Some(ExHeaderSpec {
            text: (0x0010_0000, text_len),
            rodata: (0x0010_1000, 4),
            data: (PRODUCT_DATA, 32),
            services: vec!["APT:U".into(), "ptm:sysm".into()],
            kernel: vec![0xFF00_2101],
            flag2: 1,
            ..Default::default()
        }),
        code,
        extra: icon
            .into_iter()
            .map(|bytes| ("icon".into(), bytes))
            .collect(),
        romfs: Vec::new(),
        ..Default::default()
    });
    image[0x18c] = platform;
    image[0x40c] = 3;
    image
}

fn model_icon(flags: u32) -> Vec<u8> {
    use relift_3ds_formats::synth::{SmdhSpec, smdh};
    smdh(&SmdhSpec {
        flags,
        ..Default::default()
    })
}

fn check_model_old(cache: &std::path::Path) {
    let out = model_run(cache);
    let err = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(0), "{err}");
    let want: Vec<u8> = [0x0102_0080u32, 0, 0, 0x040a_0080, 0, 0]
        .into_iter()
        .flat_map(u32::to_le_bytes)
        .collect();
    assert_eq!(out.stdout, want, "{err}");
}

#[test]
fn launch_model_explicit_new_does_not_boot_old_runtime() {
    let (project, cache) = launch_model_fixture(
        "e2e-3ds-model-explicit-new",
        &program(),
        "3dsx",
        Some("new"),
    );
    check_unsupported_new_layout(&project, &cache, "3dsx", "absent");
}

#[test]
fn launch_model_explicit_new_refuses_an_unsupported_cxi_memory_mode() {
    let mut image = model_cxi(1, Some(model_icon(1)));
    image[0x40d] = 3;
    let (project, cache) = launch_model_fixture(
        "e2e-3ds-model-unsupported-layout",
        &image,
        "cxi",
        Some("new"),
    );
    check_unsupported_new_layout(&project, &cache, "cxi", "3");
}

fn check_unsupported_new_layout(
    project: &std::path::Path,
    cache: &std::path::Path,
    kind: &str,
    mode: &str,
) {
    model_build(project, cache, false);
    let exe = cache.join(format!(
        "projects/sample/build/host/sample{}",
        std::env::consts::EXE_SUFFIX
    ));
    let message =
        "This title uses a New Nintendo 3DS memory layout that relift doesn't support yet.";
    let detail = format!("New memory layout: input {kind}, mode {mode}");
    for level in ["info", "debug"] {
        let out = relift_proc::command(&exe)
            .args(["--headless", "--debug-out", "-"])
            .env("RELIFT_LOG", level)
            .output()
            .expect("launch refusal runs");
        let err = String::from_utf8_lossy(&out.stderr);
        assert_eq!(out.status.code(), Some(1), "{err}");
        assert!(out.stdout.is_empty(), "guest unexpectedly started: {err}");
        assert_eq!(err.matches(message).count(), 1, "{err}");
        assert_eq!(
            err.matches(&detail).count(),
            usize::from(level == "debug"),
            "{err}"
        );
    }
}

fn new_model_cxi(exclusive: bool, dev1: bool) -> Vec<u8> {
    use relift_3ds_formats::synth::{ExHeaderSpec, NcchSpec, ncch};
    fn service(a: &mut Arm, name: [u8; 8], len: u32, rd: u32) {
        let lo = u32::from_le_bytes(name[..4].try_into().unwrap());
        let hi = u32::from_le_bytes(name[4..].try_into().unwrap());
        a.request(5, &[0x0005_0100, lo, hi, len, 0]);
        a.0.push(0xE597_000C | rd << 12);
    }
    fn report(a: &mut Arm, word: &mut u32, rd: u32) {
        a.0.push(0xE588_0000 | (rd << 12) | (*word * 4));
        *word += 1;
    }
    fn reply(a: &mut Arm, word: &mut u32, handle: u32, request: &[u32], count: u32) {
        a.request(handle, request);
        for i in 0..count {
            a.0.push(0xE597_0000 | (i * 4));
            report(a, word, 0);
        }
    }
    fn linear(a: &mut Arm, word: &mut u32, at: u32, size: u32) {
        a.mov32(0, 0x0001_0003);
        a.mov32(1, at);
        a.mov32(2, 0);
        a.mov32(3, size);
        a.mov32(4, 3);
        a.0.push(0xEF00_0001);
        report(a, word, 0);
        report(a, word, 1);
    }
    let mut a = Arm::default();
    let mut word = 0;
    a.0.extend([0xEE1D_4F70, 0xE284_7080]);
    a.mov32(1, PRODUCT_DATA);
    a.0.extend([0xEF00_002D, 0xE1A0_5001]);
    a.mov32(8, PRODUCT_DATA + 8);
    service(&mut a, *b"APT:U\0\0\0", 5, 9);
    service(&mut a, *b"ptm:sysm", 8, 10);
    reply(&mut a, &mut word, 9, &[0x0101_0000], 3);
    reply(&mut a, &mut word, 9, &[0x0102_0000], 3);
    reply(&mut a, &mut word, 10, &[0x040a_0000], 3);
    reply(&mut a, &mut word, 9, &[0x0103_0000], 3);
    reply(&mut a, &mut word, 10, &[0x0818_0040, 2], 2);
    reply(&mut a, &mut word, 9, &[0x0103_0000], 3);
    reply(&mut a, &mut word, 10, &[0x0818_0040, 0xfd], 2);
    reply(&mut a, &mut word, 9, &[0x0103_0000], 3);
    a.mov32(6, 0x1ff8_0000);
    for offset in [0x30, 0x40, 0x44, 0x48] {
        a.0.push(0xE596_0000 | offset);
        report(&mut a, &mut word, 0);
    }
    a.mov32(1, 0xffff_8001);
    a.mov32(2, 20);
    a.0.push(0xEF00_002B);
    for r in 0..=2 {
        report(&mut a, &mut word, r);
    }
    linear(&mut a, &mut word, 0, 0x1000);
    let app_end = if dev1 { 0x3b20_0000 } else { 0x37c0_0000 };
    linear(&mut a, &mut word, app_end - 0x1000, 0x1000);
    a.mov32(2, app_end - 4);
    a.mov32(0, 0x1243_abcd);
    a.0.extend([0xE582_0000, 0xE592_0000]);
    report(&mut a, &mut word, 0);
    linear(&mut a, &mut word, app_end, 0x1000);
    if dev1 {
        reply(&mut a, &mut word, 9, &[0x0104_0000], 3);
        a.mov32(1, 0xffff_8001);
        a.0.push(0xEF00_0038);
        a.mov32(2, PRODUCT_DATA + 0xF0);
        a.mov32(0, 1);
        a.0.push(0xE582_0000);
        a.mov32(0, PRODUCT_DATA + 0xF8);
        a.mov32(3, 1);
        a.0.push(0xEF00_0039);
        report(&mut a, &mut word, 0);
        a.mov32(2, PRODUCT_DATA + 0xF8);
        for offset in [0, 4] {
            a.0.push(0xE592_0000 | offset);
            report(&mut a, &mut word, 0);
        }
    }

    service(&mut a, *b"hid:USER", 8, 6);
    reply(&mut a, &mut word, 6, &[0x000a_0000], 2);
    service(&mut a, *b"ir:rst\0\0", 6, 6);
    a.request(6, &[0x0001_0000]);
    a.0.extend([0xE597_000C, 0xE597_9010]);
    a.mov32(11, 0x1000_0000);
    a.0.push(0xE1A0_100B);
    a.mov32(2, 1);
    a.mov32(3, 0x1000_0000);
    a.0.push(0xEF00_001F);
    report(&mut a, &mut word, 0);
    reply(&mut a, &mut word, 6, &[0x0002_0080, 10, 0], 2);
    a.mov32(0, 150_000_000);
    a.mov32(1, 0);
    a.0.push(0xEF00_000A);
    a.0.push(0xE1A0_0009);
    a.mov32(2, 2_000_000_000);
    a.mov32(3, 0);
    a.0.push(0xEF00_0024);
    report(&mut a, &mut word, 0);
    a.0.extend([0xE59B_1010, 0xE08B_1201, 0xE591_0018]);
    report(&mut a, &mut word, 0);
    a.0.push(0xE591_0024);
    report(&mut a, &mut word, 0);
    service(&mut a, *b"gsp::Gpu", 8, 6);
    a.0.push(0xEE1D_4F70);
    a.mov32(0, 4 << 14 | 2);
    a.mov32(1, PRODUCT_DATA + 0xF0);
    a.0.extend([0xE584_0180, 0xE584_1184]);
    reply(&mut a, &mut word, 6, &[0x0004_0080, 0x40_0000, 4], 2);
    a.mov32(2, PRODUCT_DATA + 0xF0);
    a.0.extend([0xE592_0000, 0xE200_0004]);
    report(&mut a, &mut word, 0);
    a.0.push(0xE1A0_0008);
    a.mov32(1, word * 4);
    a.0.extend([0xEF00_003D, 0xEF00_0003, 0xEAFF_FFFE]);
    let mut code: Vec<u8> = a.0.into_iter().flat_map(u32::to_le_bytes).collect();
    let text_len = u32::try_from(code.len()).unwrap();
    assert!(text_len <= 0x1000);
    code.resize(0x2000, 0);
    code.extend_from_slice(b"srv:\0\0\0\0");
    code.resize(0x2100, 0);
    let mut image = ncch(&NcchSpec {
        exheader: Some(ExHeaderSpec {
            text: (0x0010_0000, text_len),
            rodata: (0x0010_1000, 4),
            data: (PRODUCT_DATA, 0x100),
            services: vec![
                "APT:U".into(),
                "ptm:sysm".into(),
                "hid:USER".into(),
                "ir:rst".into(),
                "gsp::Gpu".into(),
            ],
            flag2: if dev1 { 2 } else { 1 },
            ..Default::default()
        }),
        code,
        extra: vec![(
            "icon".into(),
            model_icon(if exclusive { 0x1001 } else { 1 }),
        )],
        romfs: Vec::new(),
        ..Default::default()
    });
    image[0x18c] = 2;
    image[0x40c] = 3;
    image
}

fn check_new_launch(name: &str, exclusive: bool, model: Option<&str>, dev1: bool) {
    let (project, cache) =
        launch_model_fixture(name, &new_model_cxi(exclusive, dev1), "cxi", model);
    model_build(&project, &cache, false);
    let host = cache.join("projects/sample/build/host");
    let out = relift_proc::command(host.join(format!("sample{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--debug-out", "-"])
        .env(
            "RELIFT_INPUT_SCRIPT",
            "1+600:p1.zl,1+600:p1.a,1+600:p1.cstick_x=1,1+600:p1.cstick_y=-1",
        )
        .output()
        .expect("ordinary generated New Prod runner");
    let err = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(0), "{err}");
    let (words, tail) = out.stdout.as_chunks::<4>();
    assert!(tail.is_empty(), "{err}");
    let words: Vec<_> = words.iter().copied().map(u32::from_le_bytes).collect();
    let mut expected = vec![
        0x0101_0080,
        0,
        1,
        0x0102_0080,
        0,
        1,
        0x040a_0080,
        0,
        1,
        0x0103_0080,
        0,
        4,
        0x0818_0040,
        0,
        0x0103_0080,
        0,
        3,
        0x0818_0040,
        0,
        0x0103_0080,
        0,
        4,
        6,
        0x07c0_0000,
        0x0640_0000,
        0x0200_0000,
        0,
        0xf000_0000,
        0,
        0,
        0x3000_0000,
        0,
        0x37bf_f000,
        0x1243_abcd,
        0xe0e0_1bf5,
        0,
        0x000a_0047,
        0,
        0,
        0x0002_0040,
        0,
        0,
        0x0900_4000,
        0xff64_009c,
        0x0004_0042,
        0,
        4,
    ];
    if dev1 {
        expected[22..25].copy_from_slice(&[7, 0x0b20_0000, 0x02e0_0000]);
        expected[32] = 0x3b1f_f000;
        drop(expected.splice(36..36, [0x0104_0080, 0, 0, 0, 0x0b20_0000, 0]));
    }
    assert_eq!(words, expected, "{err}");
}

#[test]
fn launch_model_smdh_exclusive_boots_new_prod_by_default() {
    check_new_launch("e2e-3ds-model-smdh-new-prod", true, None, false);
}

#[test]
fn launch_model_explicit_new_boots_a_dual_compatible_prod_title() {
    check_new_launch("e2e-3ds-model-explicit-new-prod", false, Some("new"), false);
}

#[test]
fn launch_model_dev1_uses_the_extended_application_region() {
    check_new_launch("e2e-3ds-model-new-dev1", true, None, true);
}

#[test]
fn launch_model_explicit_old_refuses_smdh_exclusive_content() {
    check_launch_model_refusal(
        "e2e-3ds-model-old-smdh-exclusive",
        &model_cxi(1, Some(model_icon(0x1001))),
        "cxi",
        Some("old"),
        "This title requires a New Nintendo 3DS and cannot run with model = \"old\".",
    );
}

#[test]
fn launch_model_snake_without_exclusivity_reports_old() {
    let (project, cache) = launch_model_fixture(
        "e2e-3ds-model-snake-label",
        &model_cxi(2, Some(model_icon(1))),
        "cxi",
        None,
    );
    let notice = "This program is labeled for New Nintendo 3DS and may not run correctly.";
    let field = "NCCH content platform 2 (flags[4] at offset 0x18C)";
    let out = model_build(&project, &cache, false);
    check_model_old(&cache);
    assert_eq!(out.matches(notice).count(), 1, "{out}");
    assert!(!out.contains(field), "{out}");
    let out = model_build(&project, &cache, true);
    assert_eq!(out.matches(notice).count(), 1, "{out}");
    assert_eq!(out.matches(field).count(), 1, "{out}");
}

#[test]
fn launch_model_optional_new_exheader_settings_report_old() {
    let image = model_cxi(1, Some(model_icon(1)));
    let content = relift_3ds_formats::Ncch::parse(&image).unwrap();
    let exheader = content.exheader().unwrap().unwrap();
    assert_eq!(content.header().flags.platform(), 1);
    assert!(exheader.access.local.cpu_804mhz());
    assert!(exheader.access.local.l2_cache());
    assert_eq!(exheader.access.local.flag2 & 15, 1);
    assert!(exheader.access.kernel.flags().unwrap().core2());
    let (project, cache) = launch_model_fixture("e2e-3ds-model-optional-new", &image, "cxi", None);
    let out = model_build(&project, &cache, false);
    assert!(!out.contains("labeled for New Nintendo 3DS"), "{out}");
    check_model_old(&cache);
}

#[test]
fn launch_model_without_smdh_reports_old() {
    let (project, cache) =
        launch_model_fixture("e2e-3ds-model-no-smdh", &model_cxi(1, None), "cxi", None);
    model_build(&project, &cache, false);
    check_model_old(&cache);
}

#[test]
fn launch_model_damaged_smdh_does_not_imply_exclusivity() {
    let mut icon = model_icon(0x1001);
    icon[0] = b'!';
    let (project, cache) = launch_model_fixture(
        "e2e-3ds-model-damaged-smdh",
        &model_cxi(1, Some(icon)),
        "cxi",
        None,
    );
    model_build(&project, &cache, false);
    check_model_old(&cache);
}

fn old_memory_accounting_program() -> Vec<u8> {
    fn record(a: &mut Arm, registers: &[u32]) {
        a.0.extend(registers.iter().map(|reg| 0xE488_0004 | (reg << 12)));
    }
    fn committed(a: &mut Arm) {
        a.mov32(1, 0);
        a.mov32(2, 0);
        a.0.push(0xEF00_002A);
        record(a, &[0, 1, 2]);
    }

    let mut a = Arm::default();
    a.mov32(8, DATA);
    a.mov32(4, 0x1FF8_0000);
    for offset in [0x30, 0x40, 0x44, 0x48] {
        a.0.push(0xE594_0000 | offset);
        record(&mut a, &[0]);
    }
    a.mov32(1, 0xFFFF_8001);
    a.0.push(0xEF00_0038);
    record(&mut a, &[0]);
    a.0.push(0xE1A0_0008);
    a.mov32(2, DATA + 0xFC);
    a.mov32(3, 1);
    a.0.extend([0xEF00_0039, 0xE288_8008]);
    record(&mut a, &[0]);

    a.mov32(1, 0xFFFF_8001);
    a.mov32(2, 20);
    a.0.push(0xEF00_002B);
    record(&mut a, &[0, 1, 2]);
    committed(&mut a);

    a.mov32(0, 0x10003);
    a.mov32(1, 0);
    a.mov32(2, 0);
    a.mov32(3, 0x1000);
    a.mov32(4, 3);
    a.0.extend([0xEF00_0001, 0xE1A0_A001]);
    record(&mut a, &[0, 1]);
    a.mov32(7, 0x1234_5678);
    a.mov32(6, 0);
    a.0.extend([0xE350_0000, 0x058A_7000, 0x059A_6000]);
    record(&mut a, &[6]);
    committed(&mut a);

    a.mov32(0, 1);
    a.0.push(0xE1A0_100A);
    a.mov32(2, 0);
    a.mov32(3, 0x1000);
    a.mov32(4, 0);
    a.0.push(0xEF00_0001);
    record(&mut a, &[0]);
    committed(&mut a);
    a.mov32(0, DATA);
    a.mov32(1, 24 * 4);
    a.0.extend([0xEF00_003D, 0xEF00_0003, 0xEAFF_FFFE]);
    let mut data = vec![0; 64];
    data[63] = 1;
    x3dsx(&X3dsxSpec {
        code: a.0,
        data,
        ..Default::default()
    })
}

#[test]
fn old_memory_accounting_and_linear_addresses_are_consistent() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (project, cache) = launch_model_fixture(
        "e2e-3ds-old-memory-accounting",
        &old_memory_accounting_program(),
        "3dsx",
        None,
    );
    model_build(&project, &cache, false);
    let out = model_run(&cache);
    let err = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(0), "{err}");
    assert_eq!(out.stdout.len(), 24 * 4, "{err}");
    let words: Vec<_> = out
        .stdout
        .as_chunks::<4>()
        .0
        .iter()
        .copied()
        .map(u32::from_le_bytes)
        .collect();
    assert_eq!(words[0], 0, "Old APPMEMTYPE");
    assert_eq!(words[1], 0x0400_0000, "Old APPMEMALLOC");
    assert_eq!(
        &words[2..4],
        &[0x02C0_0000, 0x0140_0000],
        "Old system and base memory"
    );
    assert_eq!(&words[4..8], &[0, 0x0400_0000, 0, 0], "Old COMMIT limit");
    assert_eq!(
        &words[8..11],
        &[0, 0x0C00_0000, 0],
        "Old LINEAR address offset"
    );
    assert_eq!(
        &words[14..17],
        &[0, 0x1400_0000, 0x1234_5678],
        "Old LINEAR allocation and data"
    );
    assert_eq!(
        [
            words[11], words[13], words[17], words[19], words[20], words[21], words[23]
        ],
        [0; 7],
        "accounting and free results"
    );
    let before = words[12];
    assert!(before > 0, "program image and stack are committed");
    assert_eq!(words[18], before + 0x1000, "commit grows by one page");
    assert_eq!(words[22], before, "free restores initial committed size");
}

fn thread_info_program() -> Vec<u8> {
    let mut a = Arm::default();
    a.mov32(6, 0);
    for (handle, selector, want) in [
        (0xFFFF_8000, 0, 0xD8E0_07ED),
        (0xFFFF_8000, u32::MAX, 0xD8E0_07ED),
        (0xFFFF_8001, 0, 0xD8E0_07F7),
        (0, u32::MAX, 0xD8E0_07F7),
    ] {
        a.mov32(1, handle);
        a.mov32(2, selector);
        a.0.push(0xEF00_002C);
        a.mov32(5, want);
        a.0.extend([0xE020_0005, 0xE186_6000]);
    }
    kernel_probe_result(&mut a, DATA);
    x3dsx(&X3dsxSpec {
        code: a.0,
        data: vec![u32::from_le_bytes(*b"?\n\0\0")],
        ..Default::default()
    })
}

fn thread_core_program() -> Vec<u8> {
    let mut a = Arm::default();
    a.mov32(4, DATA);
    a.0.push(0xE1A0_0004);
    a.mov32(1, 0xFFFF_8000);
    a.mov32(2, 2);
    a.0.extend([0xEF00_000D, 0xE1A0_6000, 0xE594_0000]);
    a.mov32(5, 0xA5A5_0001);
    a.0.extend([0xE020_0005, 0xE186_6000]);
    a.mov32(1, 0xFFFF_8000);
    a.0.extend([0xEF00_000F, 0xE186_6000, 0xE186_6001]);
    kernel_probe_result(&mut a, DATA + 4);
    x3dsx(&X3dsxSpec {
        code: a.0,
        data: vec![0xA5A5_A5A5, u32::from_le_bytes(*b"?\n\0\0")],
        ..Default::default()
    })
}

fn abandoned_mutex_program() -> Vec<u8> {
    let mut a = Arm(vec![0xE350_0000, 0x1A00_0000]);
    a.mov32(1, 0);
    a.0.extend([0xEF00_0013, 0xE1A0_6000, 0xE1A0_8001]);
    a.mov32(0, 0x38);
    a.mov32(1, 0x0010_0000);
    a.0.push(0xE1A0_2008);
    a.mov32(3, 0x0FFF_F000);
    a.mov32(4, 0);
    a.0.extend([0xEF00_0008, 0xE186_6000, 0xE1A0_0001]);
    a.mov32(2, 2_000_000_000);
    a.mov32(3, 0);
    a.0.extend([0xEF00_0024, 0xE186_6000, 0xE1A0_0008]);
    a.mov32(2, 0);
    a.0.extend([0xEF00_0024, 0xE186_6000]);
    a.mov32(4, DATA);
    a.0.extend([0xE594_0004, 0xE186_6000]);
    kernel_probe_result(&mut a, DATA);
    let worker_offset = a.0.len() as u32 - 3;
    a.0[1] |= worker_offset;
    a.0.push(0xE1A0_8000);
    a.mov32(6, 0);
    for _ in 0..2 {
        a.0.push(0xE1A0_0008);
        a.mov32(2, 0);
        a.mov32(3, 0);
        a.0.extend([0xEF00_0024, 0xE186_6000]);
    }
    a.mov32(4, DATA);
    a.0.extend([0xE584_6004, 0xEF00_0009, 0xEAFF_FFFE]);
    x3dsx(&X3dsxSpec {
        code: a.0,
        data: vec![u32::from_le_bytes(*b"?\n\0\0"), u32::MAX],
        ..Default::default()
    })
}

fn native_firmware_stub_program() -> Vec<u8> {
    let mut a = Arm::default();
    a.mov32(6, 0);
    a.mov32(4, DATA);
    a.mov32(5, 0xF8C0_07F4);
    for n in [
        0x0E, 0x10, 0x26, 0x2E, 0x2F, 0x30, 0x31, 0x3B, 0x4B, 0x4C, 0x4D, 0x4E, 0x74,
    ] {
        a.0.push(0xE1A0_0004);
        a.mov32(1, 0xFFFF_8000);
        a.mov32(2, 2);
        a.0.extend([0xEF00_0000 | n, 0xE020_0005, 0xE186_6000]);
    }
    a.0.push(0xE594_0000);
    a.mov32(5, 0xA5A5_A5A5);
    a.0.extend([0xE020_0005, 0xE186_6000]);
    kernel_probe_result(&mut a, DATA + 4);
    x3dsx(&X3dsxSpec {
        code: a.0,
        data: vec![0xA5A5_A5A5, u32::from_le_bytes(*b"?\n\0\0")],
        ..Default::default()
    })
}

fn process_handle_program() -> Vec<u8> {
    let mut a = Arm::default();
    a.mov32(1, 0xFFFF_8001);
    a.0.extend([0xEF00_0035, 0xE1A0_6000, 0xEF00_0033, 0xE186_6000]);
    a.0.push(0xE1A0_8001);
    a.mov32(1, 0xFFFF_8000);
    a.0.extend([0xEF00_0037, 0xE186_6000, 0xE1A0_9001]);
    a.0.extend([0xE1A0_2001, 0xE1A0_1008, 0xEF00_0034, 0xE186_6000]);
    a.0.extend([0xEF00_0037, 0xE186_6000, 0xE021_1009, 0xE186_6001]);
    a.0.push(0xE1A0_2008);
    a.mov32(3, 0x0010_0034);
    a.0.extend([0xEF00_007D, 0xE186_6000]);
    for (reg, want) in [(1, 0x0010_0000), (2, 0x1000), (3, 5), (4, 4), (5, 0)] {
        a.mov32(7, want);
        a.0.extend([0xE020_0007 | reg << 16, 0xE186_6000]);
    }
    kernel_probe_result(&mut a, DATA);
    x3dsx(&X3dsxSpec {
        code: a.0,
        data: vec![u32::from_le_bytes(*b"?\n\0\0")],
        ..Default::default()
    })
}

fn check_process_info(a: &mut Arm, selector: u32, result: u32, value: u32) {
    a.mov32(1, 0xFFFF_8001);
    a.mov32(2, selector);
    a.0.push(0xEF00_002B);
    a.mov32(5, result);
    a.0.extend([0xE020_0005, 0xE186_6000]);
    if result == 0 {
        a.mov32(5, value);
        a.0.extend([0xE021_1005, 0xE186_6001, 0xE186_6002]);
    }
}

fn process_info_program() -> Vec<u8> {
    let mut a = Arm::default();
    a.mov32(6, 0);
    a.mov32(1, 0xFFFF_8000);
    a.0.extend([0xEF00_0027, 0xE186_6000, 0xE1A0_8001]);
    check_process_info(&mut a, 4, 0, 1);
    a.0.extend([0xE1A0_0008, 0xEF00_0023, 0xE186_6000]);
    for (selector, value) in [(4, 0), (5, 1), (6, 0), (7, 1), (8, 0), (19, 0x100)] {
        check_process_info(&mut a, selector, 0, value);
    }
    check_process_info(&mut a, 9, 0xD8E0_07ED, 0);
    kernel_probe_result(&mut a, DATA);
    x3dsx(&X3dsxSpec {
        code: a.0,
        data: vec![u32::from_le_bytes(*b"?\n\0\0")],
        ..Default::default()
    })
}

fn process_protect_program() -> Vec<u8> {
    let mut a = Arm::default();
    a.mov32(1, 0xFFFF_8001);
    a.0.extend([0xEF00_0027, 0xE1A0_6000, 0xE1A0_8001]);
    a.mov32(9, 0x0800_0000);
    a.mov32(0, 3);
    a.0.push(0xE1A0_1009);
    a.mov32(2, 0);
    a.mov32(3, 0x1000);
    a.mov32(4, 3);
    a.0.extend([0xEF00_0001, 0xE186_6000]);
    a.mov32(7, 0x1234_5678);
    a.0.push(0xE589_7000);
    for perm in [1, 3] {
        a.0.extend([0xE1A0_0008, 0xE1A0_1009]);
        a.mov32(2, 0);
        a.mov32(3, 0x1000);
        a.mov32(4, 6);
        a.mov32(5, perm);
        a.0.extend([0xEF00_0070, 0xE186_6000]);
        a.0.extend([0xE1A0_2009, 0xEF00_0002, 0xE186_6000]);
        a.mov32(5, perm);
        a.0.extend([0xE023_3005, 0xE186_6003]);
        a.0.extend([0xE599_0000, 0xE020_0007, 0xE186_6000]);
    }
    kernel_probe_result(&mut a, DATA);
    x3dsx(&X3dsxSpec {
        code: a.0,
        data: vec![u32::from_le_bytes(*b"?\n\0\0")],
        ..Default::default()
    })
}

fn guest_session_program(port: bool) -> Vec<u8> {
    let mut a = Arm(vec![0xE350_0000, 0x1A00_0000]);
    if port {
        a.mov32(2, DATA + 8);
        a.mov32(3, 1);
        a.0.extend([0xEF00_0047, 0xE1A0_6000, 0xE1A0_9001]);
        a.mov32(1, DATA + 8);
        a.0.extend([0xEF00_002D, 0xE186_6000, 0xE1A0_8001]);
        a.0.extend([0xE1A0_1009, 0xEF00_004A, 0xE186_6000, 0xE1A0_2001]);
    } else {
        a.0.extend([0xEF00_0049, 0xE1A0_6000, 0xE1A0_8002, 0xE1A0_2001]);
    }
    a.mov32(0, 0x28);
    a.mov32(1, 0x0010_0000);
    a.mov32(3, 0x0FFF_F000);
    a.mov32(4, 0);
    a.0.extend([0xEF00_0008, 0xE186_6000, 0xEE1D_7F70, 0xE287_7080]);
    a.request(8, &[0x0001_0040, 0x1020_3040]);
    a.0.extend([0xE186_6000, 0xE597_0004]);
    a.mov32(5, 0x4030_2010);
    a.0.extend([0xE020_0005, 0xE186_6000, 0xE1A0_0008, 0xEF00_0032]);
    a.mov32(5, 0xC920_181A);
    a.0.extend([0xE020_0005, 0xE186_6000]);
    kernel_probe_result(&mut a, DATA);
    let worker_offset = a.0.len() as u32 - 3;
    a.0[1] |= worker_offset;
    a.0.extend([0xE1A0_8000, 0xEE1D_7F70, 0xE287_7080]);
    a.mov32(6, DATA + 4);
    a.0.extend([0xE586_8000, 0xE1A0_1006]);
    a.mov32(2, 1);
    a.mov32(3, 0);
    a.0.extend([0xEF00_004F, 0xE180_5001, 0xE597_0004]);
    a.mov32(4, 0x1020_3040);
    a.0.extend([0xE020_0004, 0xE185_5000]);
    a.mov32(4, 0x4030_2010);
    a.0.extend([0xE024_4005, 0xE587_4004, 0xE1A0_1006]);
    a.mov32(2, 0);
    a.0.extend([0xE1A0_3008, 0xEF00_004F, 0xE1A0_0008, 0xEF00_0023]);
    a.0.extend([0xEF00_0009, 0xEAFF_FFFE]);
    x3dsx(&X3dsxSpec {
        code: a.0,
        data: vec![
            u32::from_le_bytes(*b"?\n\0\0"),
            0,
            u32::from_le_bytes(*b"rl:t"),
            u32::from_le_bytes(*b"est\0"),
        ],
        ..Default::default()
    })
}

fn process_alias_program() -> Vec<u8> {
    let mut a = Arm::default();
    a.mov32(1, 0xFFFF_8001);
    a.0.extend([0xEF00_0027, 0xE1A0_6000, 0xE1A0_8001]);
    a.mov32(9, 0x0800_0000);
    a.mov32(10, 0x1000_0000);
    a.mov32(0, 3);
    a.0.push(0xE1A0_1009);
    a.mov32(2, 0);
    a.mov32(3, 0x10000);
    a.mov32(4, 3);
    a.0.extend([0xEF00_0001, 0xE186_6000]);
    a.mov32(7, 0x1234_5678);
    a.0.push(0xE589_7000);
    for (op, perm) in [(4, 3), (5, 0)] {
        a.0.extend([0xE1A0_0008, 0xE1A0_100A, 0xE1A0_2009]);
        a.mov32(3, 0x10000);
        a.mov32(4, op);
        a.mov32(5, perm);
        a.0.extend([0xEF00_0070, 0xE186_6000]);
        if op == 4 {
            a.0.extend([0xE59A_0000, 0xE020_0007, 0xE186_6000]);
            a.mov32(7, 0x89AB_CDEF);
            a.0.push(0xE58A_7000);
            a.0.extend([0xE1A0_2009, 0xEF00_0002, 0xE186_6000, 0xE186_6003]);
        }
    }
    a.0.extend([0xE599_0000, 0xE020_0007, 0xE186_6000]);
    a.0.extend([0xE1A0_200A, 0xEF00_0002, 0xE186_6000, 0xE186_6004]);
    kernel_probe_result(&mut a, DATA);
    x3dsx(&X3dsxSpec {
        code: a.0,
        data: vec![u32::from_le_bytes(*b"?\n\0\0")],
        ..Default::default()
    })
}

fn wait_set_program() -> Vec<u8> {
    let mut a = Arm::default();
    a.mov32(4, DATA);
    a.mov32(1, 0);
    a.0.extend([0xEF00_0017, 0xE1A0_6000, 0xE584_1000, 0xE1A0_8001]);
    a.0.extend([0xE1A0_0008, 0xEF00_0018, 0xE186_6000]);
    a.0.extend([0xEF00_0021, 0xE186_6000, 0xE584_1004]);
    a.mov32(7, 0);
    a.mov32(5, 0xD8E0_07F7);
    for all in [0, 1] {
        a.mov32(0, 0);
        a.0.push(0xE1A0_1004);
        a.mov32(2, 2);
        a.mov32(3, all);
        a.0.extend([0xE1A0_4007, 0xEF00_0025, 0xE020_0005, 0xE186_6000]);
        a.mov32(4, DATA);
    }
    a.0.push(0xE1A0_0008);
    a.mov32(2, 0);
    a.mov32(3, 0);
    a.0.extend([0xEF00_0024, 0xE186_6000]);
    a.mov32(0, 0);
    a.0.push(0xE1A0_1004);
    a.mov32(2, 0);
    a.mov32(3, 1);
    a.0.extend([0xE1A0_4007, 0xEF00_0025, 0xE186_6000]);
    kernel_probe_result(&mut a, DATA + 8);
    x3dsx(&X3dsxSpec {
        code: a.0,
        data: vec![0, 0, u32::from_le_bytes(*b"?\n\0\0")],
        ..Default::default()
    })
}

#[test]
fn wait_sets_validate_handles_before_consuming_signals() {
    run_kernel_probe("wait-set", &wait_set_program());
}

fn kernel_probe_result(a: &mut Arm, addr: u32) {
    a.mov32(4, addr);
    a.0.extend([
        0xE356_0000,
        0x03A0_0050,
        0x13A0_0046,
        0xE5C4_0000,
        0xE1A0_0004,
        0xE3A0_1002,
        0xEF00_003D,
        0xEF00_0003,
        0xEAFF_FFFE,
    ]);
}

#[test]
fn thread_info_validates_the_handle_and_rejects_every_selector() {
    run_kernel_probe("info", &thread_info_program());
}

#[test]
fn the_main_thread_reports_its_affinity_and_ideal_processor() {
    run_kernel_probe("core", &thread_core_program());
}

#[test]
fn an_exiting_threads_recursively_locked_mutex_can_be_acquired() {
    run_kernel_probe("mutex", &abandoned_mutex_program());
}

#[test]
fn native_firmware_stub_calls_return_the_guest_error() {
    run_kernel_probe("stubs", &native_firmware_stub_program());
}

#[test]
fn the_current_process_and_thread_can_be_reopened_and_queried() {
    run_kernel_probe("handles", &process_handle_program());
}

#[test]
fn process_info_tracks_handles_and_reports_standard_selectors() {
    run_kernel_probe("procinfo", &process_info_program());
}

#[test]
fn control_process_memory_changes_heap_permissions_without_discarding_bytes() {
    run_kernel_probe("protect", &process_protect_program());
}

#[test]
fn guest_ipc_session_round_trips_between_arm_threads() {
    run_kernel_probe("guest-ipc", &guest_session_program(false));
}

#[test]
fn guest_ipc_named_port_connects_arm_threads() {
    run_kernel_probe("guest-port", &guest_session_program(true));
}

#[test]
fn guest_process_heap_alias_preserves_arm_writes_on_unmap() {
    run_kernel_probe("guest-process-alias", &process_alias_program());
}

fn run_kernel_probe(name: &str, program: &[u8]) {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch(&format!("e2e-3ds-thread-{name}"));
    let project = root.join(name);
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join(format!("{name}.3dsx"));
    relift_cache::write_if_changed(&image, program).expect("the 3DSX is writable");
    let cache = root.join("cache").display().to_string();
    let image = image.display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", &image]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{err}");
    assert!(err.contains(", 0 not lifted"), "{err}");
    let reports = root.join("reports");
    let host = root.join("cache/projects").join(name).join("build/host");
    let out = relift_proc::command(host.join(format!("{name}{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--debug-out", "-"])
        .env("RELIFT_REPORT_DIR", &reports)
        .output()
        .expect("the program runs");
    let err = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(0), "{err}");
    assert_eq!(out.stdout, b"P\n", "{err}");
    assert_eq!(std::fs::read_dir(&reports).map_or(0, Iterator::count), 0);
}

#[cfg(target_os = "linux")]
fn pica_irq_program(autostop: bool, sequence: u8) -> Vec<u8> {
    const LIST: u32 = 0x1F20_0000;
    const SHM: u32 = 0x1000_0000;
    const WORD: u32 = DATA + 8;
    const RESULT: u32 = DATA + 12;
    const COMMAND: u32 = DATA + 16;
    let word = if autostop { 1 } else { 15 };
    let request = 0x10 + word;
    let register_offset = 4 * word;
    let mut data = vec![u32::from_le_bytes(*b"srv:"), 0, 0, 0];
    data.extend([
        0x1133_7711,
        0x000F_0000 | request,
        0xFFFF_FF5A,
        0x0001_0000 | request,
        0xABCD_EF12,
        0x000F_0012,
        0,
        0,
    ]);
    if !autostop {
        data.extend([0, 0x0001_0000 | request, 0x5A, 0x0001_0000 | request]);
    }
    let list_words = data.len() as u32 - 4;
    let control = COMMAND + list_words * 4;
    data.extend([list_words / 2, 0, phys(LIST) >> 3, 0, 1]);
    data.push(u32::from_le_bytes(*b"P\n\0\0"));
    let mut a = Arm::default();
    let check = |a: &mut Arm, expected: u32, stage: u32| {
        a.mov32(1, expected);
        a.0.extend([
            0xE150_0001,
            0x0A00_0005,
            0xE3A0_0000 | (b'A' as u32 + stage),
        ]);
        a.0.extend([
            0xE587_0000,
            0xE1A0_0007,
            0xE3A0_1001,
            0xEF00_003D,
            0xEF00_0003,
        ]);
    };
    let write = |a: &mut Arm, offset: u32, value| {
        a.mov32(2, WORD);
        a.mov32(0, value);
        a.0.push(0xE582_0000);
        a.request(6, &[0x0001_0082, 0x40_0000 + offset, 4, 4 << 14 | 2, WORD]);
        a.0.push(0xE597_0004);
        check(a, 0, 1);
    };
    let read = |a: &mut Arm, offset: u32, expected, stage| {
        a.request(6, &[0x0004_0080, 0x40_0000 + offset, 4]);
        a.0.push(0xE597_0004);
        check(a, 0, 2);
        a.mov32(0, RESULT);
        a.0.push(0xE590_0000);
        check(a, expected, stage);
    };
    a.0.extend([0xEE1D_4F70, 0xE284_7080]);
    a.mov32(1, DATA);
    a.0.extend([0xEF00_002D, 0xE1A0_5001]);
    a.request(
        5,
        &[
            0x0005_0100,
            u32::from_le_bytes(*b"gsp:"),
            u32::from_le_bytes(*b":Gpu"),
            8,
            0,
        ],
    );
    a.0.extend([0xE597_600C, 0xE3A0_1000, 0xEF00_0017, 0xE1A0_8001]);
    a.mov32(0, 0x0013_0042);
    a.0.extend([
        0xE587_0000,
        0xE3A0_0001,
        0xE587_0004,
        0xE3A0_0000,
        0xE587_0008,
        0xE587_800C,
        0xE1A0_0006,
        0xEF00_0032,
        0xE597_0004,
    ]);
    check(&mut a, 0x2A07, 3);
    a.0.push(0xE597_0010);
    a.mov32(1, SHM);
    a.0.extend([0xE3A0_2003, 0xEF00_001F]);
    check(&mut a, 0, 4);
    a.mov32(0, 4 << 14 | 2);
    a.mov32(1, RESULT);
    a.0.extend([0xE584_0180, 0xE584_1184]);
    if sequence != 0 {
        let put = |a: &mut Arm, addr, value| {
            a.mov32(2, addr);
            a.mov32(0, value);
            a.0.push(0xE582_0000);
        };
        let launch = |a: &mut Arm, set: u32| {
            if sequence == 3 {
                write(a, 0x18F0, 1);
            } else {
                let slot = SHM + 0x800 + 0x20 * (set + 1);
                for (i, value) in [0x0100_0101, LIST, 16, 1].into_iter().enumerate() {
                    put(a, slot + 4 * i as u32, value);
                }
                put(a, SHM + 0x800, 0x100 | set);
                a.request(6, &[0x000C_0000]);
                a.0.push(0xE597_0004);
                check(a, 0, 14);
            }
        };
        let wait = |a: &mut Arm, seen: u32, signaled: bool, stage| {
            a.mov32(2, 1_000_000);
            a.0.extend([0xE1A0_0008, 0xE3A0_3000, 0xEF00_0024]);
            check(a, if signaled { 0 } else { 0x0940_1BFE }, stage);
            a.mov32(2, SHM);
            a.0.push(0xE5D2_0001);
            check(a, seen, 19);
            if signaled {
                a.0.push(0xE5D2_000B + seen);
                check(a, 5, 20);
            }
        };
        write(&mut a, 0x1084, 0x5A);
        write(&mut a, 0x1004, 0xABCD_0051);
        if sequence == 5 {
            write(&mut a, 0x1040, 0x1111_1111);
            write(&mut a, 0x1080, 0);
        }
        if matches!(sequence, 1 | 3 | 5) {
            write(&mut a, 0x10C0, 0xFFFF_FFE0);
        }
        put(&mut a, LIST, 0x1234_5678);
        put(
            &mut a,
            LIST + 4,
            if sequence == 5 {
                0x000F_0045
            } else {
                0x000F_0010
            },
        );
        if sequence == 3 {
            write(&mut a, 0x18E0, 2);
            write(&mut a, 0x18E8, phys(LIST) >> 3);
        }
        launch(&mut a, 0);
        wait(&mut a, 1, true, 15);
        read(
            &mut a,
            0x1040,
            if sequence == 5 { 0 } else { 0x1234_5678 },
            21,
        );
        match sequence {
            5 => {
                launch(&mut a, 1);
                wait(&mut a, 1, false, 26);
                write(&mut a, 0x1000, 0x1111_1111);
                launch(&mut a, 2);
                wait(&mut a, 2, true, 25);
                read(&mut a, 0x1040, 0, 23);
                read(&mut a, 0x1044, 0xABCD_0051, 24);
            }
            1 | 4 => {
                launch(&mut a, 1);
                wait(&mut a, 2, true, 16);
                launch(&mut a, 2);
                wait(&mut a, 3, true, 18);
                if sequence == 1 {
                    put(&mut a, LIST, 0);
                    launch(&mut a, 3);
                    wait(&mut a, 3, false, 22);
                    read(&mut a, 0x1040, 0, 23);
                }
                read(&mut a, 0x1044, 0xABCD_0051, 24);
            }
            2 => {
                launch(&mut a, 1);
                wait(&mut a, 2, true, 16);
                write(&mut a, 0x10C0, 0xFFFF_FFE0);
                put(&mut a, LIST, 0x5A);
                put(&mut a, LIST + 4, 0x000F_0011);
                launch(&mut a, 2);
                wait(&mut a, 3, true, 17);
                read(&mut a, 0x1040, 0, 23);
                read(&mut a, 0x1044, 0x5A, 24);
            }
            3 => {
                launch(&mut a, 1);
                wait(&mut a, 1, false, 16);
                read(&mut a, 0x1000, 0x1234_5678, 21);
                write(&mut a, 0x1000, 0);
                read(&mut a, 0x1040, 0, 23);
                launch(&mut a, 2);
                wait(&mut a, 2, true, 18);
                read(&mut a, 0x1044, 0xABCD_0051, 24);
            }
            _ => unreachable!(),
        }
    } else {
        write(&mut a, 0x1080 + register_offset, 0xDEAD_775A);
        write(
            &mut a,
            0x10C0,
            if autostop { 0xFFFF_FFEF } else { u32::MAX },
        );
        write(
            &mut a,
            0x10C4,
            if autostop { u32::MAX } else { 0xEFFF_FFFF },
        );
        write(&mut a, 0x10D0, u32::from(autostop));
        a.mov32(0, COMMAND);
        a.mov32(1, LIST);
        a.mov32(2, list_words);
        a.0.extend([0xE490_3004, 0xE481_3004, 0xE252_2001, 0x1AFF_FFFB]);
        a.request(6, &[0x0001_0082, 0x40_18E0, 20, 20 << 14 | 2, control]);
        a.0.push(0xE597_0004);
        check(&mut a, 0, 5);
        a.0.extend([0xE1A0_0008, 0xE3A0_2000, 0xE3A0_3000, 0xEF00_0024]);
        check(&mut a, 0, 6);
        a.mov32(2, SHM);
        a.0.push(0xE5D2_000C);
        check(&mut a, 5, 7);
        a.0.push(0xE5D2_0001);
        check(&mut a, if autostop { 1 } else { 2 }, 8);
        if !autostop {
            a.0.push(0xE5D2_000D);
            check(&mut a, 5, 13);
        }
        read(&mut a, 0x1040 + register_offset, 0x1133_775A, 9);
        read(&mut a, 0x1000 + register_offset, 0x1133_775A, 10);
        read(&mut a, 0x1048, if autostop { 0 } else { 0xABCD_EF12 }, 11);
        write(&mut a, 0x1000 + register_offset, 0);
        read(&mut a, 0x1040 + register_offset, 0, 12);
    }
    a.mov32(0, control + 20);
    a.0.extend([0xE3A0_1002, 0xEF00_003D, 0xEF00_0003, 0xEAFF_FFFE]);
    assert!(a.0.len() * 4 <= 0x1000);
    x3dsx(&X3dsxSpec {
        code: a.0,
        data,
        ..Default::default()
    })
}

#[cfg(target_os = "linux")]
#[test]
fn pica_irq_byte_match_signals_and_autostops_before_the_next_write() {
    run_kernel_probe("pica-irq-autostop", &pica_irq_program(true, 0));
}

#[cfg(target_os = "linux")]
#[test]
fn pica_irq_can_signal_twice_without_autostop() {
    run_kernel_probe("pica-irq-repeat", &pica_irq_program(false, 0));
}

#[cfg(target_os = "linux")]
#[test]
fn pica_irq_gx_rearms_finalize_before_each_extended_list() {
    run_kernel_probe("pica-irq-gx-rearm", &pica_irq_program(false, 1));
}

#[cfg(target_os = "linux")]
#[test]
fn pica_irq_gx_can_switch_from_default_to_extended_masks() {
    run_kernel_probe("pica-irq-gx-mask-switch", &pica_irq_program(false, 2));
}

#[cfg(target_os = "linux")]
#[test]
fn pica_irq_direct_lists_require_the_callers_acknowledge() {
    run_kernel_probe("pica-irq-direct-ack", &pica_irq_program(false, 3));
}

#[cfg(target_os = "linux")]
#[test]
fn pica_irq_default_gx_lists_signal_once_each() {
    run_kernel_probe("pica-irq-default-gx", &pica_irq_program(false, 4));
}

#[cfg(target_os = "linux")]
#[test]
fn pica_irq_gx_ack_can_assert_unmasked_zero_comparison() {
    run_kernel_probe("pica-irq-gx-ack-edge", &pica_irq_program(false, 5));
}

fn pdc_clock_program(case: u8) -> Vec<u8> {
    use relift_3ds_formats::x3dsx::{BASE, PAGE};

    let data_addr = BASE + if case == 1 { 2 * PAGE } else { PAGE };
    let word = data_addr + 8;
    let result = data_addr + 12;
    let mut a = Arm::default();
    let fail = |a: &mut Arm, marker: u8| {
        a.mov32(0, u32::from(marker));
        a.0.extend([
            0xE587_0000,
            0xE1A0_0007,
            0xE3A0_1001,
            0xEF00_003D,
            0xEF00_0003,
        ]);
    };
    let check = |a: &mut Arm, cond: u32, marker| {
        a.0.push(cond | 0x0A00_0005);
        fail(a, marker);
    };
    let eq = |a: &mut Arm, value, marker| {
        a.mov32(1, value);
        a.0.push(0xE150_0001);
        check(a, 0, marker);
    };
    let write = |a: &mut Arm, offset: u32, value| {
        a.mov32(2, word);
        a.mov32(0, value);
        a.0.push(0xE582_0000);
        a.request(6, &[0x0001_0082, 0x40_0000 + offset, 4, 4 << 14 | 2, word]);
        a.0.push(0xE597_0004);
        eq(a, 0, b'w');
    };
    let read = |a: &mut Arm, offset: u32| {
        a.request(6, &[0x0004_0080, 0x40_0000 + offset, 4]);
        a.0.push(0xE597_0004);
        eq(a, 0, b'r');
        a.mov32(2, result);
        a.0.push(0xE592_0000);
    };
    a.0.extend([0xEE1D_4F70, 0xE284_7080]);
    a.mov32(1, data_addr);
    a.0.extend([0xEF00_002D, 0xE1A0_5001]);
    a.request(
        5,
        &[
            0x0005_0100,
            u32::from_le_bytes(*b"gsp:"),
            u32::from_le_bytes(*b":Gpu"),
            8,
            0,
        ],
    );
    a.0.push(0xE597_600C);
    a.mov32(0, 4 << 14 | 2);
    a.mov32(1, result);
    a.0.extend([0xE584_0180, 0xE584_1184]);
    read(&mut a, 0);
    eq(&mut a, 0x0001_0002, b'm');
    write(&mut a, 0, u32::MAX);
    read(&mut a, 0);
    eq(&mut a, 0x0001_0002, b'n');
    if case == 1 {
        write(&mut a, 0x474, 0x10701);
        write(&mut a, 0x574, 0x10701);
        let flags_are = |a: &mut Arm, value, marker| {
            read(a, 0x034);
            a.mov32(1, 0xFC00_0000);
            a.0.push(0xE000_0001);
            eq(a, value, marker);
        };
        flags_are(&mut a, 0, b'a');
        let src = phys(0x1F20_0000);
        let dst = phys(0x1F20_1000);
        for (off, value) in [
            (0x10, src >> 3),
            (0x14, (src + 32) >> 3),
            (0x20, dst >> 3),
            (0x24, (dst + 32) >> 3),
            (0xC00, src >> 3),
            (0xC04, dst >> 3),
            (0xC08, 0x0008_0008),
            (0xC0C, 0x0008_0008),
        ] {
            write(&mut a, off, value);
        }
        for (off, bit, marker) in [(0x1C, 26, b'F'), (0x2C, 27, b'G'), (0xC18, 30, b'T')] {
            write(&mut a, off, 1);
            flags_are(&mut a, 1 << bit, marker);
            write(&mut a, off, 0);
            flags_are(&mut a, 0, marker + 32);
        }
        write(&mut a, 0x1040, 0x1234_5678);
        flags_are(&mut a, 1 << 31, b'I');
        write(&mut a, 0x1000, 0);
        flags_are(&mut a, 0, b'i');
    } else {
        for (off, value) in [(0x400, 31), (0x424, 4095), (0x500, 63), (0x524, 3500)] {
            write(&mut a, off, value);
        }
        a.mov32(0, 100_000_000);
        a.0.extend([0xE3A0_1000, 0xEF00_000A]);
    }
    if case == 0 {
        for (off, limit, marker) in [
            (0x450, 31, b'V'),
            (0x454, 4095, b'H'),
            (0x550, 63, b'v'),
            (0x554, 3500, b'h'),
        ] {
            read(&mut a, off);
            a.mov32(1, limit);
            a.0.push(0xE150_0001);
            check(&mut a, 0x9000_0000, b'L');
            a.0.push(0xE1A0_9000);
            a.mov32(10, 4096);
            let loop_at = a.0.len();
            a.mov32(0, 50_000);
            a.0.extend([0xE3A0_1000, 0xEF00_000A]);
            read(&mut a, off);
            a.mov32(1, limit);
            a.0.push(0xE150_0001);
            check(&mut a, 0x9000_0000, b'L');
            a.0.push(0xE150_0009);
            let observed_wrap = a.0.len();
            a.0.push(0x3A00_0000);
            a.0.extend([0xE1A0_9000, 0xE25A_A001]);
            let back = (loop_at as isize - a.0.len() as isize - 2) as u32 & 0x00FF_FFFF;
            a.0.push(0x1A00_0000 | back);
            fail(&mut a, marker);
            a.0[observed_wrap] |= (a.0.len() - observed_wrap - 2) as u32;
        }
    } else if case == 2 {
        const SHM: u32 = 0x1000_0000;
        write(&mut a, 0x474, 0x10701);
        write(&mut a, 0x574, 0x10701);
        a.0.extend([0xE3A0_1000, 0xEF00_0017, 0xE1A0_8001]);
        a.mov32(0, 0x0013_0042);
        a.0.extend([
            0xE587_0000,
            0xE3A0_0001,
            0xE587_0004,
            0xE3A0_0000,
            0xE587_0008,
            0xE587_800C,
            0xE1A0_0006,
            0xEF00_0032,
            0xE597_0004,
        ]);
        eq(&mut a, 0x2A07, b'q');
        a.0.push(0xE597_0010);
        a.mov32(1, SHM);
        a.0.extend([0xE3A0_2003, 0xEF00_001F]);
        eq(&mut a, 0, b'm');
        let pdc_flags = |a: &mut Arm| {
            read(a, 0x034);
            a.mov32(1, 0x3000_0000);
            a.0.push(0xE000_0001);
        };
        for (base, panel) in [(0x400u32, 0u32), (0x500, 1)] {
            write(&mut a, base + 0x74, 0x10501);
            a.mov32(10, 16);
            let wait_at = a.0.len();
            a.mov32(2, 100_000_000);
            a.0.extend([0xE1A0_0008, 0xE3A0_3000, 0xEF00_0024]);
            eq(&mut a, 0, b'e');
            a.mov32(2, SHM);
            a.0.push(0xE5D2_000C);
            eq(&mut a, 2 + panel, b'j');
            a.0.extend([0xE3A0_0000, 0xE582_0000]);
            read(&mut a, base + 0x50);
            a.0.push(0xE350_0003);
            let got_phase = a.0.len();
            a.0.push(0x9A00_0000);
            a.0.push(0xE25A_A001);
            let back = (wait_at as isize - a.0.len() as isize - 2) as u32 & 0x00FF_FFFF;
            a.0.push(0x1A00_0000 | back);
            fail(&mut a, b'b' + panel as u8);
            a.0[got_phase] |= (a.0.len() - got_phase - 2) as u32;
            read(&mut a, base + 0x78);
            a.mov32(1, 1 << 17);
            a.0.push(0xE000_0001);
            eq(&mut a, 1 << 17, b's');
            write(&mut a, base + 0x74, 0x10701);
            write(&mut a, base + 0x78, 1 << 17);
            read(&mut a, base + 0x78);
            a.mov32(1, 1 << 17);
            a.0.push(0xE000_0001);
            eq(&mut a, 0, b'c');
            pdc_flags(&mut a);
            eq(&mut a, 0, b'f');
        }
    }
    a.mov32(0, data_addr + 16);
    a.0.extend([0xE3A0_1002, 0xEF00_003D, 0xEF00_0003, 0xEAFF_FFFE]);
    assert_eq!(
        BASE + (a.0.len() as u32 * 4).next_multiple_of(PAGE),
        data_addr
    );
    x3dsx(&X3dsxSpec {
        code: a.0,
        data: vec![
            u32::from_le_bytes(*b"srv:"),
            0,
            0,
            0,
            u32::from_le_bytes(*b"P\n\0\0"),
        ],
        ..Default::default()
    })
}

#[test]
fn pdc_positions_advance_and_wrap_at_each_panels_totals() {
    run_kernel_probe("pdc-positions", &pdc_clock_program(0));
}

#[test]
fn gpu_irq_status_mirrors_engine_flags_and_the_pica_comparator() {
    run_kernel_probe("gpu-irq-status", &pdc_clock_program(1));
}

#[test]
fn pdc_phase_and_panel_ack_follow_each_panels_vblank() {
    run_kernel_probe("pdc-vblank", &pdc_clock_program(2));
}

fn lcd_getters_program() -> Vec<u8> {
    let mut a = Arm::default();
    a.0.extend([0xEE1D_4F70, 0xE284_7080]);
    a.mov32(1, DATA);
    a.0.extend([0xEF00_002D, 0xE1A0_5001, 0xE1A0_6000]);
    a.request(
        5,
        &[
            0x0005_0100,
            u32::from_le_bytes(*b"gsp:"),
            u32::from_le_bytes(*b":Lcd"),
            8,
            0,
        ],
    );
    a.0.extend([0xE186_6000, 0xE597_0004, 0xE186_6000, 0xE597_800C]);
    a.request(8, &[0x000A_0080, 1, 0x27]);
    a.0.extend([0xE186_6000, 0xE597_0004, 0xE186_6000]);
    a.request(8, &[0x000A_0080, 2, 0x43]);
    a.0.extend([0xE186_6000, 0xE597_0004, 0xE186_6000]);
    for _ in 0..2 {
        for (header, request, expected) in [
            (0x0014_0080, &[0x0014_0000][..], 0),
            (0x0015_0080, &[0x0015_0040, 1][..], 0x27),
            (0x0015_0080, &[0x0015_0040, 2][..], 0x43),
        ] {
            a.request(8, request);
            a.0.extend([0xE186_6000, 0xE597_0004, 0xE186_6000, 0xE597_0000]);
            a.mov32(5, header);
            a.0.extend([0xE020_0005, 0xE186_6000, 0xE597_0008]);
            a.mov32(5, expected);
            a.0.extend([0xE020_0005, 0xE186_6000]);
        }
    }
    kernel_probe_result(&mut a, DATA + 8);
    x3dsx(&X3dsxSpec {
        code: a.0,
        data: vec![
            u32::from_le_bytes(*b"srv:"),
            0,
            u32::from_le_bytes(*b"?\n\0\0"),
        ],
        ..Default::default()
    })
}

#[test]
fn gsp_lcd_getters_return_vendor_and_per_screen_brightness() {
    run_kernel_probe("gsp-lcd-getters", &lcd_getters_program());
}

fn gsp_store_cache_program() -> Vec<u8> {
    let mut a = Arm::default();
    a.0.extend([0xEE1D_4F70, 0xE284_7080]);
    a.mov32(1, DATA);
    a.0.extend([0xEF00_002D, 0xE1A0_5001, 0xE1A0_6000]);
    a.request(
        5,
        &[
            0x0005_0100,
            u32::from_le_bytes(*b"gsp:"),
            u32::from_le_bytes(*b":Gpu"),
            8,
            0,
        ],
    );
    a.0.extend([0xE186_6000, 0xE597_0004, 0xE186_6000, 0xE597_800C]);
    a.mov32(0, 0x10003);
    a.mov32(1, 0);
    a.mov32(2, 0);
    a.mov32(3, 0x1000);
    a.mov32(4, 3);
    a.0.extend([0xEF00_0001, 0xE186_6000, 0xE281_9020]);
    a.mov32(10, 0xCAFE_128C);
    a.0.push(0xE589_A000);
    for (offset, value) in [(0, 0x001F_0082), (8, 64), (12, 0), (16, 0xFFFF_8001)] {
        a.mov32(0, value);
        a.0.push(0xE587_0000 | offset);
    }
    a.0.extend([0xE587_9004, 0xE1A0_0008, 0xEF00_0032, 0xE186_6000]);
    a.0.extend([0xE597_0004, 0xE186_6000, 0xE597_0000]);
    a.mov32(5, 0x001F_0040);
    a.0.extend([
        0xE020_0005,
        0xE186_6000,
        0xE599_0000,
        0xE020_000A,
        0xE186_6000,
    ]);
    kernel_probe_result(&mut a, DATA + 8);
    x3dsx(&X3dsxSpec {
        code: a.0,
        data: vec![
            u32::from_le_bytes(*b"srv:"),
            0,
            u32::from_le_bytes(*b"?\n\0\0"),
        ],
        ..Default::default()
    })
}

#[test]
fn gsp_store_data_cache_accepts_linear_guest_memory() {
    run_kernel_probe("gsp-store-cache", &gsp_store_cache_program());
}

fn lcd_led_shared_page_program() -> Vec<u8> {
    let mut a = Arm::default();
    a.0.extend([0xEE1D_4F70, 0xE284_7080]);
    a.mov32(1, DATA);
    a.0.extend([0xEF00_002D, 0xE1A0_5001, 0xE1A0_6000]);
    a.request(
        5,
        &[
            0x0005_0100,
            u32::from_le_bytes(*b"gsp:"),
            u32::from_le_bytes(*b":Lcd"),
            8,
            0,
        ],
    );
    a.0.extend([0xE186_6000, 0xE597_0004, 0xE186_6000, 0xE597_800C]);
    a.mov32(9, 0x1FF8_1084);
    a.0.extend([0xE599_A000, 0xE5D9_0000, 0xE186_6000]);
    for state in [1, 0] {
        a.request(8, &[0x0013_0040, state]);
        a.0.extend([0xE186_6000, 0xE597_0004, 0xE186_6000, 0xE597_0000]);
        a.mov32(5, 0x0013_0040);
        a.0.extend([
            0xE020_0005,
            0xE186_6000,
            0xE599_0000,
            0xE020_000A,
            0xE220_0000 | state,
            0xE186_6000,
        ]);
    }
    kernel_probe_result(&mut a, DATA + 8);
    x3dsx(&X3dsxSpec {
        code: a.0,
        data: vec![
            u32::from_le_bytes(*b"srv:"),
            0,
            u32::from_le_bytes(*b"?\n\0\0"),
        ],
        ..Default::default()
    })
}

#[test]
fn gsp_lcd_led_force_off_is_visible_to_guest_loads() {
    run_kernel_probe("gsp-lcd-led", &lcd_led_shared_page_program());
}

fn lcd_brightness_limits_program(header: u32, screen: u32, low: u32, high: u32) -> Vec<u8> {
    let mut a = Arm::default();
    a.0.extend([0xEE1D_4F70, 0xE284_7080]);
    a.mov32(1, DATA);
    a.0.extend([0xEF00_002D, 0xE1A0_5001, 0xE1A0_6000]);
    a.request(
        5,
        &[
            0x0005_0100,
            u32::from_le_bytes(*b"gsp:"),
            u32::from_le_bytes(*b":Lcd"),
            8,
            0,
        ],
    );
    a.0.extend([0xE186_6000, 0xE597_0004, 0xE186_6000, 0xE597_800C]);
    for (value, expected) in [
        (low - 1, low),
        (low, low),
        (low + 1, low + 1),
        (high - 1, high - 1),
        (high, high),
        (high + 1, high),
        (u32::MAX, high),
    ] {
        a.request(8, &[header, screen, value]);
        a.0.extend([0xE186_6000, 0xE597_0004, 0xE186_6000]);
        a.request(8, &[0x0015_0040, screen]);
        a.0.extend([0xE186_6000, 0xE597_0004, 0xE186_6000, 0xE597_0008]);
        a.mov32(5, expected);
        a.0.extend([0xE020_0005, 0xE186_6000]);
    }
    kernel_probe_result(&mut a, DATA + 8);
    x3dsx(&X3dsxSpec {
        code: a.0,
        data: vec![
            u32::from_le_bytes(*b"srv:"),
            0,
            u32::from_le_bytes(*b"?\n\0\0"),
        ],
        ..Default::default()
    })
}

#[test]
fn gsp_lcd_raw_brightness_clamps_in_a_guest() {
    run_kernel_probe(
        "gsp-lcd-raw-limits",
        &lcd_brightness_limits_program(0x000A_0080, 1, 0x10, 0xAC),
    );
}

#[test]
fn gsp_lcd_level_brightness_clamps_in_a_guest() {
    run_kernel_probe(
        "gsp-lcd-level-limits",
        &lcd_brightness_limits_program(0x000B_0080, 2, 1, 5),
    );
}

const FB_TOP: u32 = 0x1F00_0000;
const FB_BOTTOM: u32 = 0x1F04_8000;
const TOP_BYTES: u32 = 400 * 240 * 3;
const BOTTOM_BYTES: u32 = 320 * 240 * 3;

fn phys(va: u32) -> u32 {
    va - 0x1F00_0000 + 0x1800_0000
}

/// The program: connects to srv:, gets gsp::Gpu, fills the top framebuffer
/// blue with PSC0 and screen columns 100 to 199 green with PSC1 (24-bit
/// fills through WriteHWRegs), the bottom one red, points both screens at
/// them with SetBufferSwap and exits.
fn gsp_program() -> Vec<u8> {
    let fills: [[u32; 4]; 3] = [
        [
            phys(FB_TOP) >> 3,
            (phys(FB_TOP) + TOP_BYTES) >> 3,
            0x0000_00FF,
            0x101,
        ],
        [
            (phys(FB_TOP) + 100 * 720) >> 3,
            (phys(FB_TOP) + 200 * 720) >> 3,
            0x0000_FF00,
            0x101,
        ],
        [
            phys(FB_BOTTOM) >> 3,
            (phys(FB_BOTTOM) + BOTTOM_BYTES) >> 3,
            0x00FF_0000,
            0x101,
        ],
    ];
    let mut data = vec![u32::from_le_bytes(*b"srv:"), 0];
    for f in &fills {
        data.extend_from_slice(f);
    }
    let mut a = Arm::default();
    a.0.push(0xEE1D_4F70);
    a.0.push(0xE284_7080);
    a.mov32(1, DATA);
    a.0.push(0xEF00_002D);
    a.0.push(0xE1A0_5001);
    a.request(
        5,
        &[
            0x0005_0100,
            u32::from_le_bytes(*b"gsp:"),
            u32::from_le_bytes(*b":Gpu"),
            8,
            0,
        ],
    );
    a.0.push(0xE597_600C);
    for (k, at) in [(0u32, 0x40_0010u32), (1, 0x40_0020), (2, 0x40_0010)] {
        a.request(6, &[0x0001_0082, at, 16, 16 << 14 | 2, DATA + 8 + 16 * k]);
    }
    a.request(6, &[0x0005_0200, 0, 0, FB_TOP, FB_TOP, 720, 0x41, 0, 0]);
    a.request(
        6,
        &[0x0005_0200, 1, 0, FB_BOTTOM, FB_BOTTOM, 720, 0x01, 0, 0],
    );
    a.0.push(0xE3A0_0000);
    a.0.push(0xEF00_0003);
    a.0.push(0xEAFF_FFFE);
    assert!(a.0.len() * 4 <= 0x1000, "the code fits its page");
    x3dsx(&X3dsxSpec {
        code: a.0,
        data,
        ..Default::default()
    })
}

fn stereo_program() -> Vec<u8> {
    const RIGHT: u32 = FB_TOP + 0x10_0000;
    let fill =
        |fb, start, end, color| [(phys(fb) + start) >> 3, (phys(fb) + end) >> 3, color, 0x101];
    let fills = [
        fill(FB_TOP, 0, TOP_BYTES, 0x0000_00ff),
        fill(FB_TOP, 100 * 720, 200 * 720, 0x0000_ff00),
        fill(FB_BOTTOM, 0, BOTTOM_BYTES, 0x00ff_0000),
        fill(RIGHT, 0, TOP_BYTES, 0x0000_00ff),
        fill(RIGHT, 88 * 720, 188 * 720, 0x0000_ff00),
        fill(RIGHT, 100 * 720, 200 * 720, 0x0000_ff00),
    ];
    let mut data = vec![u32::from_le_bytes(*b"srv:"), 0];
    data.extend(fills.into_iter().flatten());
    let mut a = Arm::default();
    a.0.extend([0xEE1D_4F70, 0xE284_7080]);
    a.mov32(1, DATA);
    a.0.extend([0xEF00_002D, 0xE1A0_5001]);
    a.request(
        5,
        &[
            0x0005_0100,
            u32::from_le_bytes(*b"gsp:"),
            u32::from_le_bytes(*b":Gpu"),
            8,
            0,
        ],
    );
    a.0.push(0xE597_600C);
    for (k, at) in [
        (0, 0x40_0010),
        (1, 0x40_0020),
        (2, 0x40_0010),
        (3, 0x40_0010),
    ] {
        a.request(6, &[0x0001_0082, at, 16, 16 << 14 | 2, DATA + 8 + 16 * k]);
    }
    a.mov32(4, 0x1ff8_1080);
    a.0.extend([0xE1A0_0004, 0xE3A0_1004, 0xEF00_003D]);
    a.mov32(5, 0x3f80_0000);
    a.0.extend([0xE594_4000, 0xE154_0005]);
    a.request(6, &[0x0001_0082, 0x40_0020, 16, 16 << 14 | 2]);
    let send = a.0.split_off(a.0.len() - 2);
    a.mov32(0, DATA + 8 + 16 * 4);
    a.0.extend([0x1280_0010, 0xE587_0010]);
    a.0.extend(send);
    a.request(6, &[0x0005_0200, 0, 0, FB_TOP, RIGHT, 720, 0x21, 0, 0]);
    let send = a.0.split_off(a.0.len() - 2);
    a.mov32(5, 0x3f00_0000);
    a.0.extend([0xE154_0005, 0x03A0_0000, 0x0587_0010]);
    a.0.extend(send);
    a.request(
        6,
        &[0x0005_0200, 1, 0, FB_BOTTOM, FB_BOTTOM, 720, 0x01, 0, 0],
    );
    a.mov32(0, 1_000_000_000);
    a.mov32(1, 0);
    a.0.extend([0xEF00_000A, 0xEAFF_FFFD]);
    x3dsx(&X3dsxSpec {
        code: a.0,
        data,
        ..Default::default()
    })
}

#[test]
fn authored_3ds_stereo_has_exact_eye_pixels_at_zero_and_maximum() {
    if let Some(path) = std::env::var_os("RELIFT_EXPORT_3DS_STEREO_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), &stereo_program())
            .expect("export authored fixture");
    }
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (project, cache) = launch_model_fixture("e2e-3ds-stereo", &stereo_program(), "3dsx", None);
    model_build(&project, &cache, false);
    let program = cache.join(format!(
        "projects/sample/build/host/sample{}",
        std::env::consts::EXE_SUFFIX
    ));
    let root = project.parent().expect("scratch directory");
    let settings = root.join("stereo.json");
    relift_cache::write_if_changed(
        &settings,
        br#"{"video.ctr_stereo":"half","video.ctr_depth":100}"#,
    )
    .expect("settings file");
    let capture = |args: &[&str], slider: f32| {
        let path = root.join("stereo.png");
        let _ = std::fs::remove_file(&path);
        let out = relift_proc::command(&program)
            .args(["--headless", "--frames", "8", "--debug-out", "-", "--png"])
            .arg(&path)
            .args(args)
            .env("RELIFT_REPORT_DIR", root.join("reports"))
            .output()
            .expect("the authored guest runs");
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
        assert_eq!(
            out.stdout,
            slider.to_le_bytes(),
            "the guest 3D slider float"
        );
        std::fs::read(path).expect("the capture was written")
    };
    let legacy = capture(&[], 0.0);
    assert_eq!(
        legacy,
        capture(
            &[
                "--relift-set",
                "video.ctr_stereo=off",
                "--relift-set",
                "video.ctr_depth=100"
            ],
            0.0
        )
    );
    if let Some(path) = std::env::var_os("RELIFT_EXPORT_3DS_LEGACY_PNG") {
        relift_cache::write_if_changed(std::path::Path::new(&path), &legacy)
            .expect("export legacy capture");
    }
    for (args, width, disparity, slider) in [
        (
            &[
                "--relift-set",
                "video.ctr_stereo=full",
                "--relift-set",
                "video.ctr_depth=0",
            ][..],
            3840,
            0,
            0.0,
        ),
        (
            &[
                "--relift-set",
                "video.ctr_stereo=full",
                "--relift-set",
                "video.ctr_depth=50",
            ][..],
            3840,
            0,
            0.5,
        ),
        (
            &[
                "--relift-set",
                "video.ctr_stereo=full",
                "--relift-set",
                "video.ctr_depth=100",
            ][..],
            3840,
            12,
            1.0,
        ),
        (
            &[
                "--relift-settings",
                settings.to_str().expect("settings path"),
            ][..],
            1920,
            12,
            1.0,
        ),
    ] {
        let bytes = capture(args, slider);
        let mut png = png::Decoder::new(std::io::Cursor::new(bytes))
            .read_info()
            .expect("PNG info");
        let mut px = vec![0; png.output_buffer_size().expect("PNG size")];
        let info = png.next_frame(&mut px).expect("PNG image");
        assert_eq!(
            (info.width, info.height),
            (width, 1080),
            "stereo capture dimensions"
        );
        assert_eq!(info.color_type, png::ColorType::Rgb);
        let eye_width = width / 2;
        let factor = 3840 / width;
        let left = (eye_width - 900 / factor) / 2;
        for (i, actual) in px[..info.buffer_size()]
            .as_chunks::<3>()
            .0
            .iter()
            .enumerate()
        {
            let x = u32::try_from(i).expect("image pixels") % width;
            let y = u32::try_from(i).expect("image pixels") / width;
            let local = x % eye_width;
            let wanted = if (left..left + 900 / factor).contains(&local) {
                let sx = (local - left) * 400 / (900 / factor);
                let shift = if x < eye_width { 0 } else { disparity };
                if y < 540 {
                    if (100 - shift..200 - shift).contains(&sx) {
                        [0, 255, 0]
                    } else {
                        [0, 0, 255]
                    }
                } else if (40..360).contains(&sx) {
                    [255, 0, 0]
                } else {
                    [0, 0, 0]
                }
            } else {
                [0, 0, 0]
            };
            assert_eq!(
                *actual, wanted,
                "{width} disparity {disparity}: pixel ({x}, {y})"
            );
        }
    }
}

#[test]
fn authored_3ds_stereo_bottom_can_be_beside_or_hidden_in_both_eye_images() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (project, cache) =
        launch_model_fixture("e2e-3ds-stereo-layout", &stereo_program(), "3dsx", None);
    model_build(&project, &cache, false);
    let program = cache.join(format!(
        "projects/sample/build/host/sample{}",
        std::env::consts::EXE_SUFFIX
    ));
    let root = project.parent().expect("scratch directory");
    for (setting, beside) in [
        ("video.ctr_bottom=beside", true),
        ("video.ctr_bottom=hidden", false),
    ] {
        let capture = root.join(if beside { "beside.png" } else { "hidden.png" });
        let output = relift_proc::command(&program)
            .args([
                "--headless",
                "--frames",
                "8",
                "--relift-set",
                "video.ctr_stereo=full",
                "--relift-set",
                setting,
                "--png",
            ])
            .arg(&capture)
            .env("RELIFT_REPORT_DIR", root.join("reports"))
            .output()
            .expect("run 3DS layout fixture");
        assert!(
            output.status.success(),
            "{}",
            String::from_utf8_lossy(&output.stderr)
        );
        let file = std::fs::File::open(capture).expect("stereo capture");
        let mut png = png::Decoder::new(std::io::BufReader::new(file))
            .read_info()
            .expect("PNG info");
        let mut px = vec![0; png.output_buffer_size().expect("PNG size")];
        let info = png.next_frame(&mut px).expect("PNG image");
        assert_eq!(
            (info.width, info.height, info.color_type),
            (3840, 1080, png::ColorType::Rgb)
        );
        let (content_x, content_width, content_y, content_height, native_width) = if beside {
            (60, 1800, 240, 600, 720)
        } else {
            (60, 1800, 0, 1080, 400)
        };
        for (i, actual) in px[..info.buffer_size()]
            .as_chunks::<3>()
            .0
            .iter()
            .enumerate()
        {
            let x = i % 3840;
            let y = i / 3840;
            let lx = x % 1920;
            let wanted = if !(content_x..content_x + content_width).contains(&lx)
                || !(content_y..content_y + content_height).contains(&y)
            {
                [0, 0, 0]
            } else {
                let sx = (lx - content_x) * native_width / content_width;
                let shift = if x < 1920 { 0 } else { 12 };
                if sx >= 400 {
                    [255, 0, 0]
                } else if (100 - shift..200 - shift).contains(&sx) {
                    [0, 255, 0]
                } else {
                    [0, 0, 255]
                }
            };
            assert_eq!(*actual, wanted, "{setting}: pixel ({x}, {y})");
        }
    }
}

/// The capture the program should leave: the top screen above the bottom
/// one, which is centred, on black.
fn gsp_expected() -> Vec<u8> {
    let mut want = vec![0u8; 400 * 480 * 3];
    for y in 0..480usize {
        for x in 0..400usize {
            let c: [u8; 3] = if y < 240 {
                if (100..200).contains(&x) {
                    [0, 0xFF, 0]
                } else {
                    [0, 0, 0xFF]
                }
            } else if (40..360).contains(&x) {
                [0xFF, 0, 0]
            } else {
                [0, 0, 0]
            };
            want[3 * (y * 400 + x)..][..3].copy_from_slice(&c);
        }
    }
    want
}

#[test]
fn a_synthetic_3dsx_fills_both_screens_through_gsp() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-3ds-gsp");
    let project = root.join("gsp");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join("gsp.3dsx");
    relift_cache::write_if_changed(&image, &gsp_program()).expect("the 3DSX is writable");
    let cache = root.join("cache").display().to_string();
    let image = image.display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", &image]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{err}");
    assert!(err.contains(", 0 not lifted"), "{err}");
    let host = root.join("cache/projects/gsp/build/host");
    let png = root.join("screens.png");
    let reports = root.join("reports");
    let out = relift_proc::command(host.join(format!("gsp{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--png"])
        .arg(&png)
        .env("RELIFT_REPORT_DIR", &reports)
        .output()
        .expect("the program runs");
    let err = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(0), "{err}");
    let left = std::fs::read_dir(&reports).map_or(0, Iterator::count);
    assert_eq!(left, 0, "{err}");
    let file = std::fs::File::open(&png).expect("the capture was written");
    let mut reader = png::Decoder::new(std::io::BufReader::new(file))
        .read_info()
        .expect("the capture is a PNG");
    let mut px = vec![0u8; reader.output_buffer_size().expect("a size")];
    let info = reader.next_frame(&mut px).expect("the capture decodes");
    assert_eq!((info.width, info.height), (400, 480));
    assert_eq!(info.color_type, png::ColorType::Rgb);
    let want = gsp_expected();
    let first = px[..info.buffer_size()]
        .chunks(3)
        .zip(want.chunks(3))
        .position(|(a, b)| a != b);
    assert_eq!(
        first.map(|i| (i % 400, i / 400)),
        None,
        "the first pixel that differs (x, y)"
    );
}
