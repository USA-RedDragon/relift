use super::{DSI_ARM9_C, dsi_project_configure, put32, read_peeks, tiny, tools};
use std::path::PathBuf;

struct Scratch(PathBuf);

impl Drop for Scratch {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

fn digest(data: &[u8]) -> u32 {
    data.iter().fold(2166136261u32, |h, &b| {
        (h ^ u32::from(b)).wrapping_mul(16777619)
    })
}

#[test]
fn lifted_arm7_negotiates_the_synthetic_mmc_register_profile() {
    if !tools() {
        relift_build::skip_test("clang, ld.lld or llvm-objcopy is not on PATH");
        return;
    }
    let scratch = Scratch(tiny::scratch("e2e-nds-dsi-mmc-registers"));
    let root = &scratch.0;
    let path = root.join("synthetic-mmc.img");
    let mut image = vec![0u8; 8192 * 512];
    image[446 + 4] = 0x06;
    put32(&mut image, 446 + 8, 1);
    put32(&mut image, 446 + 12, 8191);
    image[510..512].copy_from_slice(&[0x55, 0xaa]);
    let vbr = &mut image[512..1024];
    vbr[11..17].copy_from_slice(&[0, 2, 1, 1, 0, 2]);
    vbr[21] = 0xf8;
    vbr[510..].copy_from_slice(&[0x55, 0xaa]);
    let vbr_hash = digest(vbr);
    image[1024..1536].fill(0xa7);
    let next_hash = digest(&image[1024..1536]);
    relift_cache::write_if_changed(&path, &image).expect("authored clear MMC fixture");
    let addresses = std::array::from_fn::<_, 37, _>(|i| 0x0210_0040 + i as u32 * 4);
    let (project, cache) = dsi_project_configure(
        root,
        2,
        DSI_ARM9_C,
        include_str!("nds-mmc-profile.c"),
        &addresses,
        |rom| {
            put32(rom, 0x1b8, 0x0004_0007);
            relift_nds_formats::synth::fix_crcs(rom);
        },
    );
    let build = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&build.stderr);
    assert!(build.status.success(), "{stderr}");
    assert!(stderr.contains("0 instructions not lifted"), "{stderr}");
    let settings = root.join("settings.json");
    relift_cache::write_if_changed(&settings, b"{}").expect("private empty settings");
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
            "4000000",
            "--relift-set",
            "dsi.sd=",
            "--relift-set",
        ])
        .arg(format!("dsi.nand={}", path.display()))
        .arg("--relift-settings")
        .arg(&settings)
        .output()
        .expect("the lifted MMC program runs");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(
        out.status.success()
            && stderr.contains("the program turned the console off at tick")
            && stderr.contains("unfound 0"),
        "{stdout}{stderr}"
    );
    let got = read_peeks(&stdout, &addresses);
    assert_eq!(got[0], 0x4d4d_0000, "probe did not finish: {got:08x?}");
    let mut ext = [0u8; 512];
    ext[192] = 2;
    ext[194] = 2;
    ext[196] = 1;
    ext[212..216].copy_from_slice(&8192u32.to_le_bytes());
    ext[504] = 1;
    let reset_ext = digest(&ext);
    ext[185] = 1;
    let high_speed_ext = digest(&ext);
    let expected = [
        0x4d4d_0000,
        0x00ff_8080,
        0x80ff_8080,
        0x0000_0110,
        0x4654_1000,
        0x5245_4c49,
        0x0000_0100,
        0x0400,
        0x800a_4000,
        0xffc0_007f,
        0x320f_5901,
        0x0090_0e00,
        0x0600,
        0x0900,
        reset_ext,
        0x0900,
        0x0900,
        high_speed_ext,
        0x0900,
        0x0980,
        0x0900,
        0x0900,
        reset_ext,
        vbr_hash,
        0x0600,
        1 << 22,
        0x0600,
        0x0600,
        0x8000_0900,
        0x0900,
        reset_ext,
        0x0900,
        1 << 24,
        vbr_hash,
        (1 << 24) | 4,
        next_hash,
        0x0900,
    ];
    assert_eq!(got, expected, "synthetic MMC reply transcript");
    assert_eq!(std::fs::read(&path).expect("private MMC fixture"), image);
}
