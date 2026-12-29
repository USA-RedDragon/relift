use super::{Spec, file_imports::compile, kernel, synth, tiny, unsupported};
use std::{fs, path::Path, time::Duration};

fn write(path: &Path, bytes: &[u8]) {
    relift_cache::write_if_changed(path, bytes).unwrap();
}

#[test]
fn authored_pwrite_keeps_the_file_cursor() {
    let root = tiny::scratch("orbis-pwrite");
    let code = compile(
        &root,
        "pwrite",
        true,
        &["--defsym=paths=0x4000", "--defsym=imports=0x4080"],
    );
    let mut data = [0u8; 128];
    for (slot, path) in ["/download0/payload", "/app0/readonly"]
        .into_iter()
        .enumerate()
    {
        data[slot * 64..][..path.len()].copy_from_slice(path.as_bytes());
    }
    let bytes = synth::build_split(
        &Spec {
            code,
            imports: vec![kernel(&[
                "sceKernelOpen",
                "sceKernelClose",
                "sceKernelLseek",
                "sceKernelPwrite",
                "sceKernelPread",
                "_exit",
            ])],
            ps5_tags: true,
            ..Spec::default()
        },
        &data,
    );
    let app = root.join("app");
    let readonly = app.join("readonly");
    fs::create_dir_all(app.join("sce_sys")).unwrap();
    write(&app.join("eboot.bin"), &bytes);
    write(&readonly, b"not writable");
    write(
        &app.join("sce_sys/param.json"),
        br#"{"titleId":"TEST00001","downloadDataSize":1}"#,
    );
    let cache = root.join("cache");
    let mut failures = Vec::new();
    for mode in ["lifted", "whole"] {
        let project = root.join(mode);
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
        let imported = run(&["import", app.to_str().unwrap()]);
        assert!(imported.status.success(), "{imported:?}");
        let built = if mode == "whole" {
            run(&["build", "--dev", "--emit.exec", "native"])
        } else {
            run(&["build", "--emit.exec", "lifted"])
        };
        assert!(built.status.success(), "{built:?}");
        let bin = cache.join("projects").join(mode).join("build/host");
        assert_eq!(bin.join("analysis/0.zst").is_file(), mode == "lifted");
        for (case, (label, expected)) in [("positioned", b"aXYdef"), ("refusals", b"abcdef")]
            .into_iter()
            .enumerate()
        {
            let saves = root.join(format!("save-{mode}-{label}"));
            let mount = saves.join("ps5-TEST00001/download0");
            fs::create_dir_all(&mount).unwrap();
            let payload = mount.join("payload");
            write(&payload, b"abcdef");
            let out = tiny::deadline::child_output(
                relift_proc::command(bin.join(mode))
                    .current_dir(&project)
                    .env("RELIFT_SAVE", &saves)
                    .args(std::iter::repeat_n("case", case)),
                Duration::from_secs(10),
            )
            .unwrap();
            if mode == "whole" && unsupported(&out) {
                break;
            }
            let disk = fs::read(&payload).unwrap();
            let unchanged = fs::read(&readonly).unwrap() == b"not writable";
            let ok = unchanged
                && disk.as_slice() == expected
                && out.status.code() == Some(37)
                && out.stdout.is_empty();
            eprintln!("ps5-{mode} pwrite {label}: {} ({ok})", out.status);
            if !ok {
                failures.push(format!("{mode} {label}: disk={disk:?} {out:?}"));
            }
        }
    }
    fs::remove_dir_all(root).unwrap();
    assert!(failures.is_empty(), "{}", failures.join("\n"));
}
