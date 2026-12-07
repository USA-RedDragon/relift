//! Command-line Mac programs lifted and run on this host, matched byte for
//! byte against the Mac's own run: stdout, stderr and the exit code, and no
//! missed code (the runtime has no interpreter, so a clean run interpreted
//! nothing).
//!
//! Everything a case needs is Apple's or was made on a Mac, so none of it is
//! committed. `RELIFT_MAC_DSC` names the arm64e shared cache's main file
//! (beside it the Mac's `dyld` and `featureflags.shm`, as `relift import`
//! takes them), and `RELIFT_MAC_MATCH` a folder of cases, one folder each:
//! `program` (the Mac's file), `args` (one argument per line), `out.txt`,
//! `err.txt` and `rc.txt` from the Mac's run, and `cwd/`, the folder it ran
//! in. `RELIFT_MAC_DSC_X86` and `RELIFT_MAC_MATCH_X86` are the same for the
//! x86_64 slice: the x86_64 shared cache, and cases whose outputs are the
//! Mac's run of that slice (`arch -x86_64`, under Rosetta). Each pair is
//! skipped with a note when either of it is unset; the test fails when both
//! are.
//!
//! The lifted C compiles at -O0 (`relift build --dev`, as e2e_linux does)
//! into one cache directory the cases share, so a later case reuses the
//! system libraries an earlier one compiled. Measured cold on the lane's PC
//! (32 cores, shared with other builds): the three builds alone 286 s, this
//! test 688 s; at -O2 about 10 minutes per distinct program. The programs
//! must match the Mac at -O0 as at -O2.

mod tiny;

use std::path::{Path, PathBuf};

fn case_dirs(dsc: &str, cases: &str) -> Option<(PathBuf, Vec<PathBuf>)> {
    let dsc = PathBuf::from(std::env::var_os(dsc)?);
    let root = PathBuf::from(std::env::var_os(cases)?);
    let mut cases: Vec<PathBuf> = std::fs::read_dir(&root)
        .expect("RELIFT_MAC_MATCH reads")
        .flatten()
        .map(|e| e.path())
        .filter(|p| p.join("program").is_file())
        .collect();
    cases.sort();
    Some((dsc, cases))
}

fn copy_tree(from: &Path, to: &Path) {
    std::fs::create_dir_all(to).expect("creates");
    for e in std::fs::read_dir(from).expect("reads").flatten() {
        let (src, dst) = (e.path(), to.join(e.file_name()));
        if src.is_dir() {
            copy_tree(&src, &dst);
        } else {
            let bytes = std::fs::read(&src).expect("reads");
            relift_cache::write_if_changed(&dst, &bytes).expect("copies");
        }
    }
}

/// Imports, builds and runs one case in `root`; the differences from the
/// Mac's run, empty when it matches.
fn run_case(case: &Path, dsc: &Path, cache: &str, root: &Path) -> Vec<String> {
    let name = case
        .file_name()
        .expect("a name")
        .to_string_lossy()
        .to_string();
    let project = root.join(&name);
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let program = project.join(&name);
    let bytes = std::fs::read(case.join("program")).expect("the program reads");
    relift_cache::write_if_changed(&program, &bytes).expect("the program copies");
    let sysroot = dsc
        .parent()
        .expect("the cache's folder")
        .display()
        .to_string();
    let image = program.display().to_string();
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            cache,
            "import",
            "--sysroot",
            &sysroot,
            &image,
        ],
    );
    assert!(
        out.status.success(),
        "{name} import: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift_env(
        &project,
        &["--cache-dir", cache, "-j", "8", "build", "--dev"],
        &[("RELIFT_TEST_SEED", "off")],
    );
    assert!(
        out.status.success(),
        "{name} build: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    let exe = Path::new(cache)
        .join("projects")
        .join(&name)
        .join("build/host")
        .join(&name);
    let cwd = root.join(format!("{name}-cwd"));
    if case.join("cwd").is_dir() {
        copy_tree(&case.join("cwd"), &cwd);
    } else {
        std::fs::create_dir_all(&cwd).expect("creates");
    }
    let args: Vec<String> = std::fs::read_to_string(case.join("args"))
        .unwrap_or_default()
        .lines()
        .map(String::from)
        .collect();
    let run = relift_proc::command(&exe)
        .args(&args)
        .current_dir(&cwd)
        .output()
        .expect("the lifted program runs");
    let want = |f: &str| std::fs::read(case.join(f)).expect("the Mac's output reads");
    let rc = run
        .status
        .code()
        .map_or_else(|| "signal\n".to_string(), |c| format!("{c}\n"));
    let mut diffs = Vec::new();
    for (what, got, mac) in [
        ("stdout", run.stdout.clone(), want("out.txt")),
        ("stderr", run.stderr.clone(), want("err.txt")),
        ("exit code", rc.into_bytes(), want("rc.txt")),
    ] {
        if got != mac {
            diffs.push(format!(
                "{name} {what}: relift {:?}, the Mac {:?}",
                String::from_utf8_lossy(&got),
                String::from_utf8_lossy(&mac)
            ));
        }
    }
    if String::from_utf8_lossy(&run.stderr).contains("missed code") {
        diffs.push(format!("{name}: missed code reached"));
    }
    diffs
}

/// Every case of one slice: imported with the cache `dsc_var` names, built
/// into one cache directory and run; the differences from the Mac.
fn run_slice(dsc_var: &str, cases_var: &str, tag: &str) -> Option<Vec<String>> {
    let (dsc, cases) = case_dirs(dsc_var, cases_var)?;
    assert!(!cases.is_empty(), "{cases_var} holds no case");
    let root = tiny::scratch(&format!("macos-match-{tag}"));
    let cache = root.join("cache").display().to_string();
    Some(
        cases
            .iter()
            .flat_map(|c| run_case(c, &dsc, &cache, &root))
            .map(|d| format!("{tag}: {d}"))
            .collect(),
    )
}

#[test]
fn mac_programs_match_the_macs_own_run() {
    let slices = [
        ("RELIFT_MAC_DSC", "RELIFT_MAC_MATCH", "arm64"),
        ("RELIFT_MAC_DSC_X86", "RELIFT_MAC_MATCH_X86", "x86_64"),
    ];
    let mut ran = 0;
    let mut diffs = Vec::new();
    for (dsc, cases, tag) in slices {
        if let Some(d) = run_slice(dsc, cases, tag) {
            ran += 1;
            diffs.extend(d);
        } else {
            eprintln!("note: no {tag} Mac cases (set {dsc} and {cases})");
        }
    }
    if ran == 0 {
        relift_build::skip_test(
            "no Mac cases (set RELIFT_MAC_DSC and RELIFT_MAC_MATCH, or RELIFT_MAC_DSC_X86 and RELIFT_MAC_MATCH_X86)",
        );
        return;
    }
    assert!(diffs.is_empty(), "{}", diffs.join("\n"));
}
