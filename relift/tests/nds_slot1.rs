//! Build a synthetic two-CPU cartridge with one project-supplied Slot-1 device.

use relift_cache::write_if_changed;
use std::fs;
use std::path::PathBuf;

struct Scratch(PathBuf);

impl Drop for Scratch {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}

#[test]
fn local_original_is_verified_without_modifying_the_project() {
    let path = std::env::temp_dir().join(format!("original-{}", std::process::id()));
    fs::create_dir(&path).unwrap();
    let scratch = Scratch(path);
    let dir = &scratch.0;
    let rom = relift_nds_formats::synth::rom(&Default::default());
    let digest = relift_nds_formats::checksum::hex(&relift_nds_formats::checksum::sha256(&rom));
    let manifest = format!("[game]\nguest='nds'\ntitle='Shared'\nrom_sha256='{digest}'\n[nds]\n");
    write_if_changed(&dir.join("relift.toml"), manifest.as_bytes()).unwrap();
    let original = dir.join("selected.nds");
    write_if_changed(&original, b"wrong revision").unwrap();
    let build = |slot: &str, policy: &str| {
        relift_proc::command(env!("CARGO_BIN_EXE_relift"))
            .current_dir(dir)
            .env("XDG_CONFIG_HOME", dir.join("config"))
            .args(["--cache-dir", "cache", "-j", "2", "--original", slot])
            .arg(&original)
            .args(["build", "--package.appimage", policy])
            .env("RELIFT_APPIMAGE_CACHE_ONLY", "1")
            .env_remove("RELIFT_APPIMAGE_RUNTIME")
            .args(["--toolchain.appimagetool", "appimagetool"])
            .output()
            .unwrap()
    };
    let rejected = build("game.rom", "never");
    assert!(!rejected.status.success());
    assert!(
        String::from_utf8_lossy(&rejected.stderr).contains("rom_sha256"),
        "{rejected:?}"
    );
    write_if_changed(&original, &rom).unwrap();
    let unrelated = build("game.program", "never");
    assert!(!unrelated.status.success());
    assert!(String::from_utf8_lossy(&unrelated.stderr).contains("game.program"));
    write_if_changed(&dir.join("relift.toml"), b"[game]\nguest='nds'\n").unwrap();
    let unpinned = build("game.rom", "never");
    assert!(!unpinned.status.success());
    assert!(String::from_utf8_lossy(&unpinned.stderr).contains("game.rom_sha256"));
    assert!(!dir.join("cache").exists());
    write_if_changed(&dir.join("relift.toml"), manifest.as_bytes()).unwrap();
    let out = build("game.rom", "never");
    assert!(out.status.success(), "{out:?}");
    assert_eq!(
        fs::read_to_string(dir.join("relift.toml")).unwrap(),
        manifest
    );
    // Requesting an AppImage must reach the packager, not silently return
    // the ELF from the previous build. No tool or download is needed: the
    // fresh cache cannot contain the pinned runtime.
    #[cfg(all(
        target_os = "linux",
        any(target_arch = "x86_64", target_arch = "aarch64")
    ))]
    {
        let out = build("game.rom", "always");
        assert!(
            !out.status.success(),
            "expected an AppImage request, got {out:?}"
        );
        assert!(
            String::from_utf8_lossy(&out.stderr).contains("AppImage runtime not cached"),
            "{out:?}"
        );
    }
    assert_eq!(fs::read(original).unwrap(), rom);
}

#[test]
fn cached_original_must_match_any_declared_pin() {
    let path = std::env::temp_dir().join(format!("cached-original-{}", std::process::id()));
    fs::create_dir(&path).unwrap();
    let scratch = Scratch(path);
    let dir = &scratch.0;
    let rom = relift_nds_formats::synth::rom(&Default::default());
    let digest = relift_nds_formats::checksum::hex(&relift_nds_formats::checksum::sha256(&rom));
    fs::create_dir(dir.join("local copy")).unwrap();
    let cached = dir.join("local copy/rom.nds");
    write_if_changed(&cached, &rom).unwrap();
    let build = |pin: &str| {
        let manifest =
            format!("[game]\nguest='nds'\ntitle='Shared'\nimport_dir='local copy'\n{pin}\n[nds]\n");
        write_if_changed(&dir.join("relift.toml"), manifest.as_bytes()).unwrap();
        let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
            .current_dir(dir)
            .env("XDG_CONFIG_HOME", dir.join("config"))
            .env("RELIFT_PACKAGE_APPIMAGE", "never")
            .args(["--cache-dir", "cache", "-j", "2", "build"])
            .output()
            .unwrap();
        assert_eq!(
            fs::read_to_string(dir.join("relift.toml")).unwrap(),
            manifest
        );
        assert_eq!(fs::read(&cached).unwrap(), rom);
        out
    };
    for pin in [
        format!("rom_sha256='{}'", "0".repeat(64)),
        "rom_sha256='bad'".into(),
        "rom_sha256=42".into(),
    ] {
        let out = build(&pin);
        assert!(!out.status.success(), "accepted {pin}");
        assert!(
            String::from_utf8_lossy(&out.stderr).contains("game.rom_sha256"),
            "{out:?}"
        );
    }
    for pin in [
        format!("rom_sha256='{}'", digest.to_ascii_uppercase()),
        String::new(),
    ] {
        let out = build(&pin);
        assert!(out.status.success(), "{out:?}");
    }
}

#[test]
fn discovery_reports_completed_runs_in_plain_build_logs() {
    use relift_nds_formats::synth::{self, OverlaySpec, Spec};

    let path = std::env::temp_dir().join(format!("discovery-{}", std::process::id()));
    fs::create_dir(&path).unwrap();
    let scratch = Scratch(path);
    let dir = &scratch.0;
    // A call from ARM9 seeds a second run of the overlay, not a fourth unit.
    let mut spec = Spec::default();
    spec.arm9.entry = spec.arm9.ram;
    let overlay = 0x0220_0000;
    spec.overlays9.push(OverlaySpec {
        id: 4,
        ram: overlay,
        data: 0xe12f_ff1eu32.to_le_bytes().to_vec(), // bx lr
        bss: 0,
        compress: false,
        authenticated: false,
        static_init: (0, 0),
    });
    let mut rom = synth::rom(&spec);
    let at = relift_nds_formats::Rom::parse(&rom)
        .unwrap()
        .header
        .arm9
        .rom_offset as usize;
    let call = 0xeb00_0000 | ((overlay - spec.arm9.entry - 8) >> 2);
    rom[at..at + 4].copy_from_slice(&call.to_le_bytes());
    rom[at + 4..at + 8].copy_from_slice(&0xeaff_fffeu32.to_le_bytes());
    synth::fix_crcs(&mut rom);
    write_if_changed(&dir.join("test.nds"), &rom).unwrap();
    let tool = |args: &[&str]| {
        let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
            .current_dir(dir)
            .env("XDG_CONFIG_HOME", dir.join("config"))
            .args(["--cache-dir", "cache", "-j", "2"])
            .env("RELIFT_PACKAGE_APPIMAGE", "never")
            .args(args)
            .output()
            .unwrap();
        assert!(out.status.success(), "{out:?}");
        assert!(!String::from_utf8_lossy(&out.stdout).contains("discovery"));
        String::from_utf8(out.stderr).unwrap()
    };
    tool(&["import", "test.nds"]);
    let plain = tool(&["build"]);
    let (_, progress) = plain
        .split_once("discovering code in 3 units")
        .expect(&plain);
    let (progress, _) = progress.split_once("unresolved").expect(&plain);
    assert!(!progress.contains('%'), "{plain}");
    for unit in ["static", "arm7", "ov4"] {
        assert!(progress.contains(&format!("{unit} run 1 in ")), "{plain}");
    }
    assert!(progress.contains("4 runs  ov4 run 2 in "), "{plain}");
    assert!(progress.contains("in 3 units, 4 runs,"), "{plain}");
    let quiet = tool(&["-q", "build"]);
    assert!(!quiet.contains("discovering code") && !quiet.contains("ov4 run"));
    let json = tool(&["-q", "--progress", "json", "build"]);
    let events: Vec<serde_json::Value> = json
        .lines()
        .filter(|line| line.starts_with('{'))
        .map(|line| serde_json::from_str(line).unwrap())
        .filter(|event: &serde_json::Value| event["stage"] == "analyze")
        .collect();
    assert!(
        events
            .iter()
            .any(|e| e["done"] == 4 && e["total"].is_null()),
        "{json}"
    );
}

#[test]
fn import_uses_the_cartridge_banner_instead_of_the_internal_title() {
    let dir = std::env::temp_dir().join(format!("banner-{}", std::process::id()));
    fs::create_dir(&dir).unwrap();
    let scratch = Scratch(dir);
    let dir = &scratch.0;
    let mut rom = relift_nds_formats::synth::rom(&Default::default());
    let offset = rom.len();
    rom[0x68..0x6c].copy_from_slice(&(offset as u32).to_le_bytes());
    let mut banner = [0u8; 0x840];
    banner[0] = 1;
    for (slot, name) in [(1, "Sample Cart\nStudio"), (2, "Étoile\nStudio")] {
        let (pairs, _) = banner[0x240 + slot * 256..].as_chunks_mut::<2>();
        for (pair, ch) in pairs.iter_mut().zip(name.encode_utf16()) {
            *pair = ch.to_le_bytes();
        }
    }
    let crc = relift_nds_formats::checksum::crc16(&banner[0x20..]);
    banner[2..4].copy_from_slice(&crc.to_le_bytes());
    rom.extend_from_slice(&banner);
    relift_nds_formats::synth::fix_crcs(&mut rom);
    write_if_changed(&dir.join("test.nds"), &rom).unwrap();
    let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
        .current_dir(dir)
        .env("XDG_CONFIG_HOME", dir.join("config"))
        .env("LC_ALL", "fr_FR.UTF-8")
        .args(["--cache-dir", "cache", "import", "test.nds"])
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let manifest = fs::read_to_string(dir.join("relift.toml")).unwrap();
    let project: toml::Value = toml::from_str(&manifest).unwrap();
    assert_eq!(project["game"]["title"].as_str(), Some("Étoile"));
    assert!(String::from_utf8_lossy(&out.stderr).contains("Étoile"));
}

#[test]
#[ignore = "requires the native C toolchain and NDS runtime"]
fn slot1_is_linked_once_and_can_be_removed() {
    let name = format!("slot1-{}", std::process::id());
    let path = std::env::temp_dir().join(&name);
    fs::create_dir(&path).unwrap();
    let scratch = Scratch(path);
    let dir = &scratch.0;
    fs::create_dir(dir.join("cart")).unwrap();
    let mut rom = relift_nds_formats::synth::rom(&Default::default());
    for at in [0x20, 0x30] {
        let off = u32::from_le_bytes(rom[at..at + 4].try_into().unwrap()) as usize;
        let ram = rom[at + 8..at + 12].to_vec();
        rom[at + 4..at + 8].copy_from_slice(&ram);
        // Both CPUs spin until the host ends the first frame.
        rom[off..off + 4].copy_from_slice(&0xeaff_fffeu32.to_le_bytes());
    }
    relift_nds_formats::synth::fix_crcs(&mut rom);
    write_if_changed(&dir.join("test.nds"), &rom).unwrap();
    let tool = |args: &[&str]| {
        let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
            .current_dir(dir)
            .env("XDG_CONFIG_HOME", dir.join("config"))
            .env("XDG_DATA_HOME", dir.join("data"))
            .args(["--cache-dir", "cache", "-j", "3"])
            .env("RELIFT_PACKAGE_APPIMAGE", "never")
            .args(args)
            .output()
            .unwrap();
        assert!(out.status.success(), "{out:?}");
        String::from_utf8_lossy(&out.stderr).into_owned()
    };
    tool(&["import", "test.nds"]);
    let manifest = dir.join("relift.toml");
    let plain = fs::read_to_string(&manifest).unwrap();
    let named = plain.replace("title = \"SYNTH\"", "title = \"Sample Cartridge\"");
    assert_ne!(named, plain);
    write_if_changed(
        &manifest,
        format!("{named}\n[nds.slot1]\nsources = [\"cart/adapter.c\", \"cart/helper.c\"]\n")
            .as_bytes(),
    )
    .unwrap();
    write_if_changed(
        &dir.join("cart/adapter.c"),
        br#"#include "slot1.h"
#include "helper.h"
int rl_nds_slot1_init(rl_nds *m) { return m ? helper() : -1; }
"#,
    )
    .unwrap();
    write_if_changed(&dir.join("cart/helper.h"), b"int helper(void);\n").unwrap();
    write_if_changed(
        &dir.join("cart/helper.c"),
        b"#include <stdio.h>\nint helper(void) { puts(\"registered\"); return -1; }\n",
    )
    .unwrap();
    let exe = dir
        .join("cache/projects")
        .join(&name)
        .join("build/host")
        .join(format!("{name}{}", std::env::consts::EXE_SUFFIX));
    let run = || {
        relift_proc::command(&exe)
            .current_dir(dir)
            .env("XDG_CONFIG_HOME", dir.join("config"))
            .env("XDG_DATA_HOME", dir.join("data"))
            .args([
                "--headless",
                "--no-save",
                "--frames",
                "1",
                "--max-ticks",
                "3000000",
            ])
            .output()
            .unwrap()
    };
    let banner = tool(&["build"]);
    assert!(banner.contains("(Sample Cartridge,"), "{banner}");
    let failed = run();
    assert_eq!(
        String::from_utf8_lossy(&failed.stdout)
            .matches("registered")
            .count(),
        1,
        "{failed:?}"
    );
    assert_eq!(failed.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&failed.stderr).contains("Slot-1"));
    // A changed source must rebuild even though the generated wrapper is unchanged.
    write_if_changed(
        &dir.join("cart/helper.c"),
        b"#include <stdio.h>\nint helper(void) { puts(\"registered\"); return 0; }\n",
    )
    .unwrap();
    tool(&["build"]);
    let started = run();
    assert!(started.status.success(), "{started:?}");
    assert_eq!(
        String::from_utf8_lossy(&started.stdout)
            .matches("registered")
            .count(),
        1,
        "{started:?}"
    );
    write_if_changed(&manifest, plain.replace("title = \"SYNTH\"", "").as_bytes()).unwrap();
    fs::remove_dir_all(dir.join("cart")).unwrap();
    let banner = tool(&["build"]);
    assert!(banner.contains("(SYNTH,"), "{banner}");
    let stock = run();
    assert!(stock.status.success(), "{stock:?}");
    assert!(!String::from_utf8_lossy(&stock.stdout).contains("registered"));
}

#[test]
fn explicit_cartridges_check_import_bytes_before_sdk_setup() {
    let path = std::env::temp_dir().join(format!("cartridge-pin-{}", std::process::id()));
    fs::create_dir(&path).unwrap();
    let scratch = Scratch(path);
    let dir = &scratch.0;
    let original = dir.join("selected image");
    for guest in ["gb", "gba", "nds", "sms", "n64"] {
        let mut image = vec![0; 0x4000 + 512];
        image[..4].copy_from_slice(&[0x37, 0x80, 0x40, 0x12]);
        write_if_changed(&original, &image).unwrap();
        // A raw-image pin must fail after stripping the copier header or
        // converting the V64 words, just like a wrong revision elsewhere.
        let pin = if matches!(guest, "sms" | "n64") {
            relift_nds_formats::checksum::hex(&relift_switch_formats::sha256(&image))
        } else {
            "0".repeat(64)
        };
        let manifest = format!("[game]\nguest='{guest}'\nrom_sha256='{pin}'\n[[sdk]]\n");
        write_if_changed(&dir.join("relift.toml"), manifest.as_bytes()).unwrap();
        let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
            .current_dir(dir)
            .env("XDG_CONFIG_HOME", dir.join("config"))
            .args(["--cache-dir", "cache", "-j", "1", "--original", "game.rom"])
            .arg(&original)
            .arg("build")
            .output()
            .unwrap();
        assert!(!out.status.success());
        assert!(
            String::from_utf8_lossy(&out.stderr).contains("does not match game.rom_sha256"),
            "{guest}: {out:?}"
        );
        assert!(!dir.join("cache").exists());
    }
}
