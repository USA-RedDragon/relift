//! What moves the hash the analysis and emit caches are keyed on: the
//! lifting sources do, nothing else does.

#[path = "../lift_hash.rs"]
mod lift_hash;

use std::collections::BTreeSet;
use std::fs;
use std::path::{Path, PathBuf};

/// The relift crates that the Switch glue (`lift_hash::GLUE`) names
/// and that are not Switch lifting code: other guests' helpers and
/// presentation. The test `the_switch_glue_links_only_hashed_or_listed_crates`
/// below keeps this list honest.
const SWITCH_GLUE_OTHER: &[&str] = &[
    "relift-cpu-x86",
    "relift-gb-formats",
    "relift-info",
    "relift-progress",
    "relift-stage",
];

fn workspace() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR"))
        .parent()
        .expect("the relift crate sits in the workspace")
        .to_path_buf()
}

fn scratch(name: &str) -> PathBuf {
    let d = Path::new(env!("CARGO_TARGET_TMPDIR")).join(name);
    let _ = fs::remove_dir_all(&d);
    fs::create_dir_all(&d).expect("scratch folder");
    d
}

fn put(root: &Path, rel: &str, bytes: &[u8]) {
    let p = root.join(rel);
    fs::create_dir_all(p.parent().expect("a folder")).expect("folder");
    relift_cache::write_if_changed(&p, bytes).expect("file");
}

fn tree(name: &str) -> PathBuf {
    let root = scratch(name);
    for c in lift_hash::CRATES.iter().chain(lift_hash::GLUE) {
        put(&root, &format!("{c}/src/lib.rs"), c.as_bytes());
        put(&root, &format!("{c}/Cargo.toml"), b"[package]\n");
    }
    for f in lift_hash::LINUX_GLUE_FILES {
        put(&root, f, f.as_bytes());
    }
    root
}

fn hash(root: &Path) -> [u8; 32] {
    lift_hash::hash(root).expect("hash")
}

#[test]
fn a_change_outside_the_lifting_sources_keeps_the_hash() {
    let root = tree("lift-hash-outside");
    let before = hash(&root);
    put(&root, "relift/src/settings.rs", b"pub fn a() {}");
    put(&root, "relift/src/build.rs", b"pub fn b() {}");
    put(&root, "gpus/nv/src/lib.rs", b"pub fn c() {}");
    put(&root, "guests/switch/shaders/src/lib.rs", b"pub fn d() {}");
    put(&root, "runtime/core/x.c", b"int e;");
    put(&root, "Cargo.lock", b"lock");
    put(&root, "core/emit/tests/t.rs", b"fn f() {}");
    put(&root, "core/emit/README.md", b"words");
    put(&root, "core/emit/target/debug/x", b"output");
    put(&root, "core/emit/gen/Cargo.toml", b"[package]\n");
    put(&root, "core/emit/gen/src/lib.rs", b"nested crate");
    assert_eq!(hash(&root), before);
}

#[test]
fn a_change_in_a_lifting_crate_moves_the_hash() {
    for c in lift_hash::CRATES.iter().chain(lift_hash::GLUE) {
        let root = tree("lift-hash-inside");
        let before = hash(&root);
        put(&root, &format!("{c}/src/lib.rs"), b"changed");
        assert_ne!(hash(&root), before, "{c}");
    }
}

#[test]
fn a_change_in_the_cli_keeps_the_hash() {
    let root = tree("lift-hash-cli");
    let before = hash(&root);
    put(
        &root,
        "relift/src/cli.rs",
        b"pub const HELP: &str = \"new\";",
    );
    assert_eq!(hash(&root), before);
}

#[test]
fn a_new_file_in_a_lifting_crate_moves_the_hash() {
    let root = tree("lift-hash-new");
    let before = hash(&root);
    put(&root, "cpus/arm64/src/new.rs", b"fn x() {}");
    assert_ne!(hash(&root), before);
}

/// The relift crates `krate` links: each name with its own `path` (relative
/// to `krate`) when the manifest gives one, else `None` (a workspace one).
fn deps_of(root: &Path, krate: &str) -> BTreeSet<(String, Option<String>)> {
    let t = fs::read_to_string(root.join(krate).join("Cargo.toml")).expect("Cargo.toml");
    let mut out = BTreeSet::new();
    let mut on = false;
    for line in t.lines() {
        if line.starts_with('[') {
            on = line.contains("dependencies") && !line.contains("dev-dependencies");
        } else if on
            && line.starts_with("relift-")
            && let Some(n) = line.split(['=', ' ']).next()
        {
            let own = line
                .split("path = \"")
                .nth(1)
                .and_then(|r| r.split('"').next())
                .map(String::from);
            out.insert((n.to_string(), own));
        }
    }
    out
}

#[test]
fn every_crate_a_lifting_crate_links_is_hashed() {
    let root = workspace();
    let ws = fs::read_to_string(root.join("Cargo.toml")).expect("workspace manifest");
    let path_of = |name: &str| -> String {
        ws.lines()
            .find(|l| l.starts_with(&format!("{name} = ")))
            .and_then(|l| l.split("path = \"").nth(1))
            .and_then(|r| r.split('"').next())
            .unwrap_or_else(|| panic!("{name} has no path in the workspace manifest"))
            .to_string()
    };
    let listed: BTreeSet<&str> = lift_hash::CRATES.iter().copied().collect();
    for c in lift_hash::CRATES {
        for (d, own) in deps_of(&root, c) {
            let p = match own {
                Some(rel) => Path::new(c).join(rel).to_string_lossy().into_owned(),
                None => path_of(&d),
            };
            assert!(
                listed.contains(p.as_str()),
                "{c} links {d} ({p}), which is not hashed"
            );
        }
    }
}

#[test]
fn gamecube_boot_trace_inputs_move_the_disc_cache_key() {
    let root = tree("gc-hash");
    for c in lift_hash::GC_CRATES {
        put(&root, &format!("{c}/src/lib.rs"), b"fn original() {}");
    }
    for c in lift_hash::GC_CRATES {
        let before = lift_hash::gc_hash(&root).expect("GameCube hash");
        put(&root, &format!("{c}/src/lib.rs"), b"fn changed() {}");
        assert_ne!(before, lift_hash::gc_hash(&root).expect("GameCube hash"));
    }
    fs::remove_dir_all(root).expect("scratch");
}

#[test]
fn the_real_tree_hashes_and_ignores_the_runtime() {
    let root = workspace();
    let files = lift_hash::files(&root).expect("files");
    assert!(files.len() > 100, "{}", files.len());
    assert!(files.iter().all(|f| !f.starts_with(root.join("runtime"))));
    assert!(files.iter().all(|f| !f.starts_with(root.join("gpus"))));
    assert!(files.iter().any(|f| f.ends_with("core/emit/src/lib.rs")));
}

#[test]
fn a_comment_change_keeps_the_hash_and_a_code_change_moves_it() {
    let root = tree("lift-hash-comment");
    let code = "fn a() -> &'static str {\n    let c = '\"';\n    \"// not a comment\"\n}\n";
    put(&root, "core/emit/src/lib.rs", code.as_bytes());
    let (all, linux) = (hash(&root), lift_hash::linux_hash(&root).expect("hash"));
    put(
        &root,
        "core/emit/src/lib.rs",
        format!(
            "//! A new doc line.\n/* a block /* nested */ */\n{}  // trailing\n\n",
            code.trim_end()
        )
        .as_bytes(),
    );
    assert_eq!(hash(&root), all, "comments and blank lines");
    assert_eq!(lift_hash::linux_hash(&root).expect("hash"), linux);
    put(
        &root,
        "core/emit/src/lib.rs",
        code.replace("// not a comment", "// not a comment!")
            .as_bytes(),
    );
    assert_ne!(hash(&root), all, "text after // inside a string is code");
    assert_ne!(lift_hash::linux_hash(&root).expect("hash"), linux);
}

#[test]
fn the_linux_hash_moves_only_with_the_linux_guests_sources() {
    let root = tree("lift-hash-linux");
    let before = lift_hash::linux_hash(&root).expect("hash");
    put(&root, "guests/switch/guest/src/lib.rs", b"changed");
    put(&root, "cpus/mips/src/lib.rs", b"changed");
    put(&root, "relift/src/a64/x.rs", b"fn x() {}");
    assert_eq!(lift_hash::linux_hash(&root).expect("hash"), before);
    for c in lift_hash::LINUX_CRATES {
        let root = tree("lift-hash-linux-inside");
        let before = lift_hash::linux_hash(&root).expect("hash");
        put(&root, &format!("{c}/src/lib.rs"), b"fn changed() {}");
        assert_ne!(lift_hash::linux_hash(&root).expect("hash"), before, "{c}");
    }
    for f in lift_hash::LINUX_GLUE_FILES {
        let root = tree("lift-hash-linux-glue");
        let before = lift_hash::linux_hash(&root).expect("hash");
        put(&root, f, b"fn changed() {}");
        assert_ne!(lift_hash::linux_hash(&root).expect("hash"), before, "{f}");
    }
}

#[test]
fn every_crate_the_linux_guest_links_is_in_its_hash() {
    let root = workspace();
    let ws = fs::read_to_string(root.join("Cargo.toml")).expect("workspace manifest");
    let path_of = |name: &str| -> String {
        ws.lines()
            .find(|l| l.starts_with(&format!("{name} = ")))
            .and_then(|l| l.split("path = \"").nth(1))
            .and_then(|r| r.split('"').next())
            .unwrap_or_else(|| panic!("{name} has no path in the workspace manifest"))
            .to_string()
    };
    let listed: BTreeSet<&str> = lift_hash::LINUX_CRATES.iter().copied().collect();
    let mut todo = vec!["guests/linux/guest".to_string()];
    let mut seen = BTreeSet::new();
    while let Some(c) = todo.pop() {
        if !seen.insert(c.clone()) {
            continue;
        }
        assert!(
            listed.contains(c.as_str()),
            "the Linux guest links {c}, which its hash leaves out"
        );
        for (d, own) in deps_of(&root, &c) {
            todo.push(match own {
                Some(rel) => Path::new(&c).join(rel).to_string_lossy().into_owned(),
                None => path_of(&d),
            });
        }
    }
}

/// A scratch tree with the real manifests of every hashed crate (so the
/// dependency closure is the real one) and a stub source file in each.
fn switch_tree(name: &str) -> PathBuf {
    let real = workspace();
    let root = scratch(name);
    put(
        &root,
        "Cargo.toml",
        &fs::read(real.join("Cargo.toml")).expect("workspace manifest"),
    );
    let mut all: BTreeSet<String> = lift_hash::CRATES.iter().map(|c| (*c).to_string()).collect();
    all.extend(lift_hash::switch_crates(&real).expect("closure"));
    all.extend(lift_hash::orbis_crates(&real).expect("closure"));
    for c in &all {
        put(
            &root,
            &format!("{c}/Cargo.toml"),
            &fs::read(real.join(c).join("Cargo.toml")).expect("manifest"),
        );
        put(&root, &format!("{c}/src/lib.rs"), c.as_bytes());
    }
    for c in lift_hash::GLUE {
        put(&root, &format!("{c}/x.rs"), c.as_bytes());
    }
    root
}

fn switch_hash(root: &Path) -> [u8; 32] {
    lift_hash::switch_hash(root).expect("hash")
}

#[test]
fn the_orbis_hash_tracks_the_lifter_and_binding_but_not_other_guests() {
    let root = switch_tree("lift-hash-orbis");
    let binder = "guests/orbis/stage/src/modules.rs";
    let cpu = "cpus/x86/src/lib.rs";
    let hash = || lift_hash::orbis_hash(&root).unwrap();
    put(&root, "Cargo.lock", b"version = 4\n");
    put(&root, binder, b"fn bind() {}");
    let before = hash();
    put(&root, "guests/switch/guest/src/lib.rs", b"fn changed() {}");
    assert_eq!(hash(), before);
    put(&root, cpu, b"fn changed() {}");
    let changed = hash();
    assert_ne!(changed, before);
    put(&root, binder, b"fn changed() {}");
    assert_ne!(hash(), changed);
    put(&root, cpu, b"const SOURCE: &str = r#\"left\nright\"#;");
    let before = hash();
    put(&root, cpu, b"const SOURCE: &str = r#\"left \nright\"#;");
    assert_ne!(hash(), before);
    let before = hash();
    put(&root, "Cargo.lock", b"version = 4\n\n");
    assert_ne!(hash(), before);
}

#[test]
fn the_switch_closure_has_the_shared_core_and_leaves_other_guests_out() {
    let c = lift_hash::switch_crates(&workspace()).expect("closure");
    for need in [
        "core/emit",
        "core/ir",
        "core/analyze",
        "core/guest",
        "cpus/arm64",
        "guests/switch/guest",
        "guests/switch/formats",
        "core/liftcache",
    ] {
        assert!(c.iter().any(|x| x == need), "{need} missing from {c:?}");
    }
    for out in [
        "cpus/ppc",
        "cpus/x86",
        "cpus/mips",
        "guests/linux/guest",
        "guests/n64/guest",
        "guests/gba/guest",
    ] {
        assert!(
            !c.iter().any(|x| x == out),
            "{out} is in the Switch closure"
        );
    }
}

#[test]
fn the_switch_hash_moves_with_its_closure_and_not_with_other_guests() {
    let root = switch_tree("lift-hash-switch");
    let before = switch_hash(&root);
    for other in [
        "cpus/ppc/src/lib.rs",
        "guests/linux/guest/src/lib.rs",
        "guests/n64/guest/src/lib.rs",
        "cpus/x86/src/lib.rs",
    ] {
        put(&root, other, b"fn changed() {}");
    }
    assert_eq!(switch_hash(&root), before, "another guest or CPU");

    for c in lift_hash::switch_crates(&workspace()).expect("closure") {
        let root = switch_tree("lift-hash-switch-inside");
        let before = switch_hash(&root);
        put(&root, &format!("{c}/src/lib.rs"), b"fn changed() {}");
        assert_ne!(switch_hash(&root), before, "{c}");
    }
}

#[test]
fn the_switch_glue_links_only_hashed_or_listed_crates() {
    let root = workspace();
    let closure = lift_hash::switch_crates(&root).expect("closure");
    let mut names = BTreeSet::new();
    let mut files = lift_hash::files(&root).expect("files");
    files.retain(|f| {
        let rel = f.strip_prefix(&root).expect("under root");
        lift_hash::GLUE.iter().any(|g| rel.starts_with(g))
    });
    assert!(!files.is_empty());
    for f in files {
        let t = fs::read_to_string(&f).expect("source");
        for w in t.split(|c: char| !(c.is_ascii_alphanumeric() || c == '_')) {
            if let Some(rest) = w.strip_prefix("relift_")
                && t.contains(&format!("{w}::"))
                && !rest.starts_with("setting")
                && !rest.starts_with("parts")
            {
                names.insert(w.replace('_', "-"));
            }
        }
    }
    assert!(names.len() > 5, "{names:?}");
    for n in names {
        if SWITCH_GLUE_OTHER.contains(&n.as_str()) {
            continue;
        }
        let ws = fs::read_to_string(root.join("Cargo.toml")).expect("manifest");
        let Some(path) = ws
            .lines()
            .find(|l| l.starts_with(&format!("{n} = ")))
            .and_then(|l| l.split("path = \"").nth(1))
            .and_then(|r| r.split('"').next())
        else {
            continue;
        };
        assert!(
            closure.iter().any(|c| c == path),
            "the Switch glue uses {n} ({path}), which its hash leaves out"
        );
    }
}
