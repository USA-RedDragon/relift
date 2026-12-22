//! Shared-cache namespaces and failed import preservation through the CLI.
use std::path::{Path, PathBuf};

struct Scratch(PathBuf);
impl Scratch {
    fn new(name: &str) -> Self {
        let path =
            std::env::temp_dir().join(format!("relift-isolation-{name}-{}", std::process::id()));
        std::fs::create_dir(&path).unwrap();
        Self(path)
    }
    fn path(&self) -> &Path {
        &self.0
    }
}
impl Drop for Scratch {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}
use std::process::{Command, Output};

fn cli(project: &Path, cache: &Path) -> Command {
    let mut cmd = relift_proc::command(env!("CARGO_BIN_EXE_relift"));
    cmd.current_dir(project)
        .env("XDG_CONFIG_HOME", project.join("config"))
        .env("XDG_DATA_HOME", project.join("data"))
        .arg("--cache-dir")
        .arg(cache)
        .args(["-j", "1"]);
    cmd
}

fn ok(out: Output) {
    assert!(
        out.status.success(),
        "{}\n{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
}

#[test]
fn concurrent_same_basename_builds_keep_separate_cache_entries() {
    let scratch = Scratch::new("build");
    let root = scratch.path();
    let cache = root.join("cache");
    let exe = include_bytes!("../../cpus/mips/tests/ps1exe/gpu.exe");
    let a = root.join("a/game");
    let b = root.join("b/game");
    for (dir, title) in [(&a, "left"), (&b, "right")] {
        std::fs::create_dir_all(dir).unwrap();
        relift_cache::write_if_changed(&dir.join(format!("{title}.exe")), exe).unwrap();
    }
    std::thread::scope(|s| {
        let run = |dir: &Path, source: &str| {
            ok(cli(dir, &cache).args(["import", source]).output().unwrap());
            ok(cli(dir, &cache).args(["build", "--dev"]).output().unwrap());
        };
        let left = &a;
        let t = s.spawn(move || run(left, "left.exe"));
        run(&b, "right.exe");
        t.join().unwrap();
    });
    let import = |dir: &Path| {
        let manifest = std::fs::read_to_string(dir.join("relift.toml")).unwrap();
        let manifest: toml::Table = manifest.parse().unwrap();
        cache.join(manifest["game"]["import_dir"].as_str().unwrap())
    };
    let ai = import(&a);
    let bi = import(&b);
    assert_ne!(ai, bi, "two projects published to the same cache directory");
    for (dir, title) in [(ai, "left"), (bi, "right")] {
        assert!(dir.join("boot.exe").is_file());
        let host = dir.parent().unwrap().join("build/host");
        let program = std::fs::read_to_string(host.join("c/program.c")).unwrap();
        assert!(
            program.contains(&format!(".title = \"{title}\"")),
            "wrong generated program"
        );
        assert!(host.join(".ninja_log").is_file());
    }
}

#[test]
fn pin_rejected_reimport_leaves_accepted_switch_import_usable() {
    use relift_switch_formats::{romfs::Romfs, romfs_image};
    let scratch = Scratch::new("import");
    let project = scratch.path().join("game");
    let cache = scratch.path().join("cache");
    let dump = scratch.path().join("dump");
    std::fs::create_dir(&project).unwrap();
    relift_switch_formats::synth::game()
        .write_tree(&dump)
        .unwrap();
    ok(cli(&project, &cache)
        .arg("import")
        .arg(&dump)
        .output()
        .unwrap());
    let out = cache.join("projects/game/import");
    let receipt = out.join(".relift-import-v1");
    let manifest = project.join("relift.toml");
    let old_receipt = std::fs::read(&receipt).unwrap();
    let old_manifest = std::fs::read(&manifest).unwrap();
    let rejected = cli(&project, &cache)
        .arg("import")
        .arg(&dump)
        .args(["--update", "base"])
        .output()
        .unwrap();
    let err = String::from_utf8_lossy(&rejected.stderr);
    assert!(
        !rejected.status.success() && err.contains("this project is for title"),
        "{err}"
    );
    assert_eq!(
        std::fs::read(receipt).unwrap(),
        old_receipt,
        "rejected import was published"
    );
    assert_eq!(std::fs::read(manifest).unwrap(), old_manifest);
    let readme = |dir: &Path| {
        let image = romfs_image::find(dir).unwrap();
        let image = Romfs::open(romfs_image::open(image.path()).unwrap()).unwrap();
        let file = image
            .files()
            .iter()
            .find(|f| f.path == "readme.txt")
            .unwrap();
        let mut buf = Vec::new();
        image.copy_file(file, &mut buf).unwrap();
        buf
    };
    assert_eq!(readme(&out), b"version 2");

    relift_cache::write_if_changed(
        &dump.join("updates/131072/romfs/readme.txt"),
        b"replacement",
    )
    .unwrap();
    ok(cli(&project, &cache)
        .arg("import")
        .arg(&dump)
        .output()
        .unwrap());
    let mut settings = configulator::Configulator::<relift::settings::Settings>::new()
        .load()
        .unwrap();
    settings.cache_dir = cache;
    let game = "import_dir = 'projects/game/import'".parse().unwrap();
    let selected = relift::import::import_dir_of(&settings, Some(&game)).unwrap();
    assert_ne!(out, selected);
    assert_eq!(readme(&out), b"version 2");
    assert_eq!(readme(&selected), b"replacement");
}
