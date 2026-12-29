use std::path::Path;

use super::{built, tiny};

fn compile(root: &Path, clang: &Path, lld: &Path, target: &str, opts: &[&str], link: &[&str]) {
    let image = root.join(target);
    let obj = image.with_extension("o");
    let out = relift_proc::command(clang)
        .args([
            "-O2",
            "-ffreestanding",
            "-fno-builtin",
            "-fno-stack-protector",
            "-fno-pic",
            "-fno-pie",
            "-c",
        ])
        .args(opts)
        .arg(root.join("fixture.c"))
        .arg("-o")
        .arg(&obj)
        .output()
        .unwrap();
    assert!(out.status.success(), "{target}: {out:?}");
    let out = relift_proc::command(lld)
        .args(["-static", "-e", "_start"])
        .args(link)
        .arg(obj)
        .arg("-o")
        .arg(image)
        .output()
        .unwrap();
    assert!(out.status.success(), "{target}: {out:?}");
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Matrix {
    Memory,
    MipsOnly,
    SparseSeek,
    ClockRecords,
    Credentials,
    CredentialSetters,
    ProcessGroups,
    QueuedSignals,
    DirectIpc,
    MessageQueues,
    Pause,
    TimerExpiry,
    Scheduler,
    Futex,
    Lsm,
    Timex,
    Xattr,
    Ready,
    GuestState,
}

#[test]
fn linux_loopback_matrix() {
    check(
        "linux-loopback-matrix",
        include_bytes!("loopback_matrix.c"),
        Matrix::MipsOnly,
    );
}

#[test]
fn linux_guest_state() {
    check(
        "linux-guest-state",
        include_bytes!("guest_state.c"),
        Matrix::GuestState,
    );
}

#[test]
fn linux_ready_matrix() {
    check(
        "linux-ready-matrix",
        include_bytes!("ready_matrix.c"),
        Matrix::Ready,
    );
}

#[test]
fn linux_xattr_matrix() {
    check(
        "linux-xattr-matrix",
        include_bytes!("xattr_matrix.c"),
        Matrix::Xattr,
    );
}

#[test]
fn linux_timex_records() {
    check(
        "linux-timex-records",
        include_bytes!("timex_records.c"),
        Matrix::Timex,
    );
}

#[test]
fn linux_lsm_records() {
    check(
        "linux-lsm-records",
        include_bytes!("lsm_records.c"),
        Matrix::Lsm,
    );
}

#[test]
fn linux_futex_records() {
    check(
        "linux-futex-records",
        include_bytes!("futex_records.c"),
        Matrix::Futex,
    );
}

#[test]
fn linux_posix_message_queues() {
    check(
        "linux-posix-message-queues",
        include_bytes!("posix_mq.c"),
        Matrix::MessageQueues,
    );
}

#[test]
fn linux_sched_records() {
    check(
        "linux-sched-records",
        include_bytes!("sched_records.c"),
        Matrix::Scheduler,
    );
}

#[test]
fn linux_timer_expiry() {
    check(
        "linux-timer-expiry",
        include_bytes!("timer_expiry.c"),
        Matrix::TimerExpiry,
    );
}

#[test]
fn linux_pause_timer() {
    check(
        "linux-pause-timer",
        include_bytes!("pause_timer.c"),
        Matrix::Pause,
    );
}

#[test]
fn linux_credential_setters() {
    check(
        "linux-credential-setters",
        include_bytes!("credential_setters.c"),
        Matrix::CredentialSetters,
    );
}

#[test]
fn linux_direct_ipc() {
    check(
        "linux-direct-ipc",
        include_bytes!("ipc_direct.c"),
        Matrix::DirectIpc,
    );
}

#[test]
fn linux_queued_signals() {
    check(
        "linux-queued-signals",
        include_bytes!("queued_signals.c"),
        Matrix::QueuedSignals,
    );
}

#[test]
fn linux_process_groups() {
    check(
        "linux-process-groups",
        include_bytes!("process_groups.c"),
        Matrix::ProcessGroups,
    );
}

#[test]
fn mremap_zero_duplicates_shared_mappings() {
    check(
        "linux-mremap-zero",
        include_bytes!("mremap_zero.c"),
        Matrix::Memory,
    );
}

#[test]
fn mips_scheduler_priority_limits() {
    check(
        "linux-mips-scheduler-limits",
        include_bytes!("sched_priority_mips.c"),
        Matrix::MipsOnly,
    );
}

#[test]
fn linux_credential_query_layouts() {
    check(
        "linux-credential-layouts",
        include_bytes!("credential_reads.c"),
        Matrix::Credentials,
    );
}

#[test]
fn linux_clock_records() {
    check(
        "linux-clock-records",
        include_bytes!("clock_records.c"),
        Matrix::ClockRecords,
    );
}

#[test]
fn linux_sparse_seek_layouts() {
    check(
        "linux-sparse-seek",
        include_bytes!("sparse_seek.c"),
        Matrix::SparseSeek,
    );
}

fn check(scratch: &str, fixture: &[u8], matrix: Matrix) {
    let (Some(clang), Some(lld)) = (
        relift_build::find_tool("clang"),
        relift_build::find_tool("ld.lld"),
    ) else {
        relift_build::skip_test("no clang with ld.lld on PATH");
        return;
    };
    let private = ["--user", "--map-user=0", "--map-groups=auto", "--uts"];
    let unshare = if matrix == Matrix::GuestState {
        let Some(tool) = relift_build::find_tool("unshare") else {
            relift_build::skip_test("no unshare on PATH");
            return;
        };
        let probe = relift_proc::command(&tool)
            .args(private)
            .arg("true")
            .output()
            .unwrap();
        if !probe.status.success() {
            relift_build::skip_test(&format!("no private UTS and group mapping: {probe:?}"));
            return;
        }
        Some(tool)
    } else {
        None
    };
    let root = tiny::scratch(scratch);
    relift_cache::write_if_changed(&root.join("fixture.c"), fixture).unwrap();
    let mut native_bytes = Vec::new();
    let mut elf = |name: &str, flags: &[&str], link: &[&str]| {
        compile(&root, &clang, &lld, name, flags, link);
        let run = |exe: &Path| {
            if let Some(tool) = &unshare {
                return relift_proc::command(tool)
                    .args(private)
                    .arg(exe)
                    .output()
                    .unwrap();
            }
            let mut cmd = relift_proc::command(exe);
            if matches!(matrix, Matrix::Xattr | Matrix::Ready) {
                let cwd = root.join(format!("cwd-{name}"));
                std::fs::create_dir(&cwd).unwrap();
                cmd.current_dir(cwd);
            }
            cmd.output().unwrap()
        };
        if matches!(name, "x64" | "i386") {
            let native = run(&root.join(name));
            assert_eq!(native.status.code(), Some(0), "native {name}: {native:?}");
            native_bytes = native.stdout;
        }
        if !matches!(matrix, Matrix::Memory | Matrix::TimerExpiry) && name == "x64" {
            return;
        }
        let (lifted, _) = built(
            &root.join(format!("project-{name}")),
            &root.join(name),
            root.join("cache").to_str().unwrap(),
            (false, false, true),
            None,
        );
        let out = run(&lifted);
        assert_eq!(out.status.code(), Some(0), "lifted {name}: {out:?}");
        if matrix == Matrix::Xattr {
            let len = if name.starts_with("rv") { 36 } else { 27 };
            assert_eq!(out.stdout, native_bytes[..len], "{name} namespace results");
        }
        if matches!(matrix, Matrix::CredentialSetters | Matrix::GuestState) {
            assert_eq!(out.stdout, native_bytes, "lifted {name} setter results");
        }
        if matrix == Matrix::Credentials {
            let skip = if name.starts_with("ppc") || name.starts_with("rv") {
                24
            } else {
                0
            };
            assert_eq!(
                out.stdout,
                native_bytes[skip..],
                "lifted {name} credential bytes"
            );
        }
    };
    elf("x64", &["--target=x86_64-linux-gnu", "-mno-sse"], &[]);
    if matrix == Matrix::Memory {
        elf("i386", &["--target=i386-linux-gnu"], &[]);
        elf(
            "arm",
            &["--target=armv6-linux-gnueabi", "-marm", "-mfloat-abi=soft"],
            &[],
        );
        elf("arm64", &["--target=aarch64-linux-gnu"], &[]);
    }
    if !matches!(
        matrix,
        Matrix::MipsOnly | Matrix::ClockRecords | Matrix::Xattr | Matrix::GuestState
    ) {
        elf(
            "ppc32",
            &["--target=powerpc-linux-gnu", "-mcpu=powerpc"],
            &[],
        );
    }
    if !matches!(
        matrix,
        Matrix::MipsOnly | Matrix::Pause | Matrix::GuestState | Matrix::TimerExpiry
    ) {
        elf(
            "rv32",
            &["--target=riscv32-linux-gnu", "-march=rv32im", "-mabi=ilp32"],
            &["--no-relax"],
        );
        elf(
            "rv64",
            &["--target=riscv64-linux-gnu", "-march=rv64im", "-mabi=lp64"],
            &["--no-relax"],
        );
    }
    if matches!(
        matrix,
        Matrix::QueuedSignals
            | Matrix::DirectIpc
            | Matrix::CredentialSetters
            | Matrix::MessageQueues
    ) {
        std::fs::remove_dir_all(root).unwrap();
        return;
    }
    for (endian, o32, wide) in [
        ("be", "--target=mips-linux-gnu", "--target=mips64-linux-gnu"),
        (
            "le",
            "--target=mipsel-linux-gnu",
            "--target=mips64el-linux-gnu",
        ),
    ] {
        for (abi, flags, cpu, target, link) in [
            ("o32", "-mabi=32", "-march=mips32r2", o32, [].as_slice()),
            ("n32", "-mabi=n32", "-march=mips64r2", wide, [].as_slice()),
            (
                "n64",
                "-mabi=64",
                "-march=mips64r2",
                wide,
                ["--image-base=0x120000000"].as_slice(),
            ),
        ] {
            elf(
                &format!("{abi}{endian}"),
                &[target, flags, cpu, "-mno-abicalls", "-msoft-float", "-G0"],
                link,
            );
        }
    }
    std::fs::remove_dir_all(root).unwrap();
}
