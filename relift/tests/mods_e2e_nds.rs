//! Bundled hook mods end to end on a synthetic Nintendo DS cartridge: hooks
//! on an ARM function (`add r0, r0, r1; bx lr` at ARM9 offset 0x40) and a
//! Thumb one (`adds r0, r0, r1; bx lr` at 0x60) that the ARM9 calls, a hook
//! on the ARM7, each mod off (the stock result in main RAM) and on
//! (`--relift-set mod.<name>=true`), and the refused hooks. The cartridge is
//! hand-assembled: no SDK and no cross compiler. Skipped with a note when
//! clang is not on `PATH`.

mod tiny;

use std::collections::BTreeMap;

const PEEKS: [u32; 10] = [
    0x0210_0000,
    0x0210_0008,
    0x0210_000C,
    0x0210_0010,
    0x0210_0014,
    0x0210_0018,
    0x0210_001C,
    0x0210_0020,
    0x0210_0030,
    0x0210_0004,
];

/// The ARM9 code at `0x0200_0000`: `func(5, 7)` stored at `0x0210_0000`, the
/// Thumb function (through the pointer at `0x38`) with (1, 2) stored at
/// `0x0210_0014`, then `b .` at `0x2C`.
fn arm9() -> Vec<u8> {
    let mut b = vec![0u8; 0x68];
    let code: [(usize, u32); 12] = [
        (0x00, 0xE3A0_0005),
        (0x04, 0xE3A0_1007),
        (0x08, 0xEB00_000C),
        (0x0C, 0xE3A0_2621),
        (0x10, 0xE582_0000),
        (0x14, 0xE3A0_0001),
        (0x18, 0xE3A0_1002),
        (0x1C, 0xE59F_3014),
        (0x20, 0xE1A0_E00F),
        (0x24, 0xE12F_FF13),
        (0x28, 0xE582_0014),
        (0x2C, 0xEAFF_FFFE),
    ];
    for (at, w) in code {
        b[at..at + 4].copy_from_slice(&w.to_le_bytes());
    }
    b[0x38..0x3C].copy_from_slice(&0x0200_0061u32.to_le_bytes());
    b[0x40..0x44].copy_from_slice(&0xE080_0001u32.to_le_bytes());
    b[0x44..0x48].copy_from_slice(&0xE12F_FF1Eu32.to_le_bytes());
    b[0x60..0x64].copy_from_slice(&[0x40, 0x18, 0x70, 0x47]);
    b
}

/// The ARM7 code at `0x0380_0000`: `b .`.
fn arm7() -> Vec<u8> {
    0xEAFF_FFFEu32.to_le_bytes().to_vec()
}

fn put32(r: &mut [u8], at: usize, v: u32) {
    r[at..at + 4].copy_from_slice(&v.to_le_bytes());
}

/// The cartridge image: a header, the ARM9 binary at `0x200` loaded to
/// `0x02000000`, the ARM7 binary loaded to `0x03800000`, no file system.
fn image(arm9: &[u8], arm7: &[u8]) -> Vec<u8> {
    let mut r = vec![0u8; 0x200];
    r[..12].copy_from_slice(b"RELIFTTEST\0\0");
    r[0x0C..0x10].copy_from_slice(b"TEST");
    r[0x10..0x12].copy_from_slice(b"00");
    let off9 = r.len();
    r.extend_from_slice(arm9);
    r.resize(r.len().next_multiple_of(0x200), 0);
    let off7 = r.len();
    r.extend_from_slice(arm7);
    r.resize(r.len().next_multiple_of(0x200), 0);
    for (at, off, ram, len) in [
        (0x20, off9, 0x0200_0000u32, arm9.len()),
        (0x30, off7, 0x0380_0000, arm7.len()),
    ] {
        put32(&mut r, at, u32::try_from(off).expect("small"));
        put32(&mut r, at + 4, ram);
        put32(&mut r, at + 8, ram);
        put32(&mut r, at + 12, u32::try_from(len).expect("small"));
    }
    let total = u32::try_from(r.len()).expect("small");
    put32(&mut r, 0x80, total);
    put32(&mut r, 0x84, 0x200);
    relift_nds_formats::synth::fix_crcs(&mut r);
    r
}

/// The bundled hook mods: name and source.
const MODS: &[(&str, &str)] = &[
    (
        "seven",
        "#include <relift/mod.h>\n\nRL_HOOK(arm7, 0x0) {\n    rl_put_u32(0x02100030, 0x7777);\n}\n",
    ),
    (
        "at",
        "#include <relift/mod.h>\n\nRL_HOOK(arm9, 0x10, RL_REG(r0, uint32_t, value)) {\n    value = 77;\n}\n\nRL_HOOK(arm9, 0x28) {\n    rl_set_flag(Z, 1);\n}\n",
    ),
    (
        "args",
        "#include <relift/mod.h>\n\nRL_HOOK_ENTRY(arm9, 0x40, RL_ARG(0, uint32_t, a)) {\n    a += 100;\n}\n",
    ),
    (
        "result",
        "#include <relift/mod.h>\n\nRL_HOOK_RETURN(arm9, 0x40, RL_RET(uint32_t, r)) {\n    r += 1000;\n}\n",
    ),
    (
        "early",
        "#include <relift/mod.h>\n\nRL_HOOK_ENTRY(arm9, 0x40) {\n    rl_return_u64(999);\n}\n",
    ),
    (
        "early_thumb",
        "#include <relift/mod.h>\n\nRL_HOOK_ENTRY(arm9, 0x60) {\n    rl_return_u64(555);\n}\n",
    ),
    (
        "frame",
        "#include <relift/mod.h>\n\nRL_HOOK(arm9, 0x2C) {\n    rl_put_u32(0x02100008, (uint32_t)rl_frame_count());\n    rl_put_u32(0x0210000C, ((rl_frame_seconds() > 0.0f) ? 1u : 0u) | ((rl_pad(0).buttons & RL_PAD_X) ? 2u : 0u));\n    if (rl_u32(0x02100010) == 0) {\n        rl_put_u32(0x02100010, 1);\n        rl_put_u32(0x02100018, rl_call(RL_ADDR(arm9, 0x40), 20, 30));\n        rl_put_u32(0x0210001C, rl_call(RL_ADDR(arm9, 0x60) | 1, 1, 2));\n        rl_put_u32(0x02100020, FLAG(Z) + 2 * FLAG(T));\n    }\n}\n",
    ),
];

struct Project {
    root: std::path::PathBuf,
    dir: std::path::PathBuf,
    cache: String,
}

impl Project {
    fn new(name: &str, mods: &[(&str, &str)]) -> Option<Project> {
        Self::with_arm9(name, mods, &arm9())
    }

    fn with_arm9(name: &str, mods: &[(&str, &str)], code: &[u8]) -> Option<Project> {
        if relift_build::find_tool("clang").is_none() {
            relift_build::skip_test("no clang on PATH");
            return None;
        }
        let root = tiny::scratch(name);
        let dir = root.join("sample");
        std::fs::create_dir_all(dir.join("mods")).expect("the project dir is creatable");
        let nds = root.join("hook.nds");
        relift_cache::write_if_changed(&nds, &image(code, &arm7())).expect("the image is writable");
        let cache = root.join("cache").display().to_string();
        let out = tiny::relift(
            &dir,
            &["--cache-dir", &cache, "import", &nds.display().to_string()],
        );
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
        let p = dir.join("relift.toml");
        let peeks: Vec<String> = PEEKS.iter().map(|a| format!("{a:#x}")).collect();
        let mut toml = std::fs::read_to_string(&p)
            .expect("relift.toml")
            .replace("peek = []", &format!("peek = [{}]", peeks.join(", ")));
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

    /// Runs the program with `sets` as `--relift-set` and returns the
    /// peeked words by address as the last frame showed them.
    fn run(&self, sets: &[&str]) -> BTreeMap<u32, u32> {
        let exe = self.root.join("cache/projects/sample/build/host/sample");
        let mut args: Vec<String> = ["--headless", "--frame-log", "--max-ticks", "100000000"]
            .map(String::from)
            .into();
        for s in sets {
            args.extend(["--relift-set".to_string(), format!("mod.{s}=true")]);
        }
        let out = relift_proc::command(&exe)
            .args(&args)
            .current_dir(&self.dir)
            .env("RELIFT_INPUT_SCRIPT", "0+1000:p1.x")
            .output()
            .expect("the program runs");
        let stdout = String::from_utf8_lossy(&out.stdout).into_owned();
        let err = String::from_utf8_lossy(&out.stderr);
        assert!(
            stdout.contains("\nF 3 ") && err.contains("passed tick"),
            "{stdout}{err}"
        );
        let last = stdout
            .lines()
            .rfind(|l| l.starts_with("F "))
            .unwrap_or_default();
        let words = last
            .split(' ')
            .skip(4)
            .filter_map(|w| u32::from_str_radix(w, 16).ok());
        PEEKS.iter().copied().zip(words).collect()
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
fn bundled_hooks_change_the_result_of_arm_and_thumb_functions_on_both_cpus() {
    let Some(p) = Project::new("mods-e2e-nds", MODS) else {
        return;
    };
    let out = p.build();
    let e = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{e}");
    let hook = p
        .root
        .join("cache/projects/sample/build/host/c/mods/hooks_at.c");
    let modified = || hook.metadata().unwrap().modified().unwrap();
    let before = modified();
    let repeat = p.build();
    assert!(
        repeat.status.success(),
        "{}",
        String::from_utf8_lossy(&repeat.stderr)
    );
    assert_eq!(before, modified(), "unchanged bundled hooks were rewritten");
    let at = |m: &BTreeMap<u32, u32>, a: u32| m.get(&a).copied().unwrap_or(u32::MAX);
    let stock = p.run(&[]);
    assert_eq!(at(&stock, 0x0210_0000), 12, "func(5, 7) with every mod off");
    assert_eq!(at(&stock, 0x0210_0014), 3, "the Thumb function, mods off");
    for a in [
        0x0210_0008,
        0x0210_000C,
        0x0210_0018,
        0x0210_001C,
        0x0210_0030,
    ] {
        assert_eq!(at(&stock, a), 0, "{a:#x} untouched with every mod off");
    }
    assert_eq!(at(&p.run(&["at"]), 0x0210_0000), 77, "RL_HOOK on r0");
    assert_eq!(at(&p.run(&["args"]), 0x0210_0000), 112, "RL_ARG(0)");
    assert_eq!(at(&p.run(&["result"]), 0x0210_0000), 1012, "RL_RET");
    assert_eq!(
        at(&p.run(&["args", "result"]), 0x0210_0000),
        1112,
        "two mods, one function"
    );
    let early = p.run(&["early"]);
    assert_eq!(
        at(&early, 0x0210_0000),
        999,
        "rl_return_u64 at an ARM entry"
    );
    assert_eq!(at(&early, 0x0210_0014), 3);
    let early_thumb = p.run(&["early_thumb"]);
    assert_eq!(at(&early_thumb, 0x0210_0014), 555, "at a Thumb entry");
    assert_eq!(at(&early_thumb, 0x0210_0000), 12);
    let seven = p.run(&["seven"]);
    assert_eq!(at(&seven, 0x0210_0030), 0x7777, "a hook in the ARM7 module");
    assert_eq!(at(&seven, 0x0210_0000), 12);
    let frame = p.run(&["frame", "at"]);
    assert!(
        at(&frame, 0x0210_0008) >= 1,
        "rl_frame_count counts frames: {frame:?}"
    );
    assert_eq!(
        at(&frame, 0x0210_000C),
        3,
        "positive frame time and the X button"
    );
    assert_eq!(at(&frame, 0x0210_0018), 50, "rl_call of the ARM function");
    assert_eq!(at(&frame, 0x0210_001C), 3, "rl_call of the Thumb function");
    assert_eq!(at(&frame, 0x0210_0020), 1, "rl_set_flag then FLAG");
}

#[test]
fn pop_pc_skips_an_abandoned_call_in_a_hook_and_an_ordinary_bl() {
    let mut code = vec![0; 0x90];
    for (at, word) in [
        (0x00, 0xE3A0_D621),
        (0x04, 0xE1A0_200D),
        (0x08, 0xE3A0_0001),
        (0x0C, 0xEB00_001B),
        (0x10, 0xE582_0000),
        (0x14, 0xE582_D008),
        (0x18, 0xE582_E00C),
        (0x1C, 0xE3A0_3000),
        (0x20, 0xE582_D010),
        (0x24, 0xE582_E014),
        (0x28, 0xEAFF_FFFE),
        (0x40, 0xE92D_4000),
        (0x44, 0xEB00_0005),
        (0x48, 0xE280_000A),
        (0x4C, 0xE8BD_8000),
        (0x60, 0xE350_0000),
        (0x64, 0x012F_FF1E),
        (0x68, 0xE24F_E020),
        (0x6C, 0xE25E_F004),
        (0x80, 0xE92D_4000),
        (0x84, 0xEBFF_FFED),
        (0x88, 0xE280_0014),
        (0x8C, 0xE8BD_8000),
    ] {
        put32(&mut code, at, word);
    }
    let hook = r#"#include <relift/mod.h>
RL_HOOK(arm9, 0x1C) {
    rl_put_u32(0x02100018, rl_call(RL_ADDR(arm9, 0x40), 0));
    rl_put_u32(0x0210001C, rl_call(RL_ADDR(arm9, 0x40), 2));
    rl_put_u32(0x02100020, rl_call(RL_ADDR(arm9, 0x80), 3));
}
"#;
    let Some(p) = Project::with_arm9("mods-nds-pop", &[("pop", hook)], &code) else {
        return;
    };
    let out = p.build();
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let words = p.run(&["pop"]);
    assert_eq!(words[&0x0210_0000], 21);
    assert_eq!(words[&0x0210_0008], 0x0210_0000);
    assert_eq!(words[&0x0210_000C], 0x0200_0050);
    assert_eq!(words[&0x0210_0010], 0x0210_0000);
    assert_eq!(words[&0x0210_0014], 0x0200_0050);
    assert_eq!(words[&0x0210_0018], 10);
    assert_eq!(words[&0x0210_001C], 2);
    assert_eq!(words[&0x0210_0020], 23);
}

#[test]
fn rebuilding_prunes_only_obsolete_hook_sources() {
    let Some(p) = Project::new("mods-e2e-nds-prune", &MODS[..2]) else {
        return;
    };
    let build = || {
        let out = p.build();
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
    };
    build();
    let c = p.root.join("cache/projects/sample/build/host/c");
    let manifest = p.dir.join("relift.toml");
    let original = std::fs::read_to_string(&manifest).unwrap();
    let (one, _) = original.rsplit_once("[[mods.bundled]]").unwrap();
    let (none, _) = one.rsplit_once("[[mods.bundled]]").unwrap();
    assert!(c.join("mods/hooks_at.c").is_file());
    relift_cache::write_if_changed(&manifest, one.as_bytes()).unwrap();
    std::fs::remove_file(p.dir.join("mods/at.c")).unwrap();
    build();
    assert!(!c.join("mods/hooks_at.c").exists());
    assert!(c.join("hook_mods.c").is_file());
    assert_eq!(p.run(&["seven"])[&0x0210_0030], 0x7777);
    relift_cache::write_if_changed(&manifest, none.as_bytes()).unwrap();
    build();
    assert!(!c.join("mods").exists());
    assert!(!c.join("hook_mods.c").exists());
    assert_eq!(p.run(&[])[&0x0210_0030], 0);
}

#[test]
fn refused_nds_hooks_name_their_file_and_line() {
    let cases: &[(&str, &str, &str)] = &[
        (
            "RL_HOOK(arm9, 0x42) { }\n",
            "mods/bad.c:3: RL_HOOK at arm9+0x42 is not the start of an instruction",
            "offset",
        ),
        (
            "RL_HOOK(rom, 0x40) { }\n",
            "mods/bad.c:3: RL_HOOK names module rom, which this game does not have (it has arm9, arm7)",
            "module",
        ),
        (
            "RL_HOOK(arm9, 0x40, RL_REG(x0, uint32_t, v)) { }\n",
            "\"x0\" is not a register of ARM32",
            "register",
        ),
    ];
    for (body, want, name) in cases {
        let src = format!("#include <relift/mod.h>\n\n{body}");
        let Some(p) = Project::new(&format!("mods-e2e-nds-bad-{name}"), &[("bad", &src)]) else {
            return;
        };
        let e = refused(&p);
        assert!(e.contains(want), "{name}: {e}");
    }
}
