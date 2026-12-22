//! RELIFT_TEST_RELEASES=/trusted/staging cargo test --test desktop_components -- --ignored
//! Supply cli-v*, runtime-nds-v* and runtime-gba-v* release directories (one stable
//! version each), with CI manifests, native CLI, its notice and the NDS archive.
//! Requires a native toolchain. Executes the installed CLI and built synthetic
//! cartridge through the launcher. Never use untrusted inputs.
#![cfg(any(target_os = "linux", target_os = "windows", target_os = "macos"))]

#[path = "fixtures/files.rs"]
mod files;
#[path = "fixtures/nds.rs"]
mod nds;
use relift_launcher::{
    own_host, Backend, BuildRequest, DownloadState, JobState, Manager, QueueEvent, QueueSink,
};
use relift_nds_formats::checksum;
use serde_json::{json, Value};
use std::fs;
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

const BUILD_CACHE: &str = "build-cache";

// Keep the original release hashes and sizes. Replace network addresses with
// fixture-relative paths, staging only the files the selection should open.
fn release(source: &Path, local: &Path, prefix: &str, wanted: &[&str]) -> Value {
    let mut dirs = fs::read_dir(source)
        .unwrap()
        .map(Result::unwrap)
        .filter(|d| d.file_name().to_string_lossy().starts_with(prefix));
    let dir = dirs.next().expect(prefix).path();
    assert!(dirs.next().is_none(), "multiple releases for {prefix}");
    let tag = dir.file_name().unwrap().to_str().unwrap();
    let dest = local.join(tag);
    fs::create_dir(&dest).unwrap();
    let mut manifest: Value =
        serde_json::from_slice(&fs::read(dir.join("manifest.json")).unwrap()).unwrap();
    let mut assets = Vec::new();
    for key in ["assets", "sidecars"] {
        if let Some(items) = manifest.get_mut(key).and_then(Value::as_array_mut) {
            for item in items {
                let name = item["name"].as_str().unwrap().to_owned();
                let path = format!("{tag}/{name}");
                item["urls"] = json!([path]);
                assets.push(json!({"name":name,"size":item["size"],"browser_download_url":path}));
                if wanted.contains(&name.as_str()) {
                    files::copy_fixture(dir.join(&name), dest.join(&name)).unwrap();
                }
            }
        }
    }
    let bytes = serde_json::to_vec(&manifest).unwrap();
    relift_cache::write_if_changed(&dest.join("manifest.json"), &bytes).unwrap();
    assets.push(json!({"name":"manifest.json","size":bytes.len(),"browser_download_url":format!("{tag}/manifest.json")}));
    json!({"tag_name":tag,"draft":false,"prerelease":false,"assets":assets})
}

#[test]
#[ignore = "requires trusted local release artifacts; executes the installed CLI"]
fn clean_native_cli_and_nds_only() {
    if std::env::var_os("RELIFT_TEST_KIT_CHILD").is_some() {
        return build_and_launch();
    }
    let source =
        PathBuf::from(std::env::var_os("RELIFT_TEST_RELEASES").expect("set RELIFT_TEST_RELEASES"));
    let host = own_host();
    let binary = format!("relift-{host}{}", std::env::consts::EXE_SUFFIX);
    let local = tempfile::tempdir().unwrap();
    let index = local.path().join("releases.json");
    let releases = [
        release(
            &source,
            local.path(),
            "cli-v",
            &[&binary, "relift-cli-LICENSE.txt"],
        ),
        release(
            &source,
            local.path(),
            "runtime-nds-v",
            &["runtime-nds.tar.zst"],
        ),
        release(&source, local.path(), "runtime-gba-v", &[]),
    ];
    relift_cache::write_if_changed(&index, &serde_json::to_vec(&releases).unwrap()).unwrap();
    let root = tempfile::tempdir().unwrap();
    let mut manager = Manager::desktop(
        Some(root.path().into()),
        Some(index.to_str().unwrap()),
        false,
    );
    assert!(manager.installed().0.is_empty());
    let gba = format!("runtime-gba-{host}");
    assert!(manager
        .catalog()
        .unwrap()
        .components
        .iter()
        .any(|c| c.id() == gba));
    manager.selection.cli = true;
    manager.selection.guests.insert("nds".into());

    manager.selection.hosts.insert(host.clone());
    let cli = format!("relift-cli-{host}");
    let nds = format!("runtime-nds-{host}");
    let mut ids: Vec<_> = manager.plan().fetch.iter().map(|c| c.id()).collect();
    ids.sort();
    assert_eq!(ids, [cli.clone(), nds.clone()]);
    assert_eq!(manager.download_selected(), 2);
    let deadline = Instant::now() + Duration::from_secs(120);
    while manager.queue().unfinished() != 0 {
        assert!(Instant::now() < deadline, "{:?}", manager.views());
        manager.tick();
        std::thread::park_timeout(Duration::from_millis(5));
    }
    assert_eq!(manager.views().len(), 2);
    for view in manager.views() {
        assert_eq!(view.state, DownloadState::Done);
    }
    assert_eq!(manager.download_selected(), 0);
    drop(manager);
    local.close().unwrap();

    let offline = Manager::desktop(Some(root.path().into()), None, false);
    let installed = offline.installed();
    let mut present: Vec<_> = installed.0.iter().map(|c| c.id.clone()).collect();
    present.sort();
    assert_eq!(present, ids);
    assert!(!root.path().join(gba).exists());
    assert!(installed.0.iter().all(|c| c.abi.is_some()));
    assert_eq!(offline.incompatible("nds", &host, "DS"), None);
    let kit = offline.runtime_for("nds", &host, "DS").unwrap();
    assert_eq!(
        kit.dir,
        root.path().join(nds).join(&kit.version).join("runtime")
    );
    for file in [
        "core/core.h",
        "guests/nds/run/ndsmain.c",
        "cpus/arm32/arm32.c",
    ] {
        assert!(kit.dir.join(file).is_file(), "missing {file}");
    }
    let version = &installed.versions(&cli)[0].version;
    let dir = root.path().join(cli).join(version);
    assert_eq!(
        fs::read(dir.join("LICENSE")).unwrap(),
        fs::read(source.join(format!("cli-v{version}/relift-cli-LICENSE.txt"))).unwrap()
    );
    let output = relift_proc::command(dir.join(binary))
        .current_dir(root.path())
        .arg("--version")
        .output()
        .unwrap();
    assert!(output.status.success(), "{output:?}");
    assert_eq!(
        String::from_utf8(output.stdout).unwrap().trim(),
        format!("relift {version}")
    );
    eprintln!("Offline: {:?}, {:?}", installed.0, kit.args());

    // Start cold with no catalog, isolated settings and a captured game log.
    let work = tempfile::tempdir().unwrap();
    let path = work.path();
    let child = relift_proc::command(std::env::current_exe().unwrap())
        .args([
            "--ignored",
            "--exact",
            "clean_native_cli_and_nds_only",
            "--nocapture",
        ])
        .current_dir(path)
        .env("RELIFT_TEST_KIT_CHILD", root.path())
        .env("RELIFT_VIDEO", "headless")
        // The compiler capability probe can invoke llvm-symbolizer.
        .env("DEBUGINFOD_URLS", "")
        .env("HOME", path)
        .env("LOCALAPPDATA", path.join("local"))
        .env("APPDATA", path.join("app"))
        .env("XDG_CACHE_HOME", path.join("cache"))
        .env("XDG_CONFIG_HOME", path.join("config"))
        .env("XDG_DATA_HOME", path.join("data"))
        .output()
        .unwrap();
    let log = String::from_utf8_lossy(&child.stderr);
    eprintln!("{log}");
    assert!(child.status.success(), "{child:?}");
    assert!(
        log.contains("relift-nds: the program turned the console off at tick"),
        "{log}"
    );
    // poll_games reports the game status separately from the test process.
    let success = format!(": {}", std::process::ExitStatus::default());
    assert!(
        log.lines()
            .any(|line| line.starts_with("game ") && line.ends_with(&success)),
        "{log}"
    );
    assert_eq!(
        Manager::desktop(Some(root.path().into()), None, false).installed(),
        installed
    );
}

fn build_and_launch() {
    let root = PathBuf::from(std::env::var_os("RELIFT_TEST_KIT_CHILD").unwrap());
    let manager = Manager::desktop(Some(root.clone()), None, false);
    let mut backend = Backend::new(vec![], None);
    backend.select_cli(&manager);
    assert!(backend.cli().unwrap().starts_with(&root));
    let kit = manager.runtime_for("nds", &own_host(), "DS").unwrap();
    let work = std::env::current_dir().unwrap();
    let project = work.join("shared");
    fs::create_dir(&project).unwrap();
    let rom = nds::cartridge();
    let digest = checksum::hex(&checksum::sha256(&rom));
    let recipe = format!(
        "# Distributed project\n[game]\nguest='nds'\ntitle='DS'\nimport_dir='.'\nrom_sha256='{digest}'\n[nds]\nmax_ticks=3000000\n"
    );
    let manifest = project.join("relift.toml");
    relift_cache::write_if_changed(&manifest, recipe.as_bytes()).unwrap();
    relift_cache::write_if_changed(&project.join("rom.nds"), &rom).unwrap();
    let cache = work.join(BUILD_CACHE);
    let mut args = [
        "build",
        "--target",
        "host",
        "-j",
        "2",
        "--package.appimage",
        "never",
        "--cache-dir",
        cache.to_str().unwrap(),
    ]
    .map(String::from)
    .to_vec();
    args.extend(kit.args());
    eprintln!("{:?} {args:?}", backend.cli().unwrap());
    let id = backend
        .submit(&BuildRequest {
            cache_namespace: None,
            source: None,
            inputs: None,
            library: None,
            originals: Default::default(),
            kind: relift_launcher::platform::BuildKind::Game,
            web_jobs: 0,
            title: "DS".into(),
            project: project.clone(),
            host_dir: Some(cache.join("projects/shared/build/host")),
            target_ms: vec![],
            targets: "host".into(),
            runtime: kit.version,
            commands: vec![args],
        })
        .unwrap();
    let deadline = Instant::now() + Duration::from_secs(180);
    loop {
        let job = backend.job(id).unwrap();
        if !matches!(job.state(), JobState::Waiting | JobState::Active) {
            assert_eq!(job.state(), &JobState::Done);
            break;
        }
        if Instant::now() > deadline {
            backend.cancel_job(id);
            panic!("build timed out");
        }
        std::thread::park_timeout(Duration::from_millis(20));
    }
    assert_eq!(fs::read_to_string(&manifest).unwrap(), recipe);
    let exe = project
        .join("build/host")
        .join(format!("shared{}", std::env::consts::EXE_SUFFIX));
    let font = fs::read(project.join("build/host/fonts/0.ttf")).unwrap();
    assert_eq!(
        checksum::hex(&checksum::sha256(&font)),
        "d7aaf55c536236775d5c30810304fe98e164ee550ce9ef82f69b0164aa5d36c9"
    );
    assert!(!cache.join("sdk/fonts").exists());
    let (game, _) = backend
        .register_output(&exe)
        .expect("published DS executable");
    backend.send(QueueEvent::Launch(game));
    assert!(backend.playing());
    let deadline = Instant::now() + Duration::from_secs(30);
    while backend.playing() {
        assert!(Instant::now() < deadline, "game did not exit");
        backend.poll_games();
        std::thread::park_timeout(Duration::from_millis(20));
    }
    assert_eq!(fs::read_to_string(manifest).unwrap(), recipe);
    assert_eq!(fs::read(project.join("rom.nds")).unwrap(), rom);
}
