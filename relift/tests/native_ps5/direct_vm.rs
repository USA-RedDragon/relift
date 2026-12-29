use super::{Spec, build, file_imports::compile, kernel, synth, tiny, unsupported};
use std::{fs, path::Path, time::Duration};

fn stack_report(dir: &Path) -> bool {
    let Ok(entries) = fs::read_dir(dir) else {
        return false;
    };
    let reports: Vec<_> = entries
        .map(|entry| entry.unwrap().path())
        .filter(|path| {
            path.file_name()
                .unwrap()
                .to_string_lossy()
                .starts_with("relift-stop-")
        })
        .collect();
    reports.len() == 1
        && fs::read_to_string(&reports[0])
            .unwrap()
            .contains("alignment (stack)=0x0000000000010000")
}

#[test]
fn authored_direct_vm() {
    let root = tiny::scratch("orbis-direct-vm");
    let code = compile(
        &root,
        "direct_vm",
        true,
        &["--defsym=label=0x4000", "--defsym=imports=0x4010"],
    );
    let bytes = synth::build_split(
        &Spec {
            code,
            imports: vec![kernel(&[
                "sceKernelGetDirectMemorySize",
                "sceKernelAllocateDirectMemory",
                "sceKernelAllocateMainDirectMemory",
                "sceKernelReserveVirtualRange",
                "sceKernelMapDirectMemory",
                "sceKernelMapDirectMemory2",
                "sceKernelMtypeprotect",
                "sceKernelReleaseDirectMemory",
                "sceKernelMunmap",
                "sceKernelMapFlexibleMemory",
                "_write",
                "_exit",
            ])],
            ps5_tags: true,
            ..Spec::default()
        },
        b"direct\0",
    );
    let mut failures = Vec::new();
    for mode in ["lifted", "whole"] {
        let (dir, built) = build(&root, mode, &bytes, mode);
        assert!(built.status.success(), "{mode}: {built:?}");
        assert_eq!(dir.join("analysis/0.zst").is_file(), mode == "lifted");
        let reports = root.join(format!("reports-{mode}"));
        for (case, label) in ["lifecycle", "type", "map2-stop"].into_iter().enumerate() {
            let out = tiny::deadline::child_output(
                relift_proc::command(dir.join(mode))
                    .current_dir(root.join(mode))
                    .env("RELIFT_REPORT_DIR", &reports)
                    .args(std::iter::repeat_n("case", case)),
                Duration::from_secs(10),
            )
            .unwrap();
            if mode == "whole" && unsupported(&out) {
                break;
            }
            let ok = if case == 2 {
                out.status.code() == Some(70)
                    && out.stdout == b"direct"
                    && String::from_utf8_lossy(&out.stderr)
                        .contains("sceKernelMapDirectMemory2: PS5 mapping contract is not verified")
                    && stack_report(&reports)
            } else {
                out.status.code() == Some(37) && out.stdout.is_empty()
            };
            eprintln!("ps5-{mode} direct-vm {label}: {} ({ok})", out.status);
            if !ok {
                failures.push(format!("{mode} {label}: {out:?}"));
            }
        }
    }
    fs::remove_dir_all(root).unwrap();
    assert!(failures.is_empty(), "{}", failures.join("\n"));
}
