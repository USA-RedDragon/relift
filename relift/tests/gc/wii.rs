use super::tiny;
use std::fs;
use std::path::Path;

fn image() -> Vec<u8> {
    let mut d = super::disc();
    d[..6].copy_from_slice(b"RZZE00");
    for (at, value) in [
        (24, 0x5d1c9ea3u32),
        (28, 0),
        (0x420, 0x1000),
        (0x424, 0x1200),
        (0x428, 12),
        (0x42c, 12),
        (0x4808, 3),
        (0x480c, 0x01000000),
        (0x4814, 3),
        (0x4818, 4),
        (0x481c, 0x1340),
        (0x4820, 4),
    ] {
        d[at..at + 4].copy_from_slice(&value.to_be_bytes());
    }
    d[0x4824..0x482d].copy_from_slice(b"dir\0data\0");
    d[0x4d00..0x4d04].copy_from_slice(b"test");
    d
}

fn extract(path: &Path, d: &[u8]) {
    fs::create_dir_all(path.join("sys")).unwrap();
    fs::create_dir_all(path.join("files/dir")).unwrap();
    for (file, range) in [
        ("sys/boot.bin", 0..0x440),
        ("sys/bi2.bin", 0x440..0x2440),
        ("sys/apploader.img", 0x2440..0x24c0),
        ("sys/main.dol", 0x4000..0x4104),
        ("sys/fst.bin", 0x4800..0x4830),
        ("files/dir/data", 0x4d00..0x4d04),
    ] {
        relift_cache::write_if_changed(&path.join(file), &d[range]).unwrap();
    }
}

fn check(root: &Path, path: &Path, d: &[u8]) {
    let project = root.join("sample");
    fs::create_dir_all(&project).unwrap();
    let cache = root.join("cache");
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            cache.to_str().unwrap(),
            "import",
            path.to_str().unwrap(),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let manifest = fs::read_to_string(project.join("relift.toml")).unwrap();
    assert!(manifest.contains("model = \"wii\""), "{manifest}");
    let dir = cache.join("projects/sample/import");
    assert_eq!(fs::read(dir.join("main.dol")).unwrap(), d[0x4000..0x4104]);
    assert_eq!(
        fs::read(dir.join("apploader.img")).unwrap(),
        d[0x2440..0x24c0]
    );
    let disc = fs::read(dir.join("disc.iso")).unwrap();
    assert!(disc[..0x4d04] == d[..0x4d04]);
}

#[test]
fn wii_import_caches_only_valid_coefficient_tables() {
    let root = tiny::scratch("wii-coefficients");
    let project = root.join("sample");
    let cache = root.join("cache");
    let system = root.join("system");
    let dump = root.join("extracted");
    fs::create_dir_all(&project).unwrap();
    fs::create_dir_all(&system).unwrap();
    extract(&dump, &image());
    let input = system.join("dsp_coef.bin");
    let output = cache.join("projects/sample/import/dsp_coef.bin");
    let run = |replace| {
        let mut args = vec![
            "--cache-dir",
            cache.to_str().unwrap(),
            "import",
            "--system-data",
            system.to_str().unwrap(),
            dump.to_str().unwrap(),
        ];
        if replace {
            args.push("--replace-system-data");
        }
        tiny::relift(&project, &args)
    };
    relift_cache::write_if_changed(&input, &[0; 4096]).unwrap();
    let invalid = run(false);
    assert!(!invalid.status.success());
    assert!(String::from_utf8_lossy(&invalid.stderr).contains("AX coefficient"));
    assert!(!output.exists());

    let mut bytes = [0; 4096];
    for phase in bytes[..3072].as_chunks_mut::<8>().0 {
        phase[..2].copy_from_slice(&0x6000u16.to_be_bytes());
    }
    relift_cache::write_if_changed(&input, &bytes).unwrap();
    let first = run(false);
    assert!(
        first.status.success(),
        "{}",
        String::from_utf8_lossy(&first.stderr)
    );
    assert_eq!(fs::read(&output).unwrap(), bytes);
    let saved = bytes;
    bytes[4095] = 1;
    relift_cache::write_if_changed(&input, &bytes).unwrap();
    let refused = run(false);
    assert!(!refused.status.success());
    assert!(String::from_utf8_lossy(&refused.stderr).contains("--replace-system-data"));
    assert_eq!(fs::read(&output).unwrap(), saved);
    let replaced = run(true);
    assert!(
        replaced.status.success(),
        "{}",
        String::from_utf8_lossy(&replaced.stderr)
    );
    assert_eq!(fs::read(&output).unwrap(), bytes);
    assert_eq!(
        fs::read_to_string(output.with_extension("sha256")).unwrap(),
        "cad92e114878ae6cef7f396f1d52ca6d24afe4a442457785a93916842223b1bd  dsp_coef.bin\n"
    );
    fs::remove_dir_all(root).unwrap();
}

#[test]
fn wii_trees() {
    let d = image();
    for name in ["DATA", "", "data"] {
        let root = tiny::scratch(&format!("wii-tree-{name}"));
        let tree = root.join("tree");
        extract(&tree.join(name), &d);
        check(&root, &tree, &d);
        fs::remove_dir_all(root).unwrap();
    }
}
/// An uncompressed raw group with the disc partition table, followed by two
/// plaintext groups. Only the second partition is DATA.
fn container(d: &[u8], rvz: bool) -> Vec<u8> {
    use sha1::{Digest, Sha1};
    let stride = if rvz { 12 } else { 8 };
    let mut b = vec![0u8; 0x50200 + 2 * 0x7c04];
    let len = b.len() as u32;
    b[..4].copy_from_slice(if rvz { b"RVZ\x01" } else { b"WIA\x01" });
    b[0x58..0xd8].copy_from_slice(&d[..0x80]);
    let mut put = |i: usize, x: u32| b[i..i + 4].copy_from_slice(&x.to_be_bytes());
    for (at, x) in [
        (4, 0x1000000),
        (8, 0x1000000),
        (12, 0xdc),
        (0x28, 0xb8000),
        (0x30, len),
        (0x48, 2),
        (0x54, 0x200000),
        (0xd8, 2),
        (0xdc, 0x30),
        (0xe4, 0x124),
        (0xfc, 1),
        (0x104, 0x184),
        (0x108, 24),
        (0x10c, 3),
        (0x114, 0x19c),
        (0x118, 3 * stride),
        (0x134, 14),
        (0x138, 1),
        (0x13c, 1),
        (0x140, 1),
        (0x164, 22),
        (0x168, 1),
        (0x16c, 2),
        (0x170, 1),
        (0x188, 0x80),
        (0x190, 0x4ff80),
        (0x198, 1),
        (0x19c, 0x80),
        (0x1a0, 0x50000),
        (0x40200, 2),
        (0x40204, 0x40020 / 4),
        (0x40220, 0x50000 / 4),
        (0x40224, 1),
        (0x40228, 0x90000 / 4),
    ] {
        put(at, x);
    }
    for i in 0..2 {
        let at = 0x19c + ((i + 1) * stride) as usize;
        put(at, (0x50200 + i * 0x7c04) / 4);
        put(at + 4, 0x7c04);
    }
    b[0x57e08..][..d.len()].copy_from_slice(d);
    for (at, range) in [(0xe8, 0x124..0x184), (16, 0x48..0x124), (0x34, 0..0x34)] {
        let hash = Sha1::digest(&b[range]);
        b[at..at + 20].copy_from_slice(&hash);
    }
    b
}

#[test]
fn wii_containers() {
    let d = image();
    for rvz in [true, false] {
        let root = tiny::scratch(&format!("wii-container-{rvz}"));
        let file = root.join("disc.bin");
        relift_cache::write_if_changed(&file, &container(&d, rvz)).unwrap();
        check(&root, &file, &d);
        fs::remove_dir_all(root).unwrap();
    }
}

#[test]
fn wii_build_rel() {
    let root = tiny::scratch("wii-build");
    let tree = root.join("tree");
    let mut d = image();
    let mut rel = *include_bytes!("../../../guests/gc/formats/tests/prog/module.rel");
    rel[3] = 1;
    rel[0x83] = 1;
    d[0x4828..0x482e].copy_from_slice(b"a.rel\0");
    d[0x4820..0x4824].copy_from_slice(&(rel.len() as u32).to_be_bytes());
    d[0x4d00..][..rel.len()].copy_from_slice(&rel);
    extract(&tree, &d);
    relift_cache::write_if_changed(&tree.join("files/dir/a.rel"), &rel).unwrap();
    check(&root, &tree, &d);
    let cache = root.join("cache");
    let out = tiny::relift(
        &root.join("sample"),
        &["--cache-dir", cache.to_str().unwrap(), "-j", "4", "build"],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let c = cache.join("projects/sample/build/host/c");
    let program = fs::read_to_string(c.join("program.c")).unwrap();
    // The Wii model, the apploader's own unit (not REL 1's) and the modules
    // registered for OSLink before the machine starts.
    for want in [
        "rl_gc_app_traced_count",
        "RL_GC_WII",
        "&rl_gc_app_unit",
        "rl_gc_register_rels();",
        "#include \"dol/rels.h\"",
    ] {
        assert!(program.contains(want), "{want} missing from program.c");
    }
    assert!(
        fs::read_to_string(c.join("dol/rels.h"))
            .unwrap()
            .contains("&rl_gc_m1_unit")
    );
    assert!(c.join("rel1/unit.c").is_file());
    fs::remove_dir_all(root).unwrap();
}
