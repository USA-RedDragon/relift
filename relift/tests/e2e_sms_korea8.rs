//! Lift authored cartridges that execute from each Korean 8 KiB bank window.

mod tiny;

use std::fmt::Write as _;
use std::path::{Path, PathBuf};

fn cartridge(nemesis: bool) -> Vec<u8> {
    let mut rom = vec![0xff; 0x20000];
    let first = if nemesis { 0x1e000 } else { 0 };
    let mut bytes = vec![0xf3, 0x31, 0xf0, 0xdf];
    for (selector, page) in [10, 11, 8, 9].into_iter().enumerate() {
        bytes.extend([0x3e, page, 0x32, selector as u8, 0]);
    }
    for (i, window) in [0x40, 0x60, 0x80, 0xa0].into_iter().enumerate() {
        bytes.extend([0xcd, 0, window, 0x32, i as u8, 0xc0]);
        let last = 0x1fff + usize::from(window) * 0x100;
        let [lo, hi] = (last as u16).to_le_bytes();
        bytes.extend([0x3a, lo, hi, 0x32, (4 + i) as u8, 0xc0]);
    }
    bytes.extend([0x3a, 0xff, 0x1f, 0x32, 8, 0xc0]);
    bytes.extend([0x3a, 0xff, 0x3f, 0x32, 9, 0xc0]);
    bytes.extend([0x3e, 12, 0x32, 0, 0, 0xcd, 5, 0x80, 0x32, 12, 0xc0]);
    bytes.extend([0xcd, 0, 0x80, 0x32, 10, 0xc0]);
    bytes.extend([0x3e, 0x6a, 0x32, 11, 0xc0, 0x18, 0xfe]);
    rom[first..first + bytes.len()].copy_from_slice(&bytes);
    for bank in 0..16 {
        rom[bank * 0x2000 + 0x1fff] = 0xa0 + bank as u8;
    }
    for bank in 8..12 {
        let i = bank * 0x2000;
        rom[i..i + 3].copy_from_slice(&[0x3e, 0x20 + bank as u8, 0xc9]);
    }
    rom[0x18000..0x18008].copy_from_slice(&[0x3e, 13, 0x32, 0, 0, 0x3e, 0x99, 0xc9]);
    rom[0x1a005..0x1a008].copy_from_slice(&[0x3e, 0x2c, 0xc9]);
    rom[0x7ff0..0x7ff8].copy_from_slice(b"TMR SEGA");
    rom[0x7fff] = 0x4f;
    rom
}

fn stage_cartridge() -> Vec<u8> {
    let mut rom = cartridge(false);
    rom[..3].copy_from_slice(&[0xf3, 0x18, 0xfe]);
    rom
}

fn project(root: &Path, name: &str, rom: &[u8]) -> PathBuf {
    let cache = root.join("cache");
    let c = cache.to_str().unwrap();
    let project = root.join(name);
    std::fs::create_dir(&project).unwrap();
    let image = root.join(format!("{name}.sms"));
    relift_cache::write_if_changed(&image, rom).unwrap();
    let imported = tiny::relift(
        &project,
        &["--cache-dir", c, "import", image.to_str().unwrap()],
    );
    assert!(
        imported.status.success(),
        "{name}: {}",
        String::from_utf8_lossy(&imported.stderr)
    );
    let manifest = project.join("relift.toml");
    let config = std::fs::read_to_string(&manifest).unwrap();
    let mut edited = String::new();
    let mut replaced = false;
    for line in config.lines() {
        if line.starts_with("mapper =") {
            writeln!(edited, "mapper = '{name}'").unwrap();
            replaced = true;
        } else {
            edited.push_str(line);
            edited.push('\n');
        }
    }
    assert!(replaced, "{config}");
    relift_cache::write_if_changed(&manifest, edited.as_bytes()).unwrap();
    project
}

#[test]
fn korean_8k_mappers_reject_patches_that_leave_partial_pages() {
    let root = tiny::scratch("e2e-sms-korea8-partial");
    let name = "korea-msx";
    let project = project(&root, name, &stage_cartridge());
    let cache = root.join("cache");
    let c = cache.to_str().unwrap();
    let bad = project.join("partial.ips");
    relift_cache::write_if_changed(&bad, b"PATCH\x02\x00\x00\x00\x01\x55EOF").unwrap();
    let patched = tiny::relift_env(
        &project,
        &[
            "--cache-dir",
            c,
            "-j",
            "4",
            "build",
            "--mods",
            "partial.ips",
        ],
        &[("RELIFT_SMS_TRACE", "")],
    );
    assert!(
        !patched.status.success()
            && String::from_utf8_lossy(&patched.stderr).contains("complete 8 KiB ROM pages"),
        "{name}: {}",
        String::from_utf8_lossy(&patched.stderr)
    );
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn korean_8k_mappers_reject_unrepresentable_trace_locations() {
    let root = tiny::scratch("e2e-sms-korea8-trace");
    let name = "korea-msx";
    let project = project(&root, name, &stage_cartridge());
    let cache = root.join("cache");
    let c = cache.to_str().unwrap();
    let trace = project.join("exec.tsv");
    relift_cache::write_if_changed(
        &trace,
        b"cpu\tpc\tregion\toffset\tfirst\tcount\tbytes\nz80\t0000\trom\t0000\t0\t1\tf3\n",
    )
    .unwrap();
    let traced = tiny::relift_env(
        &project,
        &["--cache-dir", c, "-j", "4", "build"],
        &[("RELIFT_SMS_TRACE", trace.to_str().unwrap())],
    );
    assert!(
        !traced.status.success()
            && String::from_utf8_lossy(&traced.stderr)
                .contains("8 KiB mappers do not support execution traces"),
        "{name}: {}",
        String::from_utf8_lossy(&traced.stderr)
    );
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn korean_8k_mappers_lift_the_fixed_vector_and_all_four_selected_windows() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-sms-korea8");
    let cache = root.join("cache");
    let c = cache.to_str().unwrap();
    for (name, nemesis) in [("korea-msx", false), ("nemesis", true)] {
        let project = project(&root, name, &cartridge(nemesis));
        let built = tiny::relift_env(
            &project,
            &["--cache-dir", c, "-j", "4", "build"],
            &[("RELIFT_SMS_TRACE", "")],
        );
        assert!(
            built.status.success(),
            "{name}: {}",
            String::from_utf8_lossy(&built.stderr)
        );
        let path = cache.join(format!("projects/{name}/build/host/{name}"));
        let ram = root.join(format!("{name}.bin"));
        let ran = relift_proc::command(path)
            .args(["--headless", "--frames", "2", "--no-save", "--dump-ram"])
            .arg(&ram)
            .env("RELIFT_REPORT_DIR", &root)
            .output()
            .unwrap();
        assert!(
            ran.status.success(),
            "{name}: {}",
            String::from_utf8_lossy(&ran.stderr)
        );
        assert_eq!(
            &std::fs::read(ram).unwrap()[..13],
            &[
                0x28,
                0x29,
                0x2a,
                0x2b,
                0xa8,
                0xa9,
                0xaa,
                0xab,
                if nemesis { 0xaf } else { 0xa0 },
                0xa1,
                0x2c,
                0x6a,
                0x99
            ],
            "{name}"
        );
    }
    std::fs::remove_dir_all(root).unwrap();
}
