use super::{Spec, build_runtime, kernel, synth, tiny, unsupported};
use std::{fs, path::Path, time::Duration};

pub(super) fn assemble(root: &Path, source: &str) -> Vec<u8> {
    let source = Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("tests/native_ps5")
        .join(source);
    for (tool, args) in [
        (
            "clang",
            &["-c", source.to_str().unwrap(), "-o", "guest.o"][..],
        ),
        (
            "objcopy",
            &["-j", ".text", "-O", "binary", "guest.o", "guest.bin"][..],
        ),
    ] {
        let out = relift_proc::command(tool)
            .current_dir(root)
            .args(args)
            .output()
            .unwrap();
        assert!(out.status.success(), "{out:?}");
    }
    fs::read(root.join("guest.bin")).unwrap()
}

fn image(root: &Path, source: &str) -> Vec<u8> {
    let mut code = assemble(root, source);
    code.truncate(0x4000);
    synth::build_split(
        &Spec {
            code,
            imports: vec![kernel(&[
                "sceKernelGetProcessTime",
                "sceKernelGetProcessTimeCounter",
                "__error",
                "scePthreadCreate",
                "scePthreadJoin",
                "_exit",
            ])],
            ps5_tags: true,
            ..Spec::default()
        },
        &[0; 256],
    )
}

/// Give just this test two probe bindings instead of the clock handlers.
fn install(runtime: &Path, handlers: &str, name: &str) {
    let src = Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime");
    fs::create_dir_all(runtime).unwrap();
    let mut cp = relift_proc::command("cp");
    cp.arg("-a");
    for entry in fs::read_dir(src).unwrap() {
        let entry = entry.unwrap();
        if entry.file_name() != "build" {
            cp.arg(entry.path());
        }
    }
    assert!(cp.arg(runtime).status().unwrap().success());
    let table = runtime.join("guests/orbis/hle_table.c");
    let bindings = fs::read_to_string(&table)
        .unwrap()
        .replace("h_sceKernelGetProcessTime,", &format!("{name},"))
        .replace(
            "h_sceKernelGetProcessTimeCounter,",
            if name == "virtual_probe" {
                "nested_probe,"
            } else {
                "h_sceKernelGetProcessTimeCounter,"
            },
        );
    relift_cache::write_if_changed(&table, format!("{handlers}\n{bindings}").as_bytes()).unwrap();
}

#[test]
fn virtual_allocator() {
    let root = tiny::scratch("ps5-virtual");
    let runtime = root.join("runtime");
    install(&runtime, include_str!("virtual.c"), "virtual_probe");
    let bytes = image(&root, "virtual.S");
    for mode in ["lifted", "whole"] {
        let (dir, built) = build_runtime(&root, mode, &bytes, mode, Some(&runtime));
        assert!(built.status.success(), "{built:?}");
        for (slot, reason) in [("0", ""), ("1", "invalid slot 2"), ("2", "invalid slot 3")] {
            let out = tiny::deadline::child_output(
                relift_proc::command(dir.join(mode))
                    .current_dir(root.join(mode))
                    .env("RELIFT_TEST_SLOT", slot),
                Duration::from_secs(10),
            )
            .unwrap();
            if mode == "whole" && unsupported(&out) {
                break;
            }
            let log = String::from_utf8_lossy(&out.stderr);
            let expected = if slot == "0" { 37 } else { 70 };
            assert_eq!(out.status.code(), Some(expected), "{mode} {slot}: {out:?}");
            if expected == 70 {
                assert!(
                    log.contains("orbis-virtual") && log.contains(reason),
                    "{log}"
                );
            }
            eprintln!("{mode} slot case {slot}: {expected} {reason}");
        }
    }
    fs::remove_dir_all(root).unwrap();
}
#[test]
fn variadic_import() {
    let root = tiny::scratch("ps5-variadic");
    let runtime = root.join("runtime");
    install(&runtime, include_str!("variadic.c"), "variadic_probe");
    let bytes = image(&root, "variadic.S");
    for mode in ["lifted", "whole"] {
        let (dir, built) = build_runtime(&root, mode, &bytes, mode, Some(&runtime));
        assert!(built.status.success(), "{built:?}");
        let out = tiny::deadline::child_output(
            relift_proc::command(dir.join(mode)).current_dir(root.join(mode)),
            Duration::from_secs(10),
        )
        .unwrap();
        if mode == "whole" && unsupported(&out) {
            break;
        }
        assert_eq!(out.status.code(), Some(37), "{mode}: {out:?}");
        eprintln!("{mode} variadic: 37");
    }
    fs::remove_dir_all(root).unwrap();
}
