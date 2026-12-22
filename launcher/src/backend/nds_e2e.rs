//! RELIFT_TEST_CLI=/absolute/path/to/relift cargo test --lib nds_e2e -- --ignored
use super::Backend;
use crate::{fixture_file, BuildRequest, Inputs, JobState, QueueEvent, QueueSink};
use relift_nds_formats::checksum;
use std::{env, fs, path::PathBuf, time::Duration};
use web_time::Instant;

#[path = "../../tests/fixtures/nds.rs"]
mod nds;
use nds::cartridge;

#[test]
#[ignore = "requires RELIFT_TEST_CLI built from this checkout and a native toolchain"]
fn external_original() {
    exercise(false, "backend::nds_e2e::external_original");
}

#[test]
#[ignore = "requires RELIFT_TEST_CLI built from this checkout and a native toolchain"]
fn slot1_restart() {
    exercise(true, "backend::nds_e2e::slot1_restart");
}

fn exercise(slot1: bool, test: &str) {
    let mut rom = cartridge();
    if slot1 {
        // ARM9 sends a single byte before spinning. ARM7 still powers off.
        let offset = u32::from_le_bytes(rom[0x20..0x24].try_into().unwrap()) as usize;
        let words = [
            0xe3a00301u32,
            0xe2800e1a, // r0 = 0x040001a0 (AUXSPICNT)
            0xe3a01a0a,
            0xe1c010b0, // AUXSPICNT = 0xa000 (enable, serial)
            0xe3a01055,
            0xe1c010b2, // AUXSPIDATA = 0x55
            0xeafffffe,
        ];
        for (slot, word) in rom[offset..].as_chunks_mut::<4>().0.iter_mut().zip(words) {
            slot.copy_from_slice(&word.to_le_bytes());
        }
        relift_nds_formats::synth::fix_crcs(&mut rom);
    }
    let digest = checksum::hex(&checksum::sha256(&rom));
    let mut recipe = format!("# Distributed project\n[game]\nguest='nds'\ntitle='Shared'\nrom_sha256='{digest}'\n[nds]\nmax_ticks=3000000\n");
    if slot1 {
        recipe.push_str("\n[nds.slot1]\nsources=['slot1.c']\n");
    }
    // Separate processes isolate player settings and make the second launch cold.
    match env::var("RELIFT_TEST_NDS_PHASE").as_deref() {
        Ok("build") => return build_and_launch(&rom, &recipe, slot1),
        Ok("cold") => {
            return launch(&mut Backend::new(
                vec![env::current_dir().unwrap().join("shared/build/host")],
                None,
            ))
        }
        _ => (),
    }
    let dir = tempfile::tempdir().unwrap();
    let root = dir.path();
    let cli = PathBuf::from(env::var_os("RELIFT_TEST_CLI").expect("set RELIFT_TEST_CLI"))
        .canonicalize()
        .unwrap();
    let phases: &[&str] = if slot1 {
        &["build", "cold", "cold"]
    } else {
        &["build", "cold"]
    };
    for (count, &phase) in phases.iter().enumerate() {
        let out = relift_proc::command(env::current_exe().unwrap())
            .current_dir(root)
            .args(["--ignored", "--exact", test, "--nocapture"])
            .env("RELIFT_TEST_NDS_PHASE", phase)
            .env("RELIFT_TEST_CLI", &cli)
            .env("XDG_DATA_HOME", root.join("data"))
            .env("XDG_CONFIG_HOME", root.join("config"))
            .env("XDG_CACHE_HOME", root.join("xdg-cache"))
            .env("RELIFT_VIDEO", "headless")
            .env_remove("RELIFT_NDS_ROM")
            .output()
            .unwrap();
        assert!(out.status.success(), "{phase}: {out:?}");
        let stderr = String::from_utf8_lossy(&out.stderr);
        eprintln!("{phase}: {stderr}");
        assert!(
            stderr.contains("relift-nds: the program turned the console off at tick"),
            "{out:?}"
        );
        assert_eq!(
            fs::read_to_string(root.join("shared/relift.toml")).unwrap(),
            recipe
        );
        if slot1 {
            assert_eq!(stderr.matches("slot1: ").count(), 1);
            assert!(stderr
                .lines()
                .any(|l| l == format!("slot1: tx=85 count={count}")));
            let saved = fs::read(root.join("shared/build/host/Shared.sav")).unwrap();
            assert_eq!(saved, [0xc1, count as u8 + 1, 0xc3]);
            eprintln!("{phase}: Shared.sav = {saved:02x?}");
            if phase == "build" {
                fs::remove_file(root.join("shared/slot1.c")).unwrap();
            }
        }
        if phase == "build" {
            fs::remove_file(root.join("my original.nds")).unwrap();
            fs::remove_dir_all(root.join("cache")).unwrap();
        }
    }
}

fn build_and_launch(rom: &[u8], recipe: &str, slot1: bool) {
    let cli = PathBuf::from(env::var_os("RELIFT_TEST_CLI").unwrap());
    let runtime = PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .join("../runtime")
        .canonicalize()
        .unwrap();
    let root = env::current_dir().unwrap();
    let project = root.join("shared");
    fs::create_dir(&project).unwrap();
    let original = root.join("my original.nds");
    let cache = root.join("cache");
    let manifest = project.join("relift.toml");
    fixture_file(&manifest, recipe).unwrap();
    if slot1 {
        fixture_file(
            project.join("slot1.c"),
            include_str!("../../tests/fixtures/slot1.c"),
        )
        .unwrap();
    }
    let mut backend = Backend::new(vec![], Some(cli));
    let request = BuildRequest {
        cache_namespace: None,
        source: None,
        originals: [("game.rom".into(), original.clone())].into(),
        inputs: Some(Inputs::new(&project, "nds", None, None, vec![]).unwrap()),
        title: "Shared".into(),
        project: project.clone(),
        library: None,
        kind: crate::platform::BuildKind::Game,
        web_jobs: 0,
        host_dir: Some(cache.join("projects/shared/build/host")),
        target_ms: vec![],
        targets: "host".into(),
        runtime: String::new(),
        commands: vec![vec![
            "build".into(),
            "--target".into(),
            "host".into(),
            "--runtime-dir".into(),
            runtime.to_str().unwrap().into(),
            "--cache-dir".into(),
            cache.to_str().unwrap().into(),
            "-j".into(),
            "2".into(),
            "--package.appimage".into(),
            "never".into(),
        ]],
    };

    let mut wrong = rom.to_vec();
    *wrong.last_mut().unwrap() ^= 1;
    fixture_file(&original, &wrong).unwrap();
    let error = backend.submit(&request).unwrap_err();
    assert!(
        error.contains("game.rom") && error.contains("SHA-256"),
        "{error}"
    );
    assert!(backend.jobs().is_empty(), "wrong ROM queued for a worker");
    assert!(!cache.exists());
    assert!(!project.join("build").exists());
    assert_eq!(fs::read_to_string(&manifest).unwrap(), recipe);
    assert_eq!(fs::read(&original).unwrap(), wrong);

    // Offline runs can seed the CLI's pinned font inputs after checking rejection.
    if let Some(root) = env::var_os("RELIFT_TEST_FONT_CACHE") {
        let fonts = "sdk/fonts/Sans2.004";
        let source = PathBuf::from(root).join(fonts);
        let dest = cache.join(fonts);
        fs::create_dir_all(&dest).unwrap();
        for name in ["jisx0213-2004-std.txt", "NotoSansJP-VF.ttf"] {
            let input = source.join(name);
            let output = dest.join(name);
            fixture_file(&output, fs::read(&input).unwrap()).unwrap();
            fs::set_permissions(output, input.metadata().unwrap().permissions()).unwrap();
        }
    }

    // Retry the same request with the selected file corrected.
    fixture_file(&original, rom).unwrap();
    let id = backend.submit(&request).unwrap();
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
    assert_eq!(fs::read(&original).unwrap(), rom);
    backend
        .register_output(&project.join("build/host/shared"))
        .unwrap();
    launch(&mut backend);
}

fn launch(backend: &mut Backend) {
    let [game] = backend.library().entries.as_slice() else {
        panic!("{:?}", backend.library())
    };
    assert_eq!(game.title, "Shared");
    let id = game.id.to_string();
    backend.send(QueueEvent::Launch(id.clone()));
    let mut child = backend
        .running
        .remove(&id)
        .expect("launcher spawned the game");
    let deadline = Instant::now() + Duration::from_secs(30);
    loop {
        if let Some(status) = child.try_wait().unwrap() {
            assert!(status.success(), "{status}");
            break;
        }
        if Instant::now() > deadline {
            let _ = child.kill();
            let _ = child.wait();
            panic!("guest did not power off");
        }
        std::thread::park_timeout(Duration::from_millis(20));
    }
}
