//! `relift-esp32` as a subprocess over synthetic firmware.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_esp32_formats::otadata::STATE_VALID;
use relift_esp32_formats::synth::{self, DescSpec};

fn dir(name: &str) -> PathBuf {
    let d = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(name);
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).expect("the scratch dir is creatable");
    d
}

fn put(dir: &Path, name: &str, bytes: &[u8]) -> PathBuf {
    let p = dir.join(name);
    relift_cache::write_if_changed(&p, bytes).expect("the fixture is writable");
    p
}

fn tool(dir: &Path, args: &[&str]) -> Output {
    relift_proc::command(env!("CARGO_BIN_EXE_relift-esp32"))
        .args(args)
        .current_dir(dir)
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("the tool runs")
}

fn path(p: &Path) -> &str {
    p.to_str().expect("utf-8 path")
}

#[test]
fn app_image_json_and_text() {
    let d = dir("esp32-app");
    let f = put(&d, "app.bin", &synth::app(&DescSpec::default()));
    let out = tool(&d, &["info", path(&f), "--json"]);
    assert!(out.status.success());
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("JSON output");
    assert_eq!(v["kind"], "app image");
    assert_eq!(v["image"]["segments"][0]["class"], "drom");
    assert_eq!(v["image"]["segments"][3]["class"], "irom");
    assert_eq!(v["image"]["app_desc"]["project_name"], "synth_app");
    let out = tool(&d, &["info", path(&f)]);
    assert!(out.status.success());
    let t = String::from_utf8_lossy(&out.stdout);
    assert!(t.contains("kind: app image"), "{t}");
    assert!(t.contains("app: synth_app 1.0.0"), "{t}");
    assert!(t.contains("irom     flash 0x"), "{t}");
}

#[test]
fn flash_dump_reports_the_boot_app() {
    let d = dir("esp32-flash");
    let ota = synth::otadata([Some(synth::ota_entry(2, STATE_VALID)), None]);
    let f = put(&d, "flash.bin", &synth::full_flash(Some(ota)));
    let out = tool(&d, &["info", path(&f)]);
    assert!(out.status.success());
    let t = String::from_utf8_lossy(&out.stdout);
    assert!(t.contains("kind: flash dump"), "{t}");
    assert!(t.contains("partitions (md5 valid):"), "{t}");
    assert!(t.contains("otadata 0: seq 2 state valid"), "{t}");
    assert!(t.contains("boot: ota_1 (otadata sector 0) -> ota_1"), "{t}");
}

#[test]
fn table_elf_and_errors() {
    let d = dir("esp32-misc");
    let f = put(&d, "pt.bin", &synth::table(&synth::partitions(), true));
    let out = tool(&d, &["info", path(&f)]);
    assert!(out.status.success());
    assert!(String::from_utf8_lossy(&out.stdout).contains("factory"));
    let mut elf = vec![0u8; 64];
    elf[..4].copy_from_slice(b"\x7fELF");
    elf[5] = 1;
    elf[18] = 94;
    let f = put(&d, "a.elf", &elf);
    let out = tool(&d, &["info", path(&f)]);
    assert!(String::from_utf8_lossy(&out.stdout).contains("kind: Xtensa ELF"));
    let f = put(&d, "enc.bin", &vec![0x5Au8; 1 << 20]);
    let out = tool(&d, &["info", path(&f)]);
    assert!(!out.status.success());
    let e = String::from_utf8_lossy(&out.stderr);
    assert!(
        e.contains("relift-esp32:") && e.contains("not a plain image"),
        "{e}"
    );
    let f = put(&d, "junk.bin", &[0u8; 100]);
    assert!(!tool(&d, &["info", path(&f)]).status.success());
}
