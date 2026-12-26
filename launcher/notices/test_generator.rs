#[path = "../tests/fixtures/files.rs"]
mod files;
#[path = "generate.rs"]
mod generate;

use base64::{engine::general_purpose::STANDARD, Engine as _};
use files::copy_fixture;
use flate2::{write::GzEncoder, Compression};
use serde_json::{json, Value};
use sha2::{Digest, Sha256, Sha512};
use std::{
    env, fs, io,
    path::{Path, PathBuf},
};
use tar::{Builder, Header};

fn fixture() -> tempfile::TempDir {
    let parent = env::var_os("TMPDIR").map_or_else(
        || {
            option_env!("CARGO_MANIFEST_DIR")
                .map_or_else(|| PathBuf::from("launcher"), PathBuf::from)
                .join("notices")
        },
        PathBuf::from,
    );
    tempfile::tempdir_in(parent).unwrap()
}

fn write_fixture(path: impl AsRef<Path>, bytes: impl AsRef<[u8]>) -> io::Result<()> {
    relift_cache::write_if_changed(path.as_ref(), bytes.as_ref()).map(|_| ())
}

fn archive(label: &str, files: &[(&str, &str)]) -> Vec<u8> {
    let mut out = Builder::new(GzEncoder::new(Vec::new(), Compression::fast()));
    for (path, content) in files {
        let mut header = Header::new_gnu();
        header.set_mode(0o644);
        header.set_size(content.len() as u64);
        out.append_data(&mut header, format!("{label}/{path}"), content.as_bytes())
            .unwrap();
    }
    out.into_inner().unwrap().finish().unwrap()
}

fn checksum(raw: &[u8]) -> String {
    Sha256::digest(raw)
        .iter()
        .map(|byte| format!("{byte:02x}"))
        .collect()
}

fn lock_entry(name: &str, version: &str, checksum: &str) -> String {
    format!(
        r#"[[package]]
name = "{name}"
version = "{version}"
source = "registry+https://github.com/rust-lang/crates.io-index"
checksum = "{checksum}"
"#
    )
}

fn cargo_identity_frame(payload: &str) -> String {
    let payload = format!("{payload}\n");
    let id = "launcher-cargo-identities";
    format!(
        "<!-- relift:cargo-identities-v1 {id} {} {} -->\n<!--\n{payload}-->\n<!-- relift:end-cargo-identities-v1 {id} -->",
        payload.len(),
        checksum(payload.as_bytes()),
    )
}

fn rejects_edited_identity(edit: impl FnOnce(&str) -> (String, bool)) {
    let root = fixture();
    let launcher = root.path().join("launcher");
    let docs = root.path().join("docs/project");
    fs::create_dir(&launcher).unwrap();
    fs::create_dir_all(&docs).unwrap();
    let lock = format!(
        "version = 4\n{}{}",
        lock_entry("accesskit", "0.1.0", &"0".repeat(64)),
        lock_entry("demo", "1.2.3", &"0".repeat(64)),
    );
    write_fixture(launcher.join("Cargo.lock"), &lock).unwrap();
    let digest = checksum(lock.as_bytes());
    let targets = r#"{"x86_64-unknown-linux-gnu":[["accesskit","0.1.0"],["demo","1.2.3"]]}"#;
    let payload = format!(r#"{{"lock_sha256":"{digest}","targets":{targets}}}"#);
    let frame = cargo_identity_frame(&payload);
    let accesskit = "| accesskit | 0.1.0 | MIT | x86_64-unknown-linux-gnu |  |\n";
    let page = format!(
        "## Relift launcher Rust dependencies\n\nInventory: cargo\nLockfile SHA-256: {digest}\n\n\
         {frame}\n\n\
         | Name | Version | License expression | Release targets | Full texts |\n\
         | --- | --- | --- | --- | --- |\n\
         {accesskit}| demo | 1.2.3 | MIT | x86_64-unknown-linux-gnu |  |\n"
    );
    let path = docs.join("third-party-licenses.md");
    let home = root.path().join("uncached");
    let build = || generate::generate(&launcher, &home, None, |_| {});
    write_fixture(&path, &page).unwrap();
    let rows: Vec<Value> = serde_json::from_slice(&build().unwrap()).unwrap();
    assert_eq!(rows.len(), 2);

    let (changed, remove_row) = edit(&payload);
    assert_ne!(changed, payload);
    let mut changed_page = page.replacen(&payload, &changed, 1);
    if remove_row {
        changed_page = changed_page.replace(accesskit, "");
    }
    write_fixture(&path, changed_page).unwrap();
    let error = build()
        .expect_err("edited Cargo identity bytes must be rejected")
        .to_string();
    assert!(
        error.contains("launcher-cargo-identities") && error.contains("hash or byte length"),
        "{error}"
    );
}

#[test]
fn cargo_identity_rejects_added_whitespace() {
    rejects_edited_identity(|payload| (format!(" {payload}"), false));
}

#[test]
fn cargo_identity_rejects_same_length_key_reorder() {
    rejects_edited_identity(|payload| {
        let (digest, targets) = payload[1..payload.len() - 1]
            .split_once(",\"targets\":")
            .unwrap();
        let changed = format!(r#"{{"targets":{targets},{digest}}}"#);
        assert_eq!(changed.len(), payload.len());
        (changed, false)
    });
}

#[test]
fn cargo_identity_rejects_length_changing_json_escape() {
    rejects_edited_identity(|payload| (payload.replace("accesskit", r"\u0061ccesskit"), false));
}

#[test]
fn cargo_identity_rejects_removal_from_frame_and_table_with_unchanged_lock() {
    rejects_edited_identity(|payload| (payload.replace(r#"["accesskit","0.1.0"],"#, ""), true));
}

#[test]
fn canonical_page_drives_launcher_rows_and_rejects_lockfile_drift() {
    let root = fixture();
    let launcher = root.path().join("launcher");
    let docs = root.path().join("docs/project");
    fs::create_dir(&launcher).unwrap();
    fs::create_dir_all(&docs).unwrap();
    let lock = format!(
        "version = 4\n{}{}",
        lock_entry("demo", "1.2.3", &"0".repeat(64)),
        lock_entry("build-only", "1.0.0", &"0".repeat(64))
    );
    let lock_path = launcher.join("Cargo.lock");
    write_fixture(&lock_path, &lock).unwrap();
    let digest = checksum(lock.as_bytes());
    let zstd = "Embedded C license\n";
    let runtime = "Runtime license\n";
    let zstd_hash = checksum(zstd.as_bytes());
    let runtime_hash = checksum(runtime.as_bytes());
    let ids =
        json!({"lock_sha256": digest, "targets": {"wasm32-unknown-unknown": [["demo", "1.2.3"]]}});
    let frame = cargo_identity_frame(&ids.to_string());
    let page = format!("# Third-party licenses\n\n<!-- docgen:output exec=\"scripts/licenses/render.sh\" code=false -->\n<!-- relift:component bundled-zstd {} {zstd_hash} -->\n## bundled-zstd\n\nName: zstd embedded C\nVersion: reviewed pin\nSPDX: BSD-3-Clause\nSource: https://example.com/zstd\nArtifacts: launcher\n\n```text\n{zstd}```\n<!-- relift:end-component bundled-zstd -->\n\n<!-- relift:component runtime-only {} {runtime_hash} -->\n## runtime-only\n\nName: Runtime only\nVersion: 3.0\nSPDX: MIT\nSource: https://example.com/runtime\nArtifacts: runtime\n\n```text\n{runtime}```\n<!-- relift:end-component runtime-only -->\n\n## Relift launcher Rust dependencies\n\nInventory: cargo\nLockfile SHA-256: {digest}\n\n{frame}\n\n| Name | Version | License expression | Release targets | Full texts |\n| --- | --- | --- | --- | --- |\n| demo | 1.2.3 | MIT | wasm32-unknown-unknown | [COPYING](#launcher-text-001) |\n\n### launcher text 001\n\nSources: COPYING\n\n```text\nExact shared text\n```\n", zstd.len(), runtime.len());
    let page_path = docs.join("third-party-licenses.md");
    let end = "<!-- /docgen:output -->\n";
    write_fixture(&page_path, format!("{page}{end}")).unwrap();
    let home = root.path().join("cargo-home");
    let build = || generate::generate(&launcher, &home, None, |_| {});
    let rows: Vec<Value> = serde_json::from_slice(&build().unwrap()).unwrap();
    assert_eq!(rows.len(), 2);
    assert_eq!(rows[0]["name"], "demo");
    assert_eq!(rows[0]["files"][0]["text"], "Exact shared text\n");
    assert_eq!(rows[1]["name"], "zstd embedded C");
    assert_eq!(rows[1]["source"], "https://example.com/zstd");

    // An orphaned row and an omitted/replaced row must fail even in small tables.
    let orphan = page.replace("\n| demo |", "\n\n| demo |");
    write_fixture(&page_path, format!("{orphan}{end}")).unwrap();
    assert!(build().unwrap_err().to_string().contains("orphaned row"));
    let changed = page.replace("| demo | 1.2.3 |", "| build-only | 1.0.0 |");
    write_fixture(&page_path, format!("{changed}{end}")).unwrap();
    let error = build().unwrap_err().to_string();
    assert!(
        error.contains("inventory drift") && error.contains("build-only"),
        "{error}"
    );
    let mut stale = ids.clone();
    stale["lock_sha256"] = json!("0".repeat(64));
    let stale_frame = cargo_identity_frame(&stale.to_string());
    for (replacement, diagnostic) in [
        (stale_frame, "identity frame lock SHA-256 differs"),
        (String::new(), "missing launcher Cargo identity frame"),
        (
            format!("{frame}\n{frame}"),
            "duplicate Cargo identity frame",
        ),
        (
            cargo_identity_frame("{}"),
            "identity frame lock SHA-256 differs",
        ),
    ] {
        let changed = page.replace(&frame, &replacement);
        write_fixture(&page_path, format!("{changed}{end}")).unwrap();
        let error = build().unwrap_err().to_string();
        assert!(error.contains(diagnostic), "{error}");
    }
    write_fixture(&page_path, format!("{page}{end}")).unwrap();

    let web = launcher.join("web");
    fs::create_dir(&web).unwrap();
    let manifest = json!({"dependencies": {"web-demo": "^1.0.0"}});
    let npm_lock = json!({"lockfileVersion": 3, "packages": {
        "": manifest,
        "node_modules/web-demo": {"version": "1.0.0"},
    }})
    .to_string();
    let npm_lock_path = web.join("package-lock.json");
    write_fixture(web.join("package.json"), manifest.to_string()).unwrap();
    write_fixture(&npm_lock_path, &npm_lock).unwrap();
    let error = generate::generate(&launcher, &home, None, |_| {})
        .unwrap_err()
        .to_string();
    assert!(error.contains("missing launcher npm inventory"), "{error}");
    let npm_digest = checksum(npm_lock.as_bytes());
    let npm_section = format!("\n## Relift launcher npm dependencies\n\nInventory: npm\nLockfile SHA-256: {npm_digest}\n\n| Name | Version | License expression | Release targets | Full texts |\n| --- | --- | --- | --- | --- |\n| web-demo | 1.0.0 | Unavailable | All |  |\n");
    write_fixture(&page_path, format!("{page}{npm_section}{end}")).unwrap();
    let rows: Vec<Value> =
        serde_json::from_slice(&generate::generate(&launcher, &home, None, |_| {}).unwrap())
            .unwrap();
    assert_eq!(rows[1]["name"], "web-demo");
    write_fixture(&npm_lock_path, format!("{npm_lock}\n")).unwrap();
    let error = generate::generate(&launcher, &home, None, |_| {})
        .unwrap_err()
        .to_string();
    assert!(
        error.contains("package-lock.json") && error.contains("drift"),
        "{error}"
    );

    write_fixture(&lock_path, format!("{lock}\n# changed lock bytes\n")).unwrap();
    let error = generate::generate(&launcher, &home, None, |_| {})
        .unwrap_err()
        .to_string();
    assert!(
        error.contains("Cargo.lock") && error.contains("drift"),
        "{error}"
    );
}

#[test]
fn canonical_launcher_cargo_inventory_rejects_reordered_missing_and_extra_rows() {
    let root = fixture();
    let launcher = root.path().join("launcher");
    let docs = root.path().join("docs/project");
    fs::create_dir(&launcher).unwrap();
    fs::create_dir_all(&docs).unwrap();
    let lock = format!(
        "version = 4\n{}{}{}",
        lock_entry("egui", "0.35.0", &"0".repeat(64)),
        lock_entry("egui-wgpu", "0.35.0", &"0".repeat(64)),
        lock_entry("build-only", "1.0.0", &"0".repeat(64)),
    );
    write_fixture(launcher.join("Cargo.lock"), &lock).unwrap();
    let digest = checksum(lock.as_bytes());
    let identities = json!({
        "lock_sha256": digest,
        "targets": {
            "x86_64-unknown-linux-gnu": [["egui", "0.35.0"], ["egui-wgpu", "0.35.0"]],
        },
    });
    let header = format!(
        "## Relift launcher Rust dependencies\n\nInventory: cargo\nLockfile SHA-256: {digest}\n\n\
         {frame}\n\n\
         | Name | Version | License expression | Release targets | Full texts |\n\
         | --- | --- | --- | --- | --- |\n",
        frame = cargo_identity_frame(&identities.to_string()),
    );
    let egui = "| egui | 0.35.0 | MIT | x86_64-unknown-linux-gnu |  |\n";
    let egui_wgpu = "| egui-wgpu | 0.35.0 | MIT | x86_64-unknown-linux-gnu |  |\n";
    let page_path = docs.join("third-party-licenses.md");
    let home = root.path().join("uncached");
    let build = || generate::generate(&launcher, &home, None, |_| {});
    write_fixture(&page_path, format!("{header}{egui}{egui_wgpu}")).unwrap();
    build().unwrap();
    let extra = "| build-only | 1.0.0 | MIT | x86_64-unknown-linux-gnu |  |\n";
    for (rows, diagnostic) in [
        (format!("{egui_wgpu}{egui}"), "row order"),
        (egui.to_owned(), "first missing: Some"),
        (
            format!("{egui}{egui_wgpu}{extra}"),
            "first unexpected: Some",
        ),
        (
            format!(
                "{}{egui_wgpu}",
                egui.replace("x86_64-unknown-linux-gnu", "wasm32-unknown-unknown")
            ),
            "row targets",
        ),
    ] {
        write_fixture(&page_path, format!("{header}{rows}")).unwrap();
        let error = build().expect_err("edited launcher crate list must fail");
        assert!(error.to_string().contains(diagnostic), "{error}");
    }
}

#[test]
#[ignore = "requires a real shared launcher Markdown inventory at RELIFT_TEST_NOTICE_MARKDOWN"]
fn shared_generator_markdown_drives_real_launcher_inventory() {
    let real_launcher = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
    let root = fixture();
    let launcher = root.path().join("launcher");
    let docs = root.path().join("docs/project");
    fs::create_dir(&launcher).unwrap();
    fs::create_dir_all(&docs).unwrap();
    copy_fixture(
        real_launcher.join("Cargo.lock"),
        launcher.join("Cargo.lock"),
    )
    .unwrap();
    let page =
        env::var_os("RELIFT_TEST_NOTICE_MARKDOWN").expect("path to real shared generator output");
    copy_fixture(page, docs.join("third-party-licenses.md")).unwrap();
    let rows: Vec<Value> = serde_json::from_slice(
        &generate::generate(&launcher, &root.path().join("uncached"), None, |_| {}).unwrap(),
    )
    .unwrap();
    // The exact committed marker/lock bytes are exercised separately. For
    // this merged candidate, also confirm every bundled row reaches the UI.
    let mut bundled: Vec<_> = rows
        .iter()
        .filter(|row| row["bundled"] == true)
        .map(|row| row["files"][0]["path"].as_str().unwrap())
        .collect();
    bundled.sort_unstable();
    assert_eq!(
        bundled,
        [
            "encoding-data",
            "libm-fdlibm",
            "uds-windows-embedded",
            "zstd-sys-c"
        ]
    );
    let files = |name: &str| {
        rows.iter()
            .filter(move |r| r["name"] == name)
            .flat_map(|r| r["files"].as_array().unwrap())
            .collect::<Vec<_>>()
    };
    assert!(files("rustix")
        .iter()
        .any(|f| f["path"] == "LICENSE-Apache-2.0_WITH_LLVM-exception"));
    assert!(files("wayland-protocols-plasma")
        .iter()
        .any(|f| f["path"] == "plasma-wayland-protocols/COPYING.LIB"));
    let wayland = files("wayland-protocols-plasma");
    for name in [
        "BSD-3-Clause.txt",
        "CC0-1.0.txt",
        "LGPL-2.1-or-later.txt",
        "MIT-CMU.txt",
        "MIT.txt",
    ] {
        let path = format!("plasma-wayland-protocols/LICENSES/{name}");
        assert!(wayland.iter().any(|f| f["path"] == path), "missing {path}");
    }
    assert!(files("epaint_default_fonts")
        .iter()
        .any(|f| f["path"] == "fonts/UFL.txt"));
    assert!(
        !files("wasm-bindgen").is_empty(),
        "browser dependencies must not be omitted"
    );
}

#[test]
#[ignore = "requires a real shared launcher Markdown inventory at RELIFT_TEST_NOTICE_MARKDOWN"]
fn shared_generator_inventory_rejects_orphaned_egui_row() {
    assert_rejects_changed_egui_row(|row| format!("\n{row}"), "orphaned");
}

#[test]
#[ignore = "requires a real shared launcher Markdown inventory at RELIFT_TEST_NOTICE_MARKDOWN"]
fn shared_generator_inventory_rejects_missing_egui_row() {
    assert_rejects_changed_egui_row(|_| String::new(), "inventory drift");
}

fn assert_rejects_changed_egui_row(change: impl FnOnce(&str) -> String, diagnostic: &str) {
    let root = fixture();
    let launcher = root.path().join("launcher");
    let docs = root.path().join("docs/project");
    fs::create_dir(&launcher).unwrap();
    fs::create_dir_all(&docs).unwrap();
    copy_fixture(
        PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("Cargo.lock"),
        launcher.join("Cargo.lock"),
    )
    .unwrap();
    let page = fs::read_to_string(env::var_os("RELIFT_TEST_NOTICE_MARKDOWN").unwrap()).unwrap();
    let launcher_section = page
        .find("\n## Relift launcher Rust dependencies\n")
        .unwrap();
    let row = page[launcher_section..]
        .split_inclusive('\n')
        .find(|line| line.starts_with("| egui | "))
        .unwrap();
    let offset = launcher_section + page[launcher_section..].find(row).unwrap();
    let mut changed = page.clone();
    changed.replace_range(offset..offset + row.len(), &change(row));
    let page_path = docs.join("third-party-licenses.md");
    let home = root.path().join("uncached");
    write_fixture(&page_path, page).unwrap();
    generate::generate(&launcher, &home, None, |_| {}).unwrap();
    write_fixture(&page_path, changed).unwrap();
    match generate::generate(&launcher, &home, None, |_| {}) {
        Ok(output) => {
            let rows: Vec<Value> = serde_json::from_slice(&output).unwrap();
            let count = rows
                .iter()
                .filter(|row| row["ecosystem"] == "cargo")
                .count();
            panic!("changed inventory unexpectedly accepted with {count} Cargo rows");
        }
        Err(error) => assert!(error.to_string().contains(diagnostic), "{error}"),
    }
}

#[test]
fn lock_drives_inventory_and_archive_notices_are_verbatim() {
    let dir = fixture();
    let launcher = dir.path();
    let home = launcher.join("cargo-home");
    let cache = home.join("registry/cache/a-cache");
    fs::create_dir_all(&cache).unwrap();
    let text = "Copyright © 2026\r\nFull license\n";
    let raw = archive("example-1.0.0", &[
        ("Cargo.toml", "[package]\nname = 'example'\nversion = '1.0.0'\nlicense = 'MIT'\nlicense-file = 'terms/custom'\n"),
        ("src/license.rs", "not an upstream notice"),
        ("native/LICENSE.MIT", text),
        ("terms/custom", "Explicit terms\n"),
    ]);
    let checksum = checksum(&raw);
    write_fixture(cache.join("example-1.0.0.crate"), raw.clone()).unwrap();
    write_fixture(cache.join("unlocked-1.0.0.crate"), raw).unwrap();
    write_fixture(
        launcher.join("Cargo.lock"),
        format!(
            "version = 4\n{}{}{}",
            lock_entry("missing-target", "4.0.0", &"0".repeat(64)),
            lock_entry("example", "1.0.0", &checksum),
            "[[package]]\nname = 'relift-launcher'\nversion = '0.0.0'\n"
        ),
    )
    .unwrap();
    let rows: Value =
        serde_json::from_slice(&generate::generate(launcher, &home, None, |_| {}).unwrap())
            .unwrap();
    assert_eq!(
        rows,
        json!([
            { "ecosystem":"cargo", "name": "example", "version": "1.0.0", "license": "MIT", "files": [
                {"path": "native/LICENSE.MIT", "text": text},
                {"path": "terms/custom", "text": "Explicit terms\n"}
            ]},
            { "ecosystem":"cargo", "name": "missing-target", "version": "4.0.0", "license": "Unavailable (locked source archive not cached)", "files": [] }
        ])
    );
    write_fixture(cache.join("example-1.0.0.crate"), b"replaced archive").unwrap();
    let err = generate::generate(launcher, &home, None, |_| {}).unwrap_err();
    assert!(
        err.to_string().contains("archive checksum differs"),
        "{err}"
    );
}

#[test]
#[ignore = "requires the real locked .crate archives in CARGO_HOME"]
fn real_archives_preserve_llvm_exceptions_and_nested_wayland_notices() {
    let launcher = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
    let home = env::var_os("CARGO_HOME")
        .map(PathBuf::from)
        .or_else(|| env::home_dir().map(|home| home.join(".cargo")))
        .unwrap();
    let rows: Vec<Value> = serde_json::from_slice(
        &generate::generate_from_archives(&launcher, &home, None, |_| {}).unwrap(),
    )
    .unwrap();
    let lock: toml::Table = fs::read_to_string(launcher.join("Cargo.lock"))
        .unwrap()
        .parse()
        .unwrap();
    for (name, paths) in [
        ("rustix", &["LICENSE-Apache-2.0_WITH_LLVM-exception"][..]),
        (
            "linux-raw-sys",
            &["LICENSE-Apache-2.0_WITH_LLVM-exception"][..],
        ),
        (
            "wayland-protocols-plasma",
            &[
                "plasma-wayland-protocols/COPYING.LIB",
                "plasma-wayland-protocols/LICENSES/BSD-3-Clause.txt",
                "plasma-wayland-protocols/LICENSES/CC0-1.0.txt",
                "plasma-wayland-protocols/LICENSES/LGPL-2.1-or-later.txt",
                "plasma-wayland-protocols/LICENSES/MIT-CMU.txt",
                "plasma-wayland-protocols/LICENSES/MIT.txt",
            ][..],
        ),
    ] {
        let mut found = false;
        for pkg in lock["package"].as_array().unwrap() {
            if pkg["name"].as_str() != Some(name) {
                continue;
            }
            found = true;
            let version = pkg["version"].as_str().unwrap();
            let label = format!("{name}-{version}");
            let raw = fs::read_dir(home.join("registry/cache"))
                .unwrap()
                .map(|root| root.unwrap().path().join(format!("{label}.crate")))
                .filter_map(|path| fs::read(path).ok())
                .find(|raw| Some(checksum(raw).as_str()) == pkg["checksum"].as_str())
                .unwrap_or_else(|| panic!("locked archive {label} is not cached"));
            let row = rows
                .iter()
                .find(|r| r["name"] == name && r["version"] == version)
                .unwrap_or_else(|| panic!("no row for {label}"));
            let mut archive = tar::Archive::new(flate2::read::GzDecoder::new(raw.as_slice()));
            let mut checked = 0;
            for member in archive.entries().unwrap() {
                use std::io::Read as _;
                let mut member = member.unwrap();
                let path = member.path().unwrap();
                let path = path.strip_prefix(&label).unwrap().to_str().unwrap();
                if !paths.contains(&path) {
                    continue;
                }
                let file = row["files"]
                    .as_array()
                    .unwrap()
                    .iter()
                    .find(|file| file["path"] == path)
                    .unwrap_or_else(|| panic!("{label}: missing {path}"));
                let mut raw = Vec::new();
                member.read_to_end(&mut raw).unwrap();
                assert_eq!(file["text"].as_str().unwrap().as_bytes(), raw);
                checked += 1;
            }
            assert_eq!(checked, paths.len(), "{label}");
        }
        assert!(found, "{name} missing from Cargo.lock");
    }
}

#[test]
fn npm_manifest_without_lock_is_not_silently_ignored() {
    let dir = fixture();
    let launcher = dir.path();
    fs::create_dir(launcher.join("web")).unwrap();
    write_fixture(
        launcher.join("web/package.json"),
        "{\"dependencies\":{\"example\":\"1.0.0\"}}",
    )
    .unwrap();
    write_fixture(launcher.join("Cargo.lock"), "version = 4\npackage = []\n").unwrap();
    let err = generate::generate(launcher, launcher, None, |_| {}).unwrap_err();
    assert!(err.to_string().contains("web/package.json"), "{err}");
}

fn npm_fixture(lock: Value) -> tempfile::TempDir {
    let dir = fixture();
    fs::create_dir(dir.path().join("web")).unwrap();
    write_fixture(dir.path().join("Cargo.lock"), "version = 4\npackage = []\n").unwrap();
    write_fixture(dir.path().join("web/package-lock.json"), lock.to_string()).unwrap();
    write_fixture(
        dir.path().join("web/package.json"),
        lock["packages"][""].to_string(),
    )
    .unwrap();
    dir
}

#[test]
fn npm_manifest_dependency_range_must_match_lock_root() {
    let dir = npm_fixture(json!({
        "lockfileVersion": 3,
        "packages": {
            "": {"name": "launcher-fixture", "version": "1.0.0", "dependencies": {"example": "^1.0.0"}},
            "node_modules/example": {"version": "1.1.0"}
        }
    }));
    write_fixture(
        dir.path().join("web/package.json"),
        r#"{"name":"launcher-fixture","version":"1.0.0","dependencies":{"example":"^2.0.0"}}"#,
    )
    .unwrap();
    let err = generate::generate(dir.path(), dir.path(), None, |_| {}).unwrap_err();
    assert!(err.to_string().contains("package.json"), "{err}");
    assert!(err.to_string().contains("dependencies"), "{err}");
}

#[test]
fn duplicate_cargo_lock_identity_cannot_disappear_from_inventory() {
    let dir = fixture();
    let row = lock_entry("duplicate", "1.0.0", &"0".repeat(64));
    write_fixture(
        dir.path().join("Cargo.lock"),
        format!("version = 4\n{row}{row}"),
    )
    .unwrap();
    let err = generate::generate(dir.path(), dir.path(), None, |_| {}).unwrap_err();
    assert!(err.to_string().contains("Cargo.lock"), "{err}");
    assert!(err.to_string().contains("duplicate"), "{err}");
}

#[test]
fn generated_inventory_rejects_wrong_ecosystem_for_same_identity() {
    let expected = [("cargo", "example", "1.0.0"), ("npm", "example", "1.0.0")];
    let correct = br#"[{"ecosystem":"cargo","name":"example","version":"1.0.0"},{"ecosystem":"npm","name":"example","version":"1.0.0"}]"#;
    generate::validate_inventory(correct, expected).unwrap();
    let drift = br#"[{"ecosystem":"cargo","name":"example","version":"1.0.0"},{"ecosystem":"cargo","name":"example","version":"1.0.0"}]"#;
    let err = generate::validate_inventory(drift, expected).unwrap_err();
    assert!(err.to_string().contains("does not match"), "{err}");
}

#[test]
fn npm_lock_v2_and_v3_inventory_excludes_dev_only_packages() {
    let integrity = "sha512-AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA==";
    for lockfile_version in [2, 3] {
        let dir = npm_fixture(json!({
            "lockfileVersion": lockfile_version,
            "packages": {
                "": {"name": "launcher-fixture", "version": "0.0.0"},
                "node_modules/example-dev": {"version": "1.0.0", "dev": true},
                "node_modules/example-runtime": {"version": "2.0.0", "integrity": integrity},
                "node_modules/example-runtime/node_modules/@scope/shared": {
                    "version": "3.0.0", "devOptional": true, "integrity": integrity
                }
            },
            "dependencies": {"v2-legacy-only": {"version": "1.0.0"}}
        }));

        let rows: Value = serde_json::from_slice(
            &generate::generate(dir.path(), dir.path(), Some(dir.path()), |_| {}).unwrap(),
        )
        .unwrap();
        let unavailable = "Unavailable (locked source archive not cached)";
        assert_eq!(
            rows,
            json!([
                {"ecosystem":"npm", "name": "@scope/shared", "version": "3.0.0", "license": unavailable, "files": []},
                {"ecosystem":"npm", "name": "example-runtime", "version": "2.0.0", "license": unavailable, "files": []}
            ])
        );
    }
}

fn npm_content(raw: &[u8]) -> (String, PathBuf) {
    let digest = Sha512::digest(raw);
    let hex: String = digest.iter().map(|byte| format!("{byte:02x}")).collect();
    let relative = PathBuf::from("_cacache/content-v2/sha512")
        .join(&hex[..2])
        .join(&hex[2..4])
        .join(&hex[4..]);
    (format!("sha512-{}", STANDARD.encode(digest)), relative)
}

#[test]
fn npm_reads_verified_archive_for_nested_alias_and_deduplicates() {
    let license = "Complete upstream copyright © 2026\r\n";
    let raw = archive(
        "package",
        &[
            (
                "package.json",
                r#"{"name":"@scope/real","version":"1.2.3","license":"SEE LICENSE IN legal/terms"}"#,
            ),
            ("legal/terms", license),
            ("NOTICE", "Additional full notice\n"),
            ("index.js", "not a notice"),
        ],
    );
    let (integrity, relative) = npm_content(&raw);
    let package = json!({"name": "@scope/real", "version": "1.2.3", "integrity": integrity});
    let dir = npm_fixture(json!({
        "lockfileVersion": 3,
        "packages": {
            "": {},
            "node_modules/example-alias": package,
            "node_modules/example-dev/node_modules/another-alias": package,
            "node_modules/example-dev": {"version": "1.0.0", "dev": true}
        }
    }));
    let archive_path = dir.path().join(relative);
    fs::create_dir_all(archive_path.parent().unwrap()).unwrap();
    write_fixture(&archive_path, raw).unwrap();
    let mut watched = Vec::new();
    let rows: Value = serde_json::from_slice(
        &generate::generate(dir.path(), dir.path(), Some(dir.path()), |p| {
            watched.push(p.to_owned())
        })
        .unwrap(),
    )
    .unwrap();
    assert_eq!(
        rows,
        json!([
            {"ecosystem":"npm","name":"@scope/real","version":"1.2.3","license":"SEE LICENSE IN legal/terms","files":[
                {"path":"NOTICE","text":"Additional full notice\n"},
                {"path":"legal/terms","text":license}
            ]}
        ])
    );
    assert_eq!(watched.iter().filter(|p| *p == &archive_path).count(), 1);
}

#[test]
fn npm_rejects_corrupt_archive_and_wrong_manifest_identity() {
    let raw = archive(
        "package",
        &[
            (
                "package.json",
                r#"{"name":"wrong-package","version":"1.0.0","license":"MIT"}"#,
            ),
            ("LICENSE", "unrelated license text"),
        ],
    );
    let (integrity, relative) = npm_content(&raw);
    let dir = npm_fixture(json!({
        "lockfileVersion": 3,
        "packages": {"": {}, "node_modules/example": {"version": "1.0.0", "integrity": integrity}}
    }));
    let archive_path = dir.path().join(relative);
    fs::create_dir_all(archive_path.parent().unwrap()).unwrap();
    for (bytes, expected) in [
        (
            b"corrupt npm cache".as_slice(),
            "archive integrity differs from package-lock.json",
        ),
        (
            raw.as_slice(),
            "archive manifest identity differs from package-lock.json",
        ),
    ] {
        write_fixture(&archive_path, bytes).unwrap();
        let err = generate::generate(dir.path(), dir.path(), Some(dir.path()), |_| {}).unwrap_err();
        assert!(err.to_string().contains(expected), "{err}");
    }
}

#[test]
fn npm_missing_sha512_is_explicit_and_v1_is_rejected() {
    for version in [1, 3] {
        let dir = npm_fixture(json!({
            "lockfileVersion": version,
            "packages": {"": {}, "node_modules/example": {"version": "1.0.0", "integrity": "sha1-older"}}
        }));
        let result = generate::generate(dir.path(), dir.path(), Some(dir.path()), |_| {});
        if version == 1 {
            assert!(result
                .unwrap_err()
                .to_string()
                .contains("lockfileVersion must be 2 or 3"));
        } else {
            let rows: Value = serde_json::from_slice(&result.unwrap()).unwrap();
            assert_eq!(
                rows,
                json!([
                    {"ecosystem":"npm","name":"example","version":"1.0.0","license":"Unavailable (no locked npm SHA-512 integrity)","files":[]}
                ])
            );
        }
    }
}

#[test]
fn egui_supplement_requires_pinned_archive_vcs_identity() {
    let dir = fixture();
    let launcher = dir.path();
    let cache = launcher.join("registry/cache/a-cache");
    fs::create_dir_all(&cache).unwrap();
    let version = "0.38.1";
    let label = format!("egui-{version}");
    let rev = "4c9460b644b27168d16fdadf646f4390aab2250f";
    for (git, path_in_vcs, expected) in [
        (json!({"sha1": rev}), "crates/egui", 2),
        (
            json!({"sha1": "6f15dc0e16b26edce1fc2a05212eaf7e749c1d05"}),
            "crates/egui",
            0,
        ),
        (json!({"sha1": rev, "dirty": true}), "crates/egui", 0),
        (json!({"sha1": rev}), "crates/egui-wgpu", 0),
    ] {
        let raw = archive(
            &label,
            &[
                (
                    "Cargo.toml",
                    &format!("[package]\nname = 'egui'\nversion = '{version}'\nlicense = 'MIT OR Apache-2.0'\n"),
                ),
                (
                    ".cargo_vcs_info.json",
                    &json!({"git":git, "path_in_vcs":path_in_vcs}).to_string(),
                ),
            ],
        );
        let checksum = checksum(&raw);
        write_fixture(cache.join(format!("{label}.crate")), raw).unwrap();
        write_fixture(
            launcher.join("Cargo.lock"),
            format!("version = 4\n{}", lock_entry("egui", version, &checksum)),
        )
        .unwrap();
        let rows: Value =
            serde_json::from_slice(&generate::generate(launcher, launcher, None, |_| {}).unwrap())
                .unwrap();
        let files = rows[0]["files"].as_array().unwrap();
        assert_eq!(files.len(), expected);
        if expected > 0 {
            assert_eq!(files[0]["path"], "upstream/LICENSE-APACHE");
            assert_eq!(files[0]["text"], include_str!("egui-0.38.1/LICENSE-APACHE"));
            assert_eq!(files[1]["path"], "upstream/LICENSE-MIT");
            assert_eq!(files[1]["text"], include_str!("egui-0.38.1/LICENSE-MIT"));
        }
    }
}
