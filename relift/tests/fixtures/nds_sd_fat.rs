use super::{DSI_ARM9_C, dsi_project_configure, put32, read_peeks, tiny, tools};
use std::path::PathBuf;

struct Scratch(PathBuf);

impl Drop for Scratch {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

#[test]
fn lifted_arm7_walks_sd_fat_and_reads_updated_second_cluster_after_reopen() {
    if !tools() {
        relift_build::skip_test("clang, ld.lld or llvm-objcopy is not on PATH");
        return;
    }
    let scratch = Scratch(tiny::scratch("e2e-nds-dsi-sd-fat"));
    let root = &scratch.0;
    let sd = root.join("card");
    std::fs::create_dir_all(&sd).expect("private removable card folder");
    let seed = sd.join("path.bin");
    let mut data = vec![0x67; 32768 + 512];
    put32(&mut data, 0, 0x2255_9988);
    put32(&mut data, 32768, 0x1122_3344);
    put32(&mut data, 32768 + 508, 0xDEAD_BEEF);
    relift_cache::write_if_changed(&seed, &data).expect("synthetic file seed");
    let addresses = [
        0x0210_0040,
        0x0210_0044,
        0x0210_0048,
        0x0210_004C,
        0x0210_0050,
        0x0210_0054,
        0x0210_0058,
        0x0210_005C,
        0x0210_0060,
        0x0210_0064,
    ];
    let (project, cache) = dsi_project_configure(
        root,
        2,
        DSI_ARM9_C,
        include_str!("nds-sd-fat.c"),
        &addresses,
        |image| {
            put32(image, 0x1B8, 0x0004_0007);
            relift_nds_formats::synth::fix_crcs(image);
        },
    );
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(
        stderr.contains("in 3 units, 0 instructions not lifted"),
        "{stderr}"
    );
    let executable = root.join("cache/projects/sample/build/host/sample");
    let settings = root.join("settings.json");
    relift_cache::write_if_changed(&settings, b"{}").expect("private empty settings");
    let sd_setting = format!("dsi.sd={}", sd.display());
    for expected_before in [0x1122_3344, 0x1122_3399] {
        let out = relift_proc::command(&executable)
            .current_dir(root)
            .env("RELIFT_NDS_SD", &sd)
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
                "--relift-set",
                "dsi.nand=",
                "--relift-set",
                sd_setting.as_str(),
                "--relift-settings",
            ])
            .arg(&settings)
            .output()
            .expect("the lifted SD program runs");
        let stdout = String::from_utf8_lossy(&out.stdout);
        let stderr = String::from_utf8_lossy(&out.stderr);
        assert!(
            out.status.success()
                && stderr.contains("the program turned the console off at tick")
                && stderr.contains("unfound 0"),
            "{stdout}{stderr}"
        );
        assert_eq!(
            read_peeks(&stdout, &addresses),
            [
                0x5100_0000,
                0x2255_9988,
                expected_before,
                0xDEAD_BEEF,
                0x1122_3399,
                0x0040_0600,
                0x0600,
                0x2000_0900,
                0x0900,
                0x0900,
            ],
            "{stdout}{stderr}"
        );
    }
    assert!(sd.join(".relift-sd").is_dir());
    assert_eq!(std::fs::read(&seed).expect("seed file unchanged"), data);
}
