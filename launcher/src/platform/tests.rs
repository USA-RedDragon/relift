use super::*;

fn shared(files: &dyn Files) {
    files.write(Path::new("a/b/c.txt"), b"hi").unwrap();
    files.write(Path::new("a/d.txt"), b"yo!").unwrap();
    assert_eq!(files.read(Path::new("a/b/c.txt")).unwrap(), b"hi");
    assert_eq!(files.len(Path::new("a/d.txt")).unwrap(), 3);
    assert_eq!(files.read_at(Path::new("a/d.txt"), 1, 99).unwrap(), b"o!");
    assert_eq!(files.read_at(Path::new("a/d.txt"), 0, 2).unwrap(), b"yo");
    assert!(files
        .read_at(Path::new("a/d.txt"), 9, 2)
        .unwrap()
        .is_empty());
    assert_eq!(files.list(Path::new("a")).unwrap(), ["b", "d.txt"]);
    assert!(files.is_dir(Path::new("a/b")));
    assert!(!files.is_dir(Path::new("a/d.txt")));
    assert!(files.exists(Path::new("a/b")));
    assert!(!files.exists(Path::new("a/zzz")));
    assert_eq!(
        files.read(Path::new("nope")).unwrap_err().kind(),
        io::ErrorKind::NotFound
    );
    files.remove(Path::new("a/b")).unwrap();
    assert!(!files.exists(Path::new("a/b/c.txt")));
    files.remove(Path::new("a/b")).unwrap();
    assert_eq!(files.list(Path::new("a")).unwrap(), ["d.txt"]);
}

#[test]
fn memory_files_behave_like_a_filesystem() {
    shared(&MemFiles::default());
}

#[test]
fn disk_files_behave_like_a_filesystem() {
    let dir = tempfile::tempdir().unwrap();
    shared(&Disk::new(dir.path()));
}

#[test]
fn paths_cannot_leave_the_granted_folder() {
    for files in [
        Box::new(MemFiles::default()) as Box<dyn Files>,
        Box::new(Disk::new(tempfile::tempdir().unwrap().keep())),
    ] {
        let err = files.write(Path::new("../x"), b"").unwrap_err();
        assert_eq!(err.kind(), io::ErrorKind::PermissionDenied);
        assert!(files.read(Path::new("a/../../x")).is_err());
    }
}

#[test]
fn storage_round_trips_and_rejects_bad_keys() {
    let store = FileStorage::new(MemFiles::default(), "settings");
    assert_eq!(store.get("theme"), None);
    store.set("theme", "dark").unwrap();
    assert_eq!(store.get("theme").as_deref(), Some("dark"));
    assert!(store.set("../escape", "x").is_err());
    assert!(store.set("", "x").is_err());
}

struct Scripted(Outcome);

impl Runner for Scripted {
    fn program(&self) -> String {
        "relift".into()
    }
    fn run(&self, job: &Invocation<'_>, _: &dyn Fn() -> bool) -> Report {
        if let Some(observe) = job.observe {
            observe("line");
        }
        Report {
            outcome: self.0.clone(),
            stdout: job.args.join(" ").into_bytes(),
            stderr: vec![],
        }
    }
}

#[test]
fn a_runner_is_a_trait_object_the_queue_adapter_can_drive() {
    let r: Box<dyn Runner> = Box::new(Scripted(Outcome::Success));
    let args = ["build".to_string()];
    let report = r.run(
        &Invocation {
            args: &args,
            project: None,
            observe: None,
        },
        &|| false,
    );
    assert_eq!(report.outcome, Outcome::Success);
    assert_eq!(report.stdout, b"build");
}

#[test]
fn threaded_tasks_run_off_the_calling_thread() {
    let here = std::thread::current().id();
    let task = tasks::threaded(move || std::thread::current().id() != here);
    assert_eq!(task.join(), Some(true));
}

#[test]
fn inline_tasks_finish_before_spawn_returns() {
    let here = std::thread::current().id();
    let task = tasks::inline(move || std::thread::current().id() == here);
    assert!(task.is_finished());
    assert_eq!(task.join(), Some(true));
}

#[test]
fn a_panicking_thread_task_joins_as_none() {
    let task = tasks::threaded(|| -> u8 { std::panic::resume_unwind(Box::new("gone")) });
    assert_eq!(task.join(), None);
}

struct Scripted2(Vec<(String, Vec<u8>)>);

impl Chooser for Scripted2 {
    fn open(&self, _: PickKind, deliver: DeliverFiles) {
        deliver(self.0.clone());
    }
}

#[test]
fn a_chosen_file_lands_in_staging_and_is_taken_once() {
    let files = MemFiles::default();
    let chooser = Scripted2(vec![("pad.gb".into(), vec![1, 2, 3])]);
    let picker = StagedPicker::new(Box::new(chooser), Arc::new(files.clone()), "input");
    assert_eq!(picker.take(), None);
    picker.start(PickKind::File);
    let path = picker.take().expect("chosen");
    assert_eq!(path, Path::new("input/pad.gb"));
    assert_eq!(files.read(&path).unwrap(), [1, 2, 3]);
    assert_eq!(picker.take(), None);
}

#[cfg(not(target_arch = "wasm32"))]
mod raw_ingestion {
    use super::*;

    #[test]
    fn raw_ingestion_yields_between_chunks_and_keeps_the_exact_digest() {
        let mut pauses = 0;
        let mut bytes = vec![0; 2 * 1024 * 1024 + 1];
        *bytes.last_mut().unwrap() = 1;
        let expected = crate::web_library::hash(&bytes);
        let input =
            pollster::block_on(FileBytes::ingest(bytes, async || pauses += 1, || true)).unwrap();
        assert_eq!(pauses, 9);
        assert_eq!(input.0.digest.get(), Some(&expected));
        let files = MemFiles::default();
        let path = Path::new("input/test.gb");
        files.stage(path, input.clone()).unwrap();
        assert!(Arc::ptr_eq(&input.0, &files.snapshot(path).unwrap().0));
        files.remove(path.parent().unwrap()).unwrap();
        files.write(path, b"replacement").unwrap();
        assert_ne!(input.digest(), files.snapshot(path).unwrap().digest());
        assert_eq!(input.digest(), expected);
    }

    #[test]
    fn raw_ingestion_stops_before_work_or_when_a_pause_invalidates_the_pick() {
        for stop in [0, 1, 8] {
            let pauses = std::cell::Cell::new(0);
            let input = pollster::block_on(FileBytes::ingest(
                vec![42; 1024 * 1024 + 1],
                async || pauses.set(pauses.get() + 1),
                || pauses.get() < stop,
            ));
            assert!(input.is_none());
            assert_eq!(pauses.get(), stop);
        }
    }
}

#[test]
fn a_raw_pick_keeps_the_ingested_allocation_for_continue() {
    let files = MemFiles::default();
    let chooser = DeferredPicker::default();
    let picker = StagedPicker::new(Box::new(chooser.clone()), Arc::new(files.clone()), "input");
    picker.start(PickKind::File);
    let original = vec![42; 1024 * 1024 + 1];
    let allocation = original.as_ptr();
    chooser.file.lock().unwrap().take().unwrap()(vec![("pad.gb".into(), original)]);
    let path = picker.take_source().unwrap().unwrap();
    crate::web_library::raw_folder(&files, Path::new("library"), "pad", &path).unwrap();
    assert_eq!(files.map()[&path].as_slice().as_ptr(), allocation);
}

#[test]
fn a_chosen_name_cannot_escape_the_staging_folder() {
    let files = MemFiles::default();
    let chooser = Scripted2(vec![("../../etc/x".into(), vec![9])]);
    let picker = StagedPicker::new(Box::new(chooser), Arc::new(files.clone()), "input");
    picker.start(PickKind::File);
    let path = picker.take().expect("chosen");
    assert_eq!(path, Path::new("input/x"));
    assert!(files.exists(Path::new("input/x")));
}

#[test]
fn a_manifest_does_not_share_the_raw_input_folder() {
    let files = MemFiles::default();
    files
        .write(Path::new("input/unrelated.gb"), b"old")
        .unwrap();
    let chooser = Scripted2(vec![("relift.toml".into(), b"recipe".to_vec())]);
    let picker = StagedPicker::new(Box::new(chooser), Arc::new(files.clone()), "input");
    picker.start(PickKind::File);
    let manifest = picker.take().unwrap();
    let project = manifest.parent().unwrap();
    assert_eq!(project.parent(), Some(Path::new("input")));
    assert_eq!(files.list(project).unwrap(), ["relift.toml"]);
    assert_eq!(files.read(&manifest).unwrap(), b"recipe");
}

#[test]
fn a_folder_stages_all_relative_paths_in_a_fresh_project() {
    let files = MemFiles::default();
    let chooser = Scripted2(vec![
        ("Game/one/source.gb".into(), vec![1]),
        ("Game/relift.toml".into(), b"recipe".to_vec()),
        ("Game/two/source.gb".into(), vec![2]),
    ]);
    let picker = StagedPicker::new(Box::new(chooser), Arc::new(files.clone()), "input");
    picker.start(PickKind::Folder);
    let first = picker.take().unwrap();
    assert_eq!(first.parent(), Some(Path::new("input")));
    assert_eq!(files.list(&first).unwrap(), ["one", "relift.toml", "two"]);
    assert_eq!(files.read(&first.join("one/source.gb")).unwrap(), [1]);
    assert_eq!(files.read(&first.join("two/source.gb")).unwrap(), [2]);
    files.write(&first.join("extra"), b"old").unwrap();
    picker.start(PickKind::Folder);
    let second = picker.take().unwrap();
    assert_ne!(first, second);
    assert!(!files.exists(&second.join("extra")));
    assert_eq!(files.read(&first.join("extra")).unwrap(), b"old");
}

#[test]
fn invalid_folder_entries_reject_the_whole_selection() {
    for bad in [
        "Game/../x",
        "../x",
        "Game//x",
        "/x",
        "Game/./x",
        "Game/",
        "Game/a\\b",
        "Game/a\0b",
        "Game/C:/x",
        "other/y",
        "Game/relift.toml",
        "Game/relift.toml/sub",
        "x",
    ] {
        let files = MemFiles::default();
        let chooser = Scripted2(vec![
            ("Game/relift.toml".into(), vec![0]),
            (bad.into(), vec![1]),
        ]);
        let picker = StagedPicker::new(Box::new(chooser), Arc::new(files.clone()), "input");
        picker.start(PickKind::Folder);
        assert_eq!(picker.take(), None, "{bad:?}");
        assert!(files.list(Path::new("")).unwrap().is_empty(), "{bad:?}");
    }
}

#[test]
fn a_project_zip_is_a_manifest_pick_with_its_own_tree() {
    use std::io::{Cursor, Write};
    let mut zip = zip::ZipWriter::new(Cursor::new(Vec::new()));
    for (name, contents) in [
        ("repo-main/relift.toml", "[game]\nguest='nds'\n"),
        ("repo-main/mods/example.zip", "opaque"),
        ("repo-main/source/game.nds", "original"),
    ] {
        zip.start_file(name, zip::write::SimpleFileOptions::default())
            .unwrap();
        zip.write_all(contents.as_bytes()).unwrap();
    }
    let files = MemFiles::default();
    let chooser = Scripted2(vec![(
        "repo-main.ZIP".into(),
        zip.finish().unwrap().into_inner(),
    )]);
    let picker = StagedPicker::new(Box::new(chooser), Arc::new(files.clone()), "input");
    picker.start(PickKind::File);
    let manifest = picker.take_source().unwrap().unwrap();
    assert!(manifest.ends_with("relift.toml"));
    let root = manifest.parent().unwrap();
    let mut input = BuildInput::project(&files, root).unwrap();
    let resolved = BTreeMap::from([("slot1".into(), root.join("source/game.nds"))]);
    let staged = input
        .stage_originals(&files, root, &resolved, &BTreeMap::new())
        .unwrap();
    assert_eq!(staged["slot1"], "source/game.nds");
    assert_eq!(
        files.read(&root.join("mods/example.zip")).unwrap(),
        b"opaque"
    );
    assert!(!files.exists(Path::new("input/repo-main.ZIP")));
}

#[cfg(not(target_arch = "wasm32"))]
#[test]
fn native_git_requires_a_library_and_reports_fetch_errors_once() {
    let picker: &dyn Picker = &NoPicker;
    let mut missing = picker.pick_git("https://example.org/project".into(), None);
    assert!(missing.poll().unwrap_err().contains("Settings"));
    assert_eq!(missing.poll(), Ok(None));
    let mut invalid = picker.pick_git("not a URL".into(), Some("library".into()));
    let deadline = web_time::Instant::now() + std::time::Duration::from_secs(2);
    loop {
        match invalid.poll() {
            Ok(None) => {
                assert!(web_time::Instant::now() < deadline);
                std::thread::yield_now();
            }
            Err(error) => {
                assert!(error.contains("HTTPS"));
                break;
            }
            Ok(Some(_)) => panic!("invalid URL accepted"),
        }
    }
    assert_eq!(invalid.poll(), Ok(None));
    assert_eq!(picker.take_source(), Ok(None));
}

#[cfg(not(target_arch = "wasm32"))]
#[test]
fn native_git_only_publishes_when_accepted() {
    let home = tempfile::tempdir().unwrap();
    let library = home.path().join("library");
    let snapshot = || {
        Ok(BTreeMap::from([(
            "relift.toml".into(),
            b"[game]\nguest='linux'\n".to_vec(),
        )]))
    };

    // Drop after the worker starts but before the blocking download returns.
    let pick = GitPick::default();
    let (started, wait) = std::sync::mpsc::channel();
    let (resume, blocked) = std::sync::mpsc::channel();
    let worker = tasks::spawn(pick.native_worker(library.clone(), move || {
        started.send(()).unwrap();
        blocked.recv().unwrap();
        snapshot()
    }));
    wait.recv().unwrap();
    drop(pick);
    resume.send(()).unwrap();
    worker.join().unwrap();
    assert!(!library.exists());

    // Even a completed but unpolled import is still disposable.
    let pick = GitPick::default();
    pick.native_worker(library.clone(), snapshot)();
    drop(pick);
    assert!(library.read_dir().unwrap().next().is_none());

    let mut accepted = GitPick::default();
    accepted.native_worker(library.clone(), snapshot)();
    let manifest = accepted.poll().unwrap().unwrap();
    assert!(manifest.is_file());
    assert_eq!(accepted.poll(), Ok(None));
    crate::fixture_file(&manifest, b"local edits").unwrap();
    let reuse = GitPick::default();
    reuse.native_worker(library, snapshot)();
    drop(reuse);
    assert_eq!(std::fs::read(manifest).unwrap(), b"local edits");
}

#[derive(Clone, Default)]
struct DeferredPicker {
    file: Arc<Mutex<Option<DeliverFiles>>>,
    git: Arc<Mutex<Option<DeliverGit>>>,
}

impl Chooser for DeferredPicker {
    fn open(&self, _: PickKind, deliver: DeliverFiles) {
        *self.file.lock().unwrap() = Some(deliver);
    }
    fn git(&self, url: String, deliver: DeliverGit) {
        assert_eq!(url, "https://example.org/project");
        *self.git.lock().unwrap() = Some(deliver);
    }
}

#[test]
fn git_handles_own_their_staged_manifest_and_ignore_late_callbacks() {
    let files = MemFiles::default();
    let chooser = DeferredPicker::default();
    let picker = StagedPicker::new(Box::new(chooser.clone()), Arc::new(files.clone()), "input");
    let start = || picker.pick_git("https://example.org/project".into(), None);
    let tree = || {
        Ok(vec![
            ("relift.toml".into(), vec![2]),
            ("src/a".into(), vec![3]),
        ])
    };
    picker.start(PickKind::File);
    let old = start();
    let late = chooser.git.lock().unwrap().take().unwrap();
    drop(old);
    let mut current = start();
    late(tree());
    chooser.file.lock().unwrap().take().unwrap()(vec![("old.gb".into(), vec![1])]);
    assert_eq!(current.poll(), Ok(None));
    assert!(!files.exists(Path::new("input")));
    chooser.git.lock().unwrap().take().unwrap()(tree());
    let manifest = current.poll().unwrap().unwrap();
    assert!(manifest.ends_with("relift.toml"));
    assert_eq!(files.read(&manifest).unwrap(), [2]);
    assert_eq!(files.read(&manifest.with_file_name("src/a")).unwrap(), [3]);
    assert_eq!(current.poll(), Ok(None));
    assert_eq!(picker.take_source(), Ok(None));
    let mut failed = start();
    chooser.git.lock().unwrap().take().unwrap()(Err("offline".into()));
    assert_eq!(failed.poll(), Err("offline".into()));
    assert_eq!(failed.poll(), Ok(None));
}

#[test]
fn git_drop_before_poll_discards_only_the_unclaimed_checkout() {
    let files = MemFiles::default();
    let chooser = DeferredPicker::default();
    let picker = StagedPicker::new(Box::new(chooser.clone()), Arc::new(files.clone()), "input");
    let deliver = |byte| {
        let pick = picker.pick_git("https://example.org/project".into(), None);
        chooser.git.lock().unwrap().take().unwrap()(Ok(vec![
            ("relift.toml".into(), vec![byte]),
            ("src/a".into(), vec![byte]),
        ]));
        pick
    };
    let mut accepted = deliver(1);
    let manifest = accepted.poll().unwrap().unwrap();
    drop(accepted);
    let input = Path::new("input");
    let before = files.list(input).unwrap();
    drop(deliver(2));
    assert_eq!(files.list(input).unwrap(), before);
    picker.cancel();
    assert_eq!(picker.take_source(), Ok(None));
    assert_eq!(files.read(&manifest).unwrap(), [1]);
    assert_eq!(files.read(&manifest.with_file_name("src/a")).unwrap(), [1]);
}

#[test]
fn git_checkout_is_only_delivered_as_a_source() {
    let files = MemFiles::default();
    let picker = StagedPicker::new(
        Box::new(Scripted2(vec![])),
        Arc::new(files.clone()),
        "input",
    );
    let tree = vec![
        ("relift.toml".into(), b"recipe".to_vec()),
        ("mods/test.zip".into(), vec![0, 255]),
    ];
    picker.queue_git(tree.clone()).unwrap();
    assert!(picker.queue_git(tree).is_err());
    assert!(picker.take().is_none());
    let manifest = picker.take_source().unwrap().unwrap();
    assert!(manifest.ends_with("relift.toml"));
    assert_eq!(files.read(&manifest).unwrap(), b"recipe");
    assert_eq!(
        files
            .read(&manifest.with_file_name("mods/test.zip"))
            .unwrap(),
        [0, 255]
    );
    assert!(picker.take_source().unwrap().is_none());
}

#[test]
fn git_projects_follow_archive_path_rules_before_writing() {
    let files = MemFiles::default();
    let picker = StagedPicker::new(
        Box::new(Scripted2(vec![])),
        Arc::new(files.clone()),
        "input",
    );
    for names in [
        vec!["other.toml"],
        vec!["relift.toml", "sub/relift.toml"],
        vec!["relift.toml", "A", "a/b"],
        vec!["relift.toml", "mods/NUL.txt"],
        vec!["relift.toml", "a", "A"],
    ] {
        let tree = names
            .iter()
            .map(|name| (name.to_string(), vec![]))
            .collect();
        assert!(picker.queue_git(tree).is_err(), "{names:?}");
        assert!(!files.exists(Path::new("input")));
    }
}

fn sh(script: &str) -> CliCall {
    CliCall {
        args: vec!["-c".into(), script.into()],
        cwd: None,
    }
}

fn wait(mut pending: Box<dyn Pending>) -> CliOutput {
    for _ in 0..2000 {
        if let Some(out) = pending.poll() {
            return out;
        }
        std::thread::sleep(std::time::Duration::from_millis(5));
    }
    panic!("never finished");
}

#[test]
fn a_cli_call_is_pending_until_the_child_exits_then_reports_output() {
    let cli = ChildCli::new("/bin/sh");
    let mut pending = cli.start(sh("sleep 0.2; printf out; printf err >&2; exit 3"));
    assert!(pending.poll().is_none(), "returned before the child ended");
    let out = wait(pending);
    assert_eq!(out.code, Some(3));
    assert_eq!(
        (out.stdout.as_slice(), out.stderr.as_slice()),
        (&b"out"[..], &b"err"[..])
    );
}

#[test]
fn a_missing_program_reports_a_spawn_failure_not_a_panic() {
    let out = wait(ChildCli::new("/nonexistent/relift").start(sh("")));
    assert_eq!(out.code, None);
    assert!(out.spawn_error.is_some());
}

#[test]
fn a_cli_call_runs_in_its_working_folder() {
    let dir = tempfile::tempdir().unwrap();
    let mut call = sh("pwd");
    call.cwd = Some(dir.path().to_path_buf());
    let out = wait(ChildCli::new("/bin/sh").start(call));
    let shown = String::from_utf8(out.stdout).unwrap();
    assert_eq!(
        std::fs::canonicalize(shown.trim()).unwrap(),
        std::fs::canonicalize(dir.path()).unwrap()
    );
}

#[derive(Default)]
struct Journal(Arc<Mutex<Vec<String>>>);

impl Store for Journal {
    fn put(&self, path: &Path, bytes: &[u8]) {
        self.0
            .lock()
            .unwrap()
            .push(format!("put {} {}", path.display(), bytes.len()));
    }
    fn delete(&self, path: &Path) {
        self.0
            .lock()
            .unwrap()
            .push(format!("delete {}", path.display()));
    }
}

#[test]
fn durable_files_write_behind_to_the_store_but_not_for_staging() {
    let journal = Journal::default();
    let seen = journal.0.clone();
    let files = DurableFiles::new(MemFiles::default(), Arc::new(journal), ["library"]);
    files
        .write(Path::new("library/pad/relift.toml"), b"x")
        .unwrap();
    files.write(Path::new("input/pad.gb"), b"rom").unwrap();
    files.remove(Path::new("library/pad")).unwrap();
    assert_eq!(
        *seen.lock().unwrap(),
        ["put library/pad/relift.toml 1", "delete library/pad"],
        "only the kept folders reach the store"
    );
    assert_eq!(files.read(Path::new("input/pad.gb")).unwrap(), b"rom");
}

#[test]
fn restoring_fills_memory_without_echoing_back_to_the_store() {
    let journal = Journal::default();
    let seen = journal.0.clone();
    let files = DurableFiles::new(MemFiles::default(), Arc::new(journal), ["library"]);
    files.restore(Path::new("library/pad/build/pad.wasm"), b"\0asm");
    assert_eq!(
        files.read(Path::new("library/pad/build/pad.wasm")).unwrap(),
        b"\0asm"
    );
    assert!(seen.lock().unwrap().is_empty());
}

#[test]
fn audio_state_starts_once_clamps_volume_and_keeps_mute_apart() {
    let audio = AudioState::default();
    assert!(!audio.started());
    assert_eq!(audio.volume(), 1.0);
    assert!(!audio.muted());
    audio.start();
    assert!(audio.started());
    audio.set_volume(0.25);
    assert_eq!(audio.volume(), 0.25);
    audio.set_volume(3.0);
    assert_eq!(audio.volume(), 1.0);
    audio.set_volume(-1.0);
    assert_eq!(audio.volume(), 0.0);
    audio.set_volume(f32::NAN);
    assert_eq!(audio.volume(), 0.0);
    audio.set_volume(0.5);
    audio.set_muted(true);
    assert!(audio.muted());
    assert_eq!(audio.volume(), 0.5);
    audio.set_muted(false);
    assert!(!audio.muted());
}

#[test]
fn no_audio_offers_nothing() {
    let audio: &dyn Audio = &NoAudio;
    audio.start();
    audio.set_volume(0.1);
    audio.set_muted(true);
    assert!(!audio.started());
    assert!(!audio.muted());
    assert_eq!(audio.volume(), 1.0);
}

#[test]
fn services_default_has_no_audio_and_hands_it_to_nothing_started() {
    assert!(!Services::default().audio.started());
}
