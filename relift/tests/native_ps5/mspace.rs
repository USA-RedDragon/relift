use super::{ImportSpec, Spec, build, kernel, synth, tiny, unsupported};
use std::{fs, path::Path, time::Duration};

fn image(root: &Path) -> Vec<u8> {
    let sources = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/native_ps5");
    let run = |tool, args: &[&str]| {
        let out = relift_proc::command(tool)
            .args(args)
            .current_dir(root)
            .output()
            .unwrap();
        assert!(out.status.success(), "{tool}: {out:?}");
    };
    run(
        "clang",
        &[
            "-c",
            sources.join("mspace.S").to_str().unwrap(),
            "-o",
            "entry.o",
        ],
    );
    run(
        "clang",
        &[
            "-Os",
            "-ffreestanding",
            "-fno-stack-protector",
            "-fno-jump-tables",
            "-mno-red-zone",
            "-mgeneral-regs-only",
            "-c",
            sources.join("mspace.c").to_str().unwrap(),
            "-o",
            "guest.o",
        ],
    );
    run(
        "ld",
        &[
            "-Ttext=0",
            "--defsym=pool_name=0x4000",
            "--defsym=imports=0x4010",
            "-e",
            "start",
            "entry.o",
            "guest.o",
            "-o",
            "guest.elf",
        ],
    );
    run(
        "objcopy",
        &["-j", ".text", "-O", "binary", "guest.elf", "guest.bin"],
    );
    let code = fs::read(root.join("guest.bin")).unwrap();
    assert!(code.len() <= 0x4000);
    synth::build_split(
        &Spec {
            code,
            imports: vec![
                kernel(&[
                    "sceKernelMapFlexibleMemory",
                    "sceKernelMunmap",
                    "scePthreadCreate",
                    "scePthreadJoin",
                    "scePthreadYield",
                    "_exit",
                    "_write",
                ]),
                ImportSpec {
                    library: "libSceLibcInternal".into(),
                    library_id: 2,
                    module: "libSceLibcInternal".into(),
                    module_id: 2,
                    funcs: [
                        "sceLibcMspaceCreate",
                        "sceLibcMspaceDestroy",
                        "sceLibcMspaceMalloc",
                        "sceLibcMspaceFree",
                        "sceLibcMspaceRealloc",
                    ]
                    .into_iter()
                    .map(str::to_owned)
                    .collect(),
                },
            ],
            ps5_tags: true,
            ..Spec::default()
        },
        b"ready\0",
    )
}

#[test]
fn caller_backed_mspace() {
    let root = tiny::scratch("orbis-mspace");
    let bytes = image(&root);
    let mut failures = Vec::new();
    for mode in ["lifted", "whole"] {
        let (dir, built) = build(&root, mode, &bytes, mode);
        assert!(built.status.success(), "{mode}: {built:?}");
        assert_eq!(dir.join("analysis/0.zst").is_file(), mode == "lifted");
        for (case, (description, stop)) in [
            ("allocator", ""),
            ("foreign", "sceLibcMspaceFree: foreign or freed pointer"),
            ("double-free", "sceLibcMspaceFree: foreign or freed pointer"),
            ("realloc-zero", "sceLibcMspaceRealloc: zero-size realloc"),
        ]
        .into_iter()
        .enumerate()
        {
            let out = tiny::deadline::child_output(
                relift_proc::command(dir.join(mode))
                    .current_dir(root.join(mode))
                    .args(std::iter::repeat_n("case", case)),
                Duration::from_secs(10),
            )
            .unwrap();
            if mode == "whole" && unsupported(&out) {
                break;
            }
            let log = String::from_utf8_lossy(&out.stderr);
            let ok = if case == 0 {
                out.status.code() == Some(37)
            } else {
                out.status.code() == Some(70)
                    && out.stdout == b"ready"
                    && log.contains("orbis-mspace")
                    && log.contains(stop)
            };
            eprintln!(
                "ps5-{mode} mspace {description}: {} ({ok}) {stop}",
                out.status
            );
            if !ok {
                failures.push(format!("ps5-{mode} mspace {description}: {out:?}"));
            }
        }
    }
    fs::remove_dir_all(root).unwrap();
    assert!(failures.is_empty(), "{}", failures.join("\n"));
}
