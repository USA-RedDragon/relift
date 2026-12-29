use super::{Spec, build, file_imports::compile, kernel, synth, tiny, unsupported};
use std::time::Duration;

#[test]
fn authored_identity_imports() {
    let root = tiny::scratch("orbis-identity-imports");
    let mut failures = Vec::new();
    for (profile, ps5) in [("ps4", false), ("ps5", true)] {
        let code = compile(
            &root,
            "identity_imports",
            ps5,
            &["--defsym=labels=0x4000", "--defsym=imports=0x4010"],
        );
        let mut names = vec![
            "pthread_self",
            "pthread_equal",
            "pthread_join",
            "pthread_detach",
            "scePthreadDetach",
            "scePthreadGetname",
            "scePthreadCreate",
            "pthread_mutex_init",
            "pthread_mutex_lock",
            "pthread_mutex_unlock",
            "pthread_mutex_destroy",
            "sched_yield",
            "_write",
            "_exit",
        ];
        if ps5 {
            names.extend(["scePthreadExit", "scePthreadEqual", "scePthreadGetthreadid"]);
        }
        let bytes = synth::build_split(
            &Spec {
                code,
                imports: vec![kernel(&names)],
                ps5_tags: ps5,
                ..Spec::default()
            },
            b"identity\0",
        );
        for mode in ["lifted", "whole"] {
            let name = format!("{profile}-{mode}");
            let (dir, built) = build(&root, &name, &bytes, mode);
            assert!(built.status.success(), "{name}: {built:?}");
            assert_eq!(dir.join("analysis/0.zst").is_file(), mode == "lifted");
            for (case, label) in ["join", "detach", "named-stop", "explicit-exit"]
                .into_iter()
                .enumerate()
                .take(if ps5 { 4 } else { 2 })
            {
                let out = tiny::deadline::child_output(
                    relift_proc::command(dir.join(&name))
                        .current_dir(root.join(&name))
                        .env("RELIFT_VIDEO", "headless")
                        .args(std::iter::repeat_n("case", case)),
                    Duration::from_secs(10),
                )
                .unwrap();
                if mode == "whole" && unsupported(&out) {
                    break;
                }
                let ok = if case == 2 {
                    out.status.code() == Some(70)
                        && out.stdout == b"identity"
                        && String::from_utf8_lossy(&out.stderr)
                            .contains("scePthreadExit: main-thread exit is not supported")
                } else {
                    out.status.code() == Some(37) && out.stdout.is_empty()
                };
                eprintln!("{name} identity-imports {label}: {} ({ok})", out.status);
                if !ok {
                    failures.push(format!("{name} {label}: {out:?}"));
                }
            }
        }
    }
    std::fs::remove_dir_all(root).unwrap();
    assert!(failures.is_empty(), "{}", failures.join("\n"));
}
