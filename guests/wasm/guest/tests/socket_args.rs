//! Exercise socket opt-in through the native command runner, not uvwasi options alone.

mod support;

#[test]
fn a_wasi_socket_is_present_only_when_requested_by_the_runner() {
    if !support::have_clang() {
        return;
    }
    let dir = support::scratch("wasm-socket-args");
    let bytes = b"\0asm\x01\0\0\0\x01\x0a\x02`\x01\x7f\x01\x7f`\0\x01\x7f\x02\x23\x01\x16wasi_snapshot_preview1\x08fd_close\0\0\x03\x02\x01\x01\x07\x0a\x01\x06_start\0\x01\x0a\x08\x01\x06\0A\x03\x10\0\x0b";
    let built = relift_wasm::build(bytes, "m").expect("lifts");
    assert!(built.failed.is_empty());
    let exe = support::build(
        &dir,
        &built,
        r#"
#define RL_WASM_WASI
#include "run/module.c"
"#,
    );
    let run = |args: &[&str]| {
        relift_proc::command(&exe)
            .args(args)
            .output()
            .expect("runs command")
    };
    assert_eq!(run(&[]).status.code(), Some(8));
    let server =
        std::net::TcpListener::bind((std::net::Ipv4Addr::LOCALHOST, 0)).expect("test server");
    let port = server.local_addr().expect("local address").port();
    let opt = format!("--wasi-connect={port}");
    assert_eq!(run(&["--", &opt]).status.code(), Some(8));
    let out = run(&[&opt]);
    assert_eq!(out.status.code(), Some(0), "{out:?}");
    server.set_nonblocking(true).expect("nonblocking accept");
    assert!(
        server
            .accept()
            .expect("runner connected")
            .1
            .ip()
            .is_loopback()
    );
    let out = run(&[&format!("--wasi-listen={port}")]);
    assert_eq!(out.status.code(), Some(1), "{out:?}");
    assert!(!out.stderr.is_empty());
    let out = run(&["--wasi-listen=127.1:0"]);
    assert_eq!(out.status.code(), Some(1), "{out:?}");
    drop(server);
    let out = run(&[&format!("--wasi-listen=127.0.0.1:{port}")]);
    assert_eq!(out.status.code(), Some(0), "{out:?}");
    std::fs::remove_dir_all(dir).expect("removes test scratch");
}
