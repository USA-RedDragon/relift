use super::{Spec, kernel, synth, tiny, unsupported};
use std::{fs, path::Path, time::Duration};

pub(super) fn compile(root: &Path, stem: &str, ps5: bool, symbols: &[&str]) -> Vec<u8> {
    let src = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/native_ps5");
    let asm = src.join(format!("{stem}.S"));
    let c = src.join(format!("{stem}.c"));
    let run = |tool, args: &[&str]| {
        let out = relift_proc::command(tool)
            .args(args)
            .current_dir(root)
            .output()
            .unwrap();
        assert!(out.status.success(), "{tool}: {out:?}");
    };
    run("clang", &["-c", asm.to_str().unwrap(), "-o", "entry.o"]);
    run(
        "clang",
        &[
            if ps5 { "-DPS5=1" } else { "-DPS4=1" },
            "-Os",
            "-ffreestanding",
            "-fno-stack-protector",
            "-fno-jump-tables",
            "-mno-red-zone",
            "-mgeneral-regs-only",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-c",
            c.to_str().unwrap(),
            "-o",
            "fixture.o",
        ],
    );
    let mut link = vec![
        "-Ttext=0",
        "-e",
        "start",
        "entry.o",
        "fixture.o",
        "-o",
        "guest.elf",
    ];
    link.extend_from_slice(symbols);
    run("ld", &link);
    run(
        "objcopy",
        &["-j", ".text", "-O", "binary", "guest.elf", "guest.bin"],
    );
    let code = fs::read(root.join("guest.bin")).unwrap();
    assert!(code.len() <= 0x4000);
    code
}

#[test]
fn authored_file_imports() {
    let root = tiny::scratch("orbis-file-imports");
    let mut failures = Vec::new();
    for (profile, ps5) in [("ps4", false), ("ps5", true)] {
        let code = compile(
            &root,
            "file_imports",
            ps5,
            &["--defsym=paths=0x4000", "--defsym=imports=0x4100"],
        );
        let mut names = vec![
            "open", "close", "lseek", "fstat", "_ioctl", "__error", "_write", "_exit",
        ];
        if ps5 {
            names.extend([
                "_open",
                "_close",
                "_read",
                "stat",
                "unlink",
                "rmdir",
                "sceKernelOpen",
                "sceKernelClose",
                "sceKernelFstat",
                "sceKernelStat",
                "sceKernelLseek",
                "sceKernelRead",
                "sceKernelPread",
                "sceKernelWrite",
                "sceKernelPwrite",
                "sceKernelGetdents",
                "sceKernelMkdir",
                "sceKernelRmdir",
                "sceKernelRename",
                "sceKernelUnlink",
                "sceKernelTruncate",
                "sceKernelChmod",
            ]);
        }
        let mut data = [0; 0x100];
        for (i, path) in [
            "/app0/fixture/payload",
            "/app0/fixture",
            "/app0/fixture/missing",
            "/no-owned-mount/new",
            "files",
        ]
        .into_iter()
        .enumerate()
        {
            data[32 * i..32 * i + path.len()].copy_from_slice(path.as_bytes());
        }
        let image = synth::build_split(
            &Spec {
                code,
                imports: vec![kernel(&names)],
                ps5_tags: ps5,
                ..Spec::default()
            },
            &data,
        );
        let input = root.join(format!("{profile}-app"));
        let folder = input.join("fixture");
        let file = folder.join("payload");
        fs::create_dir_all(&folder).unwrap();
        relift_cache::write_if_changed(&file, b"wxyz!?").unwrap();
        relift_cache::write_if_changed(&input.join("eboot.bin"), &image).unwrap();
        for mode in ["lifted", "whole"] {
            let name = format!("{profile}-{mode}");
            let project = root.join(&name);
            let cache = root.join("cache");
            fs::create_dir(&project).unwrap();
            let run = |args: &[&str]| {
                let mut cmd = vec!["--cache-dir", cache.to_str().unwrap(), "-j", "4"];
                cmd.extend_from_slice(args);
                tiny::relift_env(
                    &project,
                    &cmd,
                    &[
                        ("RELIFT_TEST_SEED", "off"),
                        (
                            "RELIFT_ORBIS_WHOLE",
                            if mode == "whole" { "1" } else { "0" },
                        ),
                    ],
                )
            };
            let imported = run(&["import", input.to_str().unwrap()]);
            assert!(imported.status.success(), "{name}: {imported:?}");
            let built = if mode == "whole" {
                run(&["build", "--dev", "--emit.exec", "native"])
            } else {
                run(&["build", "--emit.exec", "lifted"])
            };
            assert!(built.status.success(), "{name}: {built:?}");
            let dir = cache.join("projects").join(&name).join("build/host");
            assert_eq!(dir.join("analysis/0.zst").is_file(), mode == "lifted");
            let stop = if ps5 {
                "sceKernelMkdir: no writable guest mount registered"
            } else {
                "unsupported FreeBSD fcntl command 5"
            };
            for (case, (label, code, stdout, reason)) in [
                ("shared", 37, &b""[..], ""),
                ("named-stop", 70, &b"files"[..], stop),
                ("kernel", 37, &b"files"[..], ""),
                ("aliases-readonly", 37, &b""[..], ""),
            ]
            .into_iter()
            .enumerate()
            .take(if ps5 { 4 } else { 2 })
            {
                let out = tiny::deadline::child_output(
                    relift_proc::command(dir.join(&name))
                        .current_dir(&project)
                        .args(std::iter::repeat_n("case", case)),
                    Duration::from_secs(10),
                )
                .unwrap();
                if mode == "whole" && unsupported(&out) {
                    break;
                }
                let ok = out.status.code() == Some(code)
                    && out.stdout == stdout
                    && String::from_utf8_lossy(&out.stderr).contains(reason);
                eprintln!("{name} file-imports {label}: {} ({ok})", out.status);
                if !ok {
                    failures.push(format!("{name} {label}: {out:?}"));
                }
                assert_eq!(fs::read(&file).unwrap(), b"wxyz!?");
                assert_eq!(fs::read_dir(&folder).unwrap().count(), 1);
            }
        }
    }
    fs::remove_dir_all(root).unwrap();
    assert!(failures.is_empty(), "{}", failures.join("\n"));
}
