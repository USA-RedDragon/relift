//! Bundled hook mods on the Linux guest (A64): a hand-assembled static
//! program writes `hello\n` and exits with 7; a mod's hooks change the
//! length the `write` call sees and the exit status from a byte the hook
//! reads by module offset. Without the mod switched on the program runs as
//! stock. Skipped with a note when clang is not on `PATH`.

mod tiny;

use std::path::{Path, PathBuf};

use relift_objfile::synth::{Builder, SegmentSpec, SymbolSpec};

const BASE: u64 = 0x40_0000;

/// `write(1, "hello\n", 6); exit_group(7)`: the `svc` of the write at
/// main+0x10, the exit status set at main+0x18.
fn program() -> Vec<u8> {
    let code: [u32; 10] = [
        0xd280_0808,
        0xd280_0020,
        0x1000_7fc1,
        0xd280_00c2,
        0xd400_0001,
        0xd280_0ba8,
        0xd280_00e0,
        0xd400_0001,
        0x9100_a000, // add x0, x0, #40
        0xd65f_03c0, // ret
    ];
    let mut text: Vec<u8> = code.iter().flat_map(|w| w.to_le_bytes()).collect();
    text.extend_from_slice(&0xd503_201fu32.to_le_bytes());
    let size = text.len() as u64;
    let msg = b"hello\n".to_vec();
    Builder {
        entry: BASE,
        segments: vec![
            SegmentSpec {
                addr: BASE,
                data: text,
                mem_size: size,
                flags: 5,
            },
            SegmentSpec {
                addr: BASE + 0x1000,
                mem_size: msg.len() as u64,
                data: msg,
                flags: 4,
            },
        ],
        symbols: vec![SymbolSpec {
            name: "adjust_status".into(),
            value: BASE + 0x20,
            size: 8,
            kind: 2,
            bind: 1,
        }],
        ..Builder::default()
    }
    .build()
}

const SHORT: &str = "#include <relift/mod.h>\n\nRL_HOOK(main, 0x10, RL_REG(x2, uint64_t, len)) {\n    len = 3;\n}\n\nRL_HOOK(main, 0x1c, RL_REG(w0, uint32_t, status)) {\n    if (rl_u8(RL_ADDR(main, 0x1000)) == 'h')\n        status = (uint32_t)rl_call(RL_ADDR(main, 0x20), X[2]);\n}\n";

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
        std::fs::create_dir_all(&root).expect("scratch");
        let elf = root.join("hello");
        relift_cache::write_if_changed(&elf, &program()).expect("the program is writable");
        let dir = root.join("sample");
        std::fs::create_dir_all(&dir).expect("project dir");
        let cache = root.join("cache").display().to_string();
        let image = elf.display().to_string();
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
            &[("RELIFT_EMIT_COLD", "false"), ("RELIFT_TEST_SEED", "off")],
        )
    }

    fn assert_one_hook_input(&self) {
        let ninja = Path::new(&self.cache).join("projects/sample/build/host/build.ninja");
        let contents = std::fs::read_to_string(ninja).expect("program Ninja graph");
        let edges: Vec<_> = contents
            .lines()
            .filter_map(|l| l.strip_prefix("build ")?.split_once(": "))
            .collect();
        let objects: Vec<_> = edges
            .iter()
            .filter_map(|(output, step)| {
                let source = step.strip_prefix("cc ")?;
                source.ends_with("/c/mods/hooks_short.c").then_some(*output)
            })
            .collect();
        assert_eq!(objects.len(), 1, "hook is one program input: {objects:?}");
        let object = objects[0];
        assert!(
            object.contains("/obj/prog/"),
            "not a program object: {object}"
        );
        let linked = edges
            .iter()
            .filter_map(|(_, step)| step.strip_prefix("link "))
            .flat_map(str::split_ascii_whitespace)
            .filter(|&input| input == object)
            .count();
        assert_eq!(linked, 1, "hook object is linked exactly once");
    }

    fn run(&self, env: &[(&str, &str)]) -> (String, Option<i32>) {
        let exe = Path::new(&self.cache)
            .join("projects/sample/build/host")
            .join(format!("sample{}", std::env::consts::EXE_SUFFIX));
        let out = relift_proc::command(&exe)
            .env("RELIFT_REPORT_DIR", &self.root)
            .envs(env.iter().copied())
            .output()
            .expect("the program runs");
        (
            String::from_utf8_lossy(&out.stdout).into_owned(),
            out.status.code(),
        )
    }
}

#[test]
fn a_linux_program_runs_its_bundled_hooks_when_the_mod_is_on() {
    let Some(p) = Project::new("mods-e2e-linux") else {
        return;
    };
    p.add_mod("short", SHORT);
    let out = p.build();
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert_eq!(p.run(&[]), ("hello\n".to_string(), Some(7)));
    assert_eq!(
        p.run(&[("RELIFT_MOD_SHORT", "true")]),
        ("hel".to_string(), Some(43))
    );
    p.assert_one_hook_input();
    let edited = SHORT.replace("len = 3", "len = 4");
    assert_ne!(edited, SHORT);
    p.add_mod("short", &edited);
    let out = p.build();
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    p.assert_one_hook_input();
    assert_eq!(p.run(&[]), ("hello\n".to_string(), Some(7)));
    assert_eq!(
        p.run(&[("RELIFT_MOD_SHORT", "true")]),
        ("hell".into(), Some(44))
    );
    p.add_mod(
        "short",
        "#include <relift/mod.h>\nRL_HOOK(missing, 0x10) { }\n",
    );
    let out = p.build();
    let e = String::from_utf8_lossy(&out.stderr);
    assert!(!out.status.success(), "{e}");
    assert!(e.contains("RL_HOOK names module missing"), "{e}");
    p.add_mod(
        "short",
        "#include <relift/mod.h>\nRL_HOOK(main, 0x12) { }\n",
    );
    let out = p.build();
    let e = String::from_utf8_lossy(&out.stderr);
    assert!(!out.status.success(), "{e}");
    assert!(
        e.contains("mods.bundled short: mods/short.c:2: RL_HOOK at main+0x12 is not the start of an instruction"),
        "{e}"
    );
    p.add_mod(
        "short",
        "#include <relift/mod.h>\nRL_HOOK(main, 0x10, RL_REG(r0, int, a)) { }\n",
    );
    let e = String::from_utf8_lossy(&p.build().stderr).into_owned();
    assert!(e.contains("\"r0\" is not a register of A64"), "{e}");
    let _ = std::fs::remove_dir_all(&p.root);
}
