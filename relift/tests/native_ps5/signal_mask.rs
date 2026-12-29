use super::{Spec, build_runtime, file_imports::compile, kernel, synth, tiny};
use crate::orbis_profile::native_profile_refusal;
use std::{fs, time::Duration};

#[test]
fn authored_signal_masks() {
    let root = tiny::scratch("orbis-signal-mask");
    let mut failures = Vec::new();
    let runtime =
        std::env::var_os("RELIFT_SIGNAL_MASK_PROOF_RUNTIME").map(std::path::PathBuf::from);
    for (profile, ps5) in [("ps4", false), ("ps5", true)] {
        let code = compile(&root, "signal_mask", ps5, &["--defsym=imports=0x4010"]);
        let mut names = vec!["sigprocmask", "__error", "_exit"];
        if ps5 {
            names.push("_sigprocmask");
        }
        let image = synth::build_split(
            &Spec {
                code,
                imports: vec![kernel(&names)],
                ps5_tags: ps5,
                ..Spec::default()
            },
            &[0; 16],
        );
        for mode in ["lifted", "whole"] {
            let name = format!("{profile}-{mode}");
            let (dir, built) = build_runtime(&root, &name, &image, mode, runtime.as_deref());
            assert!(built.status.success(), "{built:?}");
            assert_eq!(dir.join("analysis/0.zst").is_file(), mode == "lifted");
            let imports = &["sigprocmask", "_sigprocmask"][..if ps5 { 2 } else { 1 }];
            for (case, &label) in imports.iter().enumerate() {
                let out = tiny::deadline::child_output(
                    relift_proc::command(dir.join(&name))
                        .current_dir(root.join(&name))
                        .args(std::iter::repeat_n("case", case)),
                    Duration::from_secs(10),
                )
                .unwrap();
                if case == 0
                    && mode == "whole"
                    && let Some(reason) = native_profile_refusal(&out)
                {
                    for label in &imports[case..] {
                        relift_build::skip_optional_test(&format!("{name} {label}: {reason}"));
                    }
                    break;
                }
                let expected = if case == 0 { 37 } else { 137 };
                let ok = out.status.code() == Some(expected) && out.stdout.is_empty();
                eprintln!("{name} signal-mask {label}: {} ({ok})", out.status);
                if !ok {
                    failures.push(format!("{name} {label}: {out:?}"));
                }
            }
        }
    }
    fs::remove_dir_all(root).unwrap();
    assert!(failures.is_empty(), "{}", failures.join("\n"));
}
