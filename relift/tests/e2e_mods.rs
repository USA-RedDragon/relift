//! Code mods end to end on the tiny program: a user mod changes a patched
//! function's output, a bundled mod is off and on in one binary (a code and
//! a data patch), and the build refuses the ambiguous cases. Skipped with a
//! note when clang is not on `PATH`.

mod tiny;

use std::path::Path;

/// `movz x1, #n`.
fn movz_x1(n: u32) -> [u8; 4] {
    (0xd280_0001 | (n << 5)).to_le_bytes()
}

/// An IPS32 writing `bytes` at image offset `at`.
fn ips32(records: &[(u32, &[u8])]) -> Vec<u8> {
    let mut p = b"IPS32".to_vec();
    for (at, bytes) in records {
        p.extend_from_slice(&(at + 0x100).to_be_bytes());
        p.extend_from_slice(&(bytes.len() as u16).to_be_bytes());
        p.extend_from_slice(bytes);
    }
    p.extend_from_slice(b"EEOF");
    p
}

fn put(path: &Path, bytes: &[u8]) {
    std::fs::create_dir_all(path.parent().expect("parent")).expect("dir");
    relift_cache::write_if_changed(path, bytes).expect("write");
}

/// The patch file name for the tiny program's (all-zero) build id.
const ID: &str = "0000000000000000";

struct Project {
    root: std::path::PathBuf,
    dir: std::path::PathBuf,
    cache: String,
}

impl Project {
    fn new(name: &str) -> Option<Project> {
        Project::with(name, tiny::dump)
    }

    fn with(name: &str, dump: fn(&Path) -> std::path::PathBuf) -> Option<Project> {
        if relift_build::find_tool("clang").is_none() {
            relift_build::skip_test("no clang on PATH");
            return None;
        }
        let root = tiny::scratch(name);
        let dir = dump(&root);
        let cache = root.join("cache").display().to_string();
        let out = tiny::relift(&dir, &["--cache-dir", &cache, "import", "../dump"]);
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
        Some(Project { root, dir, cache })
    }

    fn build(&self, extra: &[&str]) -> std::process::Output {
        let mut args = vec!["--cache-dir", &self.cache, "-j", "4", "build"];
        args.extend_from_slice(extra);
        tiny::relift(&self.dir, &args)
    }

    fn run(&self, args: &[&str]) -> String {
        let exe = self.root.join("cache/projects/tiny/build/host/tiny");
        let out = relift_proc::command(&exe)
            .args(args)
            .current_dir(&self.dir)
            .output()
            .expect("the program runs");
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
        String::from_utf8_lossy(&out.stdout).into_owned()
    }

    fn add_game_toml(&self, text: &str) {
        let p = self.dir.join("relift.toml");
        let mut t = std::fs::read_to_string(&p).expect("relift.toml");
        t.push_str(text);
        relift_cache::write_if_changed(&p, t.as_bytes()).expect("write");
    }
}

fn ok(out: &std::process::Output) -> String {
    let e = String::from_utf8_lossy(&out.stderr).into_owned();
    assert!(out.status.success(), "{e}");
    e
}

fn refused(out: &std::process::Output) -> String {
    assert!(!out.status.success(), "the build should be refused");
    String::from_utf8_lossy(&out.stderr).into_owned()
}

#[test]
fn hooks_run_once_on_direct_call_and_computed_resume() {
    let Some(p) = Project::with("mods-resume", tiny::dump_resume) else {
        return;
    };
    put(
        &p.dir.join("mods/count.c"),
        br#"#include <relift/mod.h>
RL_HOOK_ENTRY(main, 0x3c, RL_REG(x0, uint64_t, start)) { start++; }
RL_HOOK(main, 0x44, RL_REG(x1, uint64_t, len)) { len -= 3; }
RL_HOOK_RETURN(main, 0x3c, RL_REG(x1, uint64_t, len)) { len -= 2; }
"#,
    );
    p.add_game_toml(
        r#"
[[mods.bundled]]
name = "count"
source = "mods/count.c"
"#,
    );
    ok(&p.build(&[]));
    assert_eq!(p.run(&[]), "hello from relift\n".repeat(2));
    assert_eq!(
        p.run(&["--relift-set", "mod.count=true"]),
        "ello from re\nhello from r\n"
    );
}

#[test]
fn verify_places_hooks_in_a_cold_only_function() {
    let Some(p) = Project::with("mods-cold-only", tiny::dump_hidden) else {
        return;
    };
    put(
        &p.dir.join("mods/count.c"),
        br#"#include <relift/mod.h>
RL_HOOK_ENTRY(main, 0x40, RL_REG(x0, uint64_t, start)) { start++; }
RL_HOOK(main, 0x44, RL_REG(x1, uint64_t, len)) { len -= 3; }
RL_HOOK_RETURN(main, 0x40, RL_REG(x1, uint64_t, len)) { len -= 2; }
"#,
    );
    p.add_game_toml(
        r#"
[[mods.bundled]]
name = "count"
source = "mods/count.c"
"#,
    );
    let args = ["--cache-dir", &p.cache, "mods", "verify", "--update"];
    ok(&tiny::relift(&p.dir, &args));
    assert_eq!(
        p.run(&["--relift-set", "mod.count=true"]),
        "ello from re\n".repeat(3)
    );
    let err = refused(&tiny::relift_env(
        &p.dir,
        &args,
        &[("RELIFT_EMIT_COLD", "false")],
    ));
    assert!(err.contains("is not the entry"), "{err}");
}

#[test]
fn cold_resume_chooses_the_same_patched_instruction_and_hooks() {
    let Some(p) = Project::with("mods-cold-patch", tiny::dump_resume) else {
        return;
    };
    put(
        &p.dir.join(format!("mods/short/{ID}.ips")),
        &ips32(&[(0x40, &movz_x1(9))]),
    );
    put(
        &p.dir.join("mods/short.c"),
        br#"#include <relift/mod.h>
RL_HOOK(main, 0x40, RL_REG(x0, uint64_t, start)) { start++; }
RL_HOOK_RETURN(main, 0x3c, RL_REG(x1, uint64_t, len)) { len--; }
"#,
    );
    p.add_game_toml(
        r#"
[[mods.bundled]]
name = "short"
source = "mods/short.c"
patch = "mods/short"
"#,
    );
    ok(&tiny::relift_env(
        &p.dir,
        &["--cache-dir", &p.cache, "build"],
        &[("RELIFT_EMIT_COLD_PIECE_KIB", "1")],
    ));
    assert_eq!(p.run(&[]), "hello from relift\n".repeat(2));
    assert_eq!(
        p.run(&["--relift-set", "mod.short=true"]),
        "ello fro\n".repeat(2)
    );
}

#[test]
fn a_user_mod_changes_the_patched_function_and_lifts_only_it() {
    let Some(p) = Project::new("mods-e2e-user") else {
        return;
    };
    ok(&p.build(&[]));
    assert_eq!(p.run(&[]), "hello from relift\n".repeat(3));
    let m = p.root.join("short");
    put(
        &m.join(format!("exefs_patches/short/{ID}.ips")),
        &ips32(&[(0x30, &movz_x1(5))]),
    );
    let e = ok(&p.build(&["--mods", m.to_str().expect("utf-8")]));
    assert!(
        e.contains("main: code mods changed 1 function; 1 reused"),
        "{e}"
    );
    assert_eq!(p.run(&[]), "hello\n".repeat(3));
    let info: serde_json::Value =
        serde_json::from_str(&p.run(&["--relift-info"])).expect("--relift-info prints JSON");
    assert_eq!(info["mods"]["code"][0]["name"], "short", "{info}");
    let other = p.root.join("other");
    put(
        &other.join(format!("exefs_patches/x/{ID}.ips")),
        &ips32(&[(0x30, &movz_x1(4))]),
    );
    let both = format!("{},{}", m.display(), other.display());
    let e = refused(&p.build(&["--mods", &both]));
    assert!(e.contains("short and other write different bytes"), "{e}");
}

#[test]
fn a_bundled_mod_is_switched_at_start() {
    let Some(p) = Project::new("mods-e2e-bundled") else {
        return;
    };
    put(
        &p.dir
            .join(format!("mods/short/exefs_patches/short/{ID}.ips")),
        &ips32(&[(0x30, &movz_x1(5)), (0x1000, b"j")]),
    );
    p.add_game_toml(
        "\n[[mods.bundled]]\nname = \"short\"\nlabel = \"Short\"\npatch = \"mods/short\"\n",
    );
    ok(&p.build(&[]));
    assert_eq!(p.run(&[]), "hello from relift\n".repeat(3));
    assert_eq!(
        p.run(&["--relift-set", "mod.short=true"]),
        "jello\n".repeat(3)
    );
    let user = p.root.join(format!("{ID}.ips"));
    put(&user, &ips32(&[(0x30, &movz_x1(3))]));
    let e = refused(&p.build(&["--mods", user.to_str().expect("utf-8")]));
    assert!(
        e.contains(&format!("{ID}.ips patches main"))
            && e.contains("which the bundled mod short also patches"),
        "{e}"
    );
    put(
        &p.dir.join(format!("mods/long/{ID}.ips")),
        &ips32(&[(0x30, &movz_x1(9))]),
    );
    p.add_game_toml("\n[[mods.bundled]]\nname = \"long\"\npatch = \"mods/long\"\n");
    let e = refused(&p.build(&[]));
    assert!(
        e.contains("the bundled mods short and long both patch main"),
        "{e}"
    );
    p.add_game_toml("exclusive = [\"short\"]\n");
    ok(&p.build(&[]));
    assert_eq!(
        p.run(&["--relift-set", "mod.long=true"]),
        "hello fro\n".repeat(3)
    );
}

/// Three hook mods on the called function (`movz x1, #17; ret` at 0x30,
/// called with the message in x0, its length printed from x1): a register
/// binding, a return hook that reads the result as a pointer and scales the
/// length by a float setting, and an entry hook that reads the message through a guest
/// struct and returns at once.
const HOOK_MODS: &[(&str, &str, &str)] = &[
    (
        "reg",
        "[\"scale\", \"skip\"]",
        "#include <relift/mod.h>\n\nRL_HOOK(main, 0x34, RL_REG(x1, uint64_t, len)) {\n    len = 5;\n}\n",
    ),
    (
        "scale",
        "[\"skip\"]",
        "#include <relift/mod.h>\n\nRL_HOOK_RETURN(main, 0x30, RL_RET(const char *, s), RL_REG(x1, uint64_t, n)) {\n    if (s[0] == 'h')\n        n = (uint64_t)((double)n * relift_setting_float(\"len_scale\"));\n}\n",
    ),
    (
        "skip",
        "[]",
        "#include <relift/mod.h>\n\nRL_GUEST_STRUCT(msg, RL_FIELD(0, char, first) RL_FIELD(6, char, f));\n\nRL_HOOK_ENTRY(main, 0x30, RL_ARG(0, struct msg *, m), RL_ARG(1, uint64_t, len)) {\n    if (m->first == 'h' && m->f == 'f' && rl_streq(rl_guest_addr(m), \"hello from relift\")) {\n        len = 9;\n        rl_return();\n    }\n}\n",
    ),
];

#[test]
fn adding_a_hook_to_a_cached_function_preserves_live_registers() {
    let Some(p) = Project::with("mods-e2e-live", tiny::dump_live_pair) else {
        return;
    };
    ok(&p.build(&[]));
    assert_eq!(p.run(&[]), "hello from relift\n".repeat(3));
    put(
        &p.dir.join("mods/live.c"),
        br#"#include <relift/mod.h>
RL_HOOK(main, 0x38, RL_REG(x8, uint64_t, a), RL_REG(x9, uint64_t, b)) {
    if (a == 10 && b == 7) {
        a = 2;
        b = 3;
    }
}
"#,
    );
    p.add_game_toml("\n[[mods.bundled]]\nname = \"live\"\nsource = \"mods/live.c\"\n");
    ok(&p.build(&[]));
    assert_eq!(p.run(&[]), "hello from relift\n".repeat(3));
    assert_eq!(
        p.run(&["--relift-set", "mod.live=true"]),
        "hello\n".repeat(3)
    );
}

#[test]
fn bundled_hooks_bind_registers_and_are_switched_at_start() {
    let Some(p) = Project::new("mods-e2e-hooks") else {
        return;
    };
    p.add_game_toml(
        "\n[settings.len_scale]\ntype = \"float\"\nlabel = \"Length scale\"\nmin = 0.0\nmax = 1.0\ndefault = 0.5\n",
    );
    for (name, exclusive, c) in HOOK_MODS {
        put(&p.dir.join(format!("mods/{name}.c")), c.as_bytes());
        p.add_game_toml(&format!(
            "\n[[mods.bundled]]\nname = \"{name}\"\nsource = \"mods/{name}.c\"\nexclusive = {exclusive}\n"
        ));
    }
    ok(&p.build(&[]));
    assert_eq!(p.run(&[]), "hello from relift\n".repeat(3));
    assert_eq!(
        p.run(&["--relift-set", "mod.reg=true"]),
        "hello\n".repeat(3)
    );
    assert_eq!(
        p.run(&["--relift-set", "mod.scale=true"]),
        "hello fr\n".repeat(3)
    );
    assert_eq!(
        p.run(&[
            "--relift-set",
            "mod.scale=true",
            "--relift-set",
            "len_scale=0.25"
        ]),
        "hell\n".repeat(3)
    );
    assert_eq!(
        p.run(&["--relift-set", "mod.skip=true"]),
        "hello fro\n".repeat(3)
    );
    p.add_game_toml("\n[[mods.bundled]]\nname = \"bad\"\nsource = \"mods/bad.c\"\n");
    let bad = |c: &str, want: &str| {
        put(&p.dir.join("mods/bad.c"), c.as_bytes());
        let e = refused(&p.build(&[]));
        assert!(e.contains(want), "{e}");
    };
    bad(
        "\n#include <relift/mod.h>\nRL_HOOK(main, 0x32) {}\n",
        "mods.bundled bad: mods/bad.c:3: RL_HOOK at main+0x32",
    );
    bad(
        "#include <relift/mod.h>\nRL_HOOK(main, 0x32) {}\n",
        "is not the start of an instruction of a function the analysis found",
    );
    bad(
        "#include <relift/mod.h>\nRL_HOOK_RETURN(main, 0x34) {}\n",
        "RL_HOOK_RETURN at main+0x34 (0x",
    );
    bad(
        "#include <relift/mod.h>\nRL_HOOK_RETURN(main, 0x34) {}\n",
        "is not the entry of a function the analysis found",
    );
    bad(
        "#include <relift/mod.h>\nRL_HOOK(sub, 0x30) {}\n",
        "mods/bad.c:2: RL_HOOK names module sub, which this game does not have (it has main)",
    );
    bad(
        "#include <relift/mod.h>\nRL_HOOK(main, 0x30) {\n    if (relift_setting_float(\"len_scal\") > 0) X[1] = 1;\n}\n",
        "mods.bundled bad: mods/bad.c:3: relift_setting_float reads \"len_scal\", which neither relift.toml nor relift declares; did you mean \"len_scale\"?",
    );
    put(
        &p.dir.join("mods/bad.c"),
        b"#include <relift/mod.h>\nRL_HOOK(main, 0x30) {}\n",
    );
    p.add_game_toml("exclusive = [\"reg\", \"scale\", \"skip\"]\n");
    bad(
        "#include <relift/mod.h>\nRL_HOOK(main, 0x30) {\n    undeclared = 1;\n}\n",
        "mods/bad.c:3:5: error",
    );
    put(
        &p.dir.join("mods/bad.c"),
        b"#include <relift/mod.h>\nRL_HOOK(main, 0x30) {}\n",
    );
    put(
        &p.dir.join("mods/old/0123456789abcdef.ips"),
        &ips32(&[(0x30, &movz_x1(5))]),
    );
    p.add_game_toml("\n[[mods.bundled]]\nname = \"old\"\npatch = \"mods/old\"\n");
    let e = refused(&p.build(&[]));
    assert!(
        e.contains("mods.bundled old: its patches are for build id 0123456789abcdef, but this dump's modules are main 0000000000000000; the mod was made for another version of the game"),
        "{e}"
    );
}

/// Sixty-four hook mods on one instruction, each declared after all the ones before:
/// the hooks chain in that order (each step `len = (len * 2 + k) % 17`,
/// which differs by order) and each runs only while its mod is on.
#[test]
fn sixty_four_bundled_mods_hook_one_function_in_declared_order() {
    let Some(p) = Project::new("mods-e2e-sixty-four") else {
        return;
    };
    for k in 0..64 {
        let c = format!(
            "#include <relift/mod.h>\n\nRL_HOOK(main, 0x34, RL_REG(x1, uint64_t, len)) {{\n    len = (len * 2 + {k}) % 17;\n}}\n"
        );
        put(&p.dir.join(format!("mods/m{k}.c")), c.as_bytes());
        let after = if k == 0 {
            String::new()
        } else {
            let names: Vec<String> = (0..k).map(|j| format!("\"m{j}\"")).collect();
            format!("after = [{}]\n", names.join(", "))
        };
        p.add_game_toml(&format!(
            "\n[[mods.bundled]]\nname = \"m{k}\"\nsource = \"mods/m{k}.c\"\n{after}"
        ));
    }
    ok(&p.build(&[]));
    let want = |on: &[usize]| {
        let n = on.iter().fold(17u64, |n, &k| (n * 2 + k as u64) % 17);
        "hello from relift"[..n as usize].to_string() + "\n"
    };
    let run = |on: &[usize]| {
        let mut args = Vec::new();
        for k in on {
            args.push("--relift-set".to_string());
            args.push(format!("mod.m{k}=true"));
        }
        let args: Vec<&str> = args.iter().map(String::as_str).collect();
        p.run(&args)
    };
    let all: Vec<usize> = (0..64).collect();
    assert_eq!(run(&[]), "hello from relift\n".repeat(3));
    assert_eq!(run(&all), want(&all).repeat(3));
    let backwards: Vec<usize> = (0..64).rev().collect();
    assert_ne!(want(&all), want(&backwards));
    let some = [1, 4, 6, 33, 63];
    assert_eq!(run(&some), want(&some).repeat(3));
    assert_ne!(run(&all), run(&some));
}

/// The general register bindings of float type: `real` binds w1 as a
/// float, `real64` x1 as a double; each holds the register's bits, so
/// x1 = 17 is a denormal, not 17.0, and the bits written back are what the
/// body stored.
const REAL_MODS: &[(&str, &str)] = &[
    (
        "real",
        "#include <relift/mod.h>\n\nRL_HOOK(main, 0x34, RL_REG(w1, float, f)) {\n    uint32_t b;\n    memcpy(&b, &f, sizeof b);\n    if (f != 17.0f && b == 17) {\n        b = 6;\n        memcpy(&f, &b, sizeof f);\n    }\n}\n",
    ),
    (
        "real64",
        "#include <relift/mod.h>\n\nRL_HOOK(main, 0x34, RL_REG(x1, double, d)) {\n    uint64_t b;\n    memcpy(&b, &d, sizeof b);\n    if (d != 17.0 && b == 17) {\n        b = 7;\n        memcpy(&d, &b, sizeof d);\n    }\n}\n",
    ),
    (
        "addr",
        "#include <relift/mod.h>\n\nstatic const uint64_t msg = RL_ADDR(main, 0x1000);\n\nstatic int fifth_is_o(void) { return rl_u8(RL_ADDR(main, 0x1004)) == 'o'; }\n\nRL_HOOK_ENTRY(main, 0x30, RL_ARG(0, uint64_t, s), RL_ARG(1, uint64_t, len)) {\n    if (s == msg && rl_streq(RL_ADDR(main, 0x1000), \"hello from relift\") && fifth_is_o()) {\n        len = 4;\n        rl_return();\n    }\n}\n",
    ),
];

#[test]
fn hook_bindings_of_floats_hold_the_register_bits_and_addresses_name_modules() {
    let Some(p) = Project::new("mods-e2e-real") else {
        return;
    };
    let names: Vec<String> = REAL_MODS.iter().map(|(n, _)| format!("\"{n}\"")).collect();
    for (name, c) in REAL_MODS {
        put(&p.dir.join(format!("mods/{name}.c")), c.as_bytes());
        let others: Vec<&str> = names
            .iter()
            .map(String::as_str)
            .filter(|n| *n != format!("\"{name}\""))
            .collect();
        p.add_game_toml(&format!(
            "\n[[mods.bundled]]\nname = \"{name}\"\nsource = \"mods/{name}.c\"\nexclusive = [{}]\n",
            others.join(", ")
        ));
    }
    ok(&p.build(&[]));
    assert_eq!(p.run(&[]), "hello from relift\n".repeat(3));
    assert_eq!(
        p.run(&["--relift-set", "mod.real=true"]),
        "hello \n".repeat(3)
    );
    assert_eq!(
        p.run(&["--relift-set", "mod.real64=true"]),
        "hello f\n".repeat(3)
    );
    assert_eq!(
        p.run(&["--relift-set", "mod.addr=true"]),
        "hell\n".repeat(3)
    );
    p.add_game_toml(&format!(
        "\n[[mods.bundled]]\nname = \"bad\"\nsource = \"mods/bad.c\"\nexclusive = [{}]\n",
        names.join(", ")
    ));
    let bad = |c: &str, want: &str| {
        put(&p.dir.join("mods/bad.c"), c.as_bytes());
        let e = refused(&p.build(&[]));
        assert!(e.contains(want), "{e}");
    };
    bad(
        "#include <relift/mod.h>\nRL_HOOK(main, 0x30, RL_REG(x1, float, f)) { f = 1; }\n",
        "an x register holds 64 bits, bind a float to a w register",
    );
    bad(
        "#include <relift/mod.h>\nRL_HOOK(main, 0x30, RL_REG(w1, double, d)) { d = 1; }\n",
        "a w register holds 32 bits, bind a double to an x register",
    );
    bad(
        "#include <relift/mod.h>\nRL_HOOK(main, 0x30) {\n    X[2] = RL_ADDR(sub, 0x10);\n}\n",
        "mods/bad.c:3: RL_ADDR names module sub, which this game does not have (it has main)",
    );
    bad(
        "#include <relift/mod.h>\nRL_HOOK(main, 0x30) {\n    X[2] = RL_ADDR(main, 0x100000);\n}\n",
        "mods/bad.c:3: RL_ADDR(main, 0x100000) is past the end of main",
    );
    bad(
        "#include <relift/mod.h>\nRL_HOOK(main, 0x30) {\n    X[2] = RL_ADDR(main, 4 * 4);\n}\n",
        "mods/bad.c:3: RL_ADDR takes (module, offset)",
    );
}

/// A hook in the loop of the tiny program with the function in `.data`'s
/// writer (`diff_program`: the function at 0x30 stores 17 at 0x2000 and
/// returns): before the message is printed it calls that function with
/// `rl_call`, which leaves every register as it was, and sets the length
/// from what the call stored and returned, the frame time (no frame was
/// presented, so one period of the frame cap) and the pad (none connected).
const CALL_MOD: &str = r#"#include <relift/mod.h>

RL_HOOK(main, 0x10, RL_REG(x1, uint64_t, len)) {
    rl_put_u64(RL_ADDR(main, 0x2000), 0);
    uint64_t sp = SP, x0 = X[0];
    uint64_t scratch = rl_stack_alloc(32);
    rl_put_u64(scratch, 3);
    uint64_t r = rl_call(RL_ADDR(main, 0x30), rl_u64(scratch), 9);
    if (r != 3 || rl_u64(RL_ADDR(main, 0x2000)) != 17 || SP != sp || X[0] != x0 || scratch % 16 || scratch >= sp)
        return;
    rl_pad_state pad = rl_pad(0);
    if (pad.connected || pad.buttons)
        return;
    len = (uint64_t)(1.0f / rl_frame_seconds() + 0.5f) / 10 - 1 + (rl_time_seconds() > 0 ? 0 : 100);
}
"#;

#[test]
fn a_hook_calls_guest_code_and_reads_the_frame_time_and_pad() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("mods-e2e-call");
    let dir = tiny::dump_diff(&root);
    let cache = root.join("cache").display().to_string();
    let out = tiny::relift(&dir, &["--cache-dir", &cache, "import", "../dump"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let p = Project { root, dir, cache };
    put(&p.dir.join("mods/call.c"), CALL_MOD.as_bytes());
    p.add_game_toml("\n[[mods.bundled]]\nname = \"call\"\nsource = \"mods/call.c\"\n");
    ok(&p.build(&[]));
    assert_eq!(p.run(&[]), "hello from relift\n".repeat(3));
    assert_eq!(
        p.run(&["--relift-set", "mod.call=true"]),
        "hello\n".repeat(3)
    );
    assert_eq!(
        p.run(&[
            "--relift-set",
            "mod.call=true",
            "--relift-set",
            "video.frame_cap=30"
        ]),
        "he\n".repeat(3)
    );
}

/// A hook on the loop's `b.ne` (after `subs x19, x19, #1`) reads the flags
/// the `subs` set and, on the first pass (x19 = 2: N 0, Z 0, C 1), sets Z,
/// so the branch falls through and the message is printed once; x19 is not
/// touched.
const FLAG_MOD: &str = r#"#include <relift/mod.h>

RL_HOOK(main, 0x14, RL_REG(x19, uint64_t, left)) {
    if (left == 2 && !FLAG(N) && !FLAG(Z) && FLAG(C) && !FLAG(V))
        rl_set_flag(Z, 1);
}
"#;

#[test]
fn a_hook_reads_and_sets_the_condition_flags() {
    let Some(p) = Project::new("mods-e2e-flags") else {
        return;
    };
    put(&p.dir.join("mods/flag.c"), FLAG_MOD.as_bytes());
    p.add_game_toml("\n[[mods.bundled]]\nname = \"flag\"\nsource = \"mods/flag.c\"\n");
    ok(&p.build(&[]));
    assert_eq!(p.run(&[]), "hello from relift\n".repeat(3));
    assert_eq!(
        p.run(&["--relift-set", "mod.flag=true"]),
        "hello from relift\n"
    );
    p.add_game_toml(
        "\n[[mods.bundled]]\nname = \"bad\"\nsource = \"mods/bad.c\"\nexclusive = [\"flag\"]\n",
    );
    put(
        &p.dir.join("mods/bad.c"),
        b"#include <relift/mod.h>\nRL_HOOK(main, 0x14) {\n    rl_set_flag(Q, 1);\n}\n",
    );
    let e = refused(&p.build(&[]));
    assert!(e.contains("RL_A64_FLAG_Q"), "{e}");
}

/// A hook after the call (x1 the length) that sets the length from two of
/// relift's own settings: the frame cap in tens, less one when the mouse
/// mode is stick; and a pad filter, which must build beside it.
const RELIFT_SETTINGS_MOD: &str = r#"#include <relift/mod.h>

RL_HOOK(main, 0xc, RL_REG(x1, uint64_t, len)) {
    len = (uint64_t)relift_setting_int("video.frame_cap") / 10 - (relift_setting_is("input.mouse.mode", "stick") ? 1 : 0);
}

RL_PAD_FILTER(no_b) {
    if (player == 0)
        pad->buttons &= ~(uint32_t)RL_PAD_B;
}
"#;

#[test]
fn hooks_read_relifts_settings_and_the_game_sets_their_defaults() {
    let Some(p) = Project::new("mods-e2e-relift-settings") else {
        return;
    };
    put(&p.dir.join("mods/rs.c"), RELIFT_SETTINGS_MOD.as_bytes());
    p.add_game_toml(
        "\n[defaults]\ninput.mouse.mode = \"stick\"\n\n[[mods.bundled]]\nname = \"rs\"\nsource = \"mods/rs.c\"\n",
    );
    ok(&p.build(&[]));
    assert_eq!(p.run(&[]), "hello from relift\n".repeat(3));
    assert_eq!(p.run(&["--relift-set", "mod.rs=true"]), "hello\n".repeat(3));
    assert_eq!(
        p.run(&[
            "--relift-set",
            "mod.rs=true",
            "--relift-set",
            "input.mouse.mode=off"
        ]),
        "hello \n".repeat(3)
    );
    assert_eq!(
        p.run(&[
            "--relift-set",
            "mod.rs=true",
            "--relift-set",
            "video.frame_cap=90"
        ]),
        "hello fr\n".repeat(3)
    );
    let info: serde_json::Value =
        serde_json::from_str(&p.run(&["--relift-info"])).expect("--relift-info prints JSON");
    let mouse = info["settings"]["runtime"]
        .as_array()
        .expect("runtime settings")
        .iter()
        .find(|s| s["key"] == "input.mouse.mode")
        .expect("input.mouse.mode")
        .clone();
    assert_eq!(mouse["default"], "stick", "{mouse}");
    let toml = std::fs::read_to_string(p.dir.join("relift.toml")).expect("relift.toml");
    let refuse_toml = |extra: &str, want: &str| {
        relift_cache::write_if_changed(
            &p.dir.join("relift.toml"),
            (toml.clone() + extra).as_bytes(),
        )
        .expect("write");
        let e = refused(&p.build(&[]));
        assert!(e.contains(want), "{e}");
    };
    refuse_toml(
        "\n[defaults.video]\nframe_cap = 10\n",
        "defaults.video.frame_cap: 10 is outside 20..480",
    );
    refuse_toml(
        "\n[defaults.video]\nfram_cap = 30\n",
        "defaults.video.fram_cap: relift has no setting \"video.fram_cap\"; did you mean \"video.frame_cap\"?",
    );
    relift_cache::write_if_changed(&p.dir.join("relift.toml"), toml.as_bytes()).expect("write");
    let bad = |c: &str, want: &str| {
        put(&p.dir.join("mods/rs.c"), c.as_bytes());
        let e = refused(&p.build(&[]));
        assert!(e.contains(want), "{e}");
    };
    bad(
        "#include <relift/mod.h>\nRL_HOOK(main, 0xc) {\n    if (relift_setting_bool(\"video.frame_cap\")) X[1] = 1;\n}\n",
        "mods/rs.c:3: relift_setting_bool reads \"video.frame_cap\", which relift declares as int",
    );
    bad(
        "#include <relift/mod.h>\nRL_HOOK(main, 0xc) {\n    if (relift_setting_is(\"input.mouse.mode\", \"sticks\")) X[1] = 1;\n}\n",
        "mods/rs.c:3: relift_setting_is: \"sticks\" is not a choice of \"input.mouse.mode\" (off, stick, delta)",
    );
}

#[test]
fn the_stored_mods_section_lists_code_bundled_and_accepted_mods() {
    let Some(p) = Project::new("mods-e2e-section") else {
        return;
    };
    put(
        &p.dir
            .join(format!("mods/short/exefs_patches/short/{ID}.ips")),
        &ips32(&[(0x30, &movz_x1(5))]),
    );
    p.add_game_toml(
        "\n[[mods.bundled]]\nname = \"short\"\nlabel = \"Short\"\npatch = \"mods/short\"\n",
    );
    let user = p.root.join("user");
    put(
        &user.join(format!("exefs_patches/user/{ID}.ips")),
        &ips32(&[(0x40, b"j")]),
    );
    ok(&p.build(&["--mods", user.to_str().expect("utf-8")]));
    let data = p.root.join("data");
    put(
        &data.join("atmosphere/contents/0100000000000000/romfs/a.txt"),
        b"a",
    );
    let info: serde_json::Value =
        serde_json::from_str(&p.run(&["--relift-info"])).expect("--relift-info prints JSON");
    let mods = &info["mods"];
    assert_eq!(mods["code"][0]["name"], "user", "{info}");
    assert_eq!(mods["bundled"][0], "mod.short", "{info}");
    assert!(
        !mods["accepts"].as_array().expect("accepts").is_empty(),
        "{info}"
    );
    let keys: Vec<&str> = info["settings"]["game"]
        .as_array()
        .expect("game settings")
        .iter()
        .filter_map(|s| s["key"].as_str())
        .collect();
    assert!(keys.contains(&"mod.short"), "{keys:?}");
}

/// The sixteen mods of [`sixteen_mods_patching_one_function_match_the_plain_lift`]:
/// each mod's writes (image offset, words) into the slots of
/// [`tiny::slots_program`], in declared order. Mods 0 to 11 add one to x9 in
/// their slot; 12 overwrites slots 0 and 1 with adds of x10 (the message
/// start); 13 branches over slot 6; 14 makes slots 11 to 13 a loop that adds
/// to x9 three times; 15 branches from slot 12 out of the slots, into the
/// loop's middle when 14 is on.
fn slot_mods() -> Vec<Vec<(u32, Vec<u32>)>> {
    let slot = |k: u64| (tiny::SLOTS + 4 * k) as u32;
    let mut out: Vec<Vec<(u32, Vec<u32>)>> = (0..12)
        .map(|k| vec![(slot(k), vec![tiny::add_x(9, 9, 1)])])
        .collect();
    out.push(vec![(slot(0), vec![tiny::add_x(10, 10, 1); 2])]);
    out.push(vec![(slot(5), vec![tiny::b(8)])]);
    out.push(vec![(
        slot(11),
        vec![
            tiny::add_x(9, 9, 1),
            tiny::subs_x(11, 11, 1),
            tiny::b_ne(-8),
        ],
    )]);
    out.push(vec![(slot(12), vec![tiny::b(0x10)])]);
    out
}

fn slot_ips(writes: &[&(u32, Vec<u32>)]) -> Vec<u8> {
    let bytes: Vec<(u32, Vec<u8>)> = writes
        .iter()
        .map(|(at, ws)| (*at, ws.iter().flat_map(|w| w.to_le_bytes()).collect()))
        .collect();
    let recs: Vec<(u32, &[u8])> = bytes.iter().map(|(a, b)| (*a, b.as_slice())).collect();
    ips32(&recs)
}

/// Sixteen bundled mods patch one function, overlapping and changing its
/// control flow (a branch over a patched slot, a loop, a branch out of the
/// slots into the loop): the one lifted function, switched by the mods on,
/// prints for each sampled set of mods what the function lifted from the
/// image with that set applied (the plain lift a variant was) prints.
#[test]
fn sixteen_mods_patching_one_function_match_the_plain_lift() {
    let Some(p) = Project::with("mods-e2e-sixteen", tiny::dump_slots) else {
        return;
    };
    let Some(q) = Project::with("mods-e2e-sixteen-ref", tiny::dump_slots) else {
        return;
    };
    let mods = slot_mods();
    for (k, w) in mods.iter().enumerate() {
        let recs: Vec<&(u32, Vec<u32>)> = w.iter().collect();
        put(&p.dir.join(format!("mods/m{k}/{ID}.ips")), &slot_ips(&recs));
        let after: Vec<String> = (0..k).map(|j| format!("\"m{j}\"")).collect();
        p.add_game_toml(&format!(
            "\n[[mods.bundled]]\nname = \"m{k}\"\npatch = \"mods/m{k}\"\nafter = [{}]\n",
            after.join(", ")
        ));
    }
    ok(&p.build(&[]));
    let samples: &[&[usize]] = &[
        &[],
        &[13],
        &[14],
        &[15],
        &[11, 14],
        &[14, 15],
        &[0, 1, 12],
        &[5, 6, 13],
        &[1, 3, 5, 7, 9, 11, 13, 15],
        &[0, 2, 4, 6, 8, 10, 12, 14],
        &[2, 6, 11, 12, 14, 15],
        &[0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 14],
        &[0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15],
    ];
    let mut seen = std::collections::BTreeSet::new();
    for on in samples {
        let mut args = Vec::new();
        for k in *on {
            args.push("--relift-set".to_string());
            args.push(format!("mod.m{k}=true"));
        }
        let args: Vec<&str> = args.iter().map(String::as_str).collect();
        let got = p.run(&args);
        let recs: Vec<&(u32, Vec<u32>)> = on.iter().flat_map(|&k| mods[k].iter()).collect();
        let user = q.root.join(format!("set{}", seen.len()));
        put(
            &user.join(format!("exefs_patches/set/{ID}.ips")),
            &slot_ips(&recs),
        );
        if on.is_empty() {
            ok(&q.build(&[]));
        } else {
            ok(&q.build(&["--mods", user.to_str().expect("utf-8")]));
        }
        let want = q.run(&[]);
        assert_eq!(got, want, "mods on: {on:?}");
        seen.insert(want);
    }
    assert!(
        seen.len() >= 8,
        "the samples print too few distinct lines: {seen:?}"
    );
}

/// The cost of mods' alternatives in a hot loop ([`tiny::dump_bench`]),
/// every build lifting the function the same way, as a mod's: with one
/// mod that writes the slot's own bytes (no alternative), with one mod
/// patching a slot of the loop (off, then on), and with 13 mods patching
/// 13 slots (more switches than the emitter walks one combination at a
/// time, so the loop gets a preemption check on every path), all off and
/// one on; and one of 12 on, whose loop has no check. Prints the best of five
/// runs of each; run with `--ignored --nocapture`.
#[test]
#[ignore = "a measurement, not a check"]
fn alternatives_in_a_hot_loop_cost() {
    let time = |p: &Project, args: &[&str]| {
        let exe = p.root.join("cache/projects/tiny/build/host/tiny");
        (0..5)
            .map(|_| {
                let t = std::time::Instant::now();
                let out = relift_proc::command(&exe)
                    .args(args)
                    .current_dir(&p.dir)
                    .output()
                    .expect("runs");
                assert!(out.status.success());
                t.elapsed().as_secs_f64()
            })
            .fold(f64::MAX, f64::min)
    };
    let with = |name: &str, mods: usize| {
        let p = Project::with(name, tiny::dump_bench)?;
        for k in 0..mods.max(1) {
            let at = (tiny::SLOTS + 4 * k as u64) as u32;
            let word = if mods == 0 {
                tiny::NOP
            } else {
                tiny::add_x(10, 10, 1)
            };
            put(
                &p.dir.join(format!("mods/m{k}/{ID}.ips")),
                &ips32(&[(at, &word.to_le_bytes())]),
            );
            let after: Vec<String> = (0..k).map(|j| format!("\"m{j}\"")).collect();
            p.add_game_toml(&format!(
                "\n[[mods.bundled]]\nname = \"m{k}\"\npatch = \"mods/m{k}\"\nafter = [{}]\n",
                after.join(", ")
            ));
        }
        ok(&p.build(&[]));
        Some(p)
    };
    let (Some(plain), Some(one), Some(twelve), Some(many)) = (
        with("mods-bench-plain", 0),
        with("mods-bench-one", 1),
        with("mods-bench-twelve", 12),
        with("mods-bench-many", 13),
    ) else {
        return;
    };
    let p0 = time(&plain, &[]);
    let off1 = time(&one, &[]);
    let on1 = time(&one, &["--relift-set", "mod.m0=true"]);
    let on12 = time(&twelve, &["--relift-set", "mod.m11=true"]);
    let off13 = time(&many, &[]);
    let on13 = time(&many, &["--relift-set", "mod.m12=true"]);
    eprintln!(
        "bench (3 x 2^29 loop turns, best of 5): no alternative {p0:.3} s; 1 mod off {off1:.3} s ({:+.1}%), on {on1:.3} s; one of 12 on {on12:.3} s ({:+.1}%); 13 mods off {off13:.3} s ({:+.1}%), one of 13 on {on13:.3} s ({:+.1}%)",
        (off1 / p0 - 1.0) * 100.0,
        (on12 / p0 - 1.0) * 100.0,
        (off13 / p0 - 1.0) * 100.0,
        (on13 / p0 - 1.0) * 100.0
    );
}
