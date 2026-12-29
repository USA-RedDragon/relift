use super::{WIFI_ARM9_C, dsi_project_sources, read_peeks, tiny, tools};
use std::path::PathBuf;

struct Scratch(PathBuf);

impl Drop for Scratch {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

#[test]
fn lifted_arm7_wmix_heartbeat_echoes_only_valid_challenges() {
    if !tools() {
        relift_build::skip_test("clang, ld.lld or llvm-objcopy is not on PATH");
        return;
    }
    let addresses = std::array::from_fn::<_, 13, _>(|i| 0x0210_0040 + i as u32 * 4);
    for (case, len, extension) in [
        ("echo", 14, 0x2008),
        ("short", 13, 0x2008),
        ("long", 15, 0x2008),
        ("unknown", 14, 0x20fe),
        ("high", 14, 0x1_2008),
    ] {
        let scratch = Scratch(tiny::scratch(&format!("e2e-nds-wmix-{case}")));
        let root = &scratch.0;
        let arm7 = format!(
            "#define REQUEST_LENGTH {len}\n#define EXTENSION {extension}\n{}",
            include_str!("nds-wmix-heartbeat.c")
        );
        let (project, cache) = dsi_project_sources(root, 2, WIFI_ARM9_C, &arm7, &addresses, false);
        let build = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
        let stderr = String::from_utf8_lossy(&build.stderr);
        assert!(build.status.success(), "{case}: {stderr}");
        assert!(stderr.contains("0 instructions not lifted"), "{stderr}");
        let settings = root.join("settings.json");
        relift_cache::write_if_changed(&settings, b"{}").expect("private settings");
        let out = relift_proc::command(root.join("cache/projects/sample/build/host/sample"))
            .current_dir(root)
            .env("RELIFT_DSI_MIC", "false")
            .env_remove("RELIFT_DSI_CAMERA_IMAGE")
            .args([
                "--headless",
                "--no-save",
                "--stats",
                "--console",
                "dsi",
                "--max-ticks",
                "2000000",
                "--relift-settings",
            ])
            .arg(settings)
            .output()
            .expect("the lifted WMIX program runs");
        let stdout = String::from_utf8_lossy(&out.stdout);
        let stderr = String::from_utf8_lossy(&out.stderr);
        let got = read_peeks(&stdout, &addresses);
        assert_eq!(
            got[1], 0x5354_4152,
            "{case} never finished startup: {stdout}{stderr}"
        );
        if case != "echo" {
            assert!(
                !out.status.success()
                    && stderr.contains("DSi SDIO: unsupported offline radio mailbox request"),
                "{case}: {stdout}{stderr}"
            );
            assert_eq!(got[0], 0, "{case} reached guest shutdown");
            assert_eq!(got[12], 0, "{case} first send returned");
            continue;
        }
        assert!(
            out.status.success()
                && stderr.contains("the program turned the console off at tick")
                && stderr.lines().any(|line| {
                    line.starts_with("relift-nds: arm7 tick ") && line.contains(", unfound 0,")
                }),
            "valid challenge stopped after startup: {stdout}{stderr}"
        );
        assert_eq!(
            got,
            [
                0x574d_0000,
                0x5354_4152,
                0x000e_0001,
                0x000e_0001,
                0x3007_1010,
                0x1357_9bdf,
                0xace0_2468,
                0x000e_0001,
                0x000e_0001,
                0x3007_1010,
                0x89ab_cdef,
                0xfdb9_7531,
                0x5345_4e54,
            ],
            "ordered WMIX lookahead and FIFO transcript"
        );
    }
}
