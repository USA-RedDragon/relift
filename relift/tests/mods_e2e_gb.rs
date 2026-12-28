//! Bundled hook mods on the Game Boy guest: a synthetic cartridge adds up
//! results of its code in `d` and ends by jumping to `0xC000 + d`, into work
//! RAM with no lifted code, where a release build stops with a report naming
//! the target. Each mod's hooks change the sum, so the report shows which
//! hooks ran; with every mod off the sum is the stock one. Skipped with a
//! note when clang is not on `PATH`.

mod tiny;

use std::path::{Path, PathBuf};

use relift_gb_formats::synth;

/// The code at `0x150`: `d` collects `b` (hooked at `0x154`), the result of
/// the function at `0x200` (3 doubled; an entry hook returns early), the
/// result of the function at `0x210` (5; a return hook changes it), the
/// carry `adc` reads after `or a` (a hook sets it) and `0x40` when a frame
/// has been presented once the delay loop ran (a hook reads the count).
fn rom() -> Vec<u8> {
    let mut rom = synth::rom(&synth::Spec::default());
    let main: &[u8] = &[
        0x16, 0x00, 0x06, 0x01, 0x78, 0x82, 0x57, 0x3E, 0x03, 0xCD, 0x00, 0x02, 0x82, 0x57, 0xCD,
        0x10, 0x02, 0x82, 0x57, 0xB7, 0x3E, 0x00, 0xCE, 0x00, 0x82, 0x57, 0x01, 0x00, 0x00, 0x0B,
        0x78, 0xB1, 0x20, 0xFB, 0x3E, 0x00, 0x82, 0x57, 0x6A, 0x26, 0xC0, 0xE9,
    ];
    rom[0x150..0x150 + main.len()].copy_from_slice(main);
    rom[0x200..0x202].copy_from_slice(&[0x87, 0xC9]);
    rom[0x210..0x213].copy_from_slice(&[0x3E, 0x05, 0xC9]);
    synth::fix_checksums(&mut rom);
    rom
}

const REGS: &str =
    "#include <relift/mod.h>\n\nRL_HOOK(rom, 0x154, RL_REG(b, uint8_t, b)) {\n    b += 0x10;\n}\n";
const ENTRY: &str = "#include <relift/mod.h>\n\nRL_HOOK_ENTRY(rom, 0x200, RL_REG(a, uint8_t, a)) {\n    if (a == 3)\n        rl_return_u64(0x20);\n}\n";
const RET: &str = "#include <relift/mod.h>\n\nRL_HOOK_RETURN(rom, 0x210, RL_REG(a, uint8_t, a)) {\n    a += 3;\n}\n";
const FLAGS: &str = "#include <relift/mod.h>\n\nRL_HOOK(rom, 0x164) {\n    rl_set_flag(C, 1);\n    if (!FLAG(C) || FLAG(Z))\n        rl_set_r(b, 0xFF);\n}\n";
const FRAMES: &str = "#include <relift/mod.h>\n\nRL_HOOK(rom, 0x174, RL_REG(a, uint8_t, a)) {\n    if (rl_frame_count() > 0 && rl_frame_seconds() > 0.0f)\n        a = 0x40;\n}\n";
const PAD: &str = "#include <relift/mod.h>\nRL_HOOK(rom, 0x174, RL_REG(a, uint8_t, a)) {\n    if (rl_pad(0).connected && (rl_pad(0).buttons & RL_PAD_A)) a = 0x41;\n}\n";
const CALL: &str = "#include <relift/mod.h>\n\nRL_HOOK(rom, 0x174, RL_REG(a, uint8_t, a)) {\n    a = rl_call(RL_ADDR(rom, 0x210));\n}\n";
const READS: &str = "#include <relift/mod.h>\n\nRL_HOOK(rom, 0x174, RL_REG(a, uint8_t, a)) {\n    a = rl_u8(0x151) == 0 && rl_u8(0x210) == 0x3E && rl_u16(0x210) == 0x053E ? 0x30 : 0;\n    rl_put_u8(0xC000, 0x55);\n    if (rl_u8(0xC000) == 0x55)\n        a += 1;\n}\n";

struct Project {
    root: PathBuf,
    dir: PathBuf,
    cache: String,
}

impl Project {
    fn new(name: &str) -> Option<Project> {
        Project::with_rom(name, &rom())
    }

    fn with_rom(name: &str, rom: &[u8]) -> Option<Project> {
        if relift_build::find_tool("clang").is_none() {
            relift_build::skip_test("no clang on PATH");
            return None;
        }
        let root = tiny::scratch(name);
        let dir = root.join("sample");
        std::fs::create_dir_all(&dir).expect("the project dir is creatable");
        let image = root.join("hooks.gb");
        relift_cache::write_if_changed(&image, rom).expect("the ROM is writable");
        let cache = root.join("cache").display().to_string();
        let out = tiny::relift(
            &dir,
            &[
                "--cache-dir",
                &cache,
                "import",
                &image.display().to_string(),
            ],
        );
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
        Some(Project { root, dir, cache })
    }

    fn add_mod(&self, name: &str, c: &str) {
        let src = self.dir.join(format!("mods/{name}.c"));
        std::fs::create_dir_all(src.parent().expect("parent")).expect("dir");
        relift_cache::write_if_changed(&src, c.as_bytes()).expect("write");
        let p = self.dir.join("relift.toml");
        let mut t = std::fs::read_to_string(&p).expect("relift.toml");
        if !t.contains(&format!("name = \"{name}\"")) {
            t.push_str(&format!(
                "\n[[mods.bundled]]\nname = \"{name}\"\nsource = \"mods/{name}.c\"\n"
            ));
        }
        relift_cache::write_if_changed(&p, t.as_bytes()).expect("write");
    }

    fn build(&self) -> std::process::Output {
        tiny::relift_env(
            &self.dir,
            &["--cache-dir", &self.cache, "-j", "1", "build"],
            &[("RELIFT_TEST_SEED", "off")],
        )
    }

    fn built(&self) {
        let out = self.build();
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
    }

    /// Runs the program with the mods in `on` switched on; the report's
    /// jump target and the program's stderr.
    fn run(&self, on: &[&str]) -> (Option<String>, String, Option<i32>) {
        let exe = Path::new(&self.cache)
            .join("projects/sample/build/host")
            .join(format!("sample{}", std::env::consts::EXE_SUFFIX));
        let reports = self.root.join(format!("reports-{}", on.join("-")));
        let _ = std::fs::remove_dir_all(&reports);
        let mut cmd = relift_proc::command(&exe);
        cmd.args(["--headless", "--no-save", "--no-audio", "--frames", "40"]);
        for m in on {
            cmd.arg("--relift-set").arg(format!("mod.{m}=true"));
        }
        let out = cmd
            .env("RELIFT_REPORT_DIR", &reports)
            .env("RELIFT_INPUT_SCRIPT", "0+40:p1.a")
            .output()
            .expect("the program runs");
        let target = std::fs::read_dir(&reports).ok().and_then(|mut d| {
            let f = d.next()?.ok()?.path();
            let t = std::fs::read_to_string(f).ok()?;
            t.lines()
                .find_map(|l| l.strip_prefix("target: "))
                .map(str::to_string)
        });
        (
            target,
            String::from_utf8_lossy(&out.stderr).into_owned(),
            out.status.code(),
        )
    }

    fn target(&self, on: &[&str]) -> String {
        let (t, e, _) = self.run(on);
        t.unwrap_or_else(|| panic!("no report for {on:?}: {e}"))
    }
}

#[test]
fn each_mods_hooks_change_the_sum_and_the_stock_sum_is_unchanged() {
    let Some(p) = Project::new("mods-e2e-gb") else {
        return;
    };
    p.add_mod("regs", REGS);
    p.add_mod("entry", ENTRY);
    p.add_mod("ret", RET);
    p.add_mod("flags", FLAGS);
    p.add_mod("frames", FRAMES);
    p.add_mod("reads", READS);
    p.add_mod("pad", PAD);
    p.built();
    assert_eq!(p.target(&[]), "0xc00c");
    assert_eq!(p.target(&["regs"]), "0xc01c");
    assert_eq!(p.target(&["entry"]), "0xc026");
    assert_eq!(p.target(&["ret"]), "0xc00f");
    assert_eq!(p.target(&["flags"]), "0xc00d");
    assert_eq!(p.target(&["frames"]), "0xc04c");
    assert_eq!(p.target(&["reads"]), "0xc03d");
    assert_eq!(p.target(&["pad"]), "0xc04d");
    assert_eq!(p.target(&["regs", "entry", "ret"]), "0xc039");
    let _ = std::fs::remove_dir_all(&p.root);
}

#[test]
fn guide_mods_change_the_frame_and_live_settings_match_startup() {
    let Some(python) = relift_build::find_tool("python3") else {
        relift_build::skip_test("no python3 on PATH");
        return;
    };
    if relift_build::find_tool("sh").is_none() || relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no sh or clang on PATH");
        return;
    }
    let crate_dir = Path::new(env!("CARGO_MANIFEST_DIR"));
    let root = tiny::scratch("mods-guide");
    let image = root.join("cb-fetch-dma.gb");
    let out = relift_proc::command(python)
        .arg("-I")
        .arg(crate_dir.join("../runtime/guests/gb/devtests/gen_roms.py"))
        .arg(&root)
        .output()
        .expect("generate the test cartridge");
    assert!(out.status.success(), "{out:?}");
    let contents = std::fs::read(&image).expect("read the generated cartridge");
    let p = Project::with_rom("mods-guide-project", &contents).expect("import the cartridge");
    let fixture = crate_dir.join("tests/fixtures/mod-guide");
    std::fs::create_dir_all(p.dir.join("mods")).unwrap();
    for file in ["mods/grid.c", "mods/accent.c"] {
        let contents = std::fs::read(fixture.join(file)).unwrap();
        relift_cache::write_if_changed(&p.dir.join(file), &contents).unwrap();
    }
    let manifest_path = p.dir.join("relift.toml");
    let mut manifest = std::fs::read_to_string(&manifest_path).unwrap();
    for table in ["grid.toml", "accent.toml"] {
        manifest.push('\n');
        manifest.push_str(&std::fs::read_to_string(fixture.join(table)).unwrap());
    }
    relift_cache::write_if_changed(&manifest_path, manifest.as_bytes()).unwrap();
    let checked = tiny::relift_env(
        &p.dir,
        &["--cache-dir", &p.cache, "-j", "1", "mods", "check"],
        &[("RELIFT_TEST_SEED", "off")],
    );
    assert!(checked.status.success(), "{checked:?}");
    let verified = tiny::relift_env(
        &p.dir,
        &[
            "--cache-dir",
            &p.cache,
            "-j",
            "1",
            "--original",
            "game.rom",
            image.to_str().unwrap(),
            "mods",
            "verify",
        ],
        &[("RELIFT_TEST_SEED", "off")],
    );
    assert!(verified.status.success(), "{verified:?}");
    let exe = Path::new(&p.cache)
        .join("projects/sample/build/host")
        .join(format!("sample{}", std::env::consts::EXE_SUFFIX));
    let frames = relift_proc::command("sh")
        .current_dir(&p.dir)
        .env("XDG_DATA_HOME", root.join("data"))
        .arg(fixture.join("frames.sh"))
        .arg(&exe)
        .output()
        .expect("run the guide's frame commands");
    assert!(frames.status.success(), "{frames:?}");
    let stdout = String::from_utf8(frames.stdout).unwrap();
    for hash in ["8fd5ebc8c6e9e545", "f5814fce7efdcc05"] {
        assert!(stdout.contains(&format!("frame {hash} ")), "{stdout}");
    }
    let frame = |settings: &[&str], script: &str| {
        let mut cmd = relift_proc::command(&exe);
        cmd.args(["--headless", "--no-save", "--no-audio", "--frames", "12"]);
        for setting in settings {
            cmd.args(["--relift-set", setting]);
        }
        cmd.env("RELIFT_AUDIO", "null")
            .env("XDG_DATA_HOME", root.join("data"))
            .env("RELIFT_INPUT_SCRIPT", script)
            .output()
            .expect("run the tutorial mod")
    };
    let wide = frame(&["mod.grid=true", "grid.wide=true"], "");
    let live = frame(&[], "3:set:mod.grid=true,6:set:grid.wide=true");
    for run in [wide, live] {
        assert!(run.status.success(), "{run:?}");
        let stdout = String::from_utf8(run.stdout).unwrap();
        assert!(stdout.contains("frame f1e53680b6022285 "), "{stdout}");
    }
    let both = frame(&["mod.grid=true", "mod.accent=true"], "");
    assert!(both.status.success(), "{both:?}");
    let stdout = String::from_utf8(both.stdout).unwrap();
    assert!(stdout.contains("frame 8e5a739ac99300a5 "), "{stdout}");
    let missing = frame(&["mod.grid=false", "mod.accent=true"], "");
    assert_eq!(missing.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&missing.stderr).contains("mod.accent requires mod.grid"));
    let _ = std::fs::remove_dir_all(root);
    let _ = std::fs::remove_dir_all(p.root);
}

#[test]
fn a_hook_cannot_call_a_guest_function_inside_an_open_instruction() {
    let Some(p) = Project::new("mods-e2e-gb-call") else {
        return;
    };
    p.add_mod("call", CALL);
    p.built();
    assert_eq!(p.target(&[]), "0xc00c");
    let (t, e, code) = p.run(&["call"]);
    assert_eq!(t, None, "{e}");
    assert_ne!(code, Some(0), "{e}");
    assert!(e.contains("rl_call of 0x0210"), "{e}");
    let _ = std::fs::remove_dir_all(&p.root);
}

#[test]
fn a_hook_the_build_cannot_place_or_bind_is_refused() {
    let Some(p) = Project::new("mods-e2e-gb-refused") else {
        return;
    };
    p.add_mod("bad", "#include <relift/mod.h>\nRL_HOOK(rom, 0x8000) { }\n");
    let e = String::from_utf8_lossy(&p.build().stderr).into_owned();
    assert!(
        e.contains("mods.bundled bad: mods/bad.c:2: RL_HOOK at rom+0x8000 is not the start of an instruction"),
        "{e}"
    );
    p.add_mod("bad", "#include <relift/mod.h>\nRL_HOOK(main, 0x154) { }\n");
    let e = String::from_utf8_lossy(&p.build().stderr).into_owned();
    assert!(
        e.contains("names module main, which this game does not have"),
        "{e}"
    );
    p.add_mod(
        "bad",
        "#include <relift/mod.h>\nRL_HOOK(rom, 0x154, RL_REG(ix, uint16_t, v)) { }\n",
    );
    let e = String::from_utf8_lossy(&p.build().stderr).into_owned();
    assert!(e.contains("\"ix\" is not a register of SM83"), "{e}");
    let _ = std::fs::remove_dir_all(&p.root);
}

/// An MBC1 cartridge whose fixed code maps bank 1, calls `0x4000` there
/// (`ld a, 5; ret`, at file offset `0x4000`, where bank 1 starts) and jumps to `0xC000 + a`.
fn banked_rom() -> Vec<u8> {
    let mut rom = synth::rom(&synth::Spec {
        cart_type: 0x01,
        rom_size: 0x01,
        ..synth::Spec::default()
    });
    let fixed = [
        0x3E, 0x01, 0xEA, 0x00, 0x20, 0xCD, 0x00, 0x40, 0x6F, 0x26, 0xC0, 0xE9,
    ];
    rom[0x150..0x150 + fixed.len()].copy_from_slice(&fixed);
    rom[0x4000..0x4003].copy_from_slice(&[0x3E, 0x05, 0xC9]);
    synth::fix_checksums(&mut rom);
    rom
}

#[test]
fn a_hook_in_a_switchable_bank_is_named_by_its_file_offset() {
    let Some(p) = Project::with_rom("mods-e2e-gb-bank", &banked_rom()) else {
        return;
    };
    p.add_mod(
        "entry",
        "#include <relift/mod.h>\n\nRL_HOOK_ENTRY(rom, 0x4000) {\n    rl_return_u64(9);\n}\n",
    );
    p.add_mod(
        "ret",
        "#include <relift/mod.h>\n\nRL_HOOK_RETURN(rom, 0x4000, RL_REG(a, uint8_t, a)) {\n    a += 2;\n}\n",
    );
    p.built();
    assert_eq!(p.target(&[]), "0xc005");
    assert_eq!(p.target(&["entry"]), "0xc009");
    assert_eq!(p.target(&["ret"]), "0xc007");
    let _ = std::fs::remove_dir_all(&p.root);
}

#[test]
fn bundled_hook_compile_error_names_relative_file_and_line() {
    let Some(p) = Project::new("mods-error-location") else {
        return;
    };
    p.add_mod(
        "short",
        "#define _POSIX_C_SOURCE 200809L\n\nRL_HOOK(rom, 0x154) {\n    missing_mod_value = 1;\n}\n",
    );
    let out = p.build();
    let log = format!(
        "{}\n{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
    assert!(!out.status.success(), "{log}");
    assert!(
        log.lines()
            .any(|l| l.starts_with("mods/short.c:4:") && l.contains("missing_mod_value")),
        "{log}"
    );
    std::fs::remove_dir_all(p.root).expect("remove project scratch");
}
