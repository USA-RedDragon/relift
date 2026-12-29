use super::{ImportSpec, Spec, build_runtime, file_imports::compile, kernel, synth, tiny};
use crate::orbis_profile::native_profile_refusal;
use std::{fs, time::Duration};

#[test]
fn authored_sysmodule_imports() {
    let root = tiny::scratch("orbis-sysmodule-imports");
    let mut failures = Vec::new();
    let runtime = std::env::var_os("RELIFT_SYSMODULE_PROOF_RUNTIME").map(std::path::PathBuf::from);
    let code = compile(&root, "sysmodule", true, &["--defsym=imports=0x4010"]);
    let image = synth::build_split(
        &Spec {
            code,
            imports: vec![
                kernel(&["_exit"]),
                ImportSpec {
                    library: "libSceSysmodule".into(),
                    library_id: 2,
                    module: "libSceSysmodule".into(),
                    module_id: 2,
                    funcs: [
                        "sceSysmoduleIsLoaded",
                        "sceSysmoduleLoadModule",
                        "sceSysmoduleUnloadModule",
                    ]
                    .map(str::to_owned)
                    .to_vec(),
                },
            ],
            ps5_tags: true,
            ..Spec::default()
        },
        &[0; 16],
    );
    for mode in ["lifted", "whole"] {
        let name = format!("ps5-{mode}");
        let (dir, built) = build_runtime(&root, &name, &image, mode, runtime.as_deref());
        assert!(built.status.success(), "{built:?}");
        assert_eq!(dir.join("analysis/0.zst").is_file(), mode == "lifted");
        let cases = ["png-refcount", "invalid-id", "status-only-load"];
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
            let ok = match case {
                0 => out.status.code() == Some(37),
                1 => out.status.code() == Some(38),
                _ => {
                    out.status.code() == Some(70)
                        && String::from_utf8_lossy(&out.stderr)
                            .contains("sceSysmoduleLoadModule: module transition is not verified")
                }
            } && out.stdout.is_empty();
            eprintln!("{name} sysmodule {label}: {} ({ok})", out.status);
            if !ok {
                failures.push(format!("{name} {label}: {out:?}"));
            }
        }
    }
    fs::remove_dir_all(root).unwrap();
    assert!(failures.is_empty(), "{}", failures.join("\n"));
}
