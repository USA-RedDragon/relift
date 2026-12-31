use super::{ImportSpec, Spec, file_imports::compile, kernel, synth, tiny};
use crate::orbis_profile::native_profile_refusal;
use std::{
    fs,
    io::{Read, Write},
    os::unix::process::ExitStatusExt,
    path::Path,
    process::Stdio,
    sync::mpsc,
    thread,
    time::Duration,
};

#[test]
fn authored_ps5_save_memory_across_process_exit() {
    let root = tiny::scratch("orbis-save-memory");
    let code = compile(
        &root,
        "save_memory",
        true,
        &[
            "--defsym=imports=0x4800",
            "--defsym=payload=0x4000",
            "--defsym=metadata=0x4200",
        ],
    );
    let library = "libSceSaveData_native";
    let guest = synth::build_split(
        &Spec {
            code,
            imports: vec![
                kernel(&["_exit", "_read", "_write"]),
                ImportSpec {
                    library: library.into(),
                    library_id: 2,
                    module: library.into(),
                    module_id: 2,
                    funcs: [
                        "sceSaveDataInitialize3",
                        "sceSaveDataSetupSaveDataMemory2",
                        "sceSaveDataGetSaveDataMemory2",
                        "sceSaveDataSetSaveDataMemory2",
                        "sceSaveDataSyncSaveDataMemory",
                    ]
                    .map(str::to_owned)
                    .to_vec(),
                },
            ],
            ps5_tags: true,
            ..Spec::default()
        },
        &[0; 0x800],
    );
    let input = root.join("save-app");
    fs::create_dir_all(input.join("sce_sys")).unwrap();
    relift_cache::write_if_changed(
        &input.join("sce_sys/param.json"),
        br#"{"titleId":"TEST00007"}"#,
    )
    .unwrap();
    relift_cache::write_if_changed(&input.join("eboot.bin"), &guest).unwrap();
    let cache = root.join("cache");
    'modes: for mode in ["lifted", "whole"] {
        let project = root.join(mode);
        let save = root.join(format!("save-{mode}"));
        fs::create_dir(&project).unwrap();
        fs::create_dir(&save).unwrap();
        let run = |args: &[&str]| {
            let mut cmd = vec!["--cache-dir", cache.to_str().unwrap(), "-j", "4"];
            cmd.extend_from_slice(args);
            tiny::relift_env(
                &project,
                &cmd,
                &[
                    ("RELIFT_TEST_SEED", "off"),
                    (
                        "RELIFT_ORBIS_WHOLE",
                        if mode == "whole" { "1" } else { "0" },
                    ),
                ],
            )
        };
        let imported = run(&["import", input.to_str().unwrap()]);
        assert!(imported.status.success(), "{mode}: {imported:?}");
        let built = if mode == "whole" {
            run(&["build", "--dev", "--emit.exec", "native"])
        } else {
            run(&["build", "--emit.exec", "lifted"])
        };
        assert!(built.status.success(), "{mode}: {built:?}");
        let dir = cache.join("projects").join(mode).join("build/host");
        assert_eq!(dir.join("analysis/0.zst").is_file(), mode == "lifted");
        let command = |save: &Path, case| {
            let mut cmd = relift_proc::command(dir.join(mode));
            cmd.current_dir(&project)
                .env("RELIFT_SAVE", save)
                .env("XDG_DATA_HOME", save)
                .env("RELIFT_ORBIS_ASSUME", "other,save-memory")
                .args(std::iter::repeat_n("case", case));
            cmd
        };
        for (case, (status, reason)) in [
            (37, ""),
            (37, ""),
            (70, "data offset/length overflow"),
            (70, "param reserved bits"),
            (70, "unmapped data buffer"),
        ]
        .into_iter()
        .enumerate()
        {
            let out =
                tiny::deadline::child_output(&mut command(&save, case), Duration::from_secs(10))
                    .unwrap();
            if mode == "whole" && case == 0 && !std::is_x86_feature_detected!("sse4a") {
                assert_eq!(out.status.code(), Some(70), "{out:?}");
                assert_eq!(
                    native_profile_refusal(&out).as_deref(),
                    Some("missing SSE4a"),
                    "{out:?}"
                );
                assert!(!save.join("ps5-TEST00007/save-memory").exists());
                writeln!(
                    std::io::stderr().lock(),
                    "authored_ps5_save_memory_across_process_exit: whole unavailable: missing SSE4a; lifted passed"
                )
                .unwrap();
                continue 'modes;
            }
            assert_eq!(
                out.status.code(),
                Some(status),
                "{mode} case {case}: {out:?}"
            );
            let log = String::from_utf8_lossy(&out.stderr);
            assert!(log.contains(reason), "{mode} case {case}: {log}");
            assert_eq!(
                log.matches("compatibility-project layouts").count(),
                1,
                "{mode} case {case}: {log}"
            );
        }
        let stored = save.join("ps5-TEST00007/save-memory/u00000001-s00000000");
        let mut expected = vec![0; 2097152];
        expected[7..10].copy_from_slice(&[1, 2, 3]);
        assert_eq!(fs::read(stored.join("memory.bin")).unwrap(), expected);
        assert_eq!(fs::read(stored.join("options.bin")).unwrap(), [3, 0, 0, 0]);
        let param = fs::read(stored.join("param.bin")).unwrap();
        assert_eq!(param.len(), 1328);
        assert_eq!(param[0], b'M');
        assert_eq!(param[1280..1284], [0xcd, 0xab, 0, 0]);

        let interrupted = root.join(format!("interrupted-{mode}"));
        fs::create_dir(&interrupted).unwrap();
        let mut child = command(&interrupted, 5)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .spawn()
            .unwrap();
        let mut stdout = child.stdout.take().unwrap();
        let (send, recv) = mpsc::sync_channel(1);
        let reader = thread::spawn(move || {
            let mut marker = [0];
            let _ = send.send(stdout.read_exact(&mut marker).map(|()| marker));
        });
        let ready = recv.recv_timeout(Duration::from_secs(10));
        let killed = child.kill();
        let status = child.wait().unwrap();
        reader.join().unwrap();
        assert_eq!(
            ready.unwrap().unwrap(),
            *b"!",
            "{mode}: Set completion marker"
        );
        killed.unwrap();
        assert_eq!(status.signal(), Some(9), "{mode}: {status}");
        let reopened =
            tiny::deadline::child_output(&mut command(&interrupted, 1), Duration::from_secs(10))
                .unwrap();
        assert_eq!(
            reopened.status.code(),
            Some(37),
            "{mode} interrupted reopen: {reopened:?}"
        );
    }
    fs::remove_dir_all(root).unwrap();
}
