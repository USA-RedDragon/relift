#[path = "../tiny/rustlib.rs"]
mod rustlib;

use super::{disc, tiny};
use std::path::Path;

#[test]
fn gamecube_links_a_pinned_flipper_archive_without_cargo() {
    let Some(archive) = std::env::var_os("RELIFT_TEST_FLIPPER_ARCHIVE") else {
        relift_build::skip_test("no RELIFT_TEST_FLIPPER_ARCHIVE supplied");
        return;
    };
    let root = tiny::scratch("e2e-flipper-prebuilt");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).unwrap();
    let image = root.join("test.iso");
    relift_cache::write_if_changed(&image, &disc()).unwrap();
    let bin = rustlib::no_cargo(&root);
    let runtime = rustlib::runtime_only(&root);
    let cache = root.join("cache");
    let common = [
        "--cache-dir",
        cache.to_str().unwrap(),
        "--runtime-dir",
        runtime.to_str().unwrap(),
        "-j",
        "2",
    ];
    let env = [("PATH", bin.to_str().unwrap()), ("RELIFT_TEST_SEED", "off")];
    rustlib::checked(tiny::relift_env(
        &project,
        &[&common[..], &["import", image.to_str().unwrap()]].concat(),
        &env,
    ));
    let resources = rustlib::checked(tiny::relift_env(
        &project,
        &[&common[..], &["settings", "--resources", "host"]].concat(),
        &env,
    ));
    let resources: serde_json::Value = serde_json::from_slice(&resources.stdout).unwrap();
    assert_eq!(resources["tools"]["Flipper library"], false);
    let handoff = rustlib::handoff(&root, Path::new(&archive), "std");
    let run = |pin: &serde_json::Value, action: &str| {
        tiny::relift_env(
            &project,
            &[&common[..], &[action]].concat(),
            &[
                env[0],
                env[1],
                ("RELIFT_FLIPPER_COMPONENT", &pin.to_string()),
            ],
        )
    };
    let boot = rustlib::checked(run(&handoff, "run"));
    assert!(String::from_utf8_lossy(&boot.stderr).contains("apploader completed 1 reads"));
    assert!(project.join("save/GZZE00.card.raw").is_file());
    let mut wrong = handoff.clone();
    wrong["features"] = serde_json::json!([]);
    rustlib::rejects_pin(
        run(&wrong, "build"),
        "RELIFT_FLIPPER_COMPONENT",
        "features must",
    );
    let mut wrong = handoff;
    wrong["sha256"] = "00".repeat(32).into();
    rustlib::rejects_pin(
        run(&wrong, "build"),
        "RELIFT_FLIPPER_COMPONENT",
        "does not match the selected pin",
    );
    std::fs::remove_dir_all(root).unwrap();
}
