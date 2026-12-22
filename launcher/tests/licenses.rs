//! The bare native executable must carry complete notices without starting the UI.
use std::{fs, path::Path};

#[test]
fn launcher_dependency_document_includes_relift_core_terms() {
    let notices = include_str!(concat!(env!("OUT_DIR"), "/launcher-dependency-notices.txt"));
    assert!(notices.contains(include_str!("../../LICENSE")));
}

#[test]
fn generated_game_notices_preserve_runtime_inventory_and_extra_files() {
    let spec: serde_json::Value =
        serde_json::from_str(include_str!("../../relift/licenses/runtime-notices.json")).unwrap();
    let games: Vec<serde_json::Value> = serde_json::from_str(include_str!(concat!(
        env!("OUT_DIR"),
        "/launcher-game-notices.json"
    )))
    .unwrap();
    let mut rows = games.iter();
    for entry in spec["components"].as_array().unwrap() {
        if entry["name"] == "relift runtime" {
            continue; // The launcher lists its installed runtime separately.
        }
        let row = rows.next().expect("missing game notice");
        assert_eq!(row["name"], entry["name"]);
        assert_eq!(row["group"], entry["group"]);
        let mut files = row["files"].as_array().unwrap().iter();
        let primary = if entry["name"] == "AppImage type 2 runtime" {
            "relift/licenses/appimage-runtime/appimage-runtime-NOTICES.txt"
        } else {
            entry["notice"].as_str().unwrap()
        };
        let extras = entry["also"].as_array().into_iter().flatten();
        for path in std::iter::once(primary).chain(extras.map(|p| p.as_str().unwrap())) {
            let file = files.next().expect("missing game notice file");
            let source = Path::new(env!("CARGO_MANIFEST_DIR")).join("..").join(path);
            assert_eq!(file["text"], fs::read_to_string(source).unwrap(), "{path}");
        }
        assert!(files.next().is_none());
    }
    assert!(rows.next().is_none());
}

#[test]
fn licenses_prints_complete_embedded_notices_without_initializing_the_launcher() {
    let home = tempfile::tempdir().unwrap();
    let output = relift_proc::command(env!("CARGO_BIN_EXE_relift-launcher"))
        .arg("--licenses")
        .env_remove("DISPLAY")
        .env_remove("WAYLAND_DISPLAY")
        .env_remove("WAYLAND_SOCKET")
        .env_remove("XDG_RUNTIME_DIR")
        .env("HOME", home.path())
        .env("USERPROFILE", home.path())
        .env("XDG_DATA_HOME", home.path())
        .env("APPDATA", home.path())
        .env("LOCALAPPDATA", home.path())
        .current_dir(home.path())
        .output()
        .unwrap();
    assert!(
        output.status.success(),
        "status: {}; stderr: {}",
        output.status,
        String::from_utf8_lossy(&output.stderr)
    );
    assert!(
        output.stderr.is_empty(),
        "{}",
        String::from_utf8_lossy(&output.stderr)
    );
    let mut expected = Vec::new();
    for (name, path) in [
        ("NOTICE", "NOTICE"),
        ("COPYING", "COPYING"),
        ("FONT-NOTICES", "licenses/FONT-NOTICES"),
        (
            "verbatimfonttexts/UFL.txt",
            "licenses/verbatimfonttexts/UFL.txt",
        ),
        (
            "verbatimfonttexts/OFL.txt",
            "licenses/verbatimfonttexts/OFL.txt",
        ),
        (
            "verbatimfonttexts/Hack-Regular.txt",
            "licenses/verbatimfonttexts/Hack-Regular.txt",
        ),
        (
            "verbatimfonttexts/emoji-icon-font-mit-license.txt",
            "licenses/verbatimfonttexts/emoji-icon-font-mit-license.txt",
        ),
    ] {
        expected.extend_from_slice(format!("===== {name} =====\n").as_bytes());
        expected.extend(fs::read(Path::new(env!("CARGO_MANIFEST_DIR")).join(path)).unwrap());
        expected.push(b'\n');
    }
    assert!(output.stdout.starts_with(&expected));
    let text = std::str::from_utf8(&output.stdout[expected.len()..]).unwrap();
    assert!(text.contains("===== Launcher dependency notices ====="));
    for package in ["egui", "wasm-bindgen"] {
        assert!(
            text.contains(&format!("\n===== {package} ")),
            "missing {package} from the shared native/browser inventory"
        );
    }
    let pinned = include_str!("../notices/egui-0.35.0/LICENSE-MIT").trim_end();
    assert!(
        text.contains(pinned),
        "the dependency text must ship verbatim"
    );
    assert_eq!(
        fs::read_dir(home.path()).unwrap().count(),
        0,
        "--licenses must not initialize launcher storage"
    );
}
