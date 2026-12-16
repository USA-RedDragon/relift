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
