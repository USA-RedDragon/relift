use super::{ImportSpec, Spec, build_runtime, file_imports::compile, kernel, synth, tiny};
use crate::orbis_profile::native_profile_refusal;
use std::{fs, time::Duration};

#[test]
fn authored_random_import() {
    let root = tiny::scratch("orbis-random-import");
    let mut failures = Vec::new();
    let runtime = std::env::var_os("RELIFT_RANDOM_PROOF_RUNTIME").map(std::path::PathBuf::from);
    for (profile, ps5) in [("ps4", false), ("ps5", true)] {
        let code = compile(&root, "random", ps5, &["--defsym=imports=0x4010"]);
        let image = synth::build_split(
            &Spec {
                code,
                imports: vec![
                    kernel(&["_exit"]),
                    ImportSpec {
                        library: "libSceRandom".into(),
                        library_id: 2,
                        module: "libSceRandom".into(),
                        module_id: 2,
                        funcs: vec!["sceRandomGetRandomNumber".into()],
                    },
                ],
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
            let cases = ["guarded-buffer", "unwritable-stop"];
            for (case, label) in cases.into_iter().enumerate() {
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
                    for label in &cases[case..] {
                        relift_build::skip_optional_test(&format!("{name} {label}: {reason}"));
                    }
                    break;
                }
                let ok = if case == 0 {
                    out.status.code() == Some(37)
                } else {
                    out.status.code() == Some(70)
                        && String::from_utf8_lossy(&out.stderr)
                            .contains("sceRandomGetRandomNumber: unwritable destination")
                } && out.stdout.is_empty();
                eprintln!("{name} random {label}: {} ({ok})", out.status);
                if !ok {
                    failures.push(format!("{name} {label}: {out:?}"));
                }
            }
        }
    }
    fs::remove_dir_all(root).unwrap();
    assert!(failures.is_empty(), "{}", failures.join("\n"));
}
