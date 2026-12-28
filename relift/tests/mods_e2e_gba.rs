//! Bundled hook mods end to end on a synthetic Game Boy Advance cartridge:
//! hooks on an ARM function (`add r0, r0, r1; bx lr` at ROM offset 0x100)
//! and a Thumb one (`adds r0, r0, r1; bx lr` at 0x120) that the ROM calls,
//! each mod off (the stock result in EWRAM) and on (`--relift-set
//! mod.<name>=true`), and the refused hooks. Skipped with a note when clang
//! is not on `PATH`.

mod tiny;

use relift_gba_formats::synth;

/// The ROM code at `0xC0`: `func(5, 7)` stored at EWRAM+0, then the Thumb
/// function (through a pointer in the literal pool at `0xFC`) with (1, 2)
/// stored at EWRAM+0x14, then `b .` at `0xF4`.
fn rom() -> Vec<u8> {
    let mut rom = synth::rom(&synth::Spec::default());
    let code: [u32; 16] = [
        0xE3A0_D403,
        0xE38D_DC7F,
        0xE3A0_0005,
        0xE3A0_1007,
        0xEB00_000A,
        0xE3A0_2402,
        0xE582_0000,
        0xE3A0_0001,
        0xE3A0_1002,
        0xE59F_3010,
        0xE1A0_E00F,
        0xE12F_FF13,
        0xE582_0014,
        0xEAFF_FFFE,
        0,
        0x0800_0121,
    ];
    for (i, w) in code.iter().enumerate() {
        rom[0xC0 + 4 * i..0xC4 + 4 * i].copy_from_slice(&w.to_le_bytes());
    }
    rom[0x100..0x104].copy_from_slice(&0xE080_0001u32.to_le_bytes());
    rom[0x104..0x108].copy_from_slice(&0xE12F_FF1Eu32.to_le_bytes());
    rom[0x120..0x124].copy_from_slice(&[0x40, 0x18, 0x70, 0x47]);
    synth::fix_complement(&mut rom);
    rom
}

/// The bundled hook mods: name and source.
const MODS: &[(&str, &str)] = &[
    (
        "at",
        "#include <relift/mod.h>\n\nRL_HOOK(rom, 0xD8, RL_REG(r0, uint32_t, value)) {\n    value = 77;\n}\n\nRL_HOOK(rom, 0xF0) {\n    rl_set_flag(Z, 1);\n}\n",
    ),
    (
        "args",
        "#include <relift/mod.h>\n\nRL_HOOK_ENTRY(rom, 0x100, RL_ARG(0, uint32_t, a)) {\n    a += 100;\n}\n",
    ),
    (
        "result",
        "#include <relift/mod.h>\n\nRL_HOOK_RETURN(rom, 0x100, RL_RET(uint32_t, r)) {\n    r += 1000;\n}\n",
    ),
    (
        "early",
        "#include <relift/mod.h>\n\nRL_HOOK_ENTRY(rom, 0x100) {\n    rl_return_u64(999);\n}\n",
    ),
    (
        "early_thumb",
        "#include <relift/mod.h>\n\nRL_HOOK_ENTRY(rom, 0x120) {\n    rl_return_u64(555);\n}\n",
    ),
    (
        "frame",
        "#include <relift/mod.h>\n\nRL_HOOK(rom, 0xF4) {\n    rl_put_u32(0x02000008, (uint32_t)rl_frame_count());\n    uint16_t keys = rl_u16(0x04000130);\n    rl_put_u32(0x0200000C, ((rl_frame_seconds() > 0.0f) ? 1u : 0u) | ((!(keys & 1) && (rl_pad(0).buttons & RL_PAD_A)) ? 2u : 0u));\n    if (rl_u32(0x02000010) == 0) {\n        rl_put_u32(0x02000010, 1);\n        rl_put_u32(0x02000018, rl_call(RL_ADDR(rom, 0x100), 20, 30));\n        rl_put_u32(0x0200001C, rl_call(RL_ADDR(rom, 0x120) | 1, 1, 2));\n        rl_put_u32(0x02000020, FLAG(Z) + 2 * FLAG(T));\n    }\n}\n",
    ),
];

struct Project {
    root: std::path::PathBuf,
    dir: std::path::PathBuf,
    cache: String,
}

impl Project {
    fn new(name: &str, mods: &[(&str, &str)]) -> Option<Project> {
        if relift_build::find_tool("clang").is_none() {
            relift_build::skip_test("no clang on PATH");
            return None;
        }
        let root = tiny::scratch(name);
        let dir = root.join("sample");
        std::fs::create_dir_all(dir.join("mods")).expect("the project dir is creatable");
        let image = root.join("hook.gba");
        relift_cache::write_if_changed(&image, &rom()).expect("the ROM is writable");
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
        let p = dir.join("relift.toml");
        let mut toml = std::fs::read_to_string(&p).unwrap_or_default();
        for (n, src) in mods {
            relift_cache::write_if_changed(&dir.join(format!("mods/{n}.c")), src.as_bytes())
                .expect("the mod source is writable");
            toml.push_str(&format!(
                "\n[[mods.bundled]]\nname = \"{n}\"\nsource = \"mods/{n}.c\"\n"
            ));
        }
        relift_cache::write_if_changed(&p, toml.as_bytes()).expect("relift.toml is writable");
        Some(Project { root, dir, cache })
    }

    fn build(&self) -> std::process::Output {
        tiny::relift_env(
            &self.dir,
            &["--cache-dir", &self.cache, "-j", "1", "build"],
            &[("RELIFT_TEST_SEED", "off")],
        )
    }

    /// Runs the program with `sets` as `--relift-set` and returns the EWRAM
    /// words at byte offsets 0 to 0x24.
    fn run(&self, sets: &[&str]) -> [u32; 9] {
        let exe = self.root.join("cache/projects/sample/build/host/sample");
        let dump = self.root.join("dump").display().to_string();
        let mut args: Vec<String> = ["--headless", "--no-save", "--frames", "6", "--dump"]
            .map(String::from)
            .into();
        args.push(dump);
        for s in sets {
            args.extend(["--relift-set".to_string(), format!("mod.{s}=true")]);
        }
        let out = relift_proc::command(&exe)
            .args(&args)
            .current_dir(&self.dir)
            .env("RELIFT_INPUT_SCRIPT", "0+10:p1.a")
            .output()
            .expect("the program runs");
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
        let ewram = std::fs::read(self.root.join("dump.ewram")).expect("the EWRAM dump");
        let mut w = [0u32; 9];
        for (i, v) in w.iter_mut().enumerate() {
            *v = u32::from_le_bytes(ewram[4 * i..4 * i + 4].try_into().expect("4 bytes"));
        }
        w
    }
}

fn refused(p: &Project) -> String {
    let out = p.build();
    assert!(!out.status.success(), "the build should be refused");
    format!(
        "{}{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    )
}

#[test]
fn bundled_hooks_change_the_result_of_arm_and_thumb_functions() {
    let Some(p) = Project::new("mods-e2e-gba", MODS) else {
        return;
    };
    let out = p.build();
    let e = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{e}");
    let stock = p.run(&[]);
    assert_eq!(stock[0], 12, "func(5, 7) with every mod off");
    assert_eq!(stock[5], 3, "the Thumb function with every mod off");
    assert_eq!(stock[2..5], [0, 0, 0], "the frame hook is off");
    assert_eq!(stock[6..9], [0, 0, 0]);
    assert_eq!(p.run(&["at"])[0], 77, "RL_HOOK writes r0 before the store");
    assert_eq!(p.run(&["args"])[0], 112, "RL_ARG(0) on entry");
    assert_eq!(p.run(&["result"])[0], 1012, "RL_RET at the return");
    assert_eq!(
        p.run(&["args", "result"])[0],
        1112,
        "two mods, one function"
    );
    let early = p.run(&["early"]);
    assert_eq!(
        early[0], 999,
        "rl_return_u64 at an ARM entry returns as bx lr"
    );
    assert_eq!(early[5], 3, "the Thumb function is untouched");
    let early_thumb = p.run(&["early_thumb"]);
    assert_eq!(early_thumb[5], 555, "rl_return_u64 at a Thumb entry");
    assert_eq!(early_thumb[0], 12, "the ARM function is untouched");
    let frame = p.run(&["frame"]);
    assert_eq!(frame[0], 12, "the program's own result is untouched");
    assert!(
        frame[2] >= 1,
        "rl_frame_count counts presented frames: {frame:?}"
    );
    assert_eq!(frame[3], 3, "positive frame time and the A button");
    assert_eq!(frame[6], 50, "rl_call of the ARM function");
    assert_eq!(frame[7], 3, "rl_call of the Thumb function (bit 0 set)");
    assert_eq!(frame[8], 0, "the flags are as the hooked code had them");
    let both = p.run(&["at", "frame"]);
    assert_eq!(both[0], 77);
    assert_eq!(
        both[8], 1,
        "rl_set_flag(Z) in one hook is read by FLAG(Z) in the next"
    );
}

#[test]
fn refused_gba_hooks_name_their_file_and_line() {
    let cases: &[(&str, &str, &str)] = &[
        (
            "RL_HOOK(rom, 0x102) { }\n",
            "mods/bad.c:3: RL_HOOK at rom+0x102 is not the start of an instruction",
            "offset",
        ),
        (
            "RL_HOOK(arm9, 0x100) { }\n",
            "mods/bad.c:3: RL_HOOK names module arm9, which this game does not have (it has rom)",
            "module",
        ),
        (
            "RL_HOOK(rom, 0x100, RL_REG(x0, uint32_t, v)) { }\n",
            "\"x0\" is not a register of ARM32",
            "register",
        ),
        (
            "RL_HOOK(rom, 0x100, RL_REG(r0, uint8_t *, p)) { }\n",
            "!RL_MOD_IS_PTR_(T)",
            "pointer",
        ),
    ];
    for (body, want, name) in cases {
        let src = format!("#include <relift/mod.h>\n\n{body}");
        let Some(p) = Project::new(&format!("mods-e2e-gba-bad-{name}"), &[("bad", &src)]) else {
            return;
        };
        let e = refused(&p);
        assert!(e.contains(want), "{name}: {e}");
    }
}
