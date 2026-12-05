//! The CPU of a host build end to end: `--cpu` reaches every compile line
//! of the lifted code and the runtime but the start check's, the info
//! document records the choice and its features, and the program stops at
//! start, naming them, on a CPU that lacks one (`RELIFT_CPU_HIDE`).

mod tiny;

use std::path::{Path, PathBuf};

use relift_info::{Info, section};

fn built(root: &Path, cache: &str, project: &Path, args: &[&str], env: &[(&str, &str)]) -> PathBuf {
    let mut a = vec!["--cache-dir", cache, "-j", "4"];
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
