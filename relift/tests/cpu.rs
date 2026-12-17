//! The CPU of a host build end to end: `--cpu` reaches every compile line
//! of the lifted code and the runtime but the start check's, the info
//! document records the choice and its features, and the program stops at
//! start, naming them, on a CPU that lacks one (`RELIFT_CPU_HIDE`).

mod tiny;

use std::path::{Path, PathBuf};

use relift_info::{Info, section};

fn built(root: &Path, cache: &str, project: &Path, args: &[&str], env: &[(&str, &str)]) -> PathBuf {
    let mut a = vec!["--cache-dir", cache, "-j", "1"];
    a.extend_from_slice(args);
    a.push("build");
    let out = tiny::relift_env(project, &a, env);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    std::fs::read_dir(root.join("cache").join("projects"))
        .unwrap()
        .map(|e| e.unwrap().path().join("build/host"))
        .find(|p| p.is_dir())
        .expect("the build folder")
}

fn exe(host: &Path) -> PathBuf {
    let name = host
        .parent()
        .unwrap()
        .parent()
        .unwrap()
        .file_name()
        .unwrap();
    host.join(format!(
        "{}{}",
        name.to_string_lossy(),
        std::env::consts::EXE_SUFFIX
    ))
}

fn compile_lines<'a>(ninja: &'a str, src: &str) -> Vec<&'a str> {
    ninja
        .lines()
        .filter(|l| l.contains(src) || l.trim_start().starts_with("flags"))
        .collect()
}

#[test]
fn the_cpu_choice_reaches_the_compile_lines_the_document_and_the_start_check() {
    if !cfg!(target_arch = "x86_64") {
        eprintln!("not run: needs an x86-64 host");
        return;
    }
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("cpu-e2e");
    let project = tiny::dump(&root);
    let cache = root.join("cache").display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", "../dump"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let host = built(&root, &cache, &project, &["--cpu", "modern-pc"], &[]);
    let ninja = std::fs::read_to_string(host.join("build.ninja")).unwrap();
    assert!(
        ninja.contains("-march=x86-64-v3"),
        "the flag is on the compile lines"
    );
    let lines: Vec<&str> = ninja.lines().collect();
    let check = lines
        .iter()
        .position(|l| l.contains("core/cpucheck.c"))
        .expect("the start check is compiled");
    let check_flags = lines[check..]
        .iter()
        .find(|l| l.trim_start().starts_with("flags"))
        .expect("the check's flags");
    assert!(!check_flags.contains("-march="), "{check_flags}");
    assert!(check_flags.contains("-DRL_CPU_CHECK"), "{check_flags}");
    assert!(!compile_lines(&ninja, "crash.c").is_empty());
    let exe = exe(&host);
    let doc = section::read(&std::fs::read(&exe).unwrap())
        .unwrap()
        .to_vec();
    let cpu = Info::from_bytes(&doc)
        .unwrap()
        .needs
        .cpu
        .expect("needs.cpu");
    assert_eq!(cpu.choice, "modern-pc");
    assert_eq!(cpu.name, "AMD Ryzen 3000 / Intel Core 10th gen or newer");
    assert_eq!(cpu.cpu, "x86-64-v3");
    for f in ["avx2", "bmi2", "fma", "movbe", "cx16"] {
        assert!(
            cpu.features.iter().any(|x| x == f),
            "{f} in {:?}",
            cpu.features
        );
    }
    assert!(!cpu.features.iter().any(|x| x.starts_with("avx512")));
    let info = relift_proc::command(&exe)
        .arg("--relift-info")
        .env("RELIFT_CPU_HIDE", "avx2")
        .output()
        .unwrap();
    assert!(info.status.success(), "--relift-info skips the check");
    assert_eq!(info.stdout, doc);
    let run = relift_proc::command(&exe)
        .env("RELIFT_CPU_HIDE", "avx2,bmi2")
        .env("RELIFT_VIDEO", "headless")
        .output()
        .unwrap();
    let err = String::from_utf8_lossy(&run.stderr);
    assert_eq!(run.status.code(), Some(1), "{err}");
    assert!(
        err.contains(
            "made for: AMD Ryzen 3000 / Intel Core 10th gen or newer (CPU type x86-64-v3)"
        ),
        "{err}"
    );
    assert!(err.contains("lacks avx2, bmi2,"), "{err}");
    assert!(err.contains("relift build --cpu NAME"), "{err}");
}

#[test]
fn a_build_for_this_computer_names_it_and_runs() {
    if !cfg!(target_arch = "x86_64") {
        eprintln!("not run: needs an x86-64 host");
        return;
    }
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("cpu-e2e-native");
    let project = tiny::dump(&root);
    let cache = root.join("cache").display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", "../dump"]);
    assert!(out.status.success());
    let host = built(&root, &cache, &project, &[], &[]);
    let ninja = std::fs::read_to_string(host.join("build.ninja")).unwrap();
    assert!(ninja.contains("-march=native"));
    let exe = exe(&host);
    let doc = section::read(&std::fs::read(&exe).unwrap())
        .unwrap()
        .to_vec();
    let cpu = Info::from_bytes(&doc)
        .unwrap()
        .needs
        .cpu
        .expect("needs.cpu");
    assert_eq!(cpu.choice, "this-computer");
    assert!(
        cpu.name.starts_with("the computer it was built on"),
        "{}",
        cpu.name
    );
    assert_ne!(cpu.cpu, "native");
    let run = relift_proc::command(&exe)
        .env("RELIFT_VIDEO", "headless")
        .output()
        .unwrap();
    let err = String::from_utf8_lossy(&run.stderr);
    assert!(run.status.success(), "{err}");
    assert_eq!(
        String::from_utf8_lossy(&run.stdout),
        "hello from relift\n".repeat(3),
        "{err}"
    );
}

/// The lifted objects of a build folder, each with when it was written (an
/// object compiled again is written again, even with the same bytes).
fn lifted_objects(host: &Path) -> Vec<(PathBuf, std::time::SystemTime)> {
    fn walk(d: &Path, out: &mut Vec<(PathBuf, std::time::SystemTime)>) {
        for e in std::fs::read_dir(d).into_iter().flatten().flatten() {
            let p = e.path();
            if p.is_dir() {
                walk(&p, out);
            } else if p.extension().is_some_and(|x| x == "o") {
                out.push((
                    p.clone(),
                    std::fs::metadata(&p).unwrap().modified().unwrap(),
                ));
            }
        }
    }
    let mut v = Vec::new();
    walk(&host.join("obj").join("lifted"), &mut v);
    v.sort();
    v
}

/// The VEX or EVEX encoded vector instructions (AVX and later) of the
/// objects, as llvm-objdump writes them: a `v` mnemonic on xmm, ymm or zmm
/// registers. The runtime's own scalar fused multiply-adds
/// (`vfmadd231ss`, `vfmadd231sd`: inline assembly in `relift/arm64/abi.h`)
/// are left out: they run only after the run-time check `rl_fp_host_fma`
/// finds FMA3, so they are in every build, whatever its CPU.
fn avx_instructions(objdump: &Path, objs: &[(PathBuf, std::time::SystemTime)]) -> Vec<String> {
    let mut found = Vec::new();
    for (p, _) in objs {
        let out = relift_proc::command(objdump)
            .args(["-d", "--no-show-raw-insn"])
            .arg(p)
            .output()
            .unwrap();
        for l in String::from_utf8_lossy(&out.stdout).lines() {
            let Some(insn) = l.split('\t').nth(1) else {
                continue;
            };
            let mnemonic = insn.split_whitespace().next().unwrap_or_default();
            let guarded = matches!(mnemonic, "vfmadd231ss" | "vfmadd231sd");
            let avx = mnemonic.starts_with('v')
                && !guarded
                && ["%xmm", "%ymm", "%zmm"].iter().any(|r| l.contains(r));
            if avx {
                found.push(format!("{}: {}", p.display(), l.trim()));
            }
        }
    }
    found
}

/// A `PATH` like this one with `ninja` left out of every folder that has
/// it (a scratch copy of the folder, each other entry a link), so relift
/// builds with its own driver, as on a computer without Ninja.
fn path_without_ninja(root: &Path) -> std::ffi::OsString {
    let name = format!("ninja{}", std::env::consts::EXE_SUFFIX);
    let dirs: Vec<PathBuf> = std::env::split_paths(&std::env::var_os("PATH").unwrap_or_default())
        .enumerate()
        .map(|(i, d)| {
            if !d.join(&name).is_file() {
                return d;
            }
            let copy = root.join(format!("path{i}"));
            std::fs::create_dir_all(&copy).unwrap();
            for e in std::fs::read_dir(&d).into_iter().flatten().flatten() {
                if e.file_name() != std::ffi::OsStr::new(&name) {
                    #[cfg(unix)]
                    let _ = std::os::unix::fs::symlink(e.path(), copy.join(e.file_name()));
                }
            }
            copy
        })
        .collect();
    std::env::join_paths(dirs).unwrap()
}

/// One cache, two CPUs: a build for x86-64-v4 (AVX-512) and then one for
/// plain x86-64 from the same cache folder must compile every lifted object
/// again and leave no AVX instruction in them, with Ninja and with relift's
/// own driver (a computer without Ninja, where objects compiled for another
/// CPU were once linked because the driver looked only at file times).
fn another_cpu_compiles_every_lifted_object_again(ninja: bool) {
    if !cfg!(all(target_arch = "x86_64", unix)) {
        eprintln!("not run: needs an x86-64 Unix host");
        return;
    }
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    if ninja && relift_build::find_tool("ninja").is_none() {
        relift_build::skip_test("no ninja on PATH");
        return;
    }
    let Some(objdump) = relift_build::find_tool("llvm-objdump") else {
        relift_build::skip_test("no llvm-objdump on PATH");
        return;
    };
    let root = tiny::scratch(if ninja {
        "cpu-cache-ninja"
    } else {
        "cpu-cache-own"
    });
    let project = tiny::dump_cpuexact(&root);
    let cache = root.join("cache").display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", "../dump"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let path = if ninja {
        std::env::var_os("PATH").unwrap_or_default()
    } else {
        path_without_ninja(&root)
    };
    let path = path.to_string_lossy().into_owned();
    let env = [("PATH", path.as_str())];
    let host = built(&root, &cache, &project, &["--cpu", "x86-64-v4"], &env);
    assert_eq!(
        host.join("build.ninja").is_file(),
        ninja,
        "the build ran through ninja: {ninja}"
    );
    let a = lifted_objects(&host);
    assert!(!a.is_empty(), "lifted objects");
    let a_avx = avx_instructions(&objdump, &a);
    assert!(
        !a_avx.is_empty(),
        "the x86-64-v4 build uses AVX in lifted code"
    );
    let again = built(&root, &cache, &project, &["--cpu", "x86-64"], &env);
    assert_eq!(again, host, "one build folder");
    let b = lifted_objects(&host);
    assert_eq!(
        a.iter().map(|(p, _)| p).collect::<Vec<_>>(),
        b.iter().map(|(p, _)| p).collect::<Vec<_>>(),
        "the same lifted objects"
    );
    let kept: Vec<&PathBuf> = a
        .iter()
        .zip(&b)
        .filter(|(x, y)| x.1 == y.1)
        .map(|(x, _)| &x.0)
        .collect();
    assert!(
        kept.is_empty(),
        "objects of the x86-64-v4 build kept: {kept:?}"
    );
    let b_avx = avx_instructions(&objdump, &b);
    assert!(
        b_avx.is_empty(),
        "the x86-64 build has {} AVX instructions, first {:?}",
        b_avx.len(),
        b_avx.first()
    );
}

#[test]
fn another_cpu_from_the_same_cache_compiles_again_with_ninja() {
    another_cpu_compiles_every_lifted_object_again(true);
}

#[test]
fn another_cpu_from_the_same_cache_compiles_again_without_ninja() {
    another_cpu_compiles_every_lifted_object_again(false);
}
