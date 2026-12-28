use super::{DSI_ARM9_C, dsi_project_configure, put32, read_peeks, tiny, tools};
use std::path::PathBuf;

struct Scratch(PathBuf);

impl Drop for Scratch {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

#[test]
fn dsiware_installed_public_and_private_saves_stay_distinct_across_relaunch() {
    if !tools() {
        relift_build::skip_test("clang, ld.lld or llvm-objcopy is not on PATH");
        return;
    }
    let scratch = Scratch(tiny::scratch("e2e-nds-dsiware-saves"));
    let root = &scratch.0;
    let nand = root.join("nand");
    let mut seeds = Vec::new();
    for title in ["54455354", "54455355"] {
        let dir = nand.join("main/title/00030004").join(title).join("data");
        std::fs::create_dir_all(&dir).expect("synthetic title save directory");
        let other_title = u32::from(title == "54455355") << 28;
        for (name, size, word) in [
            ("private.sav", 512, 0x5052_5631u32),
            ("public.sav", 1024, 0x5055_4231),
        ] {
            let mut data = vec![0x67; size];
            put32(&mut data, 0, word ^ other_title);
            let path = dir.join(name);
            relift_cache::write_if_changed(&path, &data).expect("synthetic save seed");
            seeds.push((path, data));
        }
    }
    let addresses = [0x0210_0040, 0x0210_0044, 0x0210_0048, 0x0210_004C];
    let (project, cache) = dsi_project_configure(
        root,
        3,
        DSI_ARM9_C,
        include_str!("nds-installed-saves.c"),
        &addresses,
        |image| {
            put32(image, 0x1B4, 0x10);
            put32(image, 0x1B8, 0x0004_0007);
            put32(image, 0x1D4, 0x0210_2000);
            put32(image, 0x238, 1024);
            put32(image, 0x23C, 512);
            relift_nds_formats::synth::fix_crcs(image);
        },
    );
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    let executable = root.join("cache/projects/sample/build/host/sample");
    let settings = root.join("settings.toml");
    relift_cache::write_if_changed(&settings, b"").expect("private empty settings");
    for expected in [
        [0x5052_5631, 0x5055_4231, 3, 15],
        [0x5052_5632, 0x5055_4232, 0, 15],
    ] {
        let out = relift_proc::command(&executable)
            .current_dir(root)
            .env("RELIFT_NDS_NAND", &nand)
            .env("RELIFT_NDS_CONSOLE", "dsi")
            .env("RELIFT_DSI_MIC", "false")
            .env_remove("RELIFT_NDS_SD")
            .env_remove("RELIFT_DSI_CAMERA_IMAGE")
            .args([
                "--headless",
                "--no-save",
                "--stats",
                "--max-ticks",
                "200000000",
                "--relift-set",
                "dsi.sd=",
                "--relift-settings",
            ])
            .arg(&settings)
            .output()
            .expect("the lifted title runs");
        let stdout = String::from_utf8_lossy(&out.stdout);
        let stderr = String::from_utf8_lossy(&out.stderr);
        assert!(
            out.status.success() && stderr.contains("the program turned the console off at tick"),
            "{stdout}{stderr}"
        );
        assert_eq!(
            read_peeks(&stdout, &addresses),
            expected,
            "{stdout}{stderr}"
        );
    }
    assert!(nand.join(".relift-nand").is_dir());
    for (path, original) in seeds {
        assert_eq!(
            std::fs::read(path).expect("save seed was not removed"),
            original
        );
    }
}
