use super::{Spec, build, kernel, synth, tiny, unsupported, virtuals::assemble};
use std::time::Duration;

#[test]
fn flexible_protection() {
    let root = tiny::scratch("orbis-flexible");
    let image = assemble(&root, "flexible.S");
    let mut failures = Vec::new();
    for (profile, ps5) in [("ps4", false), ("ps5", true)] {
        let bytes = synth::build_split(
            &Spec {
                code: image[..0x4000].to_vec(),
                imports: vec![kernel(&[
                    "sceKernelMapNamedFlexibleMemory",
                    "sceKernelMapFlexibleMemory",
                    "sceKernelQueryMemoryProtection",
                    "sceKernelVirtualQuery",
                    "sceKernelMunmap",
                    "_exit",
                    "_write",
                ])],
                ps5_tags: ps5,
                ..Spec::default()
            },
            &image[0x4000..0x4100],
        );
        for (mode, fault) in [("lifted", "SIGSEGV"), ("whole", "guest signal 11")] {
            let name = format!("{profile}-{mode}");
            let (dir, built) = build(&root, &name, &bytes, mode);
            assert!(built.status.success(), "{name}: {built:?}");
            assert_eq!(dir.join("analysis/0.zst").is_file(), mode == "lifted");
            for (case, description) in ["named-rw", "unnamed-rw", "named-ro", "unnamed-ro"]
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
                let ok = if case < 2 {
                    out.status.code() == Some(37)
                } else {
                    !out.status.success() && out.stdout == b"authored" && log.contains(fault)
                };
                eprintln!("{name} {description}: {} ({ok})", out.status);
                if !ok {
                    failures.push(format!("{name} {description}: {out:?}"));
                }
            }
        }
    }
    std::fs::remove_dir_all(root).unwrap();
    assert!(failures.is_empty(), "{}", failures.join("\n"));
}
