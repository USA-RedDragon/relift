use super::*;
use crate::platform::CliCall;
use crate::{AnyTransport, Backend, DownloadState, Transport};
use std::io::{Read, Write};
use std::net::TcpListener;
use std::sync::Arc;
use std::time::Duration;
use web_time::Instant;

struct Local(String);
impl Transport for Local {
    fn open(&self, url: &str, start: u64) -> Result<Box<dyn Read + Send>, String> {
        assert!(url.ends_with(&format!("/runtime-{}", std::env::consts::ARCH)));
        assert_eq!(start, 0);
        AnyTransport.open(&self.0, start)
    }
}

#[test]
#[ignore = "set RELIFT_BINARY and RELIFT_TEST_APPIMAGE_RUNTIME; uses loopback only"]
fn loader_checks_the_selected_cli_before_and_after_one_explicit_download() {
    let root = tempfile::tempdir().unwrap();
    let cache = root.path().join("trusted");
    let cli = root.path().join("selected");
    let binary = std::env::var_os("RELIFT_BINARY").unwrap();
    std::os::unix::fs::symlink(&binary, &cli).unwrap();
    let backend = Backend::new(vec![], Some(cli.clone()));
    let call = CliCall {
        cwd: Some(root.path().to_owned()),
        args: [
            "settings",
            "--resources",
            "host",
            "--package.appimage",
            "always",
            "--cache-dir",
            cache.to_str().unwrap(),
        ]
        .map(String::from)
        .to_vec(),
    };
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let route = Local(format!("http://{}/loader", listener.local_addr().unwrap()));
    let mut manager = Manager::new(None, None, Arc::new(route));
    let begin = || AppImageCheck::start(&backend, &call, &cache).unwrap();
    let poll = |check: &mut AppImageCheck, manager: &mut Manager| {
        let end = Instant::now() + Duration::from_secs(10);
        loop {
            assert!(Instant::now() < end);
            if check.poll(&backend, &call, &cache, manager)? {
                return Ok::<_, String>(());
            }
            std::thread::yield_now();
        }
    };
    let mut mismatch = AppImageCheck::start(&backend, &call, root.path()).unwrap();
    let end = Instant::now() + Duration::from_secs(10);
    loop {
        assert!(Instant::now() < end);
        match mismatch.poll(&backend, &call, root.path(), &mut manager) {
            Err(reason) => {
                assert!(reason.contains("pins and cache"));
                break;
            }
            Ok(true) => panic!("probe cannot choose a different writable cache"),
            Ok(false) => std::thread::yield_now(),
        }
    }
    let mut declined = begin();
    assert!(declined.accept().is_err());
    poll(&mut declined, &mut manager).unwrap();
    let dest = declined.offer().unwrap().destination().to_owned();
    assert!(dest.starts_with(&cache));
    drop(declined);
    manager.tick();
    assert!(manager.views().is_empty());
    assert!(!cache.exists());
    listener.set_nonblocking(true).unwrap();
    assert_eq!(
        listener.accept().unwrap_err().kind(),
        std::io::ErrorKind::WouldBlock
    );
    let mut changed = begin();
    poll(&mut changed, &mut manager).unwrap();
    changed.accept().unwrap();
    let mut other = call.clone();
    other.args[4] = "never".into();
    assert!(changed
        .poll(&backend, &other, &cache, &mut manager)
        .is_err());
    assert!(changed.offer().is_none());
    assert!(manager.views().is_empty());
    let mut stale = begin();
    poll(&mut stale, &mut manager).unwrap();
    std::fs::remove_file(&cli).unwrap();
    stale.accept().unwrap();
    assert!(
        poll(&mut stale, &mut manager).is_err(),
        "acceptance must rerun the selected CLI"
    );
    assert!(manager.views().is_empty());
    std::os::unix::fs::symlink(&binary, &cli).unwrap();
    let mut accepted = begin();
    poll(&mut accepted, &mut manager).unwrap();
    accepted.accept().unwrap();
    assert!(accepted.accept().is_err());
    poll(&mut accepted, &mut manager).unwrap();
    let id = accepted.download().unwrap();
    let bytes = std::fs::read(std::env::var_os("RELIFT_TEST_APPIMAGE_RUNTIME").unwrap()).unwrap();
    let end = Instant::now() + Duration::from_secs(10);
    let mut requests = 0;
    while manager.queue().unfinished() > 0 {
        assert!(Instant::now() < end);
        manager.tick();
        if let Ok((mut socket, _)) = listener.accept() {
            requests += 1;
            socket
                .set_read_timeout(Some(Duration::from_secs(2)))
                .unwrap();
            let mut request = std::io::BufReader::new(&socket);
            let mut line = String::new();
            std::io::BufRead::read_line(&mut request, &mut line).unwrap();
            assert!(line.starts_with("GET /loader "));
            loop {
                line.clear();
                assert!(std::io::BufRead::read_line(&mut request, &mut line).unwrap() > 0);
                if line == "\r\n" {
                    break;
                }
            }
            write!(
                socket,
                "HTTP/1.1 200 OK\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                bytes.len()
            )
            .unwrap();
            socket.write_all(&bytes).unwrap();
        }
        std::thread::yield_now();
    }
    assert_eq!(requests, 1);
    assert_eq!(manager.views()[0].id, id);
    assert_eq!(manager.views()[0].state, DownloadState::Done);
    assert_eq!(std::fs::read(dest).unwrap(), bytes);
    poll(&mut accepted, &mut manager).unwrap();
    assert_eq!(
        accepted.resources().unwrap()["tools"]["AppImage runtime"],
        true,
        "completion must rerun preflight"
    );
    assert!(accepted.offer().is_none());
    assert!(accepted.accept().is_err());
    let mut warm = begin();
    poll(&mut warm, &mut manager).unwrap();
    assert!(warm.offer().is_none());
    assert_eq!(manager.views().len(), 1);
}
