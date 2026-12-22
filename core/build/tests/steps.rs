//! `build_with` reports real step counts from Ninja and from the direct
//! compiler path, and keeps the end of a failing tool's output. Skipped with
//! a note when Zig (or Ninja) is not on `PATH`.

use std::path::{Path, PathBuf};

use relift_build::{Compile, Event, Plan, build_with, find_tool};

fn scratch(name: &str) -> PathBuf {
    let d = Path::new(env!("CARGO_TARGET_TMPDIR")).join(name);
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).expect("the scratch dir is creatable");
    d
}

fn zig_cc(zig: &Path) -> Vec<String> {
    vec![relift_build::compiler_path(zig).unwrap(), "cc".into()]
}

fn plan(dir: &Path, cc: Vec<String>, bodies: &[&str]) -> Plan {
    let mut compiles = Vec::new();
    for (i, body) in bodies.iter().enumerate() {
        let src = dir.join(format!("f{i}.c"));
        relift_cache::write_if_changed(&src, body.as_bytes()).expect("the source writes");
        compiles.push(Compile {
            src,
            obj: dir.join("obj").join(format!("f{i}.o")),
            flags: vec!["-O0".into()],
            pool: None,
            stage: 0,
        });
    }
    Plan {
        cc,
        asm: None,
        compiles,
        output: dir.join("program"),
        link_flags: Vec::new(),
        link_inputs: Vec::new(),
        pools: Vec::new(),
        root: None,
    }
}

const MAIN: &str = "int main(void) { return 0; }\n";
const FN: &str = "int helper(void) { return 1; }\n";

fn steps(plan: &Plan, dir: &Path, ninja: Option<&Path>) -> (Vec<(usize, usize)>, usize) {
    let mut seen = Vec::new();
    let mut ticks = 0;
    build_with(plan, dir, ninja, 2, &mut |e| match e {
        Event::Step { done, total, .. } => seen.push((done, total)),
        Event::Tick => ticks += 1,
    })
    .expect("the build succeeds");
    (seen, ticks)
}

#[cfg(unix)]
#[test]
fn ninja_executes_compilers_whose_paths_contain_dollars_or_line_breaks() {
    let (Some(zig), Some(ninja)) = (find_tool("zig"), find_tool("ninja")) else {
        relift_build::skip_test("no zig or ninja on PATH");
        return;
    };
    for (case, name) in [("dollar", "zig $sdk"), ("lines", "zig $'\r\n\n")] {
        let dir = scratch(&format!("steps-ninja-{case}"));
        let compiler = dir.join(name);
        use std::os::unix::fs::PermissionsExt;

        let zig = std::path::absolute(&zig).unwrap();
        let zig = relift_build::compiler_path(&zig).unwrap();
        let script = format!(
            "#!/bin/sh\nexec '{}' cc \"$@\"\n",
            zig.replace('\'', "'\\''")
        );
        relift_cache::write_if_changed(&compiler, script.as_bytes()).unwrap();
        std::fs::set_permissions(&compiler, std::fs::Permissions::from_mode(0o755)).unwrap();
        let mut p = plan(
            &dir,
            vec![relift_build::compiler_path(&compiler).unwrap()],
            &[MAIN],
        );
        p.cc.push("-DVALUE=$literal".into());
        relift_build::build(&p, &dir, Some(&ninja), 2).unwrap();
        assert!(p.output.is_file());

        let output = dir.join("graph-program");
        let graph = relift_build::Graph {
            cc: p.cc,
            links: vec![relift_build::Link {
                output: output.clone(),
                inputs: vec![p.compiles[0].obj.clone()],
                flags: vec![],
            }],
            compiles: p.compiles,
            pools: vec![],
        };
        relift_build::build_graph(&graph, &dir, Some(&ninja), 2, &mut |_| {}).unwrap();
        assert!(output.is_file());
    }
}

#[test]
fn ninja_counts_are_ninjas_own() {
    let (Some(zig), Some(ninja)) = (find_tool("zig"), find_tool("ninja")) else {
        relift_build::skip_test("no zig or ninja on PATH");
        return;
    };
    let dir = scratch("steps-ninja");
    let p = plan(
        &dir,
        zig_cc(&zig),
        &[MAIN, FN, FN.replace("helper", "other").as_str()],
    );
    let (seen, _) = steps(&p, &dir, Some(&ninja));
    assert_eq!(seen.last(), Some(&(4, 4)), "{seen:?}");
    assert_eq!(seen.len(), 4);
    assert!(seen.iter().all(|(_, t)| *t == 4));
    let (again, _) = steps(&p, &dir, Some(&ninja));
    assert!(
        again.is_empty(),
        "an up to date build has no steps: {again:?}"
    );
}

#[test]
fn the_direct_path_counts_compiled_objects_and_the_link() {
    let Some(zig) = find_tool("zig") else {
        relift_build::skip_test("no zig on PATH");
        return;
    };
    let dir = scratch("steps-direct");
    let p = plan(&dir, zig_cc(&zig), &[MAIN, FN]);
    let (seen, _) = steps(&p, &dir, None);
    assert_eq!(seen, [(1, 3), (2, 3), (3, 3)]);
    let (again, _) = steps(&p, &dir, None);
    assert!(again.is_empty(), "{again:?}");
}

#[test]
fn a_failing_compile_keeps_the_compiler_output() {
    let Some(zig) = find_tool("zig") else {
        relift_build::skip_test("no zig on PATH");
        return;
    };
    for use_ninja in [false, true] {
        let ninja = if use_ninja { find_tool("ninja") } else { None };
        if use_ninja && ninja.is_none() {
            continue;
        }
        let dir = scratch(if use_ninja {
            "fail-ninja"
        } else {
            "fail-direct"
        });
        let p = plan(
            &dir,
            zig_cc(&zig),
            &[MAIN, "int broken(void) { return nope; }\n"],
        );
        let err = build_with(&p, &dir, ninja.as_deref(), 1, &mut |_| {})
            .expect_err("the build fails")
            .to_string();
        assert!(err.contains("nope"), "{err}");
    }
}

/// A link whose object list is longer than one command-line argument may be
/// (Linux: 128 KiB; Ninja runs each command as one `sh -c` string) links
/// through both paths: the objects go in a response file. Unity's Mono, 3524
/// objects, once made a 419 KB link line that the kernel refused to spawn.
#[test]
fn a_link_longer_than_one_argument_reads_a_response_file() {
    let Some(zig) = find_tool("zig") else {
        relift_build::skip_test("no zig on PATH");
        return;
    };
    for use_ninja in [false, true] {
        let ninja = if use_ninja { find_tool("ninja") } else { None };
        if use_ninja && ninja.is_none() {
            continue;
        }
        let dir = scratch(if use_ninja {
            "long-ninja"
        } else {
            "long-direct"
        });
        // Object paths near 900 bytes, the most every host's PATH_MAX (macOS: 1024) lets a file name be under this
        // scratch folder, and as many objects as put the list over 128 KiB: the component length follows the length
        // of the folder's own path, so a long CI work folder does not push a path past the limit.
        let mut deep = dir.join("obj");
        let room = 900usize.saturating_sub(deep.as_os_str().len() + 16);
        let part = (room / 4).saturating_sub(2).max(8);
        for k in 0..4 {
            deep = deep.join(format!("{k}{}", "d".repeat(part)));
        }
        let each = deep.as_os_str().len() + 16;
        let count = 128 * 1024 / each + 20;
        let mut bodies = vec![MAIN.to_string()];
        bodies.extend((0..count).map(|i| format!("int f{i}(void) {{ return {i}; }}\n")));
        let refs: Vec<&str> = bodies.iter().map(String::as_str).collect();
        let mut p = plan(&dir, zig_cc(&zig), &refs);
        for c in &mut p.compiles {
            let name = c.obj.file_name().expect("an object has a name").to_owned();
            c.obj = deep.join(name);
        }
        let line: usize = p.compiles.iter().map(|c| c.obj.as_os_str().len() + 1).sum();
        assert!(
            line > 128 * 1024,
            "the object list is {line} bytes, under one argument's limit"
        );
        build_with(&p, &dir, ninja.as_deref(), 8, &mut |_| {})
            .unwrap_or_else(|e| panic!("the long link (ninja: {use_ninja}) fails: {e}"));
        assert!(p.output.exists());
    }
}
