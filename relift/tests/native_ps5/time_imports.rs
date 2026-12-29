use super::{Spec, build, file_imports::compile, kernel, synth, tiny, unsupported};
use std::time::Duration;

#[test]
fn authored_time_imports() {
    let root = tiny::scratch("orbis-time-imports");
    let mut failures = Vec::new();
    for (profile, ps5) in [("ps4", false), ("ps5", true)] {
        let code = compile(
            &root,
            "time_imports",
            ps5,
            &["--defsym=marker=0x4000", "--defsym=imports=0x4010"],
        );
        let mut names = vec![
            "sceKernelReadTsc",
            "sceKernelGetTscFrequency",
            "sceKernelGetProcessTimeCounter",
            "sceKernelGetProcessTimeCounterFrequency",
            "sceKernelClockGettime",
            "sceKernelGettimeofday",
            "sceKernelNanosleep",
            "nanosleep",
            "__error",
            "_write",
            "_exit",
        ];
        if ps5 {
            names.extend([
                "sceKernelClockGetres",
                "clock_gettime",
                "clock_getres",
                "gettimeofday",
            ]);
        }
        let image = synth::build_split(
            &Spec {
                code,
                imports: vec![kernel(&names)],
                ps5_tags: ps5,
                ..Spec::default()
            },
            b"time",
        );
        for mode in ["lifted", "whole"] {
            let name = format!("{profile}-{mode}");
            let (dir, built) = build(&root, &name, &image, mode);
            assert!(built.status.success(), "{name}: {built:?}");
            assert_eq!(dir.join("analysis/0.zst").is_file(), mode == "lifted");
            for (case, label) in ["shared", "named-stop", "ps5"]
                .into_iter()
                .enumerate()
                .take(if ps5 { 3 } else { 2 })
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
                let ok = if case == 1 {
                    out.status.code() == Some(70)
                        && out.stdout == b"time"
                        && String::from_utf8_lossy(&out.stderr)
                            .contains("sceKernelClockGettime: unsupported clock ID 0x7f")
                } else {
                    out.status.code() == Some(37) && out.stdout.is_empty()
                };
                eprintln!("{name} time-imports {label}: {} ({ok})", out.status);
                if !ok {
                    failures.push(format!("{name} {label}: {out:?}"));
                }
            }
        }
    }
    std::fs::remove_dir_all(root).unwrap();
    assert!(failures.is_empty(), "{}", failures.join("\n"));
}
