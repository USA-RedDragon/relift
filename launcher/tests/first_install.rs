//! Rehearse a clean launcher install with an actual CLI and runtime release fixture.
#![cfg(all(target_os = "linux", target_arch = "x86_64"))]

use relift_launcher::{Backend, BuildRequest, FileTransport, JobState, Manager, QueueSink};
use std::{
    path::{Path, PathBuf},
    sync::Arc,
    time::Instant,
};

fn fixture_command(program: &Path) -> std::process::Command {
    let inherited = ["RELIFT_ARENA_LIMIT", "MALLOC_ARENA_MAX"]
        .into_iter()
        .filter_map(|key| std::env::var_os(key).map(|value| (key, value)));
    let mut command = relift_proc::command(program);
    command.envs(inherited);
    command
}

#[test]
#[ignore = "needs a local release fixture with actual Linux CLI and GB runtime artifacts"]
fn installs_builds_and_runs_from_component_artifacts() {
    let index = std::env::var("RELIFT_FIRST_INSTALL_INDEX").unwrap();
    let cartridge = std::env::var("RELIFT_FIRST_INSTALL_ROM").unwrap();
    let work = tempfile::tempdir().unwrap();
    let components = work.path().join("components");
    let mut manager = Manager::new(
        Some(components.clone()),
        Some(&index),
        Arc::new(FileTransport),
    );
    assert!(manager.installed().0.is_empty());
    let guest = "gb";
    let host = "linux-x64";
    manager.selection.cli = true;
    manager.selection.hosts.insert(host.into());
    manager.selection.guests.insert(guest.into());
    let plan = manager.plan();
    assert!(plan.refusal.is_none(), "{:?}", plan.refusal);
    assert_eq!(plan.fetch.len(), 2, "only the selected CLI and runtime");
    assert_eq!(manager.download_selected(), 2);
    let start = Instant::now();
    while manager.installed().0.len() != 2 {
        manager.tick();
        assert!(start.elapsed().as_secs() < 30, "{:?}", manager.views());
        std::thread::yield_now();
    }
    assert_eq!(manager.download_selected(), 0);
    let runtime = manager.runtime_for(guest, host, "first-install").unwrap();
    assert_eq!(runtime.version, "0.0.0");
    assert!(runtime.dir.starts_with(&components));
    assert!(manager.incompatible(guest, host, "first-install").is_none());
    let mut backend = Backend::new(Vec::new(), None);
    backend.select_cli(&manager);
    let cli = backend.cli().unwrap();
    assert!(
        cli.starts_with(&components),
        "must run the downloaded CLI: {cli:?}"
    );
    let version = fixture_command(cli).arg("--version").output().unwrap();
    assert!(version.status.success());
    assert_eq!(
        String::from_utf8_lossy(&version.stdout).trim(),
        "relift 0.0.0"
    );
    let project = work.path().join("project");
    std::fs::create_dir(&project).unwrap();
    let config = project.join("relift.toml");
    // The desktop Builder saves new-project settings before its import job runs.
    relift_cache::write_if_changed(&config, b"").unwrap();
    let mut build = [
        "build",
        "--target",
        "host",
        "--jobs",
        "1",
        "--package.appimage",
        "never",
    ]
    .into_iter()
    .map(str::to_owned)
    .collect::<Vec<_>>();
    build.extend(runtime.args());
    let output = project.join("build").join("host");
    let cli_output = PathBuf::from(std::env::var_os("XDG_CACHE_HOME").unwrap())
        .join("relift/projects/project/build/host");
    let id = backend
        .submit(&BuildRequest {
            cache_namespace: None,
            source: None,
            originals: Default::default(),
            kind: relift_launcher::platform::BuildKind::Game,
            web_jobs: 0,
            library: None,
            inputs: None,
            title: "first-install".into(),
            project: project.clone(),
            commands: vec![vec!["import".into(), cartridge], build],
            target_ms: vec![],
            host_dir: Some(cli_output),
            targets: "This device".into(),
            runtime: runtime.describe(),
        })
        .unwrap();
    let started = Instant::now();
    loop {
        let job = backend.job(id).unwrap();
        match job.state() {
            JobState::Done => break,
            JobState::Waiting | JobState::Active if started.elapsed().as_secs() < 90 => {
                std::thread::yield_now();
            }
            _ => panic!("launcher worker did not finish: {job:?}"),
        }
    }
    assert!(std::fs::read_to_string(config)
        .unwrap()
        .contains("guest = \"gb\""));
    let files: Vec<PathBuf> = std::fs::read_dir(&output)
        .unwrap_or_else(|e| panic!("{output:?}: {e}"))
        .map(|entry| entry.unwrap().path())
        .filter(|path| relift_launcher::inspect(path).is_ok())
        .collect();
    let [executable] = files.as_slice() else {
        panic!("expected one built executable: {files:?}")
    };
    let run = fixture_command(executable)
        .current_dir(&project)
        .args(["--headless", "--frames", "10"])
        .output()
        .unwrap();
    let text = String::from_utf8_lossy(&run.stdout);
    assert!(
        run.status.success(),
        "{}",
        String::from_utf8_lossy(&run.stderr)
    );
    // The synthetic fixture has a known deterministic frame after ten frames.
    assert!(
        text.contains("relift-gb: pass: frame b121582a7ae70725"),
        "{text}"
    );
    eprintln!("{text}");
}
