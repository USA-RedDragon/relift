//! The bare native executable must carry complete notices without starting the UI.
use std::{fs, path::Path, process::Command};

#[test]
fn licenses_prints_complete_embedded_notices_without_initializing_the_launcher() {
    let home = tempfile::tempdir().unwrap();
    let output = Command::new(env!("CARGO_BIN_EXE_relift-launcher"))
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
    for name in [
        "FONT-NOTICES",
        "verbatimfonttexts/UFL.txt",
        "verbatimfonttexts/OFL.txt",
        "verbatimfonttexts/Hack-Regular.txt",
        "verbatimfonttexts/emoji-icon-font-mit-license.txt",
    ] {
        expected.extend_from_slice(format!("===== {name} =====\n").as_bytes());
        expected.extend(
            fs::read(
                Path::new(env!("CARGO_MANIFEST_DIR"))
                    .join("licenses")
                    .join(name),
            )
            .unwrap(),
        );
        expected.push(b'\n');
    }
    assert_eq!(
        output.stdout, expected,
        "notices must be byte-for-byte complete and ordered"
    );
    assert_eq!(
        fs::read_dir(home.path()).unwrap().count(),
        0,
        "--licenses must not initialize launcher storage"
    );
}
