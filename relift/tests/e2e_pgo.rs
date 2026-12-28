//! End to end: profile-guided optimization of the tiny program.
//! `relift build --profile-generate` makes a program that writes a raw
//! profile below its folder when it exits through `svcExitProcess`; two
//! runs give two raw profiles. `--profile-use` with one of them (a raw
//! file, merged by relift) and then with the folder of both builds programs
//! that print what the plain build prints. The same profile again compiles
//! nothing, and another profile compiles the files again. Skipped with a
//! note when clang, its profile runtime or llvm-profdata is missing.

use std::path::{Path, PathBuf};

mod tiny;

const WANT: &str = "hello from relift\nhello from relift\nhello from relift\n";

/// Whether clang links a program with the profile runtime here.
fn profile_runtime(dir: &Path) -> bool {
    let src = dir.join("probe.c");
    relift_cache::write_if_changed(&src, b"int main(void) { return 0; }\n")
        .expect("the probe writes");
    relift_proc::command("clang")
        .arg("-fprofile-instr-generate")
        .arg(&src)
        .arg("-o")
        .arg(dir.join("probe"))
        .output()
        .is_ok_and(|o| o.status.success())
}

fn build(project: &Path, cache: &str, extra: &[&str]) -> String {
    let clang = relift_build::find_tool("clang").expect("clang preflight");
    let clang = clang.to_str().expect("UTF-8 clang path");
    let mut args = vec![
        "--cache-dir",
        cache,
        "-j",
        "1",
        "--toolchain.clang",
        clang,
        "build",
    ];
    args.extend_from_slice(extra);
    let out = tiny::relift(project, &args);
    let stderr = String::from_utf8_lossy(&out.stderr).into_owned();
    assert!(out.status.success(), "{stderr}");
    stderr
}

fn run(host: &Path, project: &Path) -> String {
    let out = relift_proc::command(host.join("tiny"))
        .env_remove("LLVM_PROFILE_FILE")
        .current_dir(project)
        .output()
        .expect("the program runs");
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    String::from_utf8_lossy(&out.stdout).into_owned()
}

fn raws(dir: &Path) -> Vec<PathBuf> {
    let mut v: Vec<PathBuf> = std::fs::read_dir(dir)
        .map(|r| r.flatten().map(|e| e.path()).collect())
        .unwrap_or_default();
    v.retain(|p| p.extension().is_some_and(|x| x == "profraw"));
    v.sort();
    v
}

fn profile_flag(ninja: &str) -> String {
    ninja
        .split_whitespace()
        .find(|w| w.starts_with("-fprofile-instr-use="))
        .unwrap_or_else(|| panic!("no profile flag in build.ninja:\n{ninja}"))
        .to_string()
}

#[test]
fn a_profile_build_runs_the_same_and_reuses_its_objects() {
    let root = tiny::scratch("e2e-pgo");
    if relift_build::find_tool("clang").is_none()
        || relift_build::find_tool("llvm-profdata").is_none()
        || !profile_runtime(&root)
    {
        relift_build::skip_test("no clang with a profile runtime, or no llvm-profdata, on PATH");
        return;
    }
    let project = tiny::dump(&root);
    let cache = root.join("cache").display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", "../dump"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let host = root.join("cache/projects/tiny/build/host");
    let ninja = || std::fs::read_to_string(host.join("build.ninja")).expect("build.ninja");

    build(&project, &cache, &["--profile-generate"]);
    let n = ninja();
    for want in [
        "-fprofile-instr-generate",
        "-fprofile-update=atomic",
        "-disable-vp=true",
        "-DRL_PROFILE_GENERATE",
        "obj/lifted-profile/",
    ] {
        assert!(n.contains(want), "{want} missing from build.ninja:\n{n}");
    }
    assert_eq!(run(&host, &project), WANT);
    assert_eq!(run(&host, &project), WANT);
    let raw_dir = host.join("profile/raw");
    let raw = raws(&raw_dir);
    assert_eq!(raw.len(), 2, "{raw:?}");

    let one = raw[0].display().to_string();
    let first = build(&project, &cache, &["--profile-use", &one]);
    let flag_one = profile_flag(&ninja());
    assert!(
        flag_one.starts_with("-fprofile-instr-use=profile/") && flag_one.ends_with(".profdata"),
        "{flag_one}"
    );
    assert!(!ninja().contains("-fprofile-instr-generate"));
    assert!(first.contains("profile "), "{first}");
    assert_eq!(run(&host, &project), WANT);

    let again = build(&project, &cache, &["--profile-use", &one]);
    assert!(again.contains("up to date"), "{again}");
    assert_eq!(profile_flag(&ninja()), flag_one);

    let both = raw_dir.display().to_string();
    let other = build(&project, &cache, &["--profile-use", &both]);
    let flag_both = profile_flag(&ninja());
    assert_ne!(flag_both, flag_one);
    assert!(!other.contains("up to date"), "{other}");
    assert_eq!(run(&host, &project), WANT);

    build(&project, &cache, &[]);
    assert!(!ninja().contains("-fprofile-instr"));
    assert_eq!(run(&host, &project), WANT);
}

#[test]
fn a_profile_that_is_not_one_is_refused() {
    let root = tiny::scratch("e2e-pgo-bad");
    let Some(clang) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return;
    };
    let clang = clang.to_str().expect("UTF-8 clang path");
    let project = tiny::dump(&root);
    let cache = root.join("cache").display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", "../dump"]);
    assert!(out.status.success());
    relift_cache::write_if_changed(&project.join("bad.profdata"), b"not a profile")
        .expect("writes");
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            &cache,
            "--toolchain.clang",
            clang,
            "build",
            "--profile-use",
            "bad.profdata",
        ],
    );
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(!out.status.success(), "{stderr}");
    assert!(
        stderr.contains("not a raw (.profraw) or merged (.profdata) profile"),
        "{stderr}"
    );
}

#[cfg(all(target_os = "linux", target_arch = "x86_64", target_env = "gnu"))]
#[test]
fn default_zig_generates_and_uses_a_profile_with_the_managed_pair() {
    let Ok(pair) = std::env::var("RELIFT_TEST_ZIG_PGO_DIR") else {
        relift_build::skip_optional_test(
            "RELIFT_TEST_ZIG_PGO_DIR does not name the installed profiler pair",
        );
        return;
    };
    let pair = Path::new(&pair);
    let profiler = pair.join("llvm-profdata");
    assert!(profiler.is_file());
    let paired_runtime = pair.join("libclang_rt.profile.a");
    assert!(paired_runtime.is_file());
    assert!(relift_build::find_tool("zig").is_some());
    let root = tiny::scratch("e2e-pgo-zig");
    let project = tiny::dump(&root);
    let cache = root.join("cache");
    let cache_arg = cache.to_str().expect("UTF-8 cache path");
    let out = tiny::relift(&project, &["--cache-dir", cache_arg, "import", "../dump"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let build = |profile_args: &[&str], profiler: &Path| {
        let mut args = vec!["--cache-dir", cache_arg, "-j", "1", "build"];
        args.extend_from_slice(profile_args);
        tiny::relift_env(
            &project,
            &args,
            &[(
                "RELIFT_LLVM_PROFDATA",
                profiler.to_str().expect("UTF-8 profiler path"),
            )],
        )
    };
    let unpaired = root.join("llvm-profdata");
    let profiler_bytes = std::fs::read(&profiler).expect("read profiler");
    relift_cache::write_if_changed(&unpaired, &profiler_bytes)
        .expect("copy profiler without runtime");
    let permissions = std::fs::metadata(&profiler)
        .expect("read profiler mode")
        .permissions();
    std::fs::set_permissions(&unpaired, permissions).expect("copy profiler mode");
    let generate = ["--profile-generate"];
    let rejects_runtime = || {
        let missing = build(&generate, &unpaired);
        let stderr = String::from_utf8_lossy(&missing.stderr);
        assert!(
            !missing.status.success() && stderr.contains("supported Zig profile runtime"),
            "{stderr}"
        );
    };
    rejects_runtime();
    let mut corrupt = std::fs::read(&paired_runtime).expect("read verified runtime");
    corrupt[0] ^= 1;
    relift_cache::write_if_changed(&root.join("libclang_rt.profile.a"), &corrupt)
        .expect("write invalid runtime");
    rejects_runtime();

    let out = build(&generate, &profiler);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let host = cache.join("projects/tiny/build/host");
    let ninja = || std::fs::read_to_string(host.join("build.ninja")).expect("build.ninja");
    assert!(ninja().contains("zig cc"));
    assert!(ninja().contains("libclang_rt.profile.a"));
    assert_eq!(run(&host, &project), WANT);
    let raw = raws(&host.join("profile/raw"));
    assert_eq!(raw.len(), 1);
    assert!(std::fs::metadata(&raw[0]).expect("raw file").len() > 8);

    let out = build(
        &["--profile-use", raw[0].to_str().expect("UTF-8 raw path")],
        &profiler,
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert!(profile_flag(&ninja()).ends_with(".profdata"));
    assert!(!ninja().contains("libclang_rt.profile.a"));
    assert_eq!(run(&host, &project), WANT);
}
