use super::{Spec, file_imports::compile, kernel, synth, tiny, unsupported};
use std::{fs, os::unix::fs::symlink, path::Path, time::Duration};

fn write(path: &Path, bytes: &[u8]) {
    relift_cache::write_if_changed(path, bytes).unwrap();
}

#[test]
fn authored_writable_file() {
    let root = tiny::scratch("orbis-writable-file");
    let code = compile(
        &root,
        "writable_file",
        true,
        &["--defsym=paths=0x4000", "--defsym=imports=0x4280"],
    );
    let mut data = [0u8; 0x280];
    for (index, path) in [
        "/download0/fresh",
        "/download0/from",
        "/download0/fresh/moved",
        "/download0/sce-unlink",
        "/download0/posix-unlink",
        "/download0/../sentinel",
        "/download0/link",
        "/download0/../escape",
        "/download0/dir-link/escape",
        "/download0/keep",
    ]
    .into_iter()
    .enumerate()
    {
        data[index * 64..][..path.len()].copy_from_slice(path.as_bytes());
    }
    let bytes = synth::build_split(
        &Spec {
            code,
            imports: vec![kernel(&[
                "sceKernelMkdir",
                "sceKernelRename",
                "sceKernelUnlink",
                "unlink",
                "__error",
                "_exit",
            ])],
            ps5_tags: true,
            ..Spec::default()
        },
        &data,
    );
    let app = root.join("app");
    fs::create_dir_all(app.join("sce_sys")).unwrap();
    write(&app.join("eboot.bin"), &bytes);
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
        for (case, label) in ["create-move", "unlink", "confinement"]
            .into_iter()
            .enumerate()
        {
            let saves = root.join(format!("save-{mode}-{label}"));
            let title = saves.join("ps5-TEST00001");
            let mount = title.join("download0");
            fs::create_dir_all(&mount).unwrap();
            let outside = title.join("sentinel");
            write(&outside, b"outside stays unchanged");
            match case {
                0 => write(&mount.join("from"), b"move these bytes"),
                1 => {
                    write(&mount.join("sce-unlink"), b"sce");
                    write(&mount.join("posix-unlink"), b"posix");
                }
                _ => {
                    write(&mount.join("keep"), b"inside stays unchanged");
                    symlink(&outside, mount.join("link")).unwrap();
                    symlink(&title, mount.join("dir-link")).unwrap();
                }
            }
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
            let unchanged = fs::read(&outside)
                .as_deref()
                .is_ok_and(|b| b == b"outside stays unchanged");
            let disk = match case {
                0 => {
                    !mount.join("from").exists()
                        && fs::read(mount.join("fresh/moved"))
                            .as_deref()
                            .is_ok_and(|b| b == b"move these bytes")
                }
                1 => fs::read_dir(&mount).is_ok_and(|mut entries| entries.next().is_none()),
                _ => {
                    fs::read(mount.join("keep"))
                        .as_deref()
                        .is_ok_and(|b| b == b"inside stays unchanged")
                        && fs::read_link(mount.join("link")).is_ok_and(|p| p == outside)
                        && fs::read_link(mount.join("dir-link")).is_ok_and(|p| p == title)
                        && !title.join("escape").exists()
                }
            };
            let ok = disk && unchanged && out.status.code() == Some(37) && out.stdout.is_empty();
            eprintln!("ps5-{mode} writable-file {label}: {} ({ok})", out.status);
            if !ok {
                failures.push(format!("{mode} {label}: disk={disk} {out:?}"));
            }
        }
    }
    fs::remove_dir_all(root).unwrap();
    assert!(failures.is_empty(), "{}", failures.join("\n"));
}
