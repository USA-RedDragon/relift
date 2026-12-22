//! Bundled C translation units on a synthetic Game Boy cartridge.
mod tiny;

use relift::mods::bundled;
use relift_cache::write_if_changed;
use std::fs;

const MOD: &str = "\n[[mods.bundled]]\nname='short'\nsource='mods/main.c'\n";

#[test]
fn adjacent_headers_and_separate_helpers_rebuild() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("mods-sources");
    let dir = root.join("sample");
    fs::create_dir_all(&dir).unwrap();
    let mut rom = relift_gb_formats::synth::rom(&Default::default());
    // Load the hooked register into L, then jump to 0xc000 + L (unlifted RAM).
    rom[0x150..0x156].copy_from_slice(&[0x16, 0, 0x6a, 0x26, 0xc0, 0xe9]);
    relift_gb_formats::synth::fix_checksums(&mut rom);
    write_if_changed(&root.join("test.gb"), &rom).unwrap();
    let cache = root.join("cache");
    let run = |args: &[&str]| {
        let mut cli = vec!["--cache-dir", cache.to_str().unwrap(), "-j", "1"];
        cli.extend_from_slice(args);
        let out = tiny::relift_env(&dir, &cli, &[("RELIFT_TEST_SEED", "off")]);
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
    };
    run(&["import", "../test.gb"]);
    let manifest = dir.join("relift.toml");
    let text = fs::read_to_string(&manifest).unwrap() + MOD + "sources=['lib/main.c']\n";
    write_if_changed(&manifest, text.as_bytes()).unwrap();
    let game = text.parse().unwrap();
    let hash = || {
        bundled::read_for(&game, &dir, "", &relift::mods::cpus::SM83)
            .unwrap()
            .remove(0)
            .hash
    };
    fs::create_dir_all(dir.join("mods")).unwrap();
    fs::create_dir_all(dir.join("lib")).unwrap();
    let put = |name: &str, text: &str| write_if_changed(&dir.join(name), text.as_bytes()).unwrap();
    put(
        "mods/main.c",
        "#include \"local.h\"\nRL_HOOK(rom, 0x152, RL_REG(d, uint8_t, result)) { result = value() + OFFSET; }\n",
    );
    put("mods/local.h", "int value(void);\n#define OFFSET 1\n");
    put(
        "lib/main.c",
        "#include \"local.h\"\nint value(void) { return SIZE; }\n",
    );
    put("lib/local.h", "#include \"size.h\"\n");
    put("lib/size.h", "#define SIZE 4\n");
    let check = |expected: &str| {
        run(&["build"]);
        let reports = root.join(format!("reports-{expected}"));
        let out = relift_proc::command(
            cache
                .join("projects/sample/build/host")
                .join(format!("sample{}", std::env::consts::EXE_SUFFIX)),
        )
        .current_dir(&dir)
        .args([
            "--headless",
            "--no-save",
            "--no-audio",
            "--frames",
            "2",
            "--relift-set",
            "mod.short=true",
        ])
        .env("RELIFT_REPORT_DIR", &reports)
        .output()
        .unwrap();
        let report = fs::read_dir(reports)
            .unwrap_or_else(|e| panic!("{e}: {}", String::from_utf8_lossy(&out.stderr)))
            .next()
            .unwrap()
            .unwrap();
        let text = fs::read_to_string(report.path()).unwrap();
        assert!(
            text.lines()
                .any(|l| l.strip_prefix("target: ") == Some(expected)),
            "{text}"
        );
    };
    check("0xc005");
    let first = hash();
    put("lib/size.h", "#define SIZE 2\n");
    assert_ne!(hash(), first);
    check("0xc003");
    let second = hash();
    put("lib/main.c", "int value(void) { return 1; }\n");
    assert_ne!(hash(), second);
    check("0xc002");
    fs::remove_dir_all(root).unwrap();
}

#[test]
fn sources_must_be_distinct_project_files() {
    let root = tiny::scratch("mods-sources-paths");
    let dir = root.join("project");
    fs::create_dir_all(dir.join("mods")).unwrap();
    write_if_changed(&dir.join("mods/main.c"), b"RL_HOOK(main, 0x34) {}\n").unwrap();
    write_if_changed(&dir.join("other.c"), b"int other;\n").unwrap();
    write_if_changed(&root.join("outside.c"), b"int outside;\n").unwrap();
    let refused = |paths: &str| {
        let manifest = format!("{MOD}sources=[{paths}]").parse().unwrap();
        let error = bundled::read(&manifest, &dir, "").expect_err(paths);
        assert!(error.to_string().contains("mods.bundled short"), "{error}");
    };
    refused("'mods/./main.c'");
    refused("'other.c', './other.c'");
    refused("'../outside.c'");
    refused(&format!("'{}'", dir.join("other.c").display()));
    #[cfg(unix)]
    {
        std::os::unix::fs::symlink(root.join("outside.c"), dir.join("link.c")).unwrap();
        refused("'link.c'");
    }
    write_if_changed(
        &dir.join("mods/main.c"),
        b"#include \"../../outside.c\"\nRL_HOOK(main, 0x34) {}\n",
    )
    .unwrap();
    refused("");
    fs::remove_dir_all(root).unwrap();
}

#[cfg(target_os = "linux")]
#[test]
fn bundled_hook_build_is_independent_of_project_location() {
    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return;
    };
    let root = tiny::scratch("mods-relocation");
    let runtime = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime");
    let game = format!("{MOD}sources=['mods/helper.c']\n").parse().unwrap();
    let build = |name: &str| {
        let project = root.join(name);
        let generated = project.join("build");
        fs::create_dir_all(project.join("mods")).unwrap();
        write_if_changed(
            &project.join("mods/main.c"),
            b"const char *mod_file(void) { return __FILE__; }\nRL_HOOK(rom, 0x154) {}\n",
        )
        .unwrap();
        write_if_changed(
            &project.join("mods/helper.c"),
            b"#include <stdio.h>\nconst char *mod_file(void);\nbool rl_mod_on(uint32_t i) { return i == 0; }\nint main(void) { puts(mod_file()); puts(__FILE__); return 0; }\n",
        )
        .unwrap();
        let mods = relift::mods::guest::GuestMods::read(
            &game,
            &project,
            relift::mods::cpus::SM83,
            &["rom"],
        )
        .unwrap();
        let units = mods
            .write_units(&generated, &[("rom".into(), 0)], false)
            .unwrap();
        assert_eq!(units.len(), 2);
        std::os::unix::fs::symlink(&runtime, generated.join("runtime")).unwrap();
        let compile = |args: &[&str]| {
            let out = relift_proc::command(&cc)
                .current_dir(&generated)
                .args(args)
                .output()
                .unwrap();
            assert!(
                out.status.success(),
                "{}",
                String::from_utf8_lossy(&out.stderr)
            );
        };
        for unit in &units {
            compile(&[
                "-std=c11",
                "-O2",
                "-g",
                "-fdebug-compilation-dir=.",
                "-Iruntime/core/include",
                "-Iruntime/cpus/sm83/include",
                "-c",
                unit.file_name().unwrap().to_str().unwrap(),
            ]);
        }
        compile(&["hooks_short.o", "mod_helper_1_short.o", "-o", "sample"]);
        ["hooks_short.o", "mod_helper_1_short.o", "sample"]
            .map(|file| fs::read(generated.join(file)).unwrap())
    };
    let a = build("short");
    let b = build("a much longer project path");
    let path = root.canonicalize().unwrap();
    let path = path.as_os_str().as_encoded_bytes();
    let has = |bytes: &[u8], pattern: &[u8]| bytes.windows(pattern.len()).any(|w| w == pattern);
    let mut failures = Vec::new();
    for (i, name) in ["hook object", "helper object", "linked ELF"]
        .into_iter()
        .enumerate()
    {
        if a[i] != b[i] {
            failures.push(format!(
                "{name} differs across roots ({} and {} bytes)",
                a[i].len(),
                b[i].len()
            ));
        }
        if has(&a[i], path) || has(&b[i], path) {
            failures.push(format!("{name} contains an absolute project path"));
        }
    }
    assert!(failures.is_empty(), "{}", failures.join("\n"));
    for name in [b"mods/main.c\0".as_slice(), b"mods/helper.c\0"] {
        assert!(has(&a[2], name));
    }
    fs::remove_dir_all(root).unwrap();
}
