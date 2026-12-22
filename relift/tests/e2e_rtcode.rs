#![cfg(all(target_os = "linux", target_arch = "x86_64", target_env = "gnu"))]

#[path = "tiny/rustlib.rs"]
mod rustlib;
mod tiny;

use std::path::Path;

use relift_objfile::synth::{Builder, SegmentSpec};

fn arm64() -> Vec<u8> {
    const ENTRY: u64 = 0x400000;
    let code: [u32; 3] = [0xd2800ba8, 0xd28000e0, 0xd4000001];
    Builder {
        entry: ENTRY,
        segments: vec![SegmentSpec {
            addr: ENTRY,
            data: code.into_iter().flat_map(u32::to_le_bytes).collect(),
            mem_size: 12,
            flags: 5,
        }],
        ..Builder::default()
    }
    .build()
}

#[test]
fn arm64_linux_links_a_pinned_rtcode_archive_without_cargo() {
    links_pinned_archive(
        "arm64",
        "x86",
        "RELIFT_TEST_RTCODE_ARM64_ARCHIVE",
        |_, image| {
            relift_cache::write_if_changed(image, &arm64()).unwrap();
        },
    );
}

#[test]
fn i386_linux_links_a_pinned_rtcode_archive_without_cargo() {
    links_pinned_archive(
        "x86",
        "arm64",
        "RELIFT_TEST_RTCODE_X86_ARCHIVE",
        |root, image| {
            let source = root.join("guest.s");
            let object = root.join("guest.o");
            relift_cache::write_if_changed(
                &source,
                b".text\n.globl _start\n_start:\nmov $252, %eax\nmov $7, %ebx\nint $0x80\n",
            )
            .unwrap();
            rustlib::checked(
                relift_proc::command("as")
                    .arg("--32")
                    .arg(&source)
                    .arg("-o")
                    .arg(&object)
                    .output()
                    .unwrap(),
            );
            rustlib::checked(
                relift_proc::command("ld")
                    .args(["-m", "elf_i386", "-static"])
                    .arg(&object)
                    .arg("-o")
                    .arg(image)
                    .output()
                    .unwrap(),
            );
        },
    );
}

fn links_pinned_archive(
    feature: &str,
    mismatch: &str,
    fixture: &str,
    write_guest: impl FnOnce(&Path, &Path),
) {
    let Some(archive) = std::env::var_os(fixture) else {
        relift_build::skip_test(&format!("no {fixture} supplied"));
        return;
    };
    let root = tiny::scratch(&format!("e2e-rtcode-{feature}"));
    let project = root.join("sample");
    std::fs::create_dir_all(&project).unwrap();
    let image = root.join("guest");
    write_guest(&root, &image);
    let bin = rustlib::no_cargo(&root);
    let runtime = rustlib::runtime_only(&root);
    let cache = root.join("cache");
    let common = [
        "--cache-dir",
        cache.to_str().unwrap(),
        "--runtime-dir",
        runtime.to_str().unwrap(),
        "-j",
        "2",
    ];
    let env = [("PATH", bin.to_str().unwrap()), ("RELIFT_TEST_SEED", "off")];
    rustlib::checked(tiny::relift_env(
        &project,
        &[&common[..], &["import", image.to_str().unwrap()]].concat(),
        &env,
    ));
    let resources = rustlib::checked(tiny::relift_env(
        &project,
        &[&common[..], &["settings", "--resources", "host"]].concat(),
        &env,
    ));
    let resources: serde_json::Value = serde_json::from_slice(&resources.stdout).unwrap();
    assert_eq!(
        resources["tools"][if feature == "arm64" {
            "ARM64 run-time code library"
        } else {
            "x86 run-time code library"
        }],
        false
    );
    let build = |pin: &serde_json::Value| {
        tiny::relift_env(
            &project,
            &[&common[..], &["build", "--dev"]].concat(),
            &[
                env[0],
                env[1],
                ("RELIFT_RTCODE_COMPONENT", &pin.to_string()),
            ],
        )
    };
    let handoff = rustlib::handoff(&root, Path::new(&archive), feature);
    rustlib::checked(build(&handoff));
    let binary = cache.join("projects/sample/build/host/sample");
    let run = relift_proc::command(binary)
        .current_dir(&project)
        .output()
        .unwrap();
    assert_eq!(
        run.status.code(),
        Some(7),
        "{}",
        String::from_utf8_lossy(&run.stderr)
    );
    let mut wrong = handoff;
    wrong["features"] = serde_json::json!([mismatch]);
    rustlib::rejects_pin(build(&wrong), "RELIFT_RTCODE_COMPONENT", "features must");
    std::fs::remove_dir_all(root).unwrap();
}
