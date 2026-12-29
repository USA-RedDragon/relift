//! End to end for the Game Boy guest: a synthetic cartridge whose code
//! jumps (`jp hl`) to an address it builds from the joypad register goes
//! through `relift import` and `relift build`, and the release build stops
//! at the jump with a stop report that names the site: a release build has
//! no CPU interpreter to run the unlifted code on. The `--dev` build runs
//! it on the device library's CPU. Skipped with a note when clang is not
//! on `PATH`.

mod tiny;

use relift_gb_formats::synth;

#[test]
fn the_settings_loader_skips_the_gb_table() {
    #[derive(serde::Deserialize, Debug, PartialEq)]
    #[serde(deny_unknown_fields)]
    struct Settings {
        jobs: u32,
    }

    let text =
        "jobs = 3\n[[gb.cheat]]\nid = \"fixture\"\nformat = \"game-genie\"\ncode = \"3D1-52F\"\n";
    assert_eq!(
        relift::projectfile::settings_from_str::<Settings>(text).unwrap(),
        Settings { jobs: 3 }
    );
}

#[test]
fn mbc7_release_executes_reset_zero_and_high_rom_banks() {
    banked_release_runs(0x22, 0x07, [(1, 1), (0, 0), (0x81, 0x81)]);
}

#[test]
fn huc1_release_executes_reset_zero_and_masked_rom_banks() {
    banked_release_runs(0xff, 0x06, [(1, 1), (0, 0), (0x7f, 0x3f)]);
}

#[test]
fn huc3_release_executes_reset_zero_and_masked_rom_banks() {
    banked_release_runs(0xfe, 0x07, [(1, 1), (0, 0), (0xff, 0x7f)]);
}

#[test]
fn pocket_camera_release_executes_reset_zero_and_masked_rom_banks() {
    banked_release_runs(0xfc, 0x06, [(1, 1), (0, 0), (0x7f, 0x3f)]);
}

#[test]
fn tama5_release_executes_reset_zero_and_high_nibble_rom_banks() {
    banked_release_runs(0xfd, 0x05, [(1, 1), (0, 0), (0x2a, 0x2a)]);
}

#[test]
fn mbc30_release_executes_high_rom_banks_and_reads_eight_ram_banks() {
    banked_release_runs(0x10, 0x07, [(1, 1), (0x80, 0x80), (0xff, 0xff)]);
}

fn banked_release_runs(cart_type: u8, rom_size: u8, banks: [(u8, u8); 3]) {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch(&format!("e2e-gb-banks-{cart_type:02x}"));
    let mbc30 = cart_type == 0x10;
    let mut rom = synth::rom(&synth::Spec {
        cart_type,
        rom_size,
        ram_size: if mbc30 { 0x05 } else { 0 },
        ..synth::Spec::default()
    });
    rom[..0x100].fill(0xd3);
    rom[0x150..].fill(0xff);
    let mut code = Vec::new();
    if mbc30 {
        code.extend([0x3e, 0x0a, 0xea, 0, 0]);
        for bank in 0..8 {
            code.extend([0x3e, bank, 0xea, 0, 0x40, 0x3e, 0x71 + bank, 0xea, 0, 0xa0]);
        }
        for bank in 0..8 {
            code.extend([
                0x3e,
                bank,
                0xea,
                0,
                0x40,
                0xfa,
                0,
                0xa0,
                0xfe,
                0x71 + bank,
                0x28,
                1,
                0xd3,
            ]);
        }
    }
    for (i, ((selector, bank), marker)) in banks.into_iter().zip([0x5a, 0xa5, 0x3c]).enumerate() {
        if i != 0 {
            let tama5 = [
                0xaf,
                0xea,
                1,
                0xa0,
                0x3e,
                selector & 0xf,
                0xea,
                0,
                0xa0,
                0x3e,
                1,
                0xea,
                1,
                0xa0,
                0x3e,
                selector >> 4,
                0xea,
                0,
                0xa0,
            ];
            let direct = [0x3e, selector, 0xea, 0, 0x20];
            let switch = if cart_type == 0xfd {
                &tama5[..]
            } else {
                &direct[..]
            };
            code.extend_from_slice(switch);
        }
        code.extend([0xcd, 0, 0x42, 0xfe, marker, 0x28, 1, 0xd3]);
        let offset = usize::from(bank) * 0x4000 + 0x200;
        rom[offset..offset + 3].copy_from_slice(&[0x3e, marker, 0xc9]);
    }
    finish_banked_case(&root, &mut rom, code);
}

#[test]
fn mbc6_release_executes_both_rom_windows_and_a_split_instruction() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-gb-banks-20");
    let mut rom = synth::rom(&synth::Spec {
        cart_type: 0x20,
        rom_size: 0x02,
        ..synth::Spec::default()
    });
    rom[..0x100].fill(0xd3);
    rom[0x150..].fill(0xff);
    let mut code = Vec::new();
    for (page, hi, marker) in [
        (2, 0x42, 0x5a),
        (3, 0x62, 0x3c),
        (5, 0x42, 0xad),
        (4, 0x62, 0x81),
    ] {
        if page == 5 {
            code.extend([0x3e, 5, 0xea, 0, 0x20, 0x3e, 4, 0xea, 0, 0x30]);
        }
        let at = page * 0x2000 + 0x200;
        rom[at..at + 3].copy_from_slice(&[0x3e, marker, 0xc9]);
        code.extend([0xcd, 0, hi, 0xfe, marker, 0x28, 1, 0xd3]);
    }
    rom[6 * 0x2000 - 1] = 0x3e;
    rom[4 * 0x2000..4 * 0x2000 + 2].copy_from_slice(&[0x7d, 0xc9]);
    code.extend([0xcd, 0xff, 0x5f, 0xfe, 0x7d, 0x28, 1, 0xd3]);
    finish_banked_case(&root, &mut rom, code);
}

#[test]
fn a_miss_in_mbc6_flash_names_the_flash_and_learns_nothing() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-gb-mbc6-flash");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).unwrap();
    let mut rom = synth::rom(&synth::Spec {
        cart_type: 0x20,
        rom_size: 0x02,
        ..synth::Spec::default()
    });
    rom[..0x100].fill(0xd3);
    rom[0x150..].fill(0xff);
    let code = [0x3e, 8, 0xea, 0, 0x28, 0x21, 0, 0x42, 0xe9];
    rom[0x150..0x150 + code.len()].copy_from_slice(&code);
    synth::fix_checksums(&mut rom);
    let image = root.join("flash.gb");
    relift_cache::write_if_changed(&image, &rom).unwrap();
    let cache = root.join("cache").display().to_string();
    for args in [
        vec!["--cache-dir", &cache, "import", image.to_str().unwrap()],
        vec!["--cache-dir", &cache, "-j", "2", "build"],
    ] {
        let out = tiny::relift(&project, &args);
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
    }
    let learned = root.join("cache/projects/sample/import/learned.txt");
    let before = std::fs::read_to_string(&learned).unwrap_or_default();
    let reports = root.join("reports");
    let out = relift_proc::command(
        root.join("cache/projects/sample/build/host")
            .join(format!("sample{}", std::env::consts::EXE_SUFFIX)),
    )
    .args(["--headless", "--no-save", "--no-audio", "--frames", "5"])
    .env("RELIFT_REPORT_DIR", &reports)
    .output()
    .unwrap();
    let err = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(70), "{err}");
    let file = std::fs::read_dir(&reports)
        .unwrap()
        .next()
        .unwrap()
        .unwrap()
        .path();
    let report = std::fs::read_to_string(file).unwrap();
    let after = std::fs::read_to_string(&learned).unwrap_or_default();
    assert!(
        after == before && report.contains("no lifted code at guest 0x4200 (cartridge flash)"),
        "learned: {after}\n{report}"
    );
}

fn finish_banked_case(root: &std::path::Path, rom: &mut [u8], mut code: Vec<u8>) {
    code.extend([
        0x06, 3, 0x0e, 5, 0x16, 8, 0x1e, 13, 0x26, 21, 0x2e, 34, 0x40, 0x18, 0xfe,
    ]);
    rom[0x150..0x150 + code.len()].copy_from_slice(&code);
    synth::fix_checksums(rom);
    let project = root.join("sample");
    std::fs::create_dir_all(&project).unwrap();
    let image = root.join("banked.gbc");
    let case = root.join("banked.case");
    let cache = root.join("cache").display().to_string();
    relift_cache::write_if_changed(&image, rom).unwrap();
    relift_cache::write_if_changed(&case, b"protocol=mooneye\ncycles=200000\n").unwrap();
    for args in [
        vec!["--cache-dir", &cache, "import", image.to_str().unwrap()],
        vec!["--cache-dir", &cache, "-j", "2", "build"],
    ] {
        let out = tiny::relift(&project, &args);
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
    }
    let out = relift_proc::command(
        root.join("cache/projects/sample/build/host")
            .join(format!("sample{}", std::env::consts::EXE_SUFFIX)),
    )
    .args([
        "--headless",
        "--no-save",
        "--no-audio",
        "--case",
        case.to_str().unwrap(),
        "--stats",
    ])
    .output()
    .unwrap();
    let err = String::from_utf8_lossy(&out.stderr);
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(
        out.status.success() && stdout.contains("relift-gb: pass:"),
        "{stdout}\n{err}"
    );
    let lifted = err
        .split_once("relift-gb stats: lifted ")
        .and_then(|(_, stats)| stats.split_whitespace().next())
        .and_then(|n| n.parse::<u64>().ok());
    assert!(lifted.is_some_and(|n| n > 0), "{err}");
}

#[cfg(unix)]
#[test]
fn battery_save_rejections_preserve_the_original_file() {
    use std::fs;
    use std::os::unix::fs::PermissionsExt;

    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-gb-battery");
    let project = root.join("sample");
    fs::create_dir(&project).unwrap();
    let image = root.join("battery.gb");
    let cache = root.join("cache");
    let mut rom = synth::rom(&synth::Spec {
        cart_type: 0x03, // MBC1 + RAM + battery
        ram_size: 0x02,  // 8 KiB
        ..synth::Spec::default()
    });
    // Enable cartridge RAM, write $5a at $a000, then loop.
    let code = [
        0x3e, 0x0a, 0xea, 0, 0, 0x3e, 0x5a, 0xea, 0, 0xa0, 0x18, 0xfe,
    ];
    rom[0x150..0x150 + code.len()].copy_from_slice(&code);
    synth::fix_checksums(&mut rom);
    relift_cache::write_if_changed(&image, &rom).unwrap();
    let cache_arg = cache.to_str().unwrap();
    for args in [
        vec!["--cache-dir", cache_arg, "import", image.to_str().unwrap()],
        vec!["--cache-dir", cache_arg, "-j", "1", "build"],
    ] {
        let out = tiny::relift(&project, &args);
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
    }
    let save = root.join("battery.sav");
    let run = || {
        let out = relift_proc::command(cache.join("projects/sample/build/host/sample"))
            .args([
                "--headless",
                "--no-audio",
                "--no-learn",
                "--frames",
                "2",
                "--save",
                save.to_str().unwrap(),
            ])
            .output()
            .unwrap();
        let err = String::from_utf8_lossy(&out.stderr);
        assert!(out.status.success(), "{err}");
        err.into_owned()
    };
    // Positive control: the same session writes battery RAM and creates a new file.
    run();
    let original = fs::read(&save).unwrap();
    assert_eq!((original.len(), original[0]), (0x2000, 0x5a));

    let unreadable = vec![0xa5; original.len()];
    relift_cache::write_if_changed(&save, &unreadable).unwrap();
    fs::set_permissions(&save, fs::Permissions::from_mode(0o000)).unwrap();
    // Root can read mode-000 files; that run still exercises the length checks below.
    let read_error = fs::File::open(&save).is_err();
    let unreadable_err = read_error.then(run);
    fs::set_permissions(&save, fs::Permissions::from_mode(0o600)).unwrap();
    let unreadable_after = fs::read(&save).unwrap();

    relift_cache::write_if_changed(&save, &[0xa5; 17]).unwrap();
    let short_err = run();
    let short_after = fs::read(&save).unwrap();
    relift_cache::write_if_changed(&save, &vec![0x7b; original.len() + 1]).unwrap();
    let long_err = run();
    let long_after = fs::read(&save).unwrap();

    assert!(
        unreadable_after == unreadable
            && short_after == [0xa5; 17]
            && long_after == vec![0x7b; original.len() + 1],
        "overwritten battery save: unreadable={}, short={}, long={}; diagnostics: {unreadable_err:?} {short_err:?} {long_err:?}",
        unreadable_after != unreadable,
        short_after != [0xa5; 17],
        long_after != vec![0x7b; original.len() + 1],
    );
    for err in unreadable_err.into_iter().chain([short_err, long_err]) {
        assert!(err.contains("leaving it untouched"), "{err}");
    }
}

#[test]
fn dev_build_loads_the_battery_image_into_the_lifted_device() {
    use std::fs;

    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-gb-dev-battery");
    let project = root.join("sample");
    fs::create_dir(&project).unwrap();
    let image = root.join("battery.gb");
    let cache = root.join("cache");
    let save = root.join("battery.sav");
    let mut rom = synth::rom(&synth::Spec {
        cart_type: 0x03,
        ram_size: 0x02,
        ..synth::Spec::default()
    });
    rom[..0x100].fill(0xd3);
    rom[0x150..].fill(0xff);
    let code = [
        0x3e, 0x0a, 0xea, 0, 0, 0xfa, 0, 0xa0, 0xea, 1, 0xa0, 0x18, 0xfe,
    ];
    rom[0x150..0x150 + code.len()].copy_from_slice(&code);
    synth::fix_checksums(&mut rom);
    relift_cache::write_if_changed(&image, &rom).unwrap();
    let mut battery = vec![0; 0x2000];
    battery[0] = 0x5a;
    relift_cache::write_if_changed(&save, &battery).unwrap();
    let cache_arg = cache.to_str().unwrap();
    for args in [
        vec!["--cache-dir", cache_arg, "import", image.to_str().unwrap()],
        vec!["--cache-dir", cache_arg, "-j", "1", "build", "--dev"],
    ] {
        let out = tiny::relift(&project, &args);
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
    }
    let out = relift_proc::command(
        cache
            .join("projects/sample/build/host")
            .join(format!("sample{}", std::env::consts::EXE_SUFFIX)),
    )
    .current_dir(&root)
    .args([
        "--headless",
        "--no-audio",
        "--no-learn",
        "--frames",
        "5",
        "--save",
        save.to_str().unwrap(),
    ])
    .output()
    .unwrap();
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{err}");
    battery[1] = 0x5a;
    assert!(
        fs::read(&save).unwrap() == battery,
        "lifted CPU did not copy the saved byte"
    );
}

/// `ld a, $30; ldh ($00), a; ldh a, ($00); and $0F; ld h, $C0; ld l, a;
/// jp hl` at `0x150`: with no button down the joypad reads `$0F`, so the
/// jump at `0x15B` goes to `0xC00F` in work RAM, which holds no lifted code.
fn rom() -> Vec<u8> {
    let mut rom = synth::rom(&synth::Spec::default());
    rom[..0x100].fill(0xd3);
    rom[0x150..].fill(0xff);
    let code = [
        0x3E, 0x30, 0xE0, 0x00, 0xF0, 0x00, 0xE6, 0x0F, 0x26, 0xC0, 0x6F, 0xE9, 0x18, 0xFE,
    ];
    rom[0x150..0x150 + code.len()].copy_from_slice(&code);
    synth::fix_checksums(&mut rom);
    rom
}

#[test]
fn a_release_build_stops_at_unlifted_code_with_a_report_naming_the_jump() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-gb-miss");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join("miss.gb");
    relift_cache::write_if_changed(&image, &rom()).expect("the ROM is writable");
    let cache = root.join("cache").display().to_string();
    let image = image.display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", &image]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let host = root.join("cache/projects/sample/build/host");
    let reports = root.join("reports");
    let out = relift_proc::command(host.join(format!("sample{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--no-save", "--no-audio", "--frames", "5"])
        .env("RELIFT_REPORT_DIR", &reports)
        .output()
        .expect("the program runs");
    let err = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(70), "{err}");
    let files: Vec<_> = std::fs::read_dir(&reports)
        .expect("a report folder")
        .map(|e| e.unwrap().path())
        .collect();
    assert_eq!(files.len(), 1, "{files:?}");
    let report = std::fs::read_to_string(&files[0]).unwrap();
    for want in [
        "\nkind: missed code\nsummary: no lifted code at guest 0xc00f (RAM); no lifted code for the instruction in RAM (opcode 0x",
        "\nguest: gb\n",
        "\ntransfer: jump\ntarget: 0xc00f\n",
        "\ntarget where: WRAM\n",
        "\nsite: 0x15b rom0+0x15b\nsite function: ",
        "\nsite words 0x157: 0f 26 c0 6f e9 18 fe ",
        "\n  af 0f",
    ] {
        assert!(report.contains(want), "{want:?} in\n{report}");
    }
    let learned = root.join("cache/projects/sample/import/learned.txt");
    let before = std::fs::read_to_string(&learned).unwrap();
    assert!(
        before.lines().any(|line| line == "ram c00f 000"),
        "{before}"
    );
    let file = files[0].display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "report", &file]);
    let text = String::from_utf8_lossy(&out.stdout);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert!(text.contains("=> 0x015b: e9"), "{text}");
    assert!(text.contains("lifted C at the site (c/"), "{text}");
    assert!(text.contains("ram c00f 000 is already in "), "{text}");
    assert_eq!(std::fs::read_to_string(&learned).unwrap(), before);
    let out = tiny::relift(
        &project,
        &["--cache-dir", &cache, "-j", "4", "build", "--dev"],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = relift_proc::command(host.join(format!("sample{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--no-save", "--no-audio", "--frames", "5"])
        .env("RELIFT_REPORT_DIR", root.join("reports-dev"))
        .output()
        .expect("the program runs");
    let err = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(70), "{err}");
    assert!(
        err.contains("no lifted code at guest 0xc010 (RAM)"),
        "{err}"
    );
    let files: Vec<_> = std::fs::read_dir(root.join("reports-dev"))
        .expect("a development stop report folder")
        .map(|entry| entry.unwrap().path())
        .collect();
    assert_eq!(files.len(), 1, "{files:?}");
    let report = std::fs::read_to_string(&files[0]).unwrap();
    assert!(report.contains("\ntarget: 0xc010\n"), "{report}");
}

/// An MBC1 cartridge whose code at `0x150` maps bank 1 (`ld a, 1; ld
/// ($2000), a`) and calls `0x4000` there; bank 1 builds an address from the
/// joypad register and jumps to it (`jp hl` at `0x400B`), into work RAM.
fn banked_rom() -> Vec<u8> {
    let mut rom = synth::rom(&synth::Spec {
        cart_type: 0x01,
        rom_size: 0x01,
        ..synth::Spec::default()
    });
    let fixed = [0x3E, 0x01, 0xEA, 0x00, 0x20, 0xCD, 0x00, 0x40, 0x18, 0xFE];
    rom[0x150..0x150 + fixed.len()].copy_from_slice(&fixed);
    let bank1 = [
        0x3E, 0x30, 0xE0, 0x00, 0xF0, 0x00, 0xE6, 0x0F, 0x26, 0xC0, 0x6F, 0xE9,
    ];
    rom[0x4000..0x4000 + bank1.len()].copy_from_slice(&bank1);
    synth::fix_checksums(&mut rom);
    rom
}

#[test]
fn a_miss_from_a_switchable_bank_names_the_site_in_its_bank() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-gb-bank-miss");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join("bank.gb");
    relift_cache::write_if_changed(&image, &banked_rom()).expect("the ROM is writable");
    let cache = root.join("cache").display().to_string();
    let image = image.display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", &image]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let host = root.join("cache/projects/sample/build/host");
    let reports = root.join("reports");
    let out = relift_proc::command(host.join(format!("sample{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--no-save", "--no-audio", "--frames", "5"])
        .env("RELIFT_REPORT_DIR", &reports)
        .output()
        .expect("the program runs");
    let err = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(70), "{err}");
    let file = std::fs::read_dir(&reports)
        .expect("a report folder")
        .next()
        .expect("a report")
        .unwrap()
        .path();
    let report = std::fs::read_to_string(&file).unwrap();
    for want in [
        "\nkind: missed code\n",
        "\ntransfer: jump\ntarget: 0xc00f\n",
        "\nsite: 0x400b bank001+0x400b\nsite function: 0x4001 bank001+0x4001 gb_b001_4001",
    ] {
        assert!(report.contains(want), "{want:?} in\n{report}");
    }
}

/// `ld a, $20; ldh ($00), a` selects the d-pad, then the code at `0x154`
/// reads the joypad until a direction is down (`and $0F; cp $0F; jr z`)
/// and jumps (`jp hl` at `0x15F`) to `0xC000` plus the low nibble: with
/// right down, `0xC00E`.
fn pad_rom() -> Vec<u8> {
    let mut rom = synth::rom(&synth::Spec::default());
    let code = [
        0x3E, 0x20, 0xE0, 0x00, 0xF0, 0x00, 0xE6, 0x0F, 0xFE, 0x0F, 0x28, 0xF8, 0x26, 0xC0, 0x6F,
        0xE9, 0x18, 0xFE,
    ];
    rom[0x150..0x150 + code.len()].copy_from_slice(&code);
    synth::fix_checksums(&mut rom);
    rom
}

#[test]
fn an_input_script_holds_a_button_in_a_headless_run() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-gb-script");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join("pad.gb");
    relift_cache::write_if_changed(&image, &pad_rom()).expect("the ROM is writable");
    let cache = root.join("cache").display().to_string();
    let image = image.display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", &image]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let program = root
        .join("cache/projects/sample/build/host")
        .join(format!("sample{}", std::env::consts::EXE_SUFFIX));
    let out = relift_proc::command(&program)
        .args(["--headless", "--no-save", "--no-audio", "--frames", "20"])
        .env("RELIFT_REPORT_DIR", root.join("reports-none"))
        .output()
        .expect("the program runs");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let reports = root.join("reports");
    let out = relift_proc::command(&program)
        .args(["--headless", "--no-save", "--no-audio", "--frames", "20"])
        .env("RELIFT_REPORT_DIR", &reports)
        .env("RELIFT_INPUT_SCRIPT", "5+100:p1.right")
        .output()
        .expect("the program runs");
    let err = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(70), "{err}");
    let files: Vec<_> = std::fs::read_dir(&reports)
        .expect("a report folder")
        .map(|e| e.unwrap().path())
        .collect();
    assert_eq!(files.len(), 1, "{files:?}");
    let report = std::fs::read_to_string(&files[0]).unwrap();
    assert!(report.contains("\ntarget: 0xc00e\n"), "{report}");
    let _ = std::fs::remove_dir_all(&root);
}

/// Code the program writes at run time: with the d-pad selected, the joypad
/// register's low bit picks the opcode stored at `0xC000` (`add a, $3C`
/// gives `inc a` or `dec a`), followed by a `ret` at `0xC001`, and `call
/// $C000` runs it. The opcode is unknown to the analysis, so the release
/// build has no lifted code there.
fn written_rom() -> Vec<u8> {
    let mut rom = synth::rom(&synth::Spec::default());
    rom[..0x100].fill(0xd3);
    rom[0x150..].fill(0xff);
    let code = [
        0x3E, 0x20, 0xE0, 0x00, 0xF0, 0x00, 0xE6, 0x01, 0xC6, 0x3C, 0xEA, 0x00, 0xC0, 0x3E, 0xC9,
        0xEA, 0x01, 0xC0, 0xCD, 0x00, 0xC0, 0x18, 0xFE,
    ];
    rom[0x150..0x150 + code.len()].copy_from_slice(&code);
    synth::fix_checksums(&mut rom);
    rom
}

#[test]
fn a_release_build_reports_unlifted_code_written_to_ram() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-gb-written");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join("written.gb");
    relift_cache::write_if_changed(&image, &written_rom()).expect("the ROM is writable");
    let cache = root.join("cache").display().to_string();
    let image = image.display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", &image]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let program = root
        .join("cache/projects/sample/build/host")
        .join(format!("sample{}", std::env::consts::EXE_SUFFIX));
    let out = relift_proc::command(&program)
        .args([
            "--headless",
            "--no-save",
            "--no-audio",
            "--stats",
            "--frames",
            "5",
        ])
        .env("RELIFT_REPORT_DIR", root.join("reports"))
        .output()
        .expect("the program runs");
    assert_reported_unlifted_ram(&out, &root);
    let _ = std::fs::remove_dir_all(&root);
}

fn assert_reported_unlifted_ram(out: &std::process::Output, root: &std::path::Path) {
    let err = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(70), "{err}");
    assert!(
        err.contains("no lifted code at guest 0xc000 (RAM)"),
        "{err}"
    );
    let files: Vec<_> = std::fs::read_dir(root.join("reports"))
        .expect("a report folder")
        .map(|entry| entry.unwrap().path())
        .collect();
    assert_eq!(files.len(), 1, "{files:?}");
    let report = std::fs::read_to_string(&files[0]).unwrap();
    for line in ["kind: missed code", "target: 0xc000", "target where: WRAM"] {
        assert!(report.lines().any(|actual| actual == line), "{report}");
    }
}

/// An MBC5 cartridge with four banks whose code at `0x150` picks bank 1 or
/// 2 from the joypad register, copies two bytes from the window to
/// `0xC000` and calls them (`inc a` or `dec a`, then `ret`): the bank is
/// not known to the analysis, so the build cannot lift the copied code.
fn chosen_bank_rom() -> Vec<u8> {
    let mut rom = synth::rom(&synth::Spec {
        cart_type: 0x19,
        rom_size: 0x01,
        ..synth::Spec::default()
    });
    rom[..0x100].fill(0xd3);
    rom[0x150..].fill(0xff);
    let code = [
        0x3E, 0x20, 0xE0, 0x00, 0xF0, 0x00, 0xE6, 0x01, 0x3C, 0xEA, 0x00, 0x20, 0x21, 0x00, 0x40,
        0x11, 0x00, 0xC0, 0x06, 0x02, 0x2A, 0x12, 0x13, 0x05, 0x20, 0xFA, 0xCD, 0x00, 0xC0, 0x18,
        0xFE,
    ];
    rom[0x150..0x150 + code.len()].copy_from_slice(&code);
    rom[0x4000..0x4002].copy_from_slice(&[0x3C, 0xC9]);
    rom[0x8000..0x8002].copy_from_slice(&[0x3D, 0xC9]);
    synth::fix_checksums(&mut rom);
    rom
}

#[test]
fn a_release_build_reports_unlifted_code_copied_from_a_runtime_bank() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-gb-chosen");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join("chosen.gb");
    relift_cache::write_if_changed(&image, &chosen_bank_rom()).expect("the ROM is writable");
    let cache = root.join("cache").display().to_string();
    let image = image.display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", &image]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let program = root
        .join("cache/projects/sample/build/host")
        .join(format!("sample{}", std::env::consts::EXE_SUFFIX));
    let out = relift_proc::command(&program)
        .args([
            "--headless",
            "--no-save",
            "--no-audio",
            "--stats",
            "--frames",
            "5",
        ])
        .env("RELIFT_REPORT_DIR", root.join("reports"))
        .output()
        .expect("the program runs");
    assert_reported_unlifted_ram(&out, &root);
    let _ = std::fs::remove_dir_all(&root);
}

#[cfg(target_os = "linux")]
#[test]
fn lifted_mbc6_flash_reloads_without_changing_battery_bytes() {
    use std::fs;
    use std::io::Read as _;
    use std::process::{Output, Stdio};

    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-gb-mbc6-flash");
    let cache = root.join("cache");
    let project = root.join("sample");
    let image = root.join("fixture.gb");
    let save = root.join("fixture.sav");
    let user_data = root.join("data");
    fs::create_dir(&project).unwrap();
    let mut rom = synth::rom(&synth::Spec {
        cart_type: 0x20,
        ram_size: 3,
        ..synth::Spec::default()
    });
    rom[..0x100].fill(0xd3);
    rom[0x150..].fill(0xff);
    let mut code = vec![];
    let store = |code: &mut Vec<u8>, [lo, hi]: [u8; 2], value| {
        code.extend([0x3e, value, 0xea, lo, hi]);
    };
    for (addr, value) in [
        (0x0c00u16, 1),
        (0x1000, 1),
        (0x2000, 1),
        (0x2800, 8),
        (0x3000, 2),
        (0x3800, 8),
    ] {
        store(&mut code, addr.to_le_bytes(), value);
    }
    code.extend([
        0x06, b'Y', 0xfa, 0x37, 0x40, 0xfe, 0x6c, 0x28, 32, 0x06, b'N',
    ]);
    for (addr, value) in [
        (0x7555u16, 0xaa),
        (0x4aaa, 0x55),
        (0x7555, 0xa0),
        (0x4037, 0x6c),
        (0x4037, 0),
        (0x4000, 0xf0),
    ] {
        store(&mut code, addr.to_le_bytes(), value);
    }
    code.extend([
        0xfa, 0x37, 0x40, 0xfe, 0x6c, 0x28, 2, 0x06, b'X', 0x78, 0xe0, 1, 0x3e, 0x81, 0xe0, 2,
        0x18, 0xfe,
    ]);
    rom[0x150..0x150 + code.len()].copy_from_slice(&code);
    synth::fix_checksums(&mut rom);
    let digest = relift_stage::sha256_hex(&rom);
    let flash = user_data.join(format!("relift/cartridges/gb/{digest}/mbc6.flash"));
    relift_cache::write_if_changed(&image, &rom).unwrap();
    let battery = vec![0x69; 0x8000];
    relift_cache::write_if_changed(&save, &battery).unwrap();
    let cache_arg = cache.to_str().unwrap();
    for args in [
        vec!["--cache-dir", cache_arg, "import", image.to_str().unwrap()],
        vec!["--cache-dir", cache_arg, "-j", "1", "build"],
    ] {
        let out = tiny::relift(&project, &args);
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
    }
    let executable = cache.join("projects/sample/build/host/sample");
    let args = [
        "--headless",
        "--no-audio",
        "--no-learn",
        "--frames",
        "4",
        "--save",
        save.to_str().unwrap(),
    ];
    let check = |out: Output, serial| {
        let stdout = String::from_utf8_lossy(&out.stdout);
        assert!(
            out.status.success() && stdout.lines().any(|s| s.ends_with(serial)),
            "{out:?}"
        );
        assert_eq!(fs::read(&save).unwrap(), battery, "legacy SRAM changed");
        String::from_utf8(out.stderr).unwrap()
    };
    let run = |serial| {
        check(
            relift_proc::command(&executable)
                .args(args)
                .env("XDG_DATA_HOME", &user_data)
                .output()
                .unwrap(),
            serial,
        )
    };
    run(" serial N");
    let bytes = fs::read(&flash).expect("programmed MBC6 flash was not saved");
    assert_eq!(bytes.len(), 0x100101);
    assert_eq!(bytes[0x2037], 0x6c);
    assert_eq!(bytes[0x2036], 0xff);
    assert_eq!(bytes[bytes.len() - 1], 0);
    run(" serial Y");
    assert_eq!(fs::read(&flash).unwrap(), bytes);

    let mut erased = bytes.clone();
    erased[0x2037] = 0xff;
    relift_cache::write_if_changed(&flash, &erased).unwrap();
    let anchor = flash.with_extension("flash.lock");
    let mut owner = relift_proc::command("flock")
        .args(["-F", "-n"])
        .arg(anchor)
        .args(["sh", "-c", "printf x; read -r line"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .spawn()
        .expect("lock holder starts");
    let mut ready = [0];
    owner
        .stdout
        .as_mut()
        .unwrap()
        .read_exact(&mut ready)
        .unwrap();
    assert_eq!(ready, [b'x']);
    let mut long = args;
    long[4] = "601";
    let blocked = check(
        relift_proc::command(&executable)
            .args(long)
            .env("XDG_DATA_HOME", &user_data)
            .output()
            .unwrap(),
        " serial N",
    );
    let old_while_locked = fs::read(&flash).unwrap();
    owner.kill().unwrap();
    assert!(!owner.wait().unwrap().success());
    assert!(
        blocked.matches("could not write the save").count() == 1 && blocked.contains("mbc6.flash"),
        "{blocked}"
    );
    assert_eq!(old_while_locked, erased, "contender changed the owner file");

    let limited = relift_proc::command("python3")
        .args(["-I", "-c", "import os,resource,signal,sys; resource.setrlimit(resource.RLIMIT_FSIZE,(65536,65536)); signal.signal(signal.SIGXFSZ,signal.SIG_IGN); os.execv(sys.argv[1],sys.argv[1:])"])
        .arg(&executable)
        .args(args)
        .env("XDG_DATA_HOME", &user_data)
        .output()
        .unwrap();
    let limited = check(limited, " serial N");
    assert!(
        limited.contains("could not write the save") && limited.contains("mbc6.flash"),
        "{limited}"
    );
    assert_eq!(
        fs::read(&flash).unwrap(),
        erased,
        "failed temporary write replaced the old flash"
    );
    run(" serial N");
    assert_eq!(
        fs::read(&flash).unwrap(),
        bytes,
        "crashed owner left the next writer blocked"
    );
    let mut bad_lock = erased;
    *bad_lock.last_mut().unwrap() = 2;
    for malformed in [&bad_lock[..17], &bad_lock] {
        relift_cache::write_if_changed(&flash, malformed).unwrap();
        let warning = run(" serial N");
        assert!(
            warning.contains("leaving it untouched") && warning.contains("mbc6.flash"),
            "{warning}"
        );
        assert_eq!(
            fs::read(&flash).unwrap(),
            malformed,
            "invalid flash was overwritten"
        );
    }
}

#[test]
fn game_genie_is_applied_to_lifted_opcodes_and_matching_mapped_reads() {
    use std::fs;

    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-gb-genie");
    let cache = root.join("cache");
    let project = root.join("sample");
    let image = root.join("fixture.gb");
    fs::create_dir(&project).unwrap();
    let mut rom = synth::rom(&synth::Spec {
        cart_type: 0x19,
        rom_size: 1,
        ..synth::Spec::default()
    });
    let code = [
        0x3E, 1, 0xEA, 0, 0x20, 0xFA, 0, 0x42, 0x47, 0x3E, 2, 0xEA, 0, 0x20, 0xFA, 0, 0x42, 0x80,
        0xCD, 0, 0x43, 0xE0, 1, 0x3E, 0x81, 0xE0, 2, 0x18, 0xFE,
    ];
    rom[0x150..0x150 + code.len()].copy_from_slice(&code);
    rom[0x4200] = 0x3C;
    rom[0x8200] = 0x11;
    rom[0x8300..0x8302].copy_from_slice(&[0x3C, 0xC9]);
    synth::fix_checksums(&mut rom);
    relift_cache::write_if_changed(&image, &rom).unwrap();
    let cache_arg = cache.to_str().unwrap();
    let cli = |args: &[&str]| {
        let mut full = vec!["--cache-dir", cache_arg, "-j", "1"];
        full.extend_from_slice(args);
        tiny::relift(&project, &full)
    };
    let good = |out: std::process::Output| {
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
    };
    good(cli(&["import", image.to_str().unwrap()]));
    let manifest = project.join("relift.toml");
    let base = fs::read_to_string(&manifest).unwrap();
    let host = cache.join("projects/sample/build/host");
    let program = host.join(format!("sample{}", std::env::consts::EXE_SUFFIX));
    let run = |serial: &str| {
        let out = relift_proc::command(&program)
            .args([
                "--headless",
                "--no-audio",
                "--no-learn",
                "--no-save",
                "--frames",
                "4",
            ])
            .output()
            .unwrap();
        let stdout = String::from_utf8_lossy(&out.stdout);
        assert!(
            out.status.success() && stdout.lines().any(|s| s.ends_with(serial)),
            "{out:?}"
        );
    };
    let set = |body: &str| {
        relift_cache::write_if_changed(&manifest, format!("{base}\n{body}\n").as_bytes()).unwrap();
    };
    fn configuration(codes: &[(&str, &str)]) -> String {
        codes
            .iter()
            .map(|(id, code)| {
                format!("[[gb.cheat]]\nid = {id:?}\nformat = \"game-genie\"\ncode = {code:?}\n")
            })
            .collect()
    }
    good(cli(&["build"]));
    run(" serial N");
    fn c_bytes(path: &std::path::Path) -> std::collections::BTreeMap<std::path::PathBuf, Vec<u8>> {
        let mut files = std::collections::BTreeMap::new();
        for entry in std::fs::read_dir(path).unwrap() {
            let path = entry.unwrap().path();
            if path.is_dir() {
                files.extend(c_bytes(&path));
            } else if matches!(
                path.extension().and_then(std::ffi::OsStr::to_str),
                Some("c" | "h")
            ) {
                files.insert(path.clone(), std::fs::read(path).unwrap());
            }
        }
        files
    }
    let baseline_c = c_bytes(&host.join("c"));
    set("[gb]\ncheat = []");
    good(cli(&["build"]));
    assert_eq!(c_bytes(&host.join("c")), baseline_c);
    set(&configuration(&[
        ("guarded-data", "412-00B-10A"),
        ("opcode", "3D3-00B-10A"),
    ]));
    for args in [&["build"][..], &["build", "--dev"][..]] {
        good(cli(args));
        run(" serial Q");
    }
    for (code, expected) in [
        ("412-00B-00A", "matches no original byte"),
        ("412-00B", "reachable at both"),
    ] {
        set(&configuration(&[("refused", code)]));
        let out = cli(&["build"]);
        assert!(
            !out.status.success() && String::from_utf8_lossy(&out.stderr).contains(expected),
            "{out:?}"
        );
    }
    assert_eq!(fs::read(&image).unwrap(), rom);
}
