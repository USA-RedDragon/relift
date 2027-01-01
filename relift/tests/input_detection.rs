use relift::guests::by_key;

#[test]
fn supervision_is_a_fallback_unless_explicit() {
    use relift::guests::{for_import, of_input};
    let dir = std::path::Path::new(env!("CARGO_TARGET_TMPDIR"))
        .join(format!("sv-guest-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("Example.SV");
    let other = dir.join("Example.bin");
    let mut image = vec![0; 65536];
    for file in [&path, &other] {
        relift_cache::write_if_changed(file, &image).unwrap();
    }
    assert_eq!(of_input(&path).key, "supervision");
    assert_ne!(of_input(&other).key, "supervision");
    let manual = |p: &std::path::Path| for_import(p, Some("supervision")).map(|g| g.key);
    assert_eq!(manual(&other).unwrap(), "supervision");
    for (magic, key) in [([0x80, 0x37, 0x12, 0x40], "n64"), (*b"NUP\x01", "switch")] {
        image[..4].copy_from_slice(&magic);
        relift_cache::write_if_changed(&path, &image).unwrap();
        assert_eq!(of_input(&path).key, key);
        assert_eq!(manual(&path).unwrap(), "supervision");
    }
    relift_cache::write_if_changed(&other, &[0; 3]).unwrap();
    assert!(manual(&other).unwrap_err().to_string().contains("3 bytes"));
    std::fs::remove_dir_all(dir).unwrap();
}

#[test]
fn large_input_detection_uses_guest_headers_not_file_size() {
    use std::fs;
    let dir = std::path::Path::new(env!("CARGO_TARGET_TMPDIR"))
        .join(format!("large-guest-{}", std::process::id()));
    fs::create_dir_all(&dir).unwrap();
    let probe = |name: &str, data: &[u8], detect: fn(&std::path::Path) -> bool| {
        let path = dir.join(name);
        relift_cache::write_if_changed(&path, data).unwrap();
        relift_cache::lock_file(&path)
            .unwrap()
            .set_len((1 << 30) + 4)
            .unwrap();
        let found = detect(&path);
        fs::remove_file(path).unwrap();
        found
    };
    let elf = include_bytes!("../../core/objfile/tests/fixtures/elf64x/tiny64");
    let macho = include_bytes!("../../core/objfile/tests/fixtures/macho/hello");
    let nds = relift_nds_formats::synth::rom(&relift_nds_formats::synth::Spec::default());
    let n64 = relift_n64_formats::synth::rom(&relift_n64_formats::synth::Spec::default());
    let orbis = relift_orbis_formats::synth::build(&Default::default());
    let found = [
        probe("eboot.bin", &orbis, |p| {
            relift::guests::of_input(p).key == "orbis"
        }),
        probe("big.gb", &[0; 0x150], relift_gb_stage::is_rom),
        probe("big.nds", &nds, relift_nds_stage::is_rom),
        probe("big.z64", &n64, relift_n64_stage::is_rom),
        probe("big.elf", elf, |p| {
            by_key("linux").is_some_and(|g| g.is_input(p))
        }),
        probe("big.macho", macho, |p| {
            by_key("macos").is_some_and(|g| g.is_input(p))
        }),
    ];
    fs::remove_dir(dir).unwrap();
    assert_eq!(found, [true; 6]);
}
