use super::{WIFI_ARM9_C, dsi_project_sources, read_peeks, tiny, tools};
use std::path::PathBuf;

struct Scratch(PathBuf);

impl Drop for Scratch {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

#[test]
fn lifted_arm7_tsc_spi_keeps_each_buffer_word_coherent() {
    if !tools() {
        relift_build::skip_test("clang, ld.lld or llvm-objcopy is not on PATH");
        return;
    }
    let scratch = Scratch(tiny::scratch("e2e-nds-dsi-touch-burst"));
    let root = &scratch.0;
    let addresses = [0x0210_0040, 0x0210_0044, 0x0210_0048];
    let (project, cache) = dsi_project_sources(
        root,
        2,
        WIFI_ARM9_C,
        include_str!("nds-touch-burst.c"),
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
        .env("RELIFT_INPUT_SCRIPT", "2+6:touch.press,2+6:touch.y=0.25,2+2:touch.x=0.265625,2+2:p1.a,4+4:touch.x=0.78515625,4+4:p1.b")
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
        got[0], 0x5453_4384,
        "old coordinate before pen move: {got:08x?}"
    );
    assert_eq!(got[2], 0x0c90, "new coordinate after pen move: {got:08x?}");
    assert_eq!(got[1], 0x8440, "first SPI word tore during pen move");
}
