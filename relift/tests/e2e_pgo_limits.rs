//! Unsupported profile builds must fail before touching the build inputs.
mod tiny;

#[test]
fn wasi_and_cartridge_profiles_are_rejected_before_loading_build_inputs() {
    let root = tiny::scratch("pgo-target-limits");
    relift_cache::write_if_changed(&root.join("input.wasm"), b"not a wasm module").unwrap();
    let wasi = tiny::relift_env(
        &root,
        &["build", "--target", "wasm32-wasip1", "--profile-generate"],
        &[("RELIFT_TEST_SEED", "off")],
    );
    let err = String::from_utf8_lossy(&wasi.stderr);
    assert!(
        !wasi.status.success()
            && err.contains("profile builds are not available for wasm32-wasip1"),
        "{err}"
    );
    relift_cache::write_if_changed(&root.join("relift.toml"), b"[game]\nguest = \"gb\"\n").unwrap();
    let gb = tiny::relift_env(
        &root,
        &["build", "--profile-use", "not-a-profile.profdata"],
        &[("RELIFT_TEST_SEED", "off")],
    );
    let err = String::from_utf8_lossy(&gb.stderr);
    assert!(
        !gb.status.success() && err.contains("profile builds are for Switch projects"),
        "{err}"
    );
    assert!(
        !err.contains("not-a-profile.profdata"),
        "profile must not be opened: {err}"
    );
}
