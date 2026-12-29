use super::{ImportSpec, Spec, build, file_imports::compile, kernel, synth, tiny, unsupported};
use std::time::Duration;

#[test]
fn authored_equeue_imports() {
    let root = tiny::scratch("orbis-equeue-imports");
    let mut failures = Vec::new();
    for (profile, ps5) in [("ps4", false), ("ps5", true)] {
        let code = compile(
            &root,
            "equeue_imports",
            ps5,
            &["--defsym=marker=0x4000", "--defsym=imports=0x4010"],
        );
        let mut video = vec!["sceVideoOutAddFlipEvent".into()];
        if ps5 {
            video.push("sceVideoOutOpen".into());
        }
        let bytes = synth::build_split(
            &Spec {
                code,
                imports: vec![
                    kernel(&[
                        "sceKernelCreateEqueue",
                        "sceKernelDeleteEqueue",
                        "sceKernelWaitEqueue",
                        "sceKernelGetProcessTimeCounter",
                        "_write",
                        "_exit",
                    ]),
                    ImportSpec {
                        library: "libSceVideoOut".into(),
                        library_id: 2,
                        module: "libSceVideoOut".into(),
                        module_id: 2,
                        funcs: video,
                    },
                ],
                ps5_tags: ps5,
                ..Spec::default()
            },
            b"equeue\0",
        );
        for mode in ["lifted", "whole"] {
            let name = format!("{profile}-{mode}");
            let (dir, built) = build(&root, &name, &bytes, mode);
            assert!(built.status.success(), "{name}: {built:?}");
            assert_eq!(dir.join("analysis/0.zst").is_file(), mode == "lifted");
            for (case, label) in ["lifecycle", "named-stop"].into_iter().enumerate() {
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
                let ok = if case == 0 {
                    out.status.code() == Some(37) && out.stdout.is_empty()
                } else {
                    let log = String::from_utf8_lossy(&out.stderr);
                    out.status.code() == Some(70)
                        && out.stdout == b"equeue"
                        && if ps5 {
                            log.contains("sceVideoOutAddFlipEvent: kernel queue error 9")
                        } else {
                            log.contains("orbis-nid")
                                && log.contains("nid 0x1d7ce32bdc88df49")
                                && log.contains("of library libSceVideoOut, module libSceVideoOut is not implemented")
                        }
                };
                eprintln!("{name} equeue-imports {label}: {} ({ok})", out.status);
                if !ok {
                    failures.push(format!("{name} {label}: {out:?}"));
                }
            }
        }
    }
    std::fs::remove_dir_all(root).unwrap();
    assert!(failures.is_empty(), "{}", failures.join("\n"));
}
