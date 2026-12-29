//! End to end for the Master System guest: import a synthetic cartridge,
//! build without a trace, and run headless. Its interrupt counts frames,
//! records the pad and writes a tone to the PSG. A project trace can also
//! supplement discovery. Skipped with a note when clang is not on `PATH`.

#[cfg(target_os = "linux")]
mod sms_chip_probe;
mod tiny;

#[path = "sms_ram/variants.rs"]
mod ram_variants;

/// Reset at 0: `di; im 1; ld sp, $dff0; ld a, $60; out ($bf), a;
/// ld a, $81; out ($bf), a; ei; halt; jr -3`; the handler at 0x38:
/// `push af; in a, ($bf); ld a, ($c000); inc a; ld ($c000), a;
/// in a, ($dc); ld ($c001), a; ld a, $8e; out ($7f), a; ld a, $07; out ($7f), a; ld a, $90;
/// out ($7f), a; pop af; ei; reti`.
const CODE: &[(usize, &[u8])] = &[
    (
        0x0000,
        &[
            0xF3, 0xED, 0x56, 0x31, 0xF0, 0xDF, 0x3E, 0x60, 0xD3, 0xBF, 0x3E, 0x81, 0xD3, 0xBF,
            0xFB, 0x76, 0x18, 0xFD,
        ],
    ),
    (
        0x0038,
        &[
            0xF5, 0xDB, 0xBF, 0x3A, 0x00, 0xC0, 0x3C, 0x32, 0x00, 0xC0, 0xDB, 0xDC, 0x32, 0x01,
            0xC0, 0x3E, 0x8E, 0xD3, 0x7F, 0x3E, 0x07, 0xD3, 0x7F, 0x3E, 0x90, 0xD3, 0x7F, 0xF1,
            0xFB, 0xED, 0x4D,
        ],
    ),
];

fn rom() -> Vec<u8> {
    let mut rom = vec![0u8; 0x8000];
    for (at, bytes) in CODE {
        rom[*at..*at + bytes.len()].copy_from_slice(bytes);
    }
    rom[0x7FF0..0x7FF8].copy_from_slice(b"TMR SEGA");
    rom[0x7FFF] = 0x4C;
    rom
}

#[cfg(target_os = "linux")]
#[test]
fn lifted_sms_uses_the_saved_video_chip_at_start_for_only_that_game() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-sms-video-chip");
    let data = root.join("data");
    let cache = root.join("cache");
    let cache = cache.to_str().unwrap();
    let build = |name: &str, unique: u8| {
        let project = root.join(name);
        std::fs::create_dir(&project).unwrap();
        let image = root.join(format!("{name}.sms"));
        let mut cart = rom();
        let reset = [
            0xf3, 0x3e, 0x04, 0xd3, 0xbf, 0x3e, 0x80, 0xd3, 0xbf, 0x3e, 0x01, 0xd3, 0xbf, 0x3e,
            0x87, 0xd3, 0xbf, 0x3e, 0x11, 0xd3, 0xbf, 0x3e, 0xc0, 0xd3, 0xbf, 0x3e, 0x10, 0xd3,
            0xbe, 0x3e, 0x6a, 0x32, 0x00, 0xc0, 0x18, 0xfe,
        ];
        cart[..reset.len()].copy_from_slice(&reset);
        cart[0x7ffc] = 1;
        cart[0x7fea] = unique;
        relift_cache::write_if_changed(&image, &cart).unwrap();
        let imported = tiny::relift(
            &project,
            &["--cache-dir", cache, "import", image.to_str().unwrap()],
        );
        assert!(
            imported.status.success(),
            "{}",
            String::from_utf8_lossy(&imported.stderr)
        );
        let built = tiny::relift(&project, &["--cache-dir", cache, "-j", "4", "build"]);
        assert!(
            built.status.success(),
            "{}",
            String::from_utf8_lossy(&built.stderr)
        );
        (
            root.join(format!("cache/projects/{name}/build/host/{name}")),
            sms_chip_probe::settings_path(&data, &cart),
        )
    };
    let run = |exe: &std::path::Path, arm: &str, blue: u8, extra: &[&str]| {
        let shots = root.join(arm);
        std::fs::create_dir(&shots).unwrap();
        let ram = shots.join("ram.bin");
        let out = relift_proc::command(exe)
            .args(["--headless", "--frames", "3", "--no-save", "--png-dir"])
            .arg(&shots)
            .arg("--dump-ram")
            .arg(&ram)
            .args(extra)
            .env("XDG_DATA_HOME", &data)
            .env("RELIFT_REPORT_DIR", &root)
            .output()
            .unwrap();
        let stderr = String::from_utf8_lossy(&out.stderr);
        assert!(out.status.success(), "{arm}: {stderr}");
        assert_eq!(std::fs::read(ram).unwrap()[0], 0x6a, "{arm}: guest setup");
        let file = std::fs::File::open(shots.join("frame000003.png")).unwrap();
        let mut reader = png::Decoder::new(std::io::BufReader::new(file))
            .read_info()
            .unwrap();
        let mut buf = vec![0; reader.output_buffer_size().unwrap()];
        let frame = reader.next_frame(&mut buf).unwrap();
        assert_eq!(frame.color_type, png::ColorType::Rgb);
        let center = ((frame.height / 2 * frame.width + frame.width / 2) * 3) as usize;
        assert_eq!(
            &buf[center..center + 3],
            &[0, 0, blue],
            "{arm}: video chip blue level"
        );
        stderr.into_owned()
    };
    let (one, settings) = build("chip-one", 1);
    std::fs::create_dir_all(settings.parent().unwrap()).unwrap();
    let common = data.join("relift/games/sms-0001/settings.json");
    std::fs::create_dir_all(common.parent().unwrap()).unwrap();
    relift_cache::write_if_changed(&common, br#"{"sms.video_chip":"original"}"#).unwrap();
    run(&one, "unset", 0x55, &[]);
    relift_cache::write_if_changed(&settings, br#"{"sms.video_chip":"original"}"#).unwrap();
    run(&one, "original", 0x68, &[]);
    let options = root.join("options.json");
    relift_cache::write_if_changed(&options, br#"{"mods":[],"sms.video_chip":"later"}"#).unwrap();
    let args = ["--relift-settings", options.to_str().unwrap()];
    let warnings = run(&one, "original_with_options_after_restart", 0x68, &args);
    assert_eq!(
        warnings
            .matches("sms.video_chip: ignored outside the game's private settings")
            .count(),
        1,
        "{warnings}"
    );
    let (two, other) = build("chip-two", 2);
    assert_ne!(settings, other);
    run(&two, "same_product_code_other_game", 0x55, &[]);
    relift_cache::write_if_changed(&settings, br#"{"sms.video_chip":"later"}"#).unwrap();
    run(&one, "later", 0x55, &[]);
    relift_cache::write_if_changed(&settings, br#"{"sms.video_chip":"invalid-chip"}"#).unwrap();
    let warning = run(&one, "invalid", 0x55, &[]);
    assert!(
        warning.contains("sms.video_chip") && warning.contains("invalid-chip"),
        "{warning}"
    );
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
#[cfg(target_os = "linux")]
fn lifted_sms_video_chip_controls_mode_and_sprite_zoom() {
    use sms_chip_probe::{Chip, Region, Scene, authored_rom, run_native_arm};

    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-sms-video-chip-modes");
    let data = root.join("data");
    let cache = root.join("cache");
    let cache = cache.to_str().unwrap();
    for (name, scene, region) in [
        ("zoom", Scene::Zoom, Region::Ntsc),
        ("mode-ntsc", Scene::Mode1110, Region::Ntsc),
        ("mode-pal", Scene::Mode1110, Region::Pal),
        ("mirror", Scene::NametableMirror, Region::Ntsc),
    ] {
        let project = root.join(name);
        std::fs::create_dir(&project).unwrap();
        let image = root.join(format!("{name}.sms"));
        let cart = authored_rom(scene, 1);
        let settings = sms_chip_probe::settings_path(&data, &cart);
        std::fs::create_dir_all(settings.parent().unwrap()).unwrap();
        relift_cache::write_if_changed(&image, &cart).unwrap();
        let imported = tiny::relift(
            &project,
            &["--cache-dir", cache, "import", image.to_str().unwrap()],
        );
        assert!(
            imported.status.success(),
            "{}",
            String::from_utf8_lossy(&imported.stderr)
        );
        let manifest = project.join("relift.toml");
        let text = std::fs::read_to_string(&manifest).unwrap();
        let key = "region = \"ntsc-u\"";
        assert_eq!(text.matches(key).count(), 1);
        let text = text.replace(key, &format!("region = \"{}\"", region.manifest_value()));
        relift_cache::write_if_changed(&manifest, text.as_bytes()).unwrap();
        let built = tiny::relift(&project, &["--cache-dir", cache, "-j", "4", "build"]);
        assert!(
            built.status.success(),
            "{}",
            String::from_utf8_lossy(&built.stderr)
        );
        let exe = root.join(format!("cache/projects/{name}/build/host/{name}"));
        for chip in [Chip::Unset, Chip::Later, Chip::Original] {
            if let Some(json) = chip.settings_json() {
                relift_cache::write_if_changed(&settings, json).unwrap();
            } else if settings.exists() {
                std::fs::remove_file(&settings).unwrap();
            }
            let shots = root.join(format!("{name}-{chip:?}"));
            run_native_arm(&exe, &data, &root, &shots, scene, chip, region);
        }
    }
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
#[cfg(target_os = "linux")]
fn lifted_sms_family_sprite_zoom_doubles_both_axes() {
    use sms_chip_probe::ZoomProfile;

    let root = tiny::scratch("e2e-sms-family-zoom");
    let cache = root.join("cache");
    let cache = cache.to_str().unwrap();
    for profile in [ZoomProfile::GameGear, ZoomProfile::Sg1000] {
        let name = profile.extension();
        let project = root.join(name);
        std::fs::create_dir(&project).unwrap();
        let image = root.join(format!("zoom.{name}"));
        relift_cache::write_if_changed(&image, &profile.cartridge()).unwrap();
        let imported = tiny::relift(
            &project,
            &["--cache-dir", cache, "import", image.to_str().unwrap()],
        );
        assert!(
            imported.status.success(),
            "{name}: {}",
            String::from_utf8_lossy(&imported.stderr)
        );
        let built = tiny::relift_env(
            &project,
            &["--cache-dir", cache, "-j", "4", "build"],
            &[("RELIFT_SMS_TRACE", "")],
        );
        assert!(
            built.status.success(),
            "{name}: {}",
            String::from_utf8_lossy(&built.stderr)
        );
        let shots = project.join("frames");
        std::fs::create_dir(&shots).unwrap();
        let out =
            relift_proc::command(root.join(format!("cache/projects/{name}/build/host/{name}")))
                .args(["--headless", "--frames", "3", "--no-save", "--png-dir"])
                .arg(&shots)
                .arg("--dump-ram")
                .arg(shots.join("ram.bin"))
                .env("RELIFT_REPORT_DIR", &root)
                .output()
                .unwrap();
        assert!(
            out.status.success(),
            "{name}: {}",
            String::from_utf8_lossy(&out.stderr)
        );
        profile.check(&shots);
    }
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn lifted_sega_slot_zero_respects_fixed_and_banked_edges() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let mut cart = vec![0; 0x20000];
    let reset = [
        0xf3, 0x31, 0xf0, 0xdf, 0x3e, 0x07, 0x32, 0xfd, 0xff, 0x3a, 0xff, 0x03, 0x32, 0x00, 0xc0,
        0x3a, 0xff, 0x3f, 0x32, 0x01, 0xc0, 0x3a, 0x00, 0x40, 0x32, 0x02, 0xc0, 0x3a, 0x00, 0x04,
        0x32, 0x03, 0xc0, 0xc3, 0x01, 0x04,
    ];
    cart[..reset.len()].copy_from_slice(&reset);
    cart[0x03ff] = 0x1b;
    cart[0x0400] = 0x2d;
    cart[0x3fff] = 0x38;
    cart[0x4000] = 0x46;
    cart[0x7ff0..0x7ff8].copy_from_slice(b"TMR SEGA");
    cart[0x7fff] = 0x4f;
    let bank = 7 * 0x4000;
    cart[bank + 0x03ff] = 0xe1;
    cart[bank + 0x0400] = 0xa7;
    cart[bank + 0x3fff] = 0x37;
    for (offset, marker) in [(0x0401, 0xe0), (bank + 0x0401, 0x5a)] {
        cart[offset..offset + 7].copy_from_slice(&[0x3e, marker, 0x32, 0x04, 0xc0, 0x18, 0xfe]);
    }
    let root = tiny::scratch("e2e-sms-slot0");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).unwrap();
    let image = root.join("banked.sms");
    relift_cache::write_if_changed(&image, &cart).unwrap();
    let cache = root.join("cache");
    let cache_str = cache.to_str().unwrap();
    let imported = tiny::relift(
        &project,
        &["--cache-dir", cache_str, "import", image.to_str().unwrap()],
    );
    assert!(
        imported.status.success(),
        "{}",
        String::from_utf8_lossy(&imported.stderr)
    );
    let built = tiny::relift(&project, &["--cache-dir", cache_str, "-j", "4", "build"]);
    assert!(
        built.status.success(),
        "{}",
        String::from_utf8_lossy(&built.stderr)
    );
    let ram = root.join("ram.bin");
    let out = relift_proc::command(cache.join("projects/sample/build/host/sample"))
        .args([
            "--headless",
            "--frames",
            "2",
            "--dump-ram",
            ram.to_str().unwrap(),
        ])
        .env("RELIFT_REPORT_DIR", &root)
        .output()
        .expect("the lifted fixture runs");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert_eq!(
        &std::fs::read(&ram).expect("lifted RAM dump")[..5],
        &[0x1b, 0x37, 0x46, 0xa7, 0x5a]
    );
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn genesis_m3_cartridge_import_selects_sms_on_the_genesis_board() {
    let root = tiny::scratch("e2e-genesis-m3");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).unwrap();
    let image = root.join("source.md");
    relift_cache::write_if_changed(&image, &rom()).unwrap();
    relift_cache::write_if_changed(&root.join("source.md.board.toml"), b"m3 = \"low\"\n").unwrap();
    let cache = root.join("cache");
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            cache.to_str().unwrap(),
            "import",
            "--guest",
            "genesis",
            image.to_str().unwrap(),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let manifest = std::fs::read_to_string(project.join("relift.toml")).unwrap();
    assert!(manifest.contains("guest = \"sms\""), "{manifest}");
    assert!(manifest.contains("board = \"genesis\""), "{manifest}");
    std::fs::remove_dir_all(root).unwrap();
}

/// An exec trace of every instruction of [`CODE`].
fn trace() -> String {
    let mut t = String::from("cpu\tpc\tregion\toffset\tfirst_frame\tcount\tbytes\n");
    let rom = rom();
    for (at, bytes) in CODE {
        let mut off = 0;
        while off < bytes.len() {
            let a = at + off;
            let w = &rom[a..a + 4];
            let n = relift_sms::code::length(w, a as u16).expect("decodes");
            t.push_str(&format!(
                "z80\t{a:06x}\trom\t{a:x}\t0\t1\t{:02x}{:02x}{:02x}{:02x}\n",
                w[0], w[1], w[2], w[3]
            ));
            off += usize::from(n);
        }
    }
    t
}

#[test]
fn discovery_builds_and_the_program_runs_with_sound() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-sms");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join("tone.sms");
    relift_cache::write_if_changed(&image, &rom()).expect("the ROM is writable");
    let exec = project.join("exec.tsv");
    relift_cache::write_if_changed(&exec, trace().as_bytes()).expect("the trace is writable");
    let cache = root.join("cache").display().to_string();
    let image = image.display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", &image]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let toml = std::fs::read_to_string(project.join("relift.toml")).expect("relift.toml");
    assert!(toml.contains("guest = \"sms\""), "{toml}");
    let out = tiny::relift_env(
        &project,
        &["--cache-dir", &cache, "-j", "4", "build"],
        &[("RELIFT_SMS_TRACE", "")],
    );
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(stderr.contains("0 instructions not lifted"), "{stderr}");
    let host = root.join("cache/projects/sample/build/host");
    let ram = root.join("ram.bin").display().to_string();
    let out = relift_proc::command(host.join("sample"))
        .args(["--headless", "--frames", "30", "--dump-ram", &ram])
        .env("RELIFT_REPORT_DIR", &root)
        .output()
        .expect("the program runs");
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(
        out.status.success(),
        "{stdout}\n{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert!(stdout.starts_with("frames 30 "), "{stdout}");
    let audio = stdout
        .lines()
        .find(|l| l.starts_with("audio frames "))
        .expect("the sound line");
    let peak: i32 = audio
        .split_whitespace()
        .nth(4)
        .and_then(|p| p.parse().ok())
        .expect("a peak");
    assert!(peak > 1000, "{audio}");
    let ram = std::fs::read(&ram).expect("the RAM dump");
    let irqs = ram[0].wrapping_sub(0xAB);
    assert!((28..=30).contains(&irqs), "{irqs} frame interrupts");
    assert_eq!(ram[1] & 0x10, 0x10, "button 1 is up without a script");
    let scripted = root.join("ram-scripted.bin").display().to_string();
    let out = relift_proc::command(host.join("sample"))
        .args(["--headless", "--frames", "30", "--dump-ram", &scripted])
        .env("RELIFT_REPORT_DIR", &root)
        .env("RELIFT_INPUT_SCRIPT", "10+100:p1.1")
        .output()
        .expect("the program runs");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let ram = std::fs::read(&scripted).expect("the RAM dump");
    assert_eq!(ram[1] & 0x10, 0, "the input script holds button 1");
    let manifest = project.join("relift.toml");
    relift_cache::write_if_changed(
        &manifest,
        toml.replacen("[game]\n", "[game]\nexec_trace = 'exec.tsv'\n", 1)
            .as_bytes(),
    )
    .unwrap();
    let out = tiny::relift_env(
        &project,
        &["--cache-dir", &cache, "-j", "4", "build"],
        &[("RELIFT_SMS_TRACE", "nonexistent.tsv")],
    );
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(stderr.contains("0 instructions not lifted"), "{stderr}");
    let _ = std::fs::remove_dir_all(&root);
}
