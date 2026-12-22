//! Exercise the native worker, not just the picker: the user can change the
//! selected file between reviewing a project and starting a queued job.
use super::Backend;
use crate::{fixture_file, BuildRequest, Inputs, JobState, QueueSink};
use relift_nds_formats::checksum::{hex, sha256};
use std::fs;

enum Case {
    Missing,
    Mismatch,
    Verified,
}

#[test]
fn missing_project_input_stops_before_spawn() {
    check(Case::Missing);
}

#[test]
fn changed_selection_cannot_fall_back_to_a_good_import() {
    check(Case::Mismatch);
}

#[test]
fn verified_selection_reaches_build_without_rewriting_the_project() {
    check(Case::Verified);
}

fn check(case: Case) {
    for (guest, key, name, imported, metadata) in [
        (
            "gba",
            "rom",
            "game.gba",
            "rom.gba",
            "game_code='ABCD'\nversion=0\n",
        ),
        ("linux", "program", "app", "program", ""),
    ] {
        let dir = tempfile::tempdir().unwrap();
        let root = dir.path();
        let project = root.join("shared project");
        let manifest = project.join("relift.toml");
        let picked = root.join(format!("my copy of {name}"));
        let cached = project.join("cache").join(imported);
        let marker = root.join("ran");
        let mut bytes = b"original".to_vec();
        if guest == "gba" {
            bytes.resize(0xc0, 0);
            bytes[0xac..0xb0].copy_from_slice(b"ABCD");
        }
        let digest = hex(&sha256(&bytes));
        let recipe = format!("# Keep this comment\n[game]\nguest='{guest}'\ntitle='Demo'\n{metadata}import_dir='cache'\n{key}='originals/{name}'\n{key}_sha256='{digest}'\n");
        fs::create_dir(&project).unwrap();
        fixture_file(&manifest, &recipe).unwrap();
        let originals = match case {
            Case::Missing => Default::default(),
            Case::Mismatch | Case::Verified => {
                fixture_file(&picked, &bytes).unwrap();
                [(format!("game.{key}"), picked.clone())].into()
            }
        };
        let inputs = Inputs::new(&project, guest, None, None, vec![]).unwrap();
        let request = BuildRequest {
            cache_namespace: None,
            project: project.clone(),
            source: None,
            originals,
            inputs: Some(inputs),
            library: None,
            title: "Demo".into(),
            commands: vec![vec!["build".into()]],
            target_ms: vec![],
            host_dir: None,
            targets: String::new(),
            runtime: String::new(),
            kind: crate::platform::BuildKind::Game,
            web_jobs: 0,
        };
        if matches!(case, Case::Mismatch) {
            fs::create_dir(project.join("cache")).unwrap();
            fixture_file(&cached, &bytes).unwrap();
            fixture_file(&picked, b"modified").unwrap();
        }
        let backend = Backend::new(vec![], Some(probe()));
        let id = backend.enqueue("Demo", "", &["input-probe.sh".into(), "build".into()]);
        backend.queue.lock().unwrap().job_mut(id).unwrap().request = Some(request);
        backend.start_worker().unwrap().join().unwrap();
        let job = backend.job(id).unwrap();
        let state = job.state();
        assert_eq!(fs::read_to_string(&manifest).unwrap(), recipe);
        assert_eq!(
            fs::read_dir(&project).unwrap().count(),
            if matches!(case, Case::Mismatch) { 2 } else { 1 }
        );
        assert!(!project.join("originals").exists());
        if matches!(case, Case::Mismatch) {
            assert_eq!(fs::read(&cached).unwrap(), bytes);
            assert_eq!(fs::read(&picked).unwrap(), b"modified");
        } else {
            assert!(!project.join("cache").exists());
        }
        match case {
            Case::Missing | Case::Mismatch => {
                assert!(!marker.exists(), "{guest}: build ran: {state:?}");
                assert!(matches!(state, JobState::Failed(_)), "{guest}: {state:?}");
                if matches!(case, Case::Mismatch) {
                    assert!(
                        matches!(state, JobState::Failed(e) if e.contains("SHA-256")),
                        "{guest}: {state:?}"
                    );
                }
            }
            Case::Verified => {
                assert_eq!(state, &JobState::Done, "{guest}");
                assert_eq!(fs::read(&picked).unwrap(), bytes);
                assert_eq!(
                    fs::read_to_string(marker).unwrap(),
                    format!("--original\ngame.{key}\n{}\nbuild\n", picked.display())
                );
                assert_eq!(fs::read(root.join("bytes")).unwrap(), bytes);
            }
        }
    }
}

pub(super) fn probe() -> std::path::PathBuf {
    std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/fixtures/input-probe.sh")
}
