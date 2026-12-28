//! Bundled hook mods on the Nintendo 64 guest (VR4300): a synthetic ROM
//! whose boot code PI-DMAs a routine to RDRAM and calls it there; the
//! routine calls a function and stores its result and a register in RDRAM.
//! A mod's hooks change them (an instruction hook binding a register, an
//! entry hook returning a value in v0, a return hook seeing v0, `rl_call`,
//! FLAG(C), the frame count in a hook of the boot code's loop); the RDRAM
//! dump shows the result. Without the mod switched on the program runs as
//! stock. Skipped with a note when clang is not on `PATH`.

mod tiny;

use std::path::{Path, PathBuf};

use relift_n64_formats::synth;

const T0: u32 = 8;
const T1: u32 = 9;
const T2: u32 = 10;
const T4: u32 = 12;
const A0: u32 = 4;
const V0: u32 = 2;
const S0: u32 = 16;
const RA: u32 = 31;

fn i(op: u32, rs: u32, rt: u32, imm: u16) -> u32 {
    op << 26 | rs << 21 | rt << 16 | u32::from(imm)
}
fn lui(rt: u32, v: u16) -> u32 {
    i(0x0F, 0, rt, v)
}
fn ori(rt: u32, rs: u32, v: u16) -> u32 {
    i(0x0D, rs, rt, v)
}
fn andi(rt: u32, rs: u32, v: u16) -> u32 {
    i(0x0C, rs, rt, v)
}
fn addiu(rt: u32, rs: u32, v: u16) -> u32 {
    i(0x09, rs, rt, v)
}
fn sw(rt: u32, off: u16, base: u32) -> u32 {
    i(0x2B, base, rt, off)
}
fn lw(rt: u32, off: u16, base: u32) -> u32 {
    i(0x23, base, rt, off)
}
fn bne(rs: u32, rt: u32, off: i16) -> u32 {
    i(0x05, rs, rt, off as u16)
}
fn jal(t: u32) -> u32 {
    3 << 26 | (t >> 2 & 0x03FF_FFFF)
}
fn jr(rs: u32) -> u32 {
    rs << 21 | 8
}
const NOP: u32 = 0;

/// The ROM: the boot code at `0x80001000` DMAs 64 bytes from cartridge
/// `0x2000` to RDRAM `0x200000`, calls it and loops at `0x80001038`. The
/// routine: `0x200000` sets a0 = 5 and calls the function at `0x200030`
/// (v0 = a0 + 1), stores v0 at `0x300000`, stores t1 = 0x1234 (set at
/// `0x200018`) at `0x300004` (the store is at `0x20001C`).
fn rom() -> Vec<u8> {
    let mut rom = synth::rom(&synth::Spec {
        entry: 0x8000_1000,
        ..synth::Spec::default()
    });
    let boot = [
        lui(T0, 0xA460),
        lui(T1, 0x0020),
        sw(T1, 0, T0),
        lui(T1, 0x1000),
        ori(T1, T1, 0x2000),
        sw(T1, 4, T0),
        ori(T1, 0, 0x3F),
        sw(T1, 0xC, T0),
        lw(T2, 0x10, T0),
        andi(T2, T2, 1),
        bne(T2, 0, -3),
        NOP,
        jal(0x8020_0000),
        NOP,
        bne(0, T0, -1),
        NOP,
    ];
    let routine = [
        lui(T4, 0x8030),
        ori(A0, 0, 5),
        RA << 21 | S0 << 11 | 0x25,
        jal(0x8020_0030),
        NOP,
        sw(V0, 0, T4),
        ori(T1, 0, 0x1234),
        sw(T1, 4, T4),
        jr(S0),
        sw(A0, 0x28, T4),
        NOP,
        NOP,
        addiu(V0, A0, 1),
        jr(RA),
        addiu(A0, A0, 2),
        NOP,
    ];
    for (k, w) in boot.iter().enumerate() {
        rom[0x1000 + 4 * k..0x1004 + 4 * k].copy_from_slice(&w.to_be_bytes());
    }
    rom[0x1040..0x2000].fill(0);
    for (k, w) in routine.iter().enumerate() {
        rom[0x2000 + 4 * k..0x2004 + 4 * k].copy_from_slice(&w.to_be_bytes());
    }
    rom[0x2040..0x3000].fill(0);
    rom
}

const REGS: &str = r#"#include <relift/mod.h>

RL_HOOK(rdram, 0x200018) {
    uint32_t r = rl_call(RL_ADDR(rdram, 0x200030), 41);
    rl_put_u32(0x300008, r);
    rl_put_u32(0x30000C, FLAG(C) ? 1 : 2);
    rl_set_flag(C, 1);
    rl_put_u32(0x300010, FLAG(C) + 10);
    rl_put_u8(0x300021, 0x5A);
    rl_put_u16(0x300022, 0xBEEF);
}

RL_HOOK(rdram, 0x20001c, RL_REG(t1, uint32_t, v)) {
    v = 0x9999;
}

RL_HOOK_ENTRY(rdram, 0x200030, RL_ARG(0, uint32_t, a)) {
    if (a == 5)
        rl_return_u64(a * 10);
}
"#;

const RET: &str = "#include <relift/mod.h>\n\nRL_HOOK_RETURN(rdram, 0x200030, RL_RET(uint32_t, r), RL_REG(a0, uint32_t, a)) {\n    r += 100;\n    rl_put_u32(0x300024, a);\n}\n";

const FRAMES: &str = "#include <relift/mod.h>\n\nRL_HOOK(rdram, 0x1038) {\n    rl_put_u32(0x300014, (uint32_t)rl_frame_count());\n    rl_pad_state p = rl_pad(0);\n    rl_put_u32(0x300018, p.connected ? ((p.buttons & RL_PAD_A) ? 1 : 3) : 2);\n}\n";

struct Project {
    root: PathBuf,
    dir: PathBuf,
    cache: String,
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
        let image = root.join("rom.z64");
        relift_cache::write_if_changed(&image, &rom()).expect("the ROM is writable");
        let cache = root.join("cache").display().to_string();
        let image = image.display().to_string();
        let out = tiny::relift(&dir, &["--cache-dir", &cache, "import", &image]);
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

    fn rdram(&self, set: &[&str]) -> Vec<u8> {
        let exe = Path::new(&self.cache)
            .join("projects/sample/build/host")
            .join(format!("sample{}", std::env::consts::EXE_SUFFIX));
        let dump = self.root.join("dump").display().to_string();
        let mut args = vec!["--headless", "--frames", "3", "--dump", &dump];
        for s in set {
            args.extend(["--relift-set", s]);
        }
        let out = relift_proc::command(&exe)
            .args(&args)
            .env("RELIFT_INPUT_SCRIPT", "0+4:p1.a")
            .output()
            .expect("the program runs");
        assert!(
            out.status.success(),
            "{}{}",
            String::from_utf8_lossy(&out.stdout),
            String::from_utf8_lossy(&out.stderr)
        );
        std::fs::read(self.root.join("dump.rdram")).expect("the RDRAM dump")
    }
}

fn word(rdram: &[u8], at: usize) -> u32 {
    u32::from_be_bytes(rdram[at..at + 4].try_into().expect("four bytes"))
}

#[test]
fn an_n64_program_runs_its_bundled_hooks_when_the_mod_is_on() {
    let Some(p) = Project::new("mods-e2e-n64") else {
        return;
    };
    p.add_mod("regs", REGS);
    p.add_mod("ret", RET);
    p.add_mod("frames", FRAMES);
    let out = p.build();
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let stock = p.rdram(&[]);
    assert_eq!(word(&stock, 0x30_0000), 6);
    assert_eq!(word(&stock, 0x30_0004), 0x1234);
    for at in [0x08, 0x0C, 0x10, 0x14, 0x18, 0x20] {
        assert_eq!(word(&stock, 0x30_0000 + at), 0, "stock {at:#x}");
    }
    let regs = p.rdram(&["mod.regs=true"]);
    assert_eq!(word(&regs, 0x30_0000), 50, "the entry hook returned 50");
    assert_eq!(word(&regs, 0x30_0004), 0x9999, "t1 as the hook set it");
    assert_eq!(word(&regs, 0x30_0008), 42, "rl_call");
    assert_eq!(word(&regs, 0x30_000C), 2, "FLAG(C) clear");
    assert_eq!(word(&regs, 0x30_0010), 11, "rl_set_flag(C, 1)");
    assert_eq!(
        word(&regs, 0x30_0020),
        0x005A_BEEF,
        "byte and halfword stores in word layout"
    );
    let ret = p.rdram(&["mod.ret=true"]);
    assert_eq!(word(&ret, 0x30_0000), 106, "v0 + 100 before the return");
    assert_eq!(word(&ret, 0x30_0004), 0x1234);
    assert_eq!(
        word(&ret, 0x30_0024),
        5,
        "hook sees a0 before the delay slot"
    );
    assert_eq!(word(&ret, 0x30_0028), 7, "return still runs the delay slot");
    let frames = p.rdram(&["mod.frames=true"]);
    let n = word(&frames, 0x30_0014);
    assert!((1..=4).contains(&n), "frame count {n}");
    assert_eq!(
        word(&frames, 0x30_0018),
        1,
        "the connected pad reports A pressed"
    );
    assert_eq!(word(&stock, 0x30_0014), 0);
    let _ = std::fs::remove_dir_all(&p.root);
}

#[test]
fn n64_hooks_that_land_nowhere_or_name_another_cpu_are_refused() {
    let Some(p) = Project::new("mods-e2e-n64-refuse") else {
        return;
    };
    for (src, want) in [
        (
            "#include <relift/mod.h>\nRL_HOOK(rdram, 0x200002) { }\n",
            "mods.bundled m: mods/m.c:2: RL_HOOK at rdram+0x200002 is not the start of an instruction",
        ),
        (
            "#include <relift/mod.h>\nRL_HOOK(rom, 0x200000) { }\n",
            "names module rom, which this game does not have (it has rdram)",
        ),
        (
            "#include <relift/mod.h>\nRL_HOOK(rdram, 0x200000, RL_REG(x0, int, a)) { }\n",
            "\"x0\" is not a register of MIPS",
        ),
        (
            "#include <relift/mod.h>\nRL_HOOK(rdram, 0x200000, RL_REG(a0, int, a)) { }\n",
            "",
        ),
    ] {
        p.add_mod("m", src);
        let out = p.build();
        let e = String::from_utf8_lossy(&out.stderr).into_owned();
        if want.is_empty() {
            assert!(out.status.success(), "{e}");
        } else {
            assert!(!out.status.success(), "{e}");
            assert!(e.contains(want), "{e}");
        }
    }
    let _ = std::fs::remove_dir_all(&p.root);
}
