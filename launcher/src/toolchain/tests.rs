use super::*;
use crate::platform::MemFiles;

fn tar_of(files: &[(&str, &[u8])]) -> Vec<u8> {
    let mut builder = tar::Builder::new(Vec::new());
    for (name, bytes) in files {
        let mut header = tar::Header::new_gnu();
        header.set_size(bytes.len() as u64);
        header.set_mode(0o644);
        header.set_cksum();
        builder.append_data(&mut header, name, *bytes).unwrap();
    }
    builder.into_inner().unwrap()
}

fn manifest_for(tools: &[(&str, &[u8])]) -> String {
    let files: Vec<String> = tools
        .iter()
        .map(|(p, b)| {
            format!(
                r#"{{"path":"{p}","size":{},"sha256":"{}"}}"#,
                b.len(),
                hex(b)
            )
        })
        .collect();
    format!(
        r#"{{"version":"22.1.8-1","llvm":"22.1.8","target":"wasm32-wasip1","clang":"bin/clang.wasm","wasm_ld":"bin/wasm-ld.wasm","sysroot":"sysroot","resource_dir":"resource","files":[{}]}}"#,
        files.join(",")
    )
}

const TOOLS: [(&str, &[u8]); 4] = [
    ("bin/clang.wasm", b"\0asm clang"),
    ("bin/wasm-ld.wasm", b"\0asm lld"),
    ("sysroot/lib/wasm32-wasip1/libc.a", b"libc"),
    (
        "resource/lib/wasm32-unknown-wasip1/libclang_rt.builtins.a",
        b"rt",
    ),
];

fn good_pack() -> Vec<u8> {
    let manifest = manifest_for(&TOOLS);
    let mut all: Vec<(String, &[u8])> = TOOLS
        .iter()
        .map(|(p, b)| (format!("relift-llvm-wasm/{p}"), *b))
        .collect();
    all.push(("relift-llvm-wasm/manifest.json".into(), manifest.as_bytes()));
    let all: Vec<(&str, &[u8])> = all.iter().map(|(p, b)| (p.as_str(), *b)).collect();
    tar_of(&all)
}

#[test]
fn a_verified_pack_is_cached_and_read_back() {
    let files = MemFiles::default();
    let m = install(&files, &good_pack()).unwrap();
    assert_eq!(m.version, "22.1.8-1");
    assert_eq!(installed(&files, "22.1.8-1").unwrap(), m);
    assert_eq!(
        files
            .read(&cache_dir("22.1.8-1").join("bin/clang.wasm"))
            .unwrap(),
        b"\0asm clang"
    );
}

#[test]
fn a_changed_file_installs_nothing() {
    let files = MemFiles::default();
    let manifest = manifest_for(&TOOLS);
    let pack = tar_of(&[
        ("relift-llvm-wasm/bin/clang.wasm", b"EVIL"),
        ("relift-llvm-wasm/bin/wasm-ld.wasm", b"\0asm lld"),
        ("relift-llvm-wasm/sysroot/lib/wasm32-wasip1/libc.a", b"libc"),
        (
            "relift-llvm-wasm/resource/lib/wasm32-unknown-wasip1/libclang_rt.builtins.a",
            b"rt",
        ),
        ("relift-llvm-wasm/manifest.json", manifest.as_bytes()),
    ]);
    assert_eq!(
        install(&files, &pack),
        Err(Error::Mismatch("bin/clang.wasm".into()))
    );
    assert!(!files.exists(&cache_dir("22.1.8-1")));
}

#[test]
fn a_missing_file_or_manifest_is_refused() {
    let files = MemFiles::default();
    let manifest = manifest_for(&TOOLS);
    let pack = tar_of(&[
        ("relift-llvm-wasm/bin/clang.wasm", b"\0asm clang"),
        ("relift-llvm-wasm/manifest.json", manifest.as_bytes()),
    ]);
    assert!(matches!(install(&files, &pack), Err(Error::Missing(_))));
    assert_eq!(
        install(
            &files,
            &tar_of(&[("relift-llvm-wasm/bin/clang.wasm", b"x")])
        ),
        Err(Error::Missing("manifest.json".into()))
    );
}

#[test]
fn manifest_rejects_conflicting_duplicate_sizes_and_hashes() {
    let (path, original) = TOOLS[0];
    let manifest: serde_json::Value = serde_json::from_str(&manifest_for(&TOOLS)).unwrap();
    for (field, value) in [
        ("size", serde_json::json!(original.len() + 1)),
        ("sha256", serde_json::json!("0".repeat(64))),
    ] {
        let mut manifest = manifest.clone();
        let entries = manifest["files"].as_array_mut().unwrap();
        let mut duplicate = entries[0].clone();
        duplicate[field] = value;
        entries.push(duplicate);
        assert!(
            parse_manifest(manifest.to_string().as_bytes()).is_err(),
            "{path}: {field}"
        );
    }
}

#[test]
fn manifest_deduplicates_identical_entries() {
    let manifest = manifest_for(&[TOOLS.as_slice(), &TOOLS].concat());
    let parsed = parse_manifest(manifest.as_bytes()).unwrap();
    assert_eq!(parsed.files.len(), TOOLS.len());
}

#[test]
fn manifest_rejects_aliases_of_an_existing_path() {
    let files = &TOOLS[2..3];
    let (_, original) = files[0];
    for alias in [
        "sysroot//lib/wasm32-wasip1/libc.a",
        "sysroot/./lib/wasm32-wasip1/libc.a",
        "sysroot/lib/wasm32-wasip1/libc.a/",
        "sysroot\\lib\\wasm32-wasip1\\libc.a",
    ] {
        let manifest = manifest_for(&[TOOLS.as_slice(), &[(alias, original)]].concat());
        assert!(parse_manifest(manifest.as_bytes()).is_err(), "{alias}");
    }
}

#[test]
fn manifest_paths_cannot_escape_and_tools_must_be_listed() {
    let bad = br#"{"version":"1","target":"t","files":[{"path":"../x","size":1,"sha256":"00"}],"clang":"../x","wasm_ld":"a","sysroot":"b","resource_dir":"r"}"#;
    assert_eq!(parse_manifest(bad), Err(Error::Unsafe("../x".into())));
    let unlisted =
        br#"{"version":"1","target":"t","files":[],"clang":"c","wasm_ld":"a","sysroot":"b","resource_dir":"r"}"#;
    assert_eq!(parse_manifest(unlisted), Err(Error::Missing("c".into())));
    assert!(matches!(
        parse_manifest(b"nope"),
        Err(Error::BadManifest(_))
    ));
}

#[test]
fn a_cache_that_changed_on_disk_fails_verification() {
    let files = MemFiles::default();
    install(&files, &good_pack()).unwrap();
    files
        .write(&cache_dir("22.1.8-1").join("bin/wasm-ld.wasm"), b"tampered")
        .unwrap();
    assert_eq!(
        installed(&files, "22.1.8-1"),
        Err(Error::Mismatch("bin/wasm-ld.wasm".into()))
    );
    assert_eq!(
        installed(&files, "9"),
        Err(Error::Missing("manifest.json".into()))
    );
}

#[test]
fn a_zstd_pack_installs_like_a_tar() {
    let files = MemFiles::default();
    let packed = zstd::encode_all(&good_pack()[..], 3).unwrap();
    assert_eq!(install_zst(&files, &packed).unwrap().version, "22.1.8-1");
    assert!(installed(&files, "22.1.8-1").is_ok());
}

#[test]
fn a_damaged_zstd_pack_installs_nothing() {
    let files = MemFiles::default();
    let mut packed = zstd::encode_all(&good_pack()[..], 3).unwrap();
    let mid = packed.len() / 2;
    packed[mid] ^= 0xff;
    assert!(install_zst(&files, &packed).is_err());
    assert!(!files.exists(&cache_dir("22.1.8-1")));
    assert!(matches!(
        install_zst(&files, b"not zstd"),
        Err(Error::Io(_))
    ));
}

#[test]
fn the_toolchain_lanes_real_pack_installs_when_present() {
    let Some(path) = std::env::var_os("RELIFT_LLVM_WASM_PACK") else {
        return;
    };
    let files = MemFiles::default();
    let packed = std::fs::read(path).unwrap();
    let m = install_zst(&files, &packed).unwrap();
    assert_eq!(
        (m.target.as_str(), m.clang.as_str()),
        ("wasm32-wasip1", "bin/clang.wasm")
    );
    assert!(installed(&files, &m.version).is_ok());
}
