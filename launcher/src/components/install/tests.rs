use super::*;

#[cfg(not(target_arch = "wasm32"))]
#[test]
fn truncated_profdata_member_is_not_published() {
    use super::super::native::PROFDATA_BINARY;
    use std::io::Write as _;

    let root = tempfile::tempdir().unwrap();
    let mut tar = tar::Builder::new(Vec::new());
    let mut header = tar::Header::new_ustar();
    header.set_size(4);
    header.set_mode(0o644);
    tar.append_data(&mut header, PROFDATA_BINARY, &b"test"[..])
        .unwrap();
    let mut truncated = tar.into_inner().unwrap();
    truncated.truncate(512 + 2);
    let mut gzip = flate2::write::GzEncoder::new(Vec::new(), flate2::Compression::fast());
    gzip.write_all(&truncated).unwrap();
    let archive = root.path().join("profdata.tar.gz");
    crate::fixture_file(&archive, gzip.finish().unwrap()).unwrap();

    let staged = tempfile::tempdir_in(root.path()).unwrap();
    assert!(unpack_profdata(&archive, staged.path(), &AtomicBool::new(false)).is_err());
    assert!(!staged.path().join(PROFDATA_BINARY).exists());
}

#[test]
#[ignore = "set RELIFT_ARCHIVES to the component archives built by CI"]
fn packaged_runtime_and_long_names() {
    let root = std::path::PathBuf::from(std::env::var_os("RELIFT_ARCHIVES").unwrap());
    let stop = AtomicBool::new(false);
    for name in ["gnu", "pax", "bsd"] {
        let out = tempfile::tempdir().unwrap();
        let file = root.join(format!("{name}.tar.zst"));
        unpack(&file, out.path(), "gc", &stop).unwrap();
        let file = out.path().join(format!(
            "runtime/{}/{}/long.c",
            "x".repeat(130),
            "y".repeat(130)
        ));
        assert_eq!(std::fs::read(file).unwrap(), b"test");
        let links = root.join(format!("{name}-link.tar.zst"));
        let out = tempfile::tempdir().unwrap();
        assert!(unpack(&links, out.path(), "gc", &stop).is_err());
    }
    let out = tempfile::tempdir().unwrap();
    unpack(&root.join("runtime-gc.tar.zst"), out.path(), "gc", &stop).unwrap();
    for file in [
        "runtime/Makefile",
        "runtime/guests/gc/gc.h",
        "gpus/flipperc/Cargo.toml",
    ] {
        assert!(out.path().join(file).is_file(), "missing {file}");
    }
}
#[test]
fn pax_metadata_is_checked_before_extraction() {
    for (key, value, ok) in [
        ("path", "runtime/guests/gc/test.c", true),
        ("path", "runtime/../bad", false),
        ("path", "/runtime/bad", false),
        ("linkpath", "../bad", false),
        ("size", "4", true),
        ("size", "134217729", false),
    ] {
        let root = tempfile::tempdir().unwrap();
        let file = root.path().join("kit.tar.zst");
        let mut tar = tar::Builder::new(Vec::new());
        for path in [
            "runtime/core/core.h",
            "runtime/guests/gc/gc.h",
            "runtime/placeholder",
        ] {
            let last = path.ends_with("placeholder");
            if last {
                tar.append_pax_extensions([(key, value.as_bytes())])
                    .unwrap();
            }
            let mut header = tar::Header::new_ustar();
            header.set_size(if last && key == "size" { 0 } else { 4 });
            header.set_mode(0o644);
            tar.append_data(&mut header, path, &b"test"[..]).unwrap();
        }
        let bytes = tar.into_inner().unwrap();
        crate::fixture_file(&file, zstd::encode_all(&bytes[..], 1).unwrap()).unwrap();
        let dest = root.path().join("staged");
        let result = unpack(&file, &dest, "gc", &AtomicBool::new(false));
        assert_eq!(result.is_ok(), ok, "{key}={value}: {result:?}");
        if ok {
            let name = if key == "path" {
                value
            } else {
                "runtime/placeholder"
            };
            assert_eq!(std::fs::read(dest.join(name)).unwrap(), b"test");
        }
    }
}
