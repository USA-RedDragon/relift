#![cfg(any(target_os = "linux", target_os = "macos"))]

use std::io::ErrorKind;
use std::path::Path;

#[test]
fn nonoverlapping_scanline_converts_two_pixels_per_helper_call() {
    let root = Path::new(env!("CARGO_MANIFEST_DIR"))
        .ancestors()
        .nth(3)
        .expect("workspace root");
    let result = relift_proc::command("clang")
        .current_dir(root)
        .args([
            "-S",
            "-emit-llvm",
            "-O2",
            "-fno-unroll-loops",
            "-std=gnu11",
            "-Iruntime/core",
            "-Iruntime/core/include",
            "-Igpus/flipperc/include",
            "runtime/guests/gc/gxcopy.c",
            "-o",
            "-",
        ])
        .output();
    let output = match result {
        Err(err) if err.kind() == ErrorKind::NotFound => {
            eprintln!("skipped: no clang on PATH");
            return;
        }
        result => result.expect("run clang"),
    };
    assert!(
        output.status.success(),
        "{}",
        String::from_utf8_lossy(&output.stderr)
    );
    let ir = String::from_utf8(output.stdout).expect("LLVM IR is text");
    let start = ir.find("@gx_scanline(").expect("scanline definition");
    let body = ir[start..].split("\n}").next().expect("scanline body");
    let pair_loop = body
        .split("\n\n")
        .find(|block| {
            block
                .lines()
                .any(|line| line.contains(" = add ") && line.ends_with(", -2"))
                && [4, 8].iter().all(|stride| {
                    block.lines().any(|line| {
                        line.contains("getelementptr")
                            && line.split_whitespace().last().and_then(|w| w.parse().ok())
                                == Some(*stride)
                    })
                })
        })
        .expect("scanline loop consuming four source bytes and writing eight output bytes");
    let calls: Vec<_> = pair_loop
        .lines()
        .filter(|line| line.contains(" call "))
        .collect();
    assert_eq!(
        calls.len(),
        1,
        "expected one conversion call per pair:\n{pair_loop}"
    );
    let (_, operands) = calls[0]
        .split_once("@xfb_pair(")
        .expect("pixel-pair helper");
    let mut params = operands.split(')').next().unwrap_or_default().rsplit(',');
    assert_eq!(
        params.next().and_then(|arg| arg.split_whitespace().last()),
        Some("2")
    );
    assert_eq!(
        params.next().and_then(|arg| arg.split_whitespace().last()),
        Some("0")
    );
}
