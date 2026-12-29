use super::{WIFI_ARM9_C, dsi_project_sources, read_peeks, tiny, tools};
use std::path::PathBuf;

struct Scratch(PathBuf);

impl Drop for Scratch {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

#[test]
fn lifted_arm7_tsc_reports_a_complete_tap_until_read() {
    if !tools() {
        relift_build::skip_test("clang, ld.lld or llvm-objcopy is not on PATH");
        return;
    }
    let scratch = Scratch(tiny::scratch("e2e-nds-dsi-touch-edge"));
    let root = &scratch.0;
    let addresses = [
        0x0210_0040,
        0x0210_0044,
        0x0210_0048,
        0x0210_004c,
        0x0210_0050,
        0x0210_0054,
    ];
    let (project, cache) = dsi_project_sources(
        root,
        2,
        WIFI_ARM9_C,
        include_str!("nds-touch-edge.c"),
        &addresses,
        true,
    );
    let build = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&build.stderr);
    assert!(
        build.status.success() && stderr.contains("0 instructions not lifted"),
        "{stderr}"
    );
    let settings = root.join("settings.json");
    relift_cache::write_if_changed(&settings, b"{}").expect("private settings");
    let out = relift_proc::command(root.join("cache/projects/sample/build/host/sample"))
        .current_dir(root)
        .env("RELIFT_DSI_MIC", "false")
        .env_remove("RELIFT_DSI_CAMERA_IMAGE")
        .env(
            "RELIFT_INPUT_SCRIPT",
            "4+2:touch.press,4+2:touch.y=0.25,4+2:touch.x=0.265625,4+2:p1.b",
        )
        .args([
            "--headless",
            "--no-save",
            "--stats",
            "--console",
            "dsi",
            "--max-ticks",
            "12000000",
            "--relift-settings",
        ])
        .arg(settings)
        .output()
        .expect("the lifted TSC program runs");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(
        out.status.success()
            && stderr.contains("the program turned the console off at tick")
            && stderr.lines().any(|line| {
                line.starts_with("relift-nds: arm7 tick ") && line.contains(", unfound 0,")
            }),
        "{stdout}{stderr}"
    );
    let got = read_peeks(&stdout, &addresses);
    assert_eq!(
        &got[..4],
        &[0x5453_4345, 0x7000, 0x80, 0x40],
        "guest press and release: {got:08x?}"
    );
    assert_eq!(got[4], 0xf000, "complete tap lost before FCh read");
    assert_eq!(got[5], 0x7000, "FCh change bit did not clear on read");
}
