//! Bundled hook mods on the Master System guest: a synthetic cartridge
//! (code taken from an exec trace, as `e2e_sms` does) stores results of its
//! code in work RAM, which the run dumps; each mod's hooks change one byte,
//! so the dump shows which hooks ran. With every mod off the dump is the
//! stock one. Skipped with a note when clang is not on `PATH`.

mod tiny;

use std::path::{Path, PathBuf};

/// Reset code at 0 storing, at `0xC000` on: `b + ...` through a hookable
/// instruction (0), the result of the function at `0x100` (3 doubled), the
/// result of the function at `0x110` (5), the carry `adc` reads after
/// `or a` (0), and `0` after a delay loop of about 28 frames (the byte a
/// hook sets from the frame count, a call, or a read).
const CODE: &[(usize, &[u8])] = &[
    (
        0x0000,
        &[
            0xF3, 0x31, 0xF0, 0xDF, 0x06, 0x01, 0x78, 0x32, 0x00, 0xC0, 0x3E, 0x03, 0xCD, 0x00,
            0x01, 0x32, 0x01, 0xC0, 0xCD, 0x10, 0x01, 0x32, 0x02, 0xC0, 0xB7, 0x3E, 0x00, 0xCE,
            0x00, 0x32, 0x03, 0xC0, 0x01, 0x00, 0x00, 0x0B, 0x78, 0xB1, 0x20, 0xFB, 0x3E, 0x00,
            0x32, 0x04, 0xC0, 0x18, 0xFE,
        ],
    ),
    (0x0100, &[0x87, 0xC9]),
    (0x0110, &[0x3E, 0x05, 0xC9]),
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

const REGS: &str =
    "#include <relift/mod.h>\n\nRL_HOOK(rom, 0x06, RL_REG(b, uint8_t, b)) {\n    b += 0x10;\n}\n";
const ENTRY: &str = "#include <relift/mod.h>\n\nRL_HOOK_ENTRY(rom, 0x100, RL_REG(a, uint8_t, a)) {\n    if (a == 3)\n        rl_return_u64(0x20);\n}\n";
const RET: &str = "#include <relift/mod.h>\n\nRL_HOOK_RETURN(rom, 0x110, RL_REG(a, uint8_t, a)) {\n    a += 3;\n}\n";
const FLAGS: &str = "#include <relift/mod.h>\n\nRL_HOOK(rom, 0x19) {\n    rl_set_flag(C, 1);\n    if (!FLAG(C) || FLAG(Z))\n        rl_set_r(b, 0xFF);\n}\n";
const FRAMES: &str = "#include <relift/mod.h>\n\nRL_HOOK(rom, 0x2A, RL_REG(a, uint8_t, a)) {\n    if (rl_frame_count() > 0 && rl_frame_seconds() > 0.0f)\n        a = 0x40;\n}\n";
const PAD: &str = "#include <relift/mod.h>\nRL_HOOK(rom, 0x06, RL_REG(b, uint8_t, b)) {\n    if (rl_pad(0).buttons & RL_PAD_A) b = 0xff;\n}\nRL_HOOK(rom, 0x2A, RL_REG(a, uint8_t, a)) {\n    if (rl_pad(0).connected && (rl_pad(0).buttons & RL_PAD_A)) a = 0x41;\n}\n";
const CALL: &str = "#include <relift/mod.h>\n\nRL_HOOK(rom, 0x2A, RL_REG(a, uint8_t, a), RL_REG(b, uint8_t, b)) {\n    a = rl_call(RL_ADDR(rom, 0x110));\n    if (b != 0x44)\n        a += 0x10;\n}\n";
const CALL_ARGS: &str = "#include <relift/mod.h>\n\nRL_HOOK(rom, 0x2A, RL_REG(a, uint8_t, a)) {\n    a = rl_call(RL_ADDR(rom, 0x100), 0x21);\n}\n";
const READS: &str = "#include <relift/mod.h>\n\nRL_HOOK(rom, 0x2A, RL_REG(a, uint8_t, a)) {\n    a = (uint8_t)(rl_u8(0xC001) + 0x30);\n    rl_put_u8(0xC005, 0x77);\n    rl_put_u16(0xC006, 0xBEEF);\n}\n";

struct Project {
    root: PathBuf,
    dir: PathBuf,
    cache: String,
    exec: String,
}

impl Project {
    fn new(name: &str) -> Option<Project> {
        if relift_build::find_tool("clang").is_none() {
            relift_build::skip_test("no clang on PATH");
            return None;
        }
        let root = tiny::scratch(name);
        let dir = root.join("sample");
        std::fs::create_dir_all(&dir).expect("the project dir is creatable");
        let image = root.join("hooks.sms");
        relift_cache::write_if_changed(&image, &rom()).expect("the ROM is writable");
        let exec = root.join("exec.tsv");
        relift_cache::write_if_changed(&exec, trace().as_bytes()).expect("the trace is writable");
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
        Some(Project {
            root,
            dir,
            cache,
            exec: exec.display().to_string(),
        })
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
            &[
                ("RELIFT_SMS_TRACE", &self.exec),
                ("RELIFT_TEST_SEED", "off"),
            ],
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

    /// Runs the program with the mods in `on` switched on: the first eight
    /// bytes of work RAM at the end.
    fn ram(&self, on: &[&str]) -> Vec<u8> {
        let exe = Path::new(&self.cache)
            .join("projects/sample/build/host")
            .join(format!("sample{}", std::env::consts::EXE_SUFFIX));
        let dump = self.root.join(format!("ram-{}.bin", on.join("-")));
        let mut cmd = relift_proc::command(&exe);
        cmd.args(["--headless", "--frames", "40", "--dump-ram"])
            .arg(&dump);
        for m in on {
            cmd.arg("--relift-set").arg(format!("mod.{m}=true"));
        }
        let out = cmd
            .env("RELIFT_REPORT_DIR", &self.root)
            .env("RELIFT_INPUT_SCRIPT", "5+40:p1.1")
            .output()
            .expect("the program runs");
        assert!(
            out.status.success(),
            "{on:?}: {}",
            String::from_utf8_lossy(&out.stderr)
        );
        std::fs::read(&dump).expect("the RAM dump")[..8].to_vec()
    }
}

#[test]
fn each_mods_hooks_change_the_stored_bytes_and_the_stock_run_is_unchanged() {
    let Some(p) = Project::new("mods-e2e-sms") else {
        return;
    };
    for (n, c) in [
        ("regs", REGS),
        ("entry", ENTRY),
        ("ret", RET),
        ("flags", FLAGS),
        ("frames", FRAMES),
        ("pad", PAD),
        ("call", CALL),
        ("callargs", CALL_ARGS),
        ("reads", READS),
    ] {
        p.add_mod(n, c);
    }
    p.built();
    assert_eq!(p.ram(&[]), [1, 6, 5, 0, 0, 0, 0, 0]);
    assert_eq!(p.ram(&["regs"]), [0x11, 6, 5, 0, 0, 0, 0, 0]);
    assert_eq!(p.ram(&["entry"]), [1, 0x20, 5, 0, 0, 0, 0, 0]);
    assert_eq!(p.ram(&["ret"]), [1, 6, 8, 0, 0, 0, 0, 0]);
    assert_eq!(p.ram(&["flags"]), [1, 6, 5, 1, 0, 0, 0, 0]);
    assert_eq!(p.ram(&["frames"]), [1, 6, 5, 0, 0x40, 0, 0, 0]);
    assert_eq!(p.ram(&["pad"]), [1, 6, 5, 0, 0x41, 0, 0, 0]);
    assert_eq!(p.ram(&["call"]), [1, 6, 5, 0, 0x15, 0, 0, 0]);
    assert_eq!(p.ram(&["callargs"]), [1, 6, 5, 0, 0x42, 0, 0, 0]);
    assert_eq!(p.ram(&["reads"]), [1, 6, 5, 0, 0x36, 0x77, 0xEF, 0xBE]);
    let _ = std::fs::remove_dir_all(&p.root);
}

#[test]
fn a_hook_the_build_cannot_place_or_bind_is_refused() {
    let Some(p) = Project::new("mods-e2e-sms-refused") else {
        return;
    };
    p.add_mod("bad", "#include <relift/mod.h>\nRL_HOOK(rom, 0x08) { }\n");
    let e = String::from_utf8_lossy(&p.build().stderr).into_owned();
    assert!(
        e.contains(
            "mods.bundled bad: mods/bad.c:2: RL_HOOK at rom+0x8 is not the start of an instruction"
        ),
        "{e}"
    );
    p.add_mod("bad", "#include <relift/mod.h>\nRL_HOOK(main, 0x06) { }\n");
    let e = String::from_utf8_lossy(&p.build().stderr).into_owned();
    assert!(
        e.contains("names module main, which this game does not have"),
        "{e}"
    );
    p.add_mod(
        "bad",
        "#include <relift/mod.h>\nRL_HOOK(rom, 0x06, RL_REG(x0, uint64_t, v)) { }\n",
    );
    let e = String::from_utf8_lossy(&p.build().stderr).into_owned();
    assert!(e.contains("\"x0\" is not a register of Z80"), "{e}");
    let _ = std::fs::remove_dir_all(&p.root);
}
