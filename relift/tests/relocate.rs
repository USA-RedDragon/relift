//! A cache copied or hard-linked to another path, and a project moved,
//! build nothing again: every lifted C file and object is reused and the
//! program is the same bytes. Skipped with a note when clang or Ninja is not
//! on `PATH`.

use std::path::{Path, PathBuf};

mod tiny;

fn tools() -> bool {
    let found =
        relift_build::find_tool("clang").is_some() && relift_build::find_tool("ninja").is_some();
    if !found {
        relift_build::skip_test("no clang or ninja on PATH");
    }
    found
}

fn link_tree(from: &Path, to: &Path) {
    link_tree_using(from, to, &|a, b| std::fs::hard_link(a, b));
}

fn link_tree_using(from: &Path, to: &Path, link: &impl Fn(&Path, &Path) -> std::io::Result<()>) {
    std::fs::create_dir_all(to).expect("the copy dir is creatable");
    for e in std::fs::read_dir(from).expect("the dir reads").flatten() {
        let (a, b) = (e.path(), to.join(e.file_name()));
        if a.is_dir() {
            link_tree_using(&a, &b, link);
        } else if let Err(error) = link(&a, &b) {
            use std::io::ErrorKind;
            assert!(
                matches!(
                    error.kind(),
                    ErrorKind::CrossesDevices
                        | ErrorKind::PermissionDenied
                        | ErrorKind::Unsupported
                ),
                "{} -> {}: {error}",
                a.display(),
                b.display()
            );
            copy_link_target(&a, &b).expect("the link target is copied");
        }
    }
}

fn copy_link_target(from: &Path, to: &Path) -> std::io::Result<()> {
    let source = std::fs::File::open(from)?;
    let metadata = source.metadata()?;
    let mut dest = relift_cache::StreamWriter::new(to)?;
    relift_cache::copy_stream(source, &mut dest)?;
    dest.finish()?;
    relift_cache::resume_partial(to, metadata.len())?
        .set_times(std::fs::FileTimes::new().set_modified(metadata.modified()?))?;
    std::fs::set_permissions(to, metadata.permissions())
}

#[test]
fn cache_tree_copies_files_when_hard_links_are_unavailable() {
    use std::io::ErrorKind;
    let root = tiny::scratch("relocate-link-unavailable");
    let source = root.join("a/sub");
    std::fs::create_dir_all(&source).unwrap();
    let source_file = source.join("demo");
    relift_cache::write_if_changed(&source_file, b"cached bytes").unwrap();
    let original = std::fs::metadata(&source_file).unwrap().modified().unwrap();
    for kind in [
        ErrorKind::CrossesDevices,
        ErrorKind::PermissionDenied,
        ErrorKind::Unsupported,
    ] {
        let dest = root.join(format!("{kind:?}"));
        link_tree_using(&root.join("a"), &dest, &|_, _| Err(kind.into()));
        let dest = dest.join("sub/demo");
        assert_eq!(std::fs::read(&dest).unwrap(), b"cached bytes");
        assert_eq!(
            std::fs::metadata(&dest).unwrap().modified().unwrap(),
            original
        );
    }
    std::fs::remove_dir_all(&root).unwrap();
}

fn copy_tree(from: &Path, to: &Path) {
    std::fs::create_dir_all(to).expect("the copy dir is creatable");
    // Another job's scratch (a test's temporary folder) can go while the
    // walk reads it: what is gone was no source of the build.
    let Ok(dir) = std::fs::read_dir(from) else {
        return;
    };
    for e in dir.flatten() {
        let (a, b) = (e.path(), to.join(e.file_name()));
        if a.is_dir() {
            copy_tree(&a, &b);
        } else {
            copy_file(&a, &b);
        }
    }
}

/// Copies the file `a` to `b`, nothing when `a` went away meanwhile.
fn copy_file(a: &Path, b: &Path) {
    match std::fs::read(a) {
        Ok(bytes) => {
            relift_cache::write_if_changed(b, &bytes).expect("the file writes");
        }
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
        Err(e) => panic!("{}: {e}", a.display()),
    }
}

/// Copies the runtime sources to `to`, leaving out the `build` folder a
/// `make` in the runtime keeps there: it is not a source of the build, and
/// another job running in the same checkout creates and removes its files
/// while the copy walks it.
fn copy_runtime(to: &Path) {
    let from = Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime");
    std::fs::create_dir_all(to).expect("the copy dir is creatable");
    for e in std::fs::read_dir(&from)
        .expect("the runtime reads")
        .flatten()
    {
        let (a, b) = (e.path(), to.join(e.file_name()));
        if e.file_name() == "build" {
            continue;
        }
        if a.is_dir() {
            copy_tree(&a, &b);
        } else {
            copy_file(&a, &b);
        }
    }
}

fn run(project: &Path, cache: &Path, args: &[&str]) -> String {
    let cache = cache.display().to_string();
    let mut all = vec!["--cache-dir", &cache, "-j", "4"];
    all.extend_from_slice(args);
    let out = tiny::relift(project, &all);
    let text = format!(
        "{}{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
    assert!(out.status.success(), "{text}");
    text
}

fn program(cache: &Path, name: &str) -> Vec<u8> {
    std::fs::read(
        cache
            .join("projects")
            .join(name)
            .join("build/host")
            .join(format!("{name}{}", std::env::consts::EXE_SUFFIX)),
    )
    .expect("the program was built")
}

fn up_to_date(text: &str) -> bool {
    text.contains("compile  up to date,") || text.contains("compile  0 files,")
}

fn why_dirty(cache: &Path) -> String {
    let dir = cache.join("projects/tiny/build/host");
    let out = relift_proc::command("ninja")
        .args(["-n", "-d", "explain"])
        .current_dir(dir)
        .output();
    out.map_or_else(
        |e| e.to_string(),
        |o| String::from_utf8_lossy(&o.stderr).into_owned(),
    )
}

#[test]
fn a_progress_line_of_a_slow_build_is_not_an_up_to_date_build() {
    let slow = "       compile  0 files  zig cc -O2, -j4  10.1 s\n\
        \x20      compile  321 files, zig cc -O2, -j4  15m02s\n";
    assert!(!up_to_date(slow));
    assert!(up_to_date(
        "       compile  up to date, zig cc -O2, -j4  0.1 s\n"
    ));
}

#[test]
fn a_linked_copy_of_the_cache_and_a_moved_project_build_nothing() {
    if !tools() {
        return;
    }
    let root = tiny::scratch("relocate-switch");
    let project = tiny::dump(&root);
    let first = run(&project, &root.join("cache"), &["import", "../dump"]);
    drop(first);
    let first = run(&project, &root.join("cache"), &["build"]);
    assert!(!up_to_date(&first), "the first build compiles: {first}");
    let built = program(&root.join("cache"), "tiny");

    let there = root.join("elsewhere with spaces");
    link_tree(&root.join("cache"), &there.join("cache"));
    copy_tree(&project, &there.join("tiny"));
    std::fs::remove_dir_all(root.join("cache")).expect("the first cache goes");
    let explained = why_dirty(&there.join("cache"));
    let moved = run(&there.join("tiny"), &there.join("cache"), &["build"]);
    assert!(
        up_to_date(&moved),
        "a linked copy compiles nothing: {moved}{explained}"
    );
    assert_eq!(program(&there.join("cache"), "tiny"), built);

    let again = root.join("moved");
    std::fs::create_dir_all(&again).expect("the parent is creatable");
    std::fs::rename(there.join("tiny"), again.join("tiny")).expect("the project moves");
    let explained = why_dirty(&there.join("cache"));
    let after = run(&again.join("tiny"), &there.join("cache"), &["build"]);
    assert!(
        up_to_date(&after),
        "a moved project compiles nothing: {after}{explained}"
    );
    assert_eq!(program(&there.join("cache"), "tiny"), built);
}

#[test]
fn another_copy_of_the_runtime_sources_is_the_same_build() {
    if !tools() {
        return;
    }
    let root = tiny::scratch("relocate-runtime");
    let project = tiny::dump(&root);
    run(&project, &root.join("cache"), &["import", "../dump"]);
    run(&project, &root.join("cache"), &["build"]);
    let built = program(&root.join("cache"), "tiny");

    let rt: PathBuf = root.join("other relift/runtime");
    copy_runtime(&rt);
    let rt = rt.display().to_string();
    let again = run(
        &project,
        &root.join("cache"),
        &["--runtime-dir", &rt, "build"],
    );
    assert!(
        up_to_date(&again),
        "a copy of the runtime compiles nothing: {again}"
    );
    assert_eq!(program(&root.join("cache"), "tiny"), built);

    let header = Path::new(&rt).join("core/include/relift/abi_core.h");
    let mut text = std::fs::read(&header).expect("the header reads");
    text.extend_from_slice(b"\n#define RL_RELOCATE_TEST 1\n");
    relift_cache::write_if_changed(&header, &text).expect("the header writes");
    let changed = run(
        &project,
        &root.join("cache"),
        &["--runtime-dir", &rt, "build"],
    );
    assert!(
        !up_to_date(&changed),
        "a changed header rebuilds: {changed}"
    );
}

fn files(dir: &Path, out: &mut Vec<PathBuf>) {
    for e in std::fs::read_dir(dir).expect("the dir reads").flatten() {
        let p = e.path();
        if p.is_dir() {
            files(&p, out);
        } else {
            out.push(p);
        }
    }
}

fn snapshot(dir: &Path) -> Vec<(PathBuf, Vec<u8>)> {
    let mut all = Vec::new();
    files(dir, &mut all);
    all.sort();
    all.into_iter()
        .filter(|p| {
            !p.file_name()
                .is_some_and(|n| n == ".ninja_log" || n == ".ninja_deps")
        })
        .map(|p| {
            let bytes = std::fs::read(&p).expect("the file reads");
            (p.strip_prefix(dir).expect("under dir").to_path_buf(), bytes)
        })
        .collect()
}

#[test]
fn rebuilding_one_hard_linked_copy_leaves_the_other_untouched() {
    if !tools() {
        return;
    }
    let root = tiny::scratch("relocate-linked");
    let project = tiny::dump(&root);
    run(&project, &root.join("cache"), &["import", "../dump"]);
    run(&project, &root.join("cache"), &["build"]);

    link_tree(&root.join("cache"), &root.join("linked"));
    let before = snapshot(&root.join("linked"));

    let rt: PathBuf = root.join("other relift/runtime");
    copy_runtime(&rt);
    let header = rt.join("core/include/relift/abi_core.h");
    let mut text = std::fs::read(&header).expect("the header reads");
    text.extend_from_slice(b"\n#define RL_RELOCATE_TEST 1\n");
    relift_cache::write_if_changed(&header, &text).expect("the header writes");
    let rt = rt.display().to_string();
    let changed = run(
        &project,
        &root.join("cache"),
        &["--runtime-dir", &rt, "build"],
    );
    assert!(
        !up_to_date(&changed),
        "a changed header rebuilds: {changed}"
    );

    assert!(
        snapshot(&root.join("linked")) == before,
        "the rebuild changed a file of the linked copy"
    );
}

fn blob_dependencies(embed: bool) -> Option<String> {
    let clang = relift_build::find_tool("clang")?;
    let root = tiny::scratch(if embed { "blob-embed" } else { "blob-incbin" });
    let dir = root.join("with spaces/build");
    std::fs::create_dir_all(dir.join("c")).expect("the dir is creatable");
    let bytes: Vec<u8> = (0..=255).collect();
    relift_cache::write_if_changed(&dir.join("c/image0.bin"), &bytes).expect("the blob writes");
    let c = relift_guest::blob::blob_c("rl_image0", "c/image0.bin", &bytes);
    relift_cache::write_if_changed(&dir.join("c/image0.c"), c.as_bytes())
        .expect("the source writes");
    let mut flags = vec!["-std=c11", "-I."];
    if !embed {
        flags.extend(["-U__has_embed", "-Wno-builtin-macro-redefined"]);
    }
    let out = relift_proc::command(clang)
        .args(&flags)
        .args([
            "-MD",
            "-MF",
            "image0.o.d",
            "-c",
            "c/image0.c",
            "-o",
            "image0.o",
        ])
        .current_dir(&dir)
        .output()
        .expect("clang runs");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let deps = std::fs::read_to_string(dir.join("image0.o.d")).expect("the depfile reads");
    assert!(
        !deps.contains(root.to_str().expect("utf-8 path")),
        "an absolute path under the build: {deps}"
    );
    Some(deps)
}

#[test]
fn an_embedded_blob_is_recorded_by_a_path_relative_to_the_build() {
    if blob_dependencies(true).is_none() {
        relift_build::skip_test("no clang on PATH");
    }
}

#[test]
fn an_included_blob_is_recorded_by_a_path_relative_to_the_build() {
    if blob_dependencies(false).is_none() {
        relift_build::skip_test("no clang on PATH");
    }
}
