use super::{Spec, build, kernel, synth, tiny, unsupported, virtuals::assemble};
use std::time::Duration;

#[test]
fn startup_synchronization() {
    let root = tiny::scratch("orbis-startup-sync");
    let image = assemble(&root, "startup_sync.S");
    let mut failures = Vec::new();
    for (profile, ps5_tags) in [("ps4", false), ("ps5", true)] {
        let bytes = synth::build_split(
            &Spec {
                code: image[..0x4000].to_vec(),
                imports: vec![kernel(&[
                    "scePthreadMutexattrInit",
                    "scePthreadMutexattrSettype",
                    "scePthreadMutexattrDestroy",
                    "scePthreadMutexInit",
                    "scePthreadMutexDestroy",
                    "scePthreadMutexLock",
                    "scePthreadMutexUnlock",
                    "scePthreadCondInit",
                    "scePthreadCondTimedwait",
                    "scePthreadCondSignal",
                    "scePthreadCondDestroy",
                    "scePthreadCreate",
                    "scePthreadJoin",
                    "sceKernelCreateEventFlag",
                    "sceKernelDeleteEventFlag",
                    "sceKernelSetEventFlag",
                    "sceKernelPollEventFlag",
                    "sceKernelWaitEventFlag",
                    "sceKernelCreateSema",
                    "sceKernelDeleteSema",
                    "sceKernelSignalSema",
                    "sceKernelPollSema",
                    "sceKernelWaitSema",
                    "_write",
                    "_exit",
                ])],
                ps5_tags,
                ..Spec::default()
            },
            &image[0x4000..0x4100],
        );
        for mode in ["lifted", "whole"] {
            let name = format!("{profile}-{mode}");
            let (dir, built) = build(&root, &name, &bytes, mode);
            assert!(built.status.success(), "{name}: {built:?}");
            assert_eq!(dir.join("analysis/0.zst").is_file(), mode == "lifted");
            for (case, (description, stop)) in [
                ("mutex-cond", None),
                ("event", None),
                ("semaphore", None),
                (
                    "cond-attr",
                    Some((
                        "orbis-pthread",
                        "scePthreadCondInit: non-default attributes are not implemented",
                    )),
                ),
                (
                    "event-priority",
                    Some((
                        "orbis-sync",
                        "sceKernelCreateEventFlag: unsupported attribute 0x22 (priority or shared)",
                    )),
                ),
                (
                    "semaphore-priority",
                    Some((
                        "orbis-sync",
                        "sceKernelCreateSema: unsupported attribute 0x2 (priority or shared)",
                    )),
                ),
            ]
            .into_iter()
            .enumerate()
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
                let log = String::from_utf8_lossy(&out.stderr);
                let ok = match stop {
                    Some((kind, reason)) => {
                        out.status.code() == Some(70)
                            && out.stdout == b"sync"
                            && log.contains(kind)
                            && log.contains(reason)
                    }
                    None => out.status.code() == Some(37) && out.stdout.is_empty(),
                };
                eprintln!("{name} startup-sync {description}: {} ({ok})", out.status);
                if !ok {
                    failures.push(format!("{name} {description}: {out:?}"));
                }
            }
        }
    }
    std::fs::remove_dir_all(root).unwrap();
    assert!(failures.is_empty(), "{}", failures.join("\n"));
}
