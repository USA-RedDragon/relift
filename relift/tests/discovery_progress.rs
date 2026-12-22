//! The default CLI must show discovery before its completed analysis summary,
//! even on a pipe and for a cartridge too small to hit a timer.
mod tiny;

use relift_cache::write_if_changed;
use std::fs;

fn check(name: &str, rom: &[u8], row: &str) {
    let dir = tiny::scratch(&format!("discovery-{row}"));
    write_if_changed(&dir.join(name), rom).unwrap();
    let run = |args: &[&str]| {
        let mut cli = vec!["--cache-dir", "cache", "-j", "2", "--color", "never"];
        cli.extend_from_slice(args);
        tiny::relift_env(&dir, &cli, &[("RELIFT_TEST_SEED", "off")])
    };
    let import = run(&["import", name]);
    assert!(import.status.success(), "{import:?}");
    // Both guests read bundled hooks at the start of lift. Stop there to
    // exercise real discovery without requiring a native toolchain.
    let manifest = dir.join("relift.toml");
    let text = fs::read_to_string(&manifest).unwrap()
        + "\n[[mods.bundled]]\nname='stop'\nsource='mods/stop.c'\n";
    write_if_changed(&manifest, text.as_bytes()).unwrap();
    let build = |args: &[&str]| {
        let out = run(args);
        let stderr = String::from_utf8(out.stderr).unwrap();
        assert!(
            !out.status.success() && stderr.contains("stop.c"),
            "{stderr}"
        );
        stderr
    };
    let default = build(&["build"]);
    let quiet = build(&["-q", "build"]);
    let json = build(&["-q", "--progress", "json", "build"]);
    fs::remove_dir_all(dir).unwrap();
    let label = "discovering code";
    assert!(
        !quiet.contains(label) && !quiet.contains("unresolved"),
        "{quiet}"
    );
    assert!(!json.contains(label), "{json}");
    let mut lines = default.lines();
    assert!(lines.any(|line| line.contains(label)), "{default}");
    assert!(lines.any(|line| line.contains("unresolved")), "{default}");

    let mut analysis = json
        .lines()
        .filter(|line| line.starts_with('{'))
        .map(|line| serde_json::from_str::<serde_json::Value>(line).unwrap())
        .filter(|event| event["stage"] == "analyze" && event["row"] == row);
    // The two DS units give us a measurable update even on this tiny input.
    if row == "units" {
        assert!(
            analysis.any(|event| event["done"].as_u64().is_some_and(|n| n > 0)
                && event.get("total") == Some(&serde_json::Value::Null)),
            "{json}"
        );
    }
    let end = analysis.next_back().expect("analysis completion");
    assert_eq!(end.get("done"), Some(&serde_json::Value::Null), "{json}");
    assert_eq!(end.get("total"), Some(&serde_json::Value::Null), "{json}");
}

#[test]
fn ds_discovery_progress() {
    check(
        "sample.nds",
        &relift_nds_formats::synth::rom(&Default::default()),
        "units",
    );
}

#[test]
fn game_boy_discovery_progress() {
    let mut rom = relift_gb_formats::synth::rom(&Default::default());
    rom[0x150] = 0xc9; // ret
    relift_gb_formats::synth::fix_checksums(&mut rom);
    check("sample.gb", &rom, "rom");
}
