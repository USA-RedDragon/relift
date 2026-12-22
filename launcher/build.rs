#[path = "notices/generate.rs"]
mod generate;

use relift_cache::write_if_changed;
use std::{env, fs, path::PathBuf};

fn main() {
    let launcher =
        PathBuf::from(env::var_os("CARGO_MANIFEST_DIR").expect("Cargo manifest directory"));
    let out = PathBuf::from(env::var_os("OUT_DIR").expect("Cargo output directory"));
    for path in [
        "Cargo.lock",
        "NOTICE",
        "COPYING",
        "notices/generate.rs",
        "src/notices/markdown.rs",
        "notices/egui-0.35.0",
    ] {
        println!("cargo:rerun-if-changed={}", launcher.join(path).display());
    }
    let web = launcher.join("web");
    if web.is_dir() {
        println!("cargo:rerun-if-changed={}", web.display());
    }
    for var in [
        "CARGO_HOME",
        "HOME",
        "USERPROFILE",
        "npm_config_cache",
        "NPM_CONFIG_CACHE",
        "LOCALAPPDATA",
    ] {
        println!("cargo:rerun-if-env-changed={var}");
    }
    let cargo_home = env::var_os("CARGO_HOME")
        .filter(|value| !value.is_empty())
        .map(PathBuf::from)
        .or_else(|| env::home_dir().map(|home| home.join(".cargo")))
        .expect("launcher dependency notices require CARGO_HOME or a home directory");
    let npm_cache = ["npm_config_cache", "NPM_CONFIG_CACHE"]
        .into_iter()
        .filter_map(env::var_os)
        .find(|value| !value.is_empty())
        .map(|path| web.join(path))
        .or_else(|| {
            if cfg!(windows) {
                env::var_os("LOCALAPPDATA")
                    .filter(|value| !value.is_empty())
                    .map(|path| PathBuf::from(path).join("npm-cache"))
            } else {
                None
            }
        })
        .or_else(|| env::home_dir().map(|home| home.join(".npm")));
    let bytes = generate::generate(&launcher, &cargo_home, npm_cache.as_deref(), |path| {
        println!("cargo:rerun-if-changed={}", path.display());
    })
    .unwrap_or_else(|err| panic!("could not generate launcher dependency notices: {err}"));
    write_if_changed(&out.join("launcher-dependency-notices.json"), &bytes)
        .expect("write launcher dependency notices in OUT_DIR");
    let packages: Vec<serde_json::Value> =
        serde_json::from_slice(&bytes).expect("generated dependencies");
    let mut document = String::from("===== Launcher dependency notices =====\nLockfile inventory across all targets; not a list of the libraries linked into this executable.\n");
    use std::fmt::Write as _;
    // Local core crates have no registry archives in the dependency inventory.
    let core_license = launcher.join("../LICENSE");
    println!("cargo:rerun-if-changed={}", core_license.display());
    writeln!(
        document,
        "\n===== relift core · MIT =====\n{}",
        fs::read_to_string(core_license).expect("read relift core license")
    )
    .unwrap();
    for package in packages {
        let name = package["name"].as_str().expect("package name");
        let version = package["version"].as_str().expect("package version");
        let license = package["license"].as_str().unwrap_or("");
        writeln!(document, "\n===== {name} {version} · {license} =====").unwrap();
        for file in package["files"].as_array().expect("notice files") {
            let path = file["path"].as_str().expect("notice file path");
            let text = file["text"].as_str().expect("notice file text");
            writeln!(document, "\n--- {path} ---\n{text}").unwrap();
        }
    }
    write_if_changed(
        &out.join("launcher-dependency-notices.txt"),
        document.as_bytes(),
    )
    .expect("write launcher dependency license document");
    let root = launcher.parent().expect("repository root");
    let runtime_spec = root.join("relift/licenses/runtime-notices.json");
    let mut entries: serde_json::Value =
        serde_json::from_slice(&fs::read(&runtime_spec).expect("read runtime notice inventory"))
            .expect("valid runtime notice inventory");
    println!("cargo:rerun-if-changed={}", runtime_spec.display());
    let entries = entries["components"]
        .as_array_mut()
        .expect("runtime notice rows");
    for entry in entries.iter() {
        let name = entry["name"].as_str().expect("runtime notice name");
        assert!(
            entry["license"]
                .as_str()
                .is_some_and(|license| !license.trim().is_empty()),
            "{name}: missing or empty license"
        );
    }
    entries.retain(|entry| entry["name"] != "relift runtime");
    for entry in entries.iter_mut() {
        let notice = if entry["name"] == "AppImage type 2 runtime" {
            "relift/licenses/appimage-runtime/appimage-runtime-NOTICES.txt"
        } else {
            entry["notice"].as_str().expect("notice path")
        };
        let extra = entry
            .get("also")
            .and_then(serde_json::Value::as_array)
            .into_iter()
            .flatten()
            .map(|path| path.as_str().expect("extra notice path"));
        let files: Vec<_> = std::iter::once(notice).chain(extra).map(|path| {
            let path = root.join(path);
            println!("cargo:rerun-if-changed={}", path.display());
            serde_json::json!({
                "path": path.file_name().and_then(|name| name.to_str()).expect("UTF-8 notice file name"),
                "text": fs::read_to_string(&path).unwrap_or_else(|e| panic!("{}: {e}", path.display())),
            })
        }).collect();
        entry["files"] = serde_json::json!(files);
    }
    write_if_changed(
        &out.join("launcher-game-notices.json"),
        &serde_json::to_vec(entries).unwrap(),
    )
    .expect("write launcher game notices in OUT_DIR");
}
