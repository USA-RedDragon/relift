use super::{Spec, build, file_imports::compile, kernel, synth, tiny, unsupported};
use std::time::Duration;

#[test]
fn authored_vm_imports() {
    let root = tiny::scratch("orbis-vm-imports");
    let mut failures = Vec::new();
    for (profile, ps5) in [("ps4", false), ("ps5", true)] {
        let code = compile(
            &root,
            "vm_imports",
            ps5,
            &["--defsym=label=0x4000", "--defsym=imports=0x4010"],
        );
        let bytes = synth::build_split(
            &Spec {
                code,
                imports: vec![kernel(&[
                    "mmap",
                    "madvise",
                    "munmap",
                    "__error",
                    "sceKernelMprotect",
                    "sceKernelMapFlexibleMemory",
                    "sceKernelMunmap",
                    "_write",
                    "_exit",
                ])],
                ps5_tags: ps5,
                ..Spec::default()
            },
            b"unmap\0prot\0",
        );
        for (mode, fault) in [("lifted", "SIGSEGV"), ("whole", "guest signal 11")] {
            let name = format!("{profile}-{mode}");
            let (dir, built) = build(&root, &name, &bytes, mode);
            assert!(built.status.success(), "{name}: {built:?}");
            assert_eq!(dir.join("analysis/0.zst").is_file(), mode == "lifted");
            for (case, label) in ["mapping", "unmap-fault", "protect", "protect-fault"]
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
                let marker = match case {
                    1 => b"unmap".as_slice(),
                    3 => b"prot".as_slice(),
                    _ => b"".as_slice(),
                };
                let ok = if marker.is_empty() {
                    out.status.code() == Some(37) && out.stdout.is_empty()
                } else {
                    !out.status.success()
                        && out.stdout == marker
                        && String::from_utf8_lossy(&out.stderr).contains(fault)
                };
                eprintln!("{name} vm-imports {label}: {} ({ok})", out.status);
                if !ok {
                    failures.push(format!("{name} {label}: {out:?}"));
                }
            }
        }
    }
    std::fs::remove_dir_all(root).unwrap();
    assert!(failures.is_empty(), "{}", failures.join("\n"));
}
