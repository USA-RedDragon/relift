use super::{Spec, build, file_imports::compile, kernel, synth, tiny, unsupported};
use std::time::Duration;

#[test]
fn authored_cond_imports() {
    let root = tiny::scratch("orbis-cond-imports");
    let mut failures = Vec::new();
    for (profile, ps5) in [("ps4", false), ("ps5", true)] {
        let code = compile(
            &root,
            "cond_imports",
            ps5,
            &["--defsym=marker=0x4000", "--defsym=imports=0x4010"],
        );
        let mut names = vec![
            "pthread_mutexattr_init",
            "pthread_mutexattr_settype",
            "pthread_mutexattr_destroy",
            "pthread_mutex_init",
            "pthread_mutex_destroy",
            "pthread_mutex_lock",
            "pthread_mutex_unlock",
            "scePthreadCondInit",
            "pthread_cond_destroy",
            "pthread_cond_signal",
            "pthread_cond_broadcast",
            "pthread_cond_wait",
            "pthread_cond_timedwait",
            "scePthreadCondWait",
            "scePthreadCondBroadcast",
            "scePthreadCreate",
            "scePthreadJoin",
            "sceKernelClockGettime",
            "_write",
            "_exit",
        ];
        if ps5 {
            names.push("scePthreadMutexTimedlock");
        }
        let bytes = synth::build_split(
            &Spec {
                code,
                imports: vec![kernel(&names)],
                ps5_tags: ps5,
                ..Spec::default()
            },
            b"cond\0",
        );
        for mode in ["lifted", "whole"] {
            let name = format!("{profile}-{mode}");
            let (dir, built) = build(&root, &name, &bytes, mode);
            assert!(built.status.success(), "{name}: {built:?}");
            assert_eq!(dir.join("analysis/0.zst").is_file(), mode == "lifted");
            for (case, label) in [
                "mutex-attributes",
                "posix-cond",
                "sce-cond",
                "named-stop",
                "timed-mutex",
            ]
            .into_iter()
            .enumerate()
            .take(if ps5 { 5 } else { 4 })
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
                let ok = if case == 3 {
                    out.status.code() == Some(70)
                        && out.stdout == b"cond"
                        && String::from_utf8_lossy(&out.stderr).contains(
                            "scePthreadCondInit: non-default attributes are not implemented",
                        )
                } else {
                    out.status.code() == Some(37) && out.stdout.is_empty()
                };
                eprintln!("{name} cond-imports {label}: {} ({ok})", out.status);
                if !ok {
                    failures.push(format!("{name} {label}: {out:?}"));
                }
            }
        }
    }
    std::fs::remove_dir_all(root).unwrap();
    assert!(failures.is_empty(), "{}", failures.join("\n"));
}
