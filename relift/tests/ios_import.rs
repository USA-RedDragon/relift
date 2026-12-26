//! `relift import` of synthetic iOS apps over a synthetic shared cache:
//! an `.ipa`, an extracted `.app`, a bare Mach-O file, the refusals and
//! what the import keeps.

#[path = "../../guests/ios/guest/tests/common/mod.rs"]
mod common;

use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::Output;

use common::{LOAD, WEAK, binary, cache, framework_plist, info_plist, scratch, thin, words, write};

const SYS: &str = "/usr/lib/libSystem.B.dylib";
const FOUNDATION: &str = "/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation";
const UIKIT_IOS: &str = "/System/Library/Frameworks/UIKit.framework/UIKit";
const UIKIT: &str = "/System/iOSSupport/System/Library/Frameworks/UIKit.framework/Versions/A/UIKit";

fn sysroot(name: &str) -> PathBuf {
    let images: Vec<(&str, &[(u32, &str)])> = vec![
        (SYS, &[]),
        (FOUNDATION, &[(LOAD, SYS)]),
        (UIKIT, &[(LOAD, FOUNDATION)]),
    ];
    let main = cache(name, &images);
    let dir = main.parent().unwrap().to_path_buf();
    write(&dir, "dyld", &binary(7, 1, &[], &[]));
    write(&dir, "featureflags.shm", b"flags");
    dir
}

struct Run {
    out: Output,
    project: PathBuf,
    cache: PathBuf,
}

fn import(name: &str, input: &Path, sysroot: Option<&Path>) -> Run {
    let root = scratch(name);
    let project = root.join("game");
    std::fs::create_dir_all(&project).unwrap();
    let cache = root.join("cache");
    let mut cmd = relift_proc::command(env!("CARGO_BIN_EXE_relift"));
    cmd.args(["--cache-dir", cache.to_str().unwrap(), "import"])
        .arg(input);
    if let Some(s) = sysroot {
        cmd.arg("--sysroot").arg(s);
    }
    let out = cmd
        .env_remove("RELIFT_CACHE_DIR")
        .current_dir(&project)
        .output()
        .unwrap();
    Run {
        out,
        project,
        cache,
    }
}

impl Run {
    fn err(&self) -> String {
        String::from_utf8_lossy(&self.out.stderr).into_owned()
    }

    fn dir(&self) -> PathBuf {
        self.cache.join("projects/game/import")
    }

    fn manifest(&self) -> toml::Table {
        std::fs::read_to_string(self.dir().join("ios.toml"))
            .unwrap()
            .parse()
            .unwrap()
    }
}

fn app_files(main: Vec<u8>, extra: &[(&str, Vec<u8>)]) -> Vec<(String, Vec<u8>)> {
    let mut files = vec![
        ("Info.plist".to_string(), info_plist("Game")),
        ("Game".to_string(), main),
    ];
    files.extend(extra.iter().map(|(n, b)| ((*n).to_string(), b.clone())));
    files
}

fn app_dir(name: &str, files: &[(String, Vec<u8>)]) -> PathBuf {
    let root = scratch(name).join("Game.app");
    for (rel, bytes) in files {
        write(&root, rel, bytes);
    }
    root
}

fn ipa(name: &str, files: &[(String, Vec<u8>)]) -> PathBuf {
    let path = scratch(name).join("Game.ipa");
    let mut z = zip::ZipWriter::new(std::io::Cursor::new(Vec::new()));
    let o = zip::write::SimpleFileOptions::default();
    for (rel, bytes) in files {
        z.start_file(format!("Payload/Game.app/{rel}"), o).unwrap();
        z.write_all(bytes).unwrap();
    }
    relift_cache::write_if_changed(&path, &z.finish().unwrap().into_inner()).unwrap();
    path
}

fn main_binary() -> Vec<u8> {
    binary(
        2,
        2,
        &[
            (LOAD, UIKIT_IOS),
            (LOAD, SYS),
            (LOAD, "@rpath/Engine.framework/Engine"),
        ],
        &["@executable_path/Frameworks"],
    )
}

fn engine() -> Vec<u8> {
    binary(6, 2, &[(LOAD, SYS)], &[])
}

fn embedded() -> Vec<(&'static str, Vec<u8>)> {
    vec![
        ("Frameworks/Engine.framework/Engine", engine()),
        (
            "Frameworks/Engine.framework/Info.plist",
            framework_plist("Engine"),
        ),
    ]
}

fn strings(t: &toml::Table, key: &str) -> Vec<String> {
    t[key]
        .as_array()
        .unwrap()
        .iter()
        .map(|v| v.as_str().unwrap().to_string())
        .collect()
}

fn check_app_import(run: &Run) {
    assert!(run.out.status.success(), "{}", run.err());
    let m = run.manifest();
    assert_eq!(m["platform"].as_integer(), Some(2));
    assert_eq!(m["bundle_id"].as_str(), Some("dev.test.app"));
    assert_eq!(m["exec"].as_str(), Some("Game"));
    assert!(m["exec_path"].as_str().unwrap().ends_with("/Game.app/Game"));
    assert!(
        m["cache"]
            .as_str()
            .unwrap()
            .ends_with("dyld_shared_cache_arm64e")
    );
    assert_eq!(m["cache_uuid"].as_str().unwrap().len(), 32);
    let images = strings(&m, "images");
    assert!(images.contains(&UIKIT.to_string()), "{images:?}");
    assert!(images.contains(&SYS.to_string()));
    assert!(images.contains(&FOUNDATION.to_string()));
    assert!(m["weak_missing"].as_array().unwrap().is_empty());
    let emb = m["embedded"].as_array().unwrap();
    assert_eq!(emb.len(), 1);
    assert_eq!(
        emb[0]["path"].as_str(),
        Some("Frameworks/Engine.framework/Engine")
    );
    assert!(emb[0]["bias"].as_integer().is_some());
    let dir = run.dir();
    assert_eq!(std::fs::read(dir.join("program")).unwrap(), main_binary());
    assert_eq!(
        std::fs::read(dir.join("bundle/Frameworks/Engine.framework/Engine")).unwrap(),
        engine()
    );
    assert!(dir.join("dyld").is_file() && dir.join("featureflags.shm").is_file());
    let project = std::fs::read_to_string(run.project.join("relift.toml")).unwrap();
    assert!(project.contains("guest = \"ios\""), "{project}");
}

#[test]
fn an_extracted_app_imports_with_its_embedded_framework() {
    let files = app_files(main_binary(), &embedded());
    let run = import(
        "ios-app",
        &app_dir("ios-app-in", &files),
        Some(&sysroot("app")),
    );
    check_app_import(&run);
}

#[test]
fn an_ipa_imports_like_its_extracted_app() {
    let files = app_files(main_binary(), &embedded());
    let run = import("ios-ipa", &ipa("ios-ipa-in", &files), Some(&sysroot("ipa")));
    check_app_import(&run);
}

#[test]
fn a_bare_mach_o_imports_without_a_bundle() {
    let dir = scratch("ios-bare-in");
    let path = dir.join("hello");
    let bytes = binary(2, 2, &[(LOAD, SYS), (LOAD, UIKIT_IOS)], &[]);
    write(&dir, "hello", &bytes);
    let run = import("ios-bare", &path, Some(&sysroot("bare")));
    assert!(run.out.status.success(), "{}", run.err());
    let m = run.manifest();
    assert_eq!(m["exec"].as_str(), Some("hello"));
    assert!(m.get("embedded").is_none());
    assert_eq!(std::fs::read(run.dir().join("program")).unwrap(), bytes);
    assert!(!run.dir().join("bundle").exists());
}

#[test]
fn an_encrypted_binary_is_refused_by_name() {
    let mut cmds = vec![words(0x32, &[2, 0x000f_0000, 0x0010_0100, 0])];
    cmds.push(words(0x2c, &[0x1000, 0x1000, 1, 0]));
    let encrypted = thin(2, &cmds);
    let files = app_files(encrypted, &[]);
    let run = import(
        "ios-enc",
        &app_dir("ios-enc-in", &files),
        Some(&sysroot("enc")),
    );
    assert!(!run.out.status.success());
    assert!(run.err().contains("Game: encrypted"), "{}", run.err());
    assert!(!run.project.join("relift.toml").exists());
}

#[test]
fn a_simulator_binary_is_refused_by_name() {
    let sim = binary(2, 7, &[(LOAD, SYS)], &[]);
    let files = app_files(sim, &[]);
    let run = import(
        "ios-sim",
        &app_dir("ios-sim-in", &files),
        Some(&sysroot("sim")),
    );
    assert!(!run.out.status.success());
    assert!(run.err().contains("iOS simulator"), "{}", run.err());
}

#[test]
fn a_missing_library_fails_the_import_and_a_weak_one_is_reported() {
    let gone = "/System/Library/Frameworks/Gone.framework/Gone";
    let hard = binary(2, 2, &[(LOAD, SYS), (LOAD, gone)], &[]);
    let run = import(
        "ios-hard",
        &app_dir("ios-hard-in", &app_files(hard, &[])),
        Some(&sysroot("hard")),
    );
    assert!(!run.out.status.success());
    assert!(run.err().contains(gone), "{}", run.err());
    let soft = binary(2, 2, &[(LOAD, SYS), (WEAK, gone)], &[]);
    let run = import(
        "ios-soft",
        &app_dir("ios-soft-in", &app_files(soft, &[])),
        Some(&sysroot("soft")),
    );
    assert!(run.out.status.success(), "{}", run.err());
    assert_eq!(strings(&run.manifest(), "weak_missing"), [gone]);
}

#[test]
fn the_import_needs_the_shared_cache() {
    let files = app_files(main_binary(), &embedded());
    let run = import("ios-nocache", &app_dir("ios-nocache-in", &files), None);
    assert!(!run.out.status.success());
    assert!(run.err().contains("--sysroot"), "{}", run.err());
}

#[test]
fn run_says_ios_apps_do_not_run_yet() {
    let files = app_files(main_binary(), &embedded());
    let run = import(
        "ios-run",
        &app_dir("ios-run-in", &files),
        Some(&sysroot("run")),
    );
    assert!(run.out.status.success(), "{}", run.err());
    let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
        .args(["--cache-dir", run.cache.to_str().unwrap(), "run"])
        .env_remove("RELIFT_CACHE_DIR")
        .current_dir(&run.project)
        .output()
        .unwrap();
    assert!(!out.status.success());
    assert!(String::from_utf8_lossy(&out.stderr).contains("don't run yet"));
}

#[test]
fn embedded_binaries_sit_above_the_program_and_dyld_without_overlap() {
    let base = 0x1_0000_0000u64;
    let size = 0x24_0000u64;
    let mut seg = 0x19u32.to_le_bytes().to_vec();
    seg.extend(72u32.to_le_bytes());
    let mut n = [0u8; 16];
    n[..6].copy_from_slice(b"__TEXT");
    seg.extend(n);
    for w in [base, size, 0, 0x4000] {
        seg.extend(w.to_le_bytes());
    }
    for w in [5u32, 5, 0, 0] {
        seg.extend(w.to_le_bytes());
    }
    let mut file = thin(2, &[common::build_version(2), seg]);
    file.resize(0x4000, 0);
    let m = relift_objfile::macho::parse_macho(&file).unwrap();
    let at = relift_ios_stage::biases(
        ("app", &m),
        &m,
        &[("a", m.clone()), ("b", m.clone()), ("c", m.clone())],
    )
    .unwrap();
    assert_eq!(at.len(), 3);
    let spans: Vec<(u64, u64)> = at.iter().map(|b| (b + base, b + base + size)).collect();
    assert!(spans[0].0 >= base + size + size, "{spans:x?}");
    assert!(spans.windows(2).all(|w| w[0].1 <= w[1].0), "{spans:x?}");
    assert!(spans.iter().all(|s| s.0 % 0x10_0000 == 0), "{spans:x?}");
}

#[test]
fn only_ios_and_catalyst_binaries_are_ios_input() {
    let dir = scratch("ios-input");
    let probe = |name: &str, platform: u32| {
        write(&dir, name, &binary(2, platform, &[], &[]));
        (relift_ios_stage::STAGE.is_input)(&dir.join(name))
    };
    assert!(probe("ios", 2));
    assert!(probe("catalyst", 6));
    assert!(!probe("mac", 1));
    assert!(!(relift_ios_stage::STAGE.is_input)(&dir.join("none")));
}

fn build(run: &Run) -> Output {
    relift_proc::command(env!("CARGO_BIN_EXE_relift"))
        .args(["--cache-dir", run.cache.to_str().unwrap(), "build", "--dev"])
        .env_remove("RELIFT_CACHE_DIR")
        .current_dir(&run.project)
        .output()
        .unwrap()
}

#[test]
fn build_refuses_an_encrypted_embedded_binary() {
    let files = app_files(main_binary(), &embedded());
    let run = import(
        "ios-build",
        &app_dir("ios-build-in", &files),
        Some(&sysroot("build")),
    );
    assert!(run.out.status.success(), "{}", run.err());
    let path = "Frameworks/Engine.framework/Engine";
    write(
        &run.dir().join("bundle"),
        path,
        &thin(
            6,
            &[
                common::build_version(2),
                words(0x2c, &[0x1000, 0x1000, 1, 0]),
            ],
        ),
    );
    let out = build(&run);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(!out.status.success());
    assert!(
        err.contains(&format!(
            "{path}: encrypted; relift reads only decrypted apps"
        )),
        "{err}"
    );
}

fn arm64_code(file_type: u32, platform: u32, vm: u64, data: &[Vec<u8>]) -> Vec<u8> {
    let offset = 0x400;
    let size = 0x1000;
    let mut seg = words(0x19, &[]);
    seg[4..].copy_from_slice(&152u32.to_le_bytes());
    seg.extend(*b"__TEXT\0\0\0\0\0\0\0\0\0\0");
    for n in [vm, size, 0, size] {
        seg.extend(n.to_le_bytes());
    }
    for n in [5u32, 5, 1, 0] {
        seg.extend(n.to_le_bytes());
    }
    for name in ["__text", "__TEXT"] {
        let mut bytes = [0; 16];
        bytes[..name.len()].copy_from_slice(name.as_bytes());
        seg.extend(bytes);
    }
    for n in [vm + offset, 8] {
        seg.extend(n.to_le_bytes());
    }
    for n in [offset as u32, 2, 0, 0, 0x8000_0400, 0, 0, 0] {
        seg.extend(n.to_le_bytes());
    }
    let mut cmds = vec![
        common::build_version(platform),
        seg,
        words(0x8000_0028, &[offset as u32, 0, 0, 0]),
    ];
    cmds.extend_from_slice(data);
    let mut bytes = thin(file_type, &cmds);
    bytes.resize(size as usize, 0);
    bytes[offset as usize..offset as usize + 8]
        .copy_from_slice(&[0xe0, 0x00, 0x80, 0x52, 0xc0, 0x03, 0x5f, 0xd6]);
    bytes
}

#[cfg(target_os = "linux")]
#[test]
fn build_lifts_the_app_and_its_embedded_framework() {
    if ["clang", "zig"]
        .iter()
        .all(|name| relift_build::find_tool(name).is_none())
    {
        relift_build::skip_test("no clang or zig on PATH");
        return;
    }
    let sysroot = sysroot("build-arm64");
    let cache_path = sysroot.join("dyld_shared_cache_arm64e");
    let mut bytes = std::fs::read(&cache_path).unwrap();
    let cache_dyld = bytes[0x1120..0x1128].to_vec();
    bytes[0x78..0x80].copy_from_slice(&cache_dyld);
    write(&sysroot, "dyld_shared_cache_arm64e", &bytes);
    write(&sysroot, "dyld", &arm64_code(7, 1, 0, &[]));
    let main = arm64_code(
        2,
        2,
        0x1_0000_0000,
        &[
            common::dylib(LOAD, SYS),
            common::dylib(LOAD, "@rpath/Engine.framework/Engine"),
            common::rpath("@executable_path/Frameworks"),
        ],
    );
    let framework = arm64_code(6, 2, 0, &[]);
    let files = app_files(
        main,
        &[
            ("Frameworks/Engine.framework/Engine", framework),
            (
                "Frameworks/Engine.framework/Info.plist",
                framework_plist("Engine"),
            ),
        ],
    );
    let run = import(
        "ios-build-arm64",
        &app_dir("ios-build-arm64-in", &files),
        Some(&sysroot),
    );
    assert!(run.out.status.success(), "{}", run.err());
    let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
        .args(["--cache-dir", run.cache.to_str().unwrap(), "--original"])
        .arg("game.import_dir")
        .arg(run.dir())
        .args(["build", "--dev"])
        .env_remove("RELIFT_CACHE_DIR")
        .current_dir(&run.project)
        .output()
        .unwrap();
    let text = format!(
        "{}\n{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
    assert!(out.status.success(), "{text}");
    assert!(text.contains("3 functions"), "{text}");
}

#[test]
fn invalid_load_range_names_the_executable() {
    let files = app_files(arm64_code(2, 2, u64::MAX - 0x7ff, &[]), &[]);
    let run = import(
        "ios-range-overflow",
        &app_dir("ios-range-overflow-in", &files),
        Some(&sysroot("range-overflow")),
    );
    assert!(!run.out.status.success());
    let err = run.err();
    assert!(
        err.contains("Game: Mach-O segment __TEXT address range overflows"),
        "{err}"
    );
}

#[test]
fn invalid_load_bias_names_the_embedded_framework() {
    let path = "Frameworks/Engine.framework/Engine";
    let main = arm64_code(
        2,
        2,
        0x1_0000_0000,
        &[
            common::dylib(LOAD, "@rpath/Engine.framework/Engine"),
            common::rpath("@executable_path/Frameworks"),
        ],
    );
    let files = app_files(
        main,
        &[
            (path, arm64_code(6, 2, 0x1_1000_0000, &[])),
            (
                "Frameworks/Engine.framework/Info.plist",
                framework_plist("Engine"),
            ),
        ],
    );
    let run = import(
        "ios-bias-underflow",
        &app_dir("ios-bias-underflow-in", &files),
        Some(&sysroot("bias-underflow")),
    );
    assert!(!run.out.status.success());
    let err = run.err();
    assert!(
        err.contains(&format!(
            "{path}: Mach-O preferred base exceeds the planned load address"
        )),
        "{err}"
    );
}
