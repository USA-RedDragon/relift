use super::{Spec, build, file_imports::compile, kernel, synth, tiny, unsupported};
use std::time::Duration;

#[test]
fn authored_thread_imports() {
    let root = tiny::scratch("orbis-thread-imports");
    let mut failures = Vec::new();
    for (profile, ps5) in [("ps4", false), ("ps5", true)] {
        let code = compile(
            &root,
            "thread_imports",
            ps5,
            &["--defsym=state=0x4000", "--defsym=imports=0x4010"],
        );
        let mut names = vec![
            "scePthreadSelf",
            "scePthreadCreate",
            "scePthreadJoin",
            "scePthreadAttrInit",
            "scePthreadAttrDestroy",
            "scePthreadAttrGet",
            "scePthreadAttrSetstacksize",
            "scePthreadAttrGetstackaddr",
            "scePthreadAttrSetschedpolicy",
            "scePthreadAttrGetschedpolicy",
            "scePthreadAttrSetinheritsched",
            "scePthreadAttrGetinheritsched",
            "scePthreadAttrSetschedparam",
            "scePthreadAttrGetschedparam",
            "scePthreadAttrSetaffinity",
            "scePthreadAttrGetaffinity",
            "scePthreadSetprio",
            "scePthreadGetprio",
            "scePthreadSetaffinity",
            "scePthreadGetaffinity",
            "scePthreadRwlockRdlock",
            "scePthreadRwlockWrlock",
            "scePthreadRwlockUnlock",
            "pthread_key_create",
            "pthread_setspecific",
            "pthread_getspecific",
            "pthread_once",
            "pthread_rwlock_rdlock",
            "pthread_rwlock_wrlock",
            "pthread_rwlock_unlock",
            "scePthreadAttrGetdetachstate",
            "_write",
            "_exit",
        ];
        if ps5 {
            names.extend([
                "scePthreadRwlockInit",
                "scePthreadRwlockDestroy",
                "scePthreadRwlockTryrdlock",
                "scePthreadRwlockTrywrlock",
                "scePthreadRwlockTimedrdlock",
                "scePthreadRwlockTimedwrlock",
                "scePthreadKeyDelete",
                "scePthreadKeyCreate",
                "scePthreadSetspecific",
                "scePthreadGetspecific",
                "scePthreadOnce",
                "scePthreadAttrSetguardsize",
                "scePthreadAttrGetstacksize",
                "scePthreadAttrSetdetachstate",
                "pthread_getschedparam",
                "pthread_setschedparam",
            ]);
        }
        let image = synth::build_split(
            &Spec {
                code,
                imports: vec![kernel(&names)],
                ps5_tags: ps5,
                ..Spec::default()
            },
            b"\0\0\0\0\0\0\0\0thread",
        );
        for mode in ["lifted", "whole"] {
            let name = format!("{profile}-{mode}");
            let (dir, built) = build(&root, &name, &image, mode);
            assert!(built.status.success(), "{name}: {built:?}");
            assert_eq!(dir.join("analysis/0.zst").is_file(), mode == "lifted");
            for (case, label) in ["attributes-tls", "rwlock-once", "named-stop", "ps5"]
                .into_iter()
                .enumerate()
                .take(if ps5 { 4 } else { 3 })
            {
                let out = tiny::deadline::child_output(
                    relift_proc::command(dir.join(&name))
                        .current_dir(root.join(&name))
                        .args(std::iter::repeat_n("case", case)),
                    Duration::from_secs(10),
                )
                .unwrap();
                if mode == "whole" && unsupported(&out) {
                    break;
                }
                let ok = if case == 2 {
                    out.status.code() == Some(70)
                        && out.stdout == b"thread"
                        && String::from_utf8_lossy(&out.stderr)
                            .contains("scePthreadCreate: cannot reuse a running thread's stack")
                } else {
                    out.status.code() == Some(37) && out.stdout.is_empty()
                };
                eprintln!("{name} thread-imports {label}: {} ({ok})", out.status);
                if !ok {
                    failures.push(format!("{name} {label}: {out:?}"));
                }
            }
        }
    }
    std::fs::remove_dir_all(root).unwrap();
    assert!(failures.is_empty(), "{}", failures.join("\n"));
}
