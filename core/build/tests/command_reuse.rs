use std::path::{Path, PathBuf};

use relift_build::{Compile, Event, Graph, Link, Plan, build_graph, build_with, graph_steps};

struct BuildDir(PathBuf);

impl Drop for BuildDir {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn nasm_tracks_backdated_includes() {
    let (Some(cc), Some(asm), Some(ninja)) = (
        relift_build::find_tool("clang"),
        relift_build::find_tool("nasm"),
        relift_build::find_tool("ninja"),
    ) else {
        relift_build::skip_test("need clang, nasm and ninja");
        return;
    };
    for driver in [None, Some(ninja.as_path())] {
        let dir = BuildDir(Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!(
            "nasm-{}-{}",
            std::process::id(),
            driver.is_some()
        )));
        std::fs::create_dir_all(&dir.0).unwrap();
        let src = dir.0.join("main.asm");
        let inc = dir.0.join("value.inc");
        relift_cache::write_if_changed(&src, b"%include \"value.inc\"\nsection .text\nglobal main\nmain: mov eax, value\nret\nsection .note.GNU-stack noalloc noexec nowrite progbits\n").unwrap();
        let plan = Plan {
            cc: vec![cc.display().to_string()],
            asm: Some(vec![asm.display().to_string()]),
            compiles: vec![Compile {
                src,
                obj: dir.0.join("main.o"),
                flags: vec!["-felf64".into(), format!("-I{}/", dir.0.display())],
                stage: 0,
                pool: None,
            }],
            output: dir.0.join("program"),
            link_flags: vec![],
            link_inputs: vec![],
            pools: vec![],
            root: None,
        };
        for n in [3, 7] {
            relift_cache::write_if_changed(&inc, format!("%define value {n}\n").as_bytes())
                .unwrap();
            relift_cache::lock_file(&inc)
                .unwrap()
                .set_modified(std::time::UNIX_EPOCH + std::time::Duration::from_secs(1234567890))
                .unwrap();
            for expected in [2, 0] {
                let mut count = 0;
                build_with(&plan, &dir.0, driver, 1, &mut |event| {
                    if matches!(event, Event::Step { .. }) {
                        count += 1;
                    }
                })
                .unwrap();
                assert_eq!(count, expected, "NASM step count");
                assert_eq!(
                    relift_proc::command(&plan.output).status().unwrap().code(),
                    Some(n)
                );
            }
        }
    }
}

fn check_direct_reuse(use_graph: bool, switch_builder: bool) {
    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return;
    };
    let dir = BuildDir(Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!(
        "command-reuse-{}-{use_graph}-{switch_builder}",
        std::process::id()
    )));
    std::fs::create_dir_all(&dir.0).unwrap();
    let compile = |name: &str, text: &str, flags| {
        let src = dir.0.join(format!("{name}.c"));
        relift_cache::write_if_changed(&src, text.as_bytes()).unwrap();
        Compile {
            src,
            obj: dir.0.join(format!("{name}.o")),
            flags,
            stage: 0,
            pool: None,
        }
    };
    let mut plan = Plan {
        cc: vec![cc.to_str().unwrap().into()],
        asm: None,
        compiles: vec![
            compile(
                "main",
                "int main(void) { return WHICH; }\n",
                vec!["-DWHICH=3".into()],
            ),
            compile("unused", "int unused(void) { return 0; }\n", vec![]),
        ],
        output: dir
            .0
            .join(format!("program{}", std::env::consts::EXE_SUFFIX)),
        link_flags: vec![],
        link_inputs: vec![],
        pools: vec![],
        root: None,
    };
    let run = |plan: &Plan, ninja: Option<&Path>| {
        let mut steps = Vec::new();
        let mut on = |event: Event<'_>| {
            if let Event::Step { what, .. } = event {
                steps.push(what.starts_with("cc "));
            }
        };
        let predicted = if use_graph {
            let graph = Graph {
                cc: plan.cc.clone(),
                compiles: plan.compiles.clone(),
                links: vec![Link {
                    output: plan.output.clone(),
                    inputs: plan.compiles.iter().map(|c| c.obj.clone()).collect(),
                    flags: plan.link_flags.clone(),
                }],
                pools: vec![],
            };
            let predicted = graph_steps(&graph, &dir.0, ninja).unwrap().len();
            build_graph(&graph, &dir.0, ninja, 1, &mut on).unwrap();
            predicted
        } else {
            build_with(plan, &dir.0, ninja, 1, &mut on).unwrap();
            steps.len()
        };
        let compiled = steps.iter().filter(|&&is_compile| is_compile).count();
        assert_eq!(predicted, steps.len(), "dry run disagrees with real build");
        let result = relift_proc::command(&plan.output).status().unwrap().code();
        (compiled, steps.len() - compiled, result)
    };
    if switch_builder {
        let Some(ninja) = relift_build::find_tool("ninja") else {
            relift_build::skip_test("no ninja on PATH");
            return;
        };
        let ninja = Some(ninja.as_path());
        let mut direct = plan.clone();
        direct.compiles[0].flags[0] = "-DWHICH=5".into();
        assert_eq!(run(&plan, ninja), (2, 1, Some(3)));
        assert_eq!(run(&direct, None).2, Some(5));
        assert_eq!(
            run(&plan, ninja).2,
            Some(3),
            "Ninja must not reuse direct outputs"
        );
        assert_eq!(
            run(&direct, None).2,
            Some(5),
            "direct must not reuse Ninja outputs"
        );
        return;
    }
    let mut actual = Vec::new();
    let mut run = |case, plan: &Plan| {
        let (compiled, linked, result) = run(plan, None);
        actual.push((case, compiled, linked, result));
    };
    run("initial", &plan);
    run("unchanged", &plan);
    plan.compiles[0].flags[0] = "-DWHICH=5".into();
    run("compile flags", &plan);
    let cpu = match std::env::consts::ARCH {
        "x86_64" => "-march=x86-64-v2",
        "aarch64" => "-mcpu=generic",
        _ => "-O1",
    };
    plan.compiles[0].flags.push(cpu.into());
    run("CPU flag", &plan);
    plan.cc[0] = cc
        .parent()
        .unwrap()
        .join(".")
        .join(cc.file_name().unwrap())
        .into_os_string()
        .into_string()
        .unwrap();
    run("compiler program", &plan);
    plan.link_flags.push("-g".into());
    run("link flags", &plan);
    plan.compiles.pop();
    run("removed link input", &plan);
    run("unchanged after changes", &plan);
    relift_cache::write_if_changed(&plan.compiles[0].obj, b"not an object").unwrap();
    run("replaced output", &plan);
    run("unchanged after repair", &plan);
    assert_eq!(
        actual,
        [
            ("initial", 2, 1, Some(3)),
            ("unchanged", 0, 0, Some(3)),
            ("compile flags", 1, 1, Some(5)),
            ("CPU flag", 1, 1, Some(5)),
            ("compiler program", 2, 1, Some(5)),
            ("link flags", 0, 1, Some(5)),
            ("removed link input", 0, 1, Some(5)),
            ("unchanged after changes", 0, 0, Some(5)),
            ("replaced output", 1, 1, Some(5)),
            ("unchanged after repair", 0, 0, Some(5)),
        ]
    );
}

fn check_headers(use_graph: bool, use_ninja: bool) {
    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return;
    };
    let ninja = relift_build::find_tool("ninja");
    if use_ninja && ninja.is_none() {
        relift_build::skip_test("no ninja on PATH");
        return;
    }
    let ninja = ninja.as_deref().filter(|_| use_ninja);
    let dir = BuildDir(Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!(
        "headers {}-{use_graph}-{use_ninja}",
        std::process::id()
    )));
    std::fs::create_dir_all(&dir.0).unwrap();
    let header = dir.0.join("abi #1$.h");
    relift_cache::write_if_changed(&header, b"#define ABI 20\n").unwrap();
    relift_cache::write_if_changed(&dir.0.join("public.h"), b"#include \"abi #1$.h\"\n").unwrap();
    let compile = |name: &str, text: &str| {
        let src = dir.0.join(format!("{name}.c"));
        relift_cache::write_if_changed(&src, text.as_bytes()).unwrap();
        Compile {
            src,
            obj: dir.0.join(format!("{name}.o")),
            flags: vec![],
            stage: 0,
            pool: None,
        }
    };
    let plan = Plan {
        cc: vec![cc.to_str().unwrap().into()],
        asm: None,
        compiles: vec![
            compile(
                "main",
                "#include \"public.h\"\nint main(void) { return ABI; }\n",
            ),
            compile("other", "int other(void) { return 0; }\n"),
        ],
        output: dir
            .0
            .join(format!("program{}", std::env::consts::EXE_SUFFIX)),
        link_flags: vec![],
        link_inputs: vec![],
        pools: vec![],
        root: None,
    };
    let graph = Graph {
        cc: plan.cc.clone(),
        compiles: plan.compiles.clone(),
        links: vec![Link {
            output: plan.output.clone(),
            inputs: plan.compiles.iter().map(|c| c.obj.clone()).collect(),
            flags: vec![],
        }],
        pools: vec![],
    };
    let check = |case: &str, expected: &[String], abi| {
        let mut actual = Vec::new();
        let mut on = |event: Event<'_>| {
            if let Event::Step { what, .. } = event {
                actual.push(what.to_owned());
            }
        };
        if use_graph {
            let dry = graph_steps(&graph, &dir.0, ninja).unwrap();
            build_graph(&graph, &dir.0, ninja, 1, &mut on).unwrap();
            let mut dry = dry;
            dry.sort();
            let mut ran = actual.clone();
            ran.sort();
            assert_eq!(dry, ran, "{case}");
        } else {
            build_with(&plan, &dir.0, ninja, 1, &mut on).unwrap();
        }
        let result = relift_proc::command(&plan.output).status().unwrap().code();
        assert_eq!(result, Some(abi), "{case}");
        if use_ninja {
            for step in &mut actual {
                step.retain(|c| !matches!(c, '\'' | '"'));
            }
            actual.sort();
            let mut sorted = expected.to_owned();
            sorted.sort();
            assert_eq!(actual, sorted, "{case}");
        } else {
            assert_eq!(actual, expected, "{case}");
        }
    };
    let main = format!("cc {}", plan.compiles[0].src.display());
    let other = format!("cc {}", plan.compiles[1].src.display());
    let link = format!("link {}", plan.output.display());
    check("cold", &[main.clone(), other, link.clone()], 20);
    check("warm", &[], 20);
    relift_cache::write_if_changed(&header, b"#define ABI 21\n").unwrap();
    let changed = |case: &str, abi| {
        check(case, &[main.clone(), link.clone()], abi);
        check(case, &[], abi);
    };
    let rebuild = |case| changed(case, 21);
    rebuild("edited transitive header");
    let restore = |path: &Path, bytes: &[u8], seconds| {
        relift_cache::write_if_changed(path, bytes).unwrap();
        relift_cache::lock_file(path)
            .unwrap()
            .set_modified(std::time::UNIX_EPOCH + std::time::Duration::from_secs(seconds))
            .unwrap();
    };
    let src = &plan.compiles[0].src;
    restore(
        src,
        b"#include \"public.h\"\nint main(void) { return ABI+1; }\n",
        1234567890,
    );
    changed("backdated source", 22);
    restore(
        src,
        b"#include \"public.h\"\nint main(void) { return ABI+2; }\n",
        1234567890,
    );
    changed("same size and date source", 23);
    restore(&header, b"#define ABI 22\n", 1234567890);
    changed("backdated transitive header", 24);
    restore(&header, b"#define ABI 19\n", 1234567890);
    changed("same size and date transitive header", 21);
    let dep = dir.0.join("main.o.d");
    std::fs::remove_file(&dep).unwrap();
    rebuild("missing depfile");
    relift_cache::write_if_changed(&dep, b"garbage\n").unwrap();
    rebuild("malformed depfile");
    // Keep the actual escaped source name but omit all the headers.
    let deps = std::fs::read_to_string(&dep).unwrap();
    let (prefix, _) = deps.split_once("main.c").unwrap();
    relift_cache::write_if_changed(&dep, format!("{prefix}main.c\n").as_bytes()).unwrap();
    rebuild("valid but truncated depfile");
}

#[test]
fn ninja_plan_tracks_headers() {
    check_headers(false, true);
}

#[test]
fn ninja_graph_tracks_headers() {
    check_headers(true, true);
}

#[test]
fn direct_plan_tracks_headers() {
    check_headers(false, false);
}

#[test]
fn direct_graph_tracks_headers() {
    check_headers(true, false);
}

#[test]
fn direct_plan_tracks_compile_and_link_commands() {
    check_direct_reuse(false, false);
}

#[test]
fn direct_graph_tracks_compile_and_link_commands() {
    check_direct_reuse(true, false);
}

#[test]
fn switching_builders_keeps_commands_correct() {
    check_direct_reuse(false, true);
    check_direct_reuse(true, true);
}

#[cfg(not(windows))]
#[test]
fn replacing_a_linked_archive_relinks_without_recompiling() {
    let (Some(cc), Some(ar), Some(ninja)) = (
        relift_build::find_tool("clang"),
        relift_build::find_tool("ar"),
        relift_build::find_tool("ninja"),
    ) else {
        relift_build::skip_test("need clang, ar and ninja");
        return;
    };
    for ninja in [None, Some(ninja.as_path())] {
        let dir = BuildDir(Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!(
            "archive-relink-{}-{}",
            std::process::id(),
            ninja.is_some()
        )));
        std::fs::create_dir_all(&dir.0).unwrap();
        let archive = dir.0.join("libengine.a");
        let leaf = dir.0.join("leaf.c");
        let obj = dir.0.join("leaf.o");
        let replace_archive = |value| {
            relift_cache::write_if_changed(
                &leaf,
                format!("int engine(void) {{ return {value}; }}\n").as_bytes(),
            )
            .unwrap();
            assert!(
                relift_proc::command(&cc)
                    .arg("-c")
                    .arg(&leaf)
                    .arg("-o")
                    .arg(&obj)
                    .status()
                    .unwrap()
                    .success()
            );
            assert!(
                relift_proc::command(&ar)
                    .arg("rcs")
                    .arg(&archive)
                    .arg(&obj)
                    .status()
                    .unwrap()
                    .success()
            );
        };
        let main = dir.0.join("main.c");
        relift_cache::write_if_changed(
            &main,
            b"int engine(void); int main(void) { return engine(); }\n",
        )
        .unwrap();
        let plan = Plan {
            cc: vec![cc.to_str().unwrap().into()],
            asm: None,
            compiles: vec![Compile {
                src: main,
                obj: dir.0.join("main.o"),
                flags: vec![],
                stage: 0,
                pool: None,
            }],
            output: dir.0.join("program"),
            link_flags: vec![archive.display().to_string()],
            link_inputs: vec![archive.clone()],
            pools: vec![],
            root: None,
        };
        let run = || {
            relift_build::build(&plan, &dir.0, ninja, 1).unwrap();
            relift_proc::command(&plan.output).status().unwrap().code()
        };
        replace_archive(7);
        assert_eq!(run(), Some(7));
        let main_time = std::fs::metadata(&plan.compiles[0].obj)
            .unwrap()
            .modified()
            .unwrap();
        replace_archive(9);
        relift_cache::lock_file(&archive)
            .unwrap()
            .set_modified(std::time::UNIX_EPOCH + std::time::Duration::from_secs(1234567890))
            .unwrap();
        assert_eq!(run(), Some(9), "stale link with ninja={}", ninja.is_some());
        assert_eq!(
            std::fs::metadata(&plan.compiles[0].obj)
                .unwrap()
                .modified()
                .unwrap(),
            main_time
        );
    }
}

#[test]
fn zig_archive_links_coff_without_a_shell_and_removes_old_members() {
    let (Some(zig), Some(ninja)) = (
        relift_build::find_tool("zig"),
        relift_build::find_tool("ninja"),
    ) else {
        relift_build::skip_test("need zig and ninja");
        return;
    };
    for ninja in [None, Some(ninja.as_path())] {
        let dir = BuildDir(Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!(
            "archive-coff-{}-{}",
            std::process::id(),
            ninja.is_some()
        )));
        std::fs::create_dir_all(&dir.0).unwrap();
        let compile = |name: &str| {
            let src = dir.0.join(format!("{name}.c"));
            relift_cache::write_if_changed(
                &src,
                format!("__declspec(dllexport) int {name}(void) {{ return 3; }}\n").as_bytes(),
            )
            .unwrap();
            Compile {
                src,
                obj: dir.0.join(format!("{name}.o")),
                flags: vec![],
                stage: 0,
                pool: None,
            }
        };
        let mut plan = Plan {
            cc: vec![
                zig.display().to_string(),
                "cc".into(),
                "-target".into(),
                "x86_64-windows-gnu".into(),
            ],
            asm: None,
            compiles: vec![compile("retain_this_symbol"), compile("remove_this_symbol")],
            output: dir.0.join("fixture.dll"),
            link_flags: vec![
                "-shared".into(),
                "-nostdlib".into(),
                "-Wl,--no-entry".into(),
            ],
            link_inputs: vec![],
            pools: vec![],
            root: Some(dir.0.clone()),
        };
        let build = |plan: &Plan| {
            let objects = plan.compiles.iter().map(|c| c.obj.clone()).collect();
            let options = relift_build::BuildOptions {
                env: &[],
                archived: Some(&objects),
            };
            relift_build::build_with_env(plan, &dir.0, ninja, 1, options, &mut |_| {}).unwrap();
            let bytes = std::fs::read(&plan.output).unwrap();
            assert!(bytes.starts_with(b"MZ"));
            assert!(bytes.windows(18).any(|w| w == b"retain_this_symbol"));
            bytes.windows(18).any(|w| w == b"remove_this_symbol")
        };
        assert!(build(&plan));
        let archive = dir.0.join("librelift_rt.a");
        let modified = std::fs::metadata(&archive).unwrap().modified().unwrap();
        assert!(build(&plan));
        assert_eq!(
            std::fs::metadata(&archive).unwrap().modified().unwrap(),
            modified
        );
        if ninja.is_some() {
            let recipe = std::fs::read_to_string(dir.0.join("build.ninja")).unwrap();
            assert!(recipe.contains("build archive_inputs: phony"));
            assert!(recipe.contains("--whole-archive"));
            assert!(
                !recipe.contains(" ar ") && !recipe.contains(" rm ") && !recipe.contains("cmd /")
            );
        }
        plan.compiles.pop();
        assert!(!build(&plan));
    }
}

// COFF linkers do not support the relocatable link used for the intermediate.
#[cfg(not(windows))]
fn chained_graph(dir: &Path, cc: &Path) -> Graph {
    let compile = |name: &str, source: &str, flags| {
        let src = dir.join(format!("{name}.c"));
        relift_cache::write_if_changed(&src, source.as_bytes()).unwrap();
        Compile {
            src,
            obj: dir.join(format!("{name}.o")),
            flags,
            pool: None,
            stage: 0,
        }
    };
    let leaf = compile(
        "leaf",
        "int leaf(void) { return WHICH; }\n",
        vec!["-DWHICH=3".into()],
    );
    let main = compile(
        "main",
        "int leaf(void); int main(void) { return leaf(); }\n",
        vec![],
    );
    let combined = dir.join("combined.o");
    Graph {
        cc: vec![cc.to_str().unwrap().into()],
        links: vec![
            Link {
                inputs: vec![leaf.obj.clone()],
                output: combined.clone(),
                flags: vec!["-r".into(), "-nostdlib".into()],
            },
            Link {
                inputs: vec![main.obj.clone(), combined],
                output: dir.join("program"),
                flags: vec![],
            },
        ],
        compiles: vec![leaf, main],
        pools: vec![],
    }
}

#[cfg(not(windows))]
fn run_chain(graph: &Graph, dir: &Path) -> (Vec<String>, Option<i32>) {
    let predicted = graph_steps(graph, dir, None).unwrap();
    let mut actual = Vec::new();
    build_graph(graph, dir, None, 1, &mut |event| {
        if let Event::Step { what, .. } = event {
            actual.push(what.to_owned());
        }
    })
    .unwrap();
    assert_eq!(predicted, actual, "dry run and real steps disagree");
    let exit = relift_proc::command(dir.join("program"))
        .status()
        .unwrap()
        .code();
    (actual, exit)
}

#[cfg(not(windows))]
#[test]
fn direct_graph_propagates_dirty_links_to_consumers() {
    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return;
    };
    let mut actual = Vec::new();
    let mut expected = Vec::new();
    for reverse in [false, true] {
        for link_only in [false, true] {
            let dir = BuildDir(Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!(
                "chain-{}-{reverse}-{link_only}",
                std::process::id()
            )));
            std::fs::create_dir_all(&dir.0).unwrap();
            let mut graph = chained_graph(&dir.0, &cc);
            assert_eq!(run_chain(&graph, &dir.0).1, Some(3));
            assert_eq!(run_chain(&graph, &dir.0), (vec![], Some(3)));
            let mut steps = Vec::new();
            let exit = if link_only {
                graph.links[0].flags.push("-g".into());
                Some(3)
            } else {
                graph.compiles[0].flags[0] = "-DWHICH=5".into();
                steps.push(format!("cc {}", graph.compiles[0].src.display()));
                Some(5)
            };
            steps.extend(
                graph
                    .links
                    .iter()
                    .map(|l| format!("link {}", l.output.display())),
            );
            if reverse {
                graph.links.reverse();
            }
            actual.push((reverse, link_only, run_chain(&graph, &dir.0)));
            expected.push((reverse, link_only, (steps, exit)));
        }
    }
    assert_eq!(actual, expected);
}

#[cfg(not(windows))]
#[test]
fn direct_graph_can_build_a_consumer_declared_before_its_input() {
    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return;
    };
    let dir = BuildDir(
        Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("fresh-chain-{}", std::process::id())),
    );
    std::fs::create_dir_all(&dir.0).unwrap();
    let mut graph = chained_graph(&dir.0, &cc);
    graph.links.reverse();
    let (steps, exit) = run_chain(&graph, &dir.0);
    assert_eq!(steps.len(), 4);
    assert_eq!(exit, Some(3));
    assert_eq!(run_chain(&graph, &dir.0), (vec![], Some(3)));
}

#[test]
fn direct_graph_rejects_invalid_link_dependencies_before_execution() {
    let dir = BuildDir(
        Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("bad-chain-{}", std::process::id())),
    );
    let a = dir.0.join("a.o");
    let b = dir.0.join("b.o");
    let mut graph = Graph {
        cc: vec!["not-a-compiler".into()],
        compiles: vec![],
        links: vec![
            Link {
                inputs: vec![b.clone()],
                output: a.clone(),
                flags: vec![],
            },
            Link {
                inputs: vec![a.clone()],
                output: b,
                flags: vec![],
            },
        ],
        pools: vec![],
    };
    let check = |graph: &Graph, reason| {
        let dry = graph_steps(graph, &dir.0, None).unwrap_err().to_string();
        let actual = build_graph(graph, &dir.0, None, 1, &mut |_| {})
            .unwrap_err()
            .to_string();
        assert!(dry.contains(reason), "{dry}");
        assert_eq!(dry, actual);
    };
    check(&graph, "cycle");
    graph.links[1].output = a;
    check(&graph, "multiple links");
}
