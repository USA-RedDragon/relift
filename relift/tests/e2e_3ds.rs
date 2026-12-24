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
