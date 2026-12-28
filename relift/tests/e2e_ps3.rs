//! The PlayStation 3 SDK sample hello-spu-simd through the common CLI:
//! imported as a game tree with a `PARAM.SFO`, built and run headless; the
//! file the program writes under `/dev_hdd0` must equal the sample's
//! expected output. A SELF is refused at import with a request to decrypt
//! it. Our own rsx_tri, built by the command with the NV40 shader
//! translator, draws a triangle and a quad on the host's Vulkan device
//! (lavapipe in CI) and writes the pixels it reads back after the draws.
mod tiny;

use std::path::Path;

const ELF: &[u8] = include_bytes!("../../guests/ps3/guest/tests/ps3/hello_spu_simd.elf");
const EXPECTED: &str = include_str!("../../guests/ps3/guest/tests/ps3/expected.txt");
const RSX_TRI: &[u8] = include_bytes!("../../guests/ps3/guest/tests/ps3/rsx_tri/rsx_tri.elf");
const RSX_TRI_EXPECTED: &str =
    include_str!("../../guests/ps3/guest/tests/ps3/rsx_tri/expected.txt");

fn relift(project: &Path, cache: &str, args: &[&str]) -> (bool, String) {
    relift_with(project, cache, args, &[])
}

fn relift_with(project: &Path, cache: &str, args: &[&str], env: &[(&str, &str)]) -> (bool, String) {
    let mut cmd = vec!["--cache-dir", cache, "-j", "4"];
    cmd.extend(args);
    let mut vars = vec![("RELIFT_AUDIO", "null")];
    vars.extend(env);
    let out = tiny::relift_env(project, &cmd, &vars);
    let log = format!(
        "{}{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
    (out.status.success(), log)
}

fn never_appimage(project: &Path) {
    let manifest = project.join("relift.toml");
    let mut text = std::fs::read_to_string(&manifest).expect("manifest");
    text.push_str("\n[package]\nappimage = \"never\"\n");
    relift_cache::write_if_changed(&manifest, text.as_bytes()).expect("manifest");
}

#[test]
fn a_game_tree_imports_builds_and_runs_headless() {
    let root = tiny::scratch("ps3-tree");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("project");
    let game = root.join("disc/PS3_GAME");
    let sfo = relift_ps3_formats::Sfo {
        entries: vec![
            (
                "TITLE".into(),
                relift_ps3_formats::sfo::Value::Text("Hello SPU".into()),
            ),
            (
                "TITLE_ID".into(),
                relift_ps3_formats::sfo::Value::Text("TEST00001".into()),
            ),
        ],
    };
    std::fs::create_dir_all(game.join("USRDIR")).expect("tree");
    relift_cache::write_if_changed(&game.join("PARAM.SFO"), &sfo.to_bytes()).expect("sfo");
    relift_cache::write_if_changed(&game.join("USRDIR/EBOOT.BIN"), ELF).expect("elf");
    let cache = root.join("cache").display().to_string();
    let tree = root.join("disc").display().to_string();
    let (ok, log) = relift(&project, &cache, &["import", &tree]);
    assert!(ok, "{log}");
    let manifest = std::fs::read_to_string(project.join("relift.toml")).expect("manifest");
    for line in [
        "guest = \"ps3\"",
        "title = \"Hello SPU\"",
        "title_id = \"TEST00001\"",
        "dev_bdvd = ",
    ] {
        assert!(manifest.contains(line), "{manifest}");
    }
    never_appimage(&project);
    let (ok, log) = relift(&project, &cache, &["build"]);
    assert!(ok, "{log}");
    assert!(log.contains("0 instructions not lifted"), "{log}");
    let out = project.join("dev_hdd0/tmp/hello_spu_simd.txt");
    let _ = std::fs::remove_file(&out);
    let (ok, log) = relift(&project, &cache, &["run"]);
    let got = std::fs::read_to_string(&out)
        .unwrap_or_else(|e| panic!("no output file ({e}); log:\n{log}"));
    assert!(got == EXPECTED, "the file differs; log:\n{log}\n{got}");
    assert!(ok, "{log}");
    assert!(!log.contains("stop"), "{log}");
    std::fs::remove_dir_all(root).expect("cleanup");
}

#[test]
fn a_drawing_program_links_the_shader_translator_and_draws() {
    let root = tiny::scratch("ps3-rsx-tri");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("project");
    let input = root.join("rsx_tri.elf");
    relift_cache::write_if_changed(&input, RSX_TRI).expect("elf");
    let cache = root.join("cache").display().to_string();
    let (ok, log) = relift(&project, &cache, &["import", &input.display().to_string()]);
    assert!(ok, "{log}");
    never_appimage(&project);
    let (ok, log) = relift(&project, &cache, &["build"]);
    assert!(ok, "{log}");
    assert!(log.contains("0 instructions not lifted"), "{log}");
    let out = project.join("dev_hdd0/tmp/rsx_tri.txt");
    let _ = std::fs::remove_file(&out);
    let device = std::env::var("RELIFT_VK_DEVICE").unwrap_or_else(|_| "llvmpipe".into());
    let (ok, log) = relift_with(
        &project,
        &cache,
        &["run"],
        &[("RELIFT_VIDEO", "headless"), ("RELIFT_VK_DEVICE", &device)],
    );
    assert!(!log.contains("not linked"), "{log}");
    if log.contains("no host Vulkan device") && std::env::var_os("RELIFT_VK_REQUIRE").is_none() {
        std::fs::remove_dir_all(root).expect("cleanup");
        relift_build::skip_optional_test(&format!("this host has no Vulkan device\n{log}"));
        return;
    }
    let got = std::fs::read_to_string(&out)
        .unwrap_or_else(|e| panic!("no output file ({e}); log:\n{log}"));
    assert!(
        got == RSX_TRI_EXPECTED,
        "the pixels differ; log:\n{log}\n{got}"
    );
    assert!(ok, "{log}");
    assert!(!log.contains("stop"), "{log}");
    std::fs::remove_dir_all(root).expect("cleanup");
}

#[test]
fn a_self_is_refused_with_a_request_to_decrypt_it() {
    let root = tiny::scratch("ps3-self");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("project");
    let input = root.join("EBOOT.BIN");
    let mut bytes = b"SCE\0".to_vec();
    bytes.resize(0x200, 0);
    relift_cache::write_if_changed(&input, &bytes).expect("self");
    let cache = root.join("cache").display().to_string();
    let (ok, log) = relift(&project, &cache, &["import", &input.display().to_string()]);
    assert!(!ok, "{log}");
    assert!(log.contains("decrypt it to an ELF first"), "{log}");
    assert!(!project.join("relift.toml").exists());
    std::fs::remove_dir_all(root).expect("cleanup");
}
