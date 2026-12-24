//! The PlayStation 3 SDK sample hello-spu-simd through the common CLI:
//! imported as a game tree with a `PARAM.SFO`, built and run headless; the
//! file the program writes under `/dev_hdd0` must equal the sample's
//! expected output. A SELF is refused at import with a request to decrypt
//! it.
mod tiny;

use std::path::Path;

const ELF: &[u8] = include_bytes!("../../guests/ps3/guest/tests/ps3/hello_spu_simd.elf");
const EXPECTED: &str = include_str!("../../guests/ps3/guest/tests/ps3/expected.txt");

fn relift(project: &Path, cache: &str, args: &[&str]) -> (bool, String) {
    let mut cmd = vec!["--cache-dir", cache, "-j", "4"];
    cmd.extend(args);
    let out = tiny::relift_env(project, &cmd, &[("RELIFT_AUDIO", "null")]);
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
