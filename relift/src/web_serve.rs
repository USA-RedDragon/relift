//! Local HTTP host for the standalone Wasm game package.

use std::fs::File;
use std::io::{self, Read, Write};
use std::net::{Ipv4Addr, Shutdown, TcpListener, TcpStream};
use std::path::Path;
use std::time::{Duration, Instant};

const HEADER_LIMIT: usize = 8192;
const HEADER_TIMEOUT: Duration = Duration::from_secs(2);

fn bind(port: u16) -> io::Result<TcpListener> {
    TcpListener::bind((Ipv4Addr::LOCALHOST, port))
}

fn headers(out: &mut TcpStream, status: &str, media: &str, size: u64) -> io::Result<()> {
    out.write_all(format!(
        "HTTP/1.1 {status}\r\nConnection: close\r\nContent-Type: {media}\r\nContent-Length: {size}\r\n\
        Cross-Origin-Opener-Policy: same-origin\r\nCross-Origin-Embedder-Policy: require-corp\r\n\
        Cross-Origin-Resource-Policy: same-origin\r\nX-Content-Type-Options: nosniff\r\n\r\n"
    ).as_bytes())
}

fn read_request<'a>(
    mut stream: &TcpStream,
    buffer: &'a mut [u8; HEADER_LIMIT],
) -> Result<Option<&'a str>, &'static str> {
    const TIMEOUT: &str = "408 Request Timeout";
    const INVALID: &str = "400 Bad Request";
    let deadline = Instant::now() + HEADER_TIMEOUT;
    let mut used: usize = 0;
    while used < buffer.len() {
        // A timeout per read alone lets a byte trickle monopolize the server.
        let remaining = deadline.saturating_duration_since(Instant::now());
        if remaining.is_zero() {
            return Err(TIMEOUT);
        }
        stream
            .set_read_timeout(Some(remaining))
            .map_err(|_| INVALID)?;
        let n = match stream.read(&mut buffer[used..]) {
            Ok(0) if used == 0 => return Ok(None),
            Ok(0) => return Err(INVALID),
            Ok(n) => n,
            Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
            Err(e)
                if matches!(
                    e.kind(),
                    io::ErrorKind::WouldBlock | io::ErrorKind::TimedOut
                ) =>
            {
                return Err(TIMEOUT);
            }
            Err(_) => return Err(INVALID),
        };
        let start = used;
        used += n;
        // Start with the new bytes, including delimiters split across reads.
        for i in start..used {
            if buffer[i] == b'\n'
                && (buffer[..i].ends_with(b"\n\r") || buffer[..i].ends_with(b"\n"))
            {
                return std::str::from_utf8(&buffer[..=i])
                    .map(Some)
                    .map_err(|_| INVALID);
            }
        }
    }
    Err("431 Request Header Fields Too Large")
}

fn respond(root: &Path, host: &str, mut stream: TcpStream) -> io::Result<()> {
    stream.set_write_timeout(Some(Duration::from_secs(5)))?;
    let mut buffer = [0; HEADER_LIMIT];
    let request = match read_request(&stream, &mut buffer) {
        Ok(Some(request)) => request,
        Ok(None) => return Ok(()),
        Err(status) => {
            headers(&mut stream, status, "text/plain", 0)?;
            stream.shutdown(Shutdown::Write)?;
            // Closing with unread bytes can reset the connection before the 4xx
            // reaches the peer. Discard queued input only, without waiting for a client.
            stream.set_nonblocking(true)?;
            let _ = relift_cache::copy_stream(stream.take(64 * 1024), io::sink());
            return Ok(());
        }
    };
    let mut lines = request.lines();
    let mut fields = lines.next().unwrap_or_default().split_ascii_whitespace();
    let (Some(method), Some(target), Some("HTTP/1.1" | "HTTP/1.0"), None) =
        (fields.next(), fields.next(), fields.next(), fields.next())
    else {
        return headers(&mut stream, "400 Bad Request", "text/plain", 0);
    };
    let mut host_valid = false;
    for line in lines {
        if let Some((name, value)) = line.split_once(':')
            && name.eq_ignore_ascii_case("host")
        {
            if host_valid || value.trim() != host {
                return headers(&mut stream, "400 Bad Request", "text/plain", 0);
            }
            host_valid = true;
        }
    }
    if !host_valid {
        return headers(&mut stream, "400 Bad Request", "text/plain", 0);
    }
    if !matches!(method, "GET" | "HEAD") {
        return headers(&mut stream, "405 Method Not Allowed", "text/plain", 0);
    }
    let (name, media) = match target.split('?').next().unwrap_or_default() {
        "/" | "/index.html" => ("index.html", "text/html; charset=utf-8"),
        "/program.wasm" => ("program.wasm", "application/wasm"),
        "/licenses/runtime-NOTICES" => ("licenses/runtime-NOTICES", "text/plain; charset=utf-8"),
        _ => return headers(&mut stream, "404 Not Found", "text/plain", 0),
    };
    let Ok(path) = root.join(name).canonicalize() else {
        return headers(&mut stream, "404 Not Found", "text/plain", 0);
    };
    if !path.starts_with(root) || !path.is_file() {
        return headers(&mut stream, "404 Not Found", "text/plain", 0);
    }
    let mut file = File::open(path)?;
    headers(&mut stream, "200 OK", media, file.metadata()?.len())?;
    if method == "GET" {
        relift_cache::copy_stream(&mut file, &mut stream)?;
    }
    Ok(())
}

/// Serve the streaming game package in the current directory on loopback.
///
/// # Errors
/// A required package file is missing or the loopback address cannot be bound.
pub fn run(port: u16) -> io::Result<()> {
    let root = std::env::current_dir()?.canonicalize()?;
    if !root.join("index.html").is_file() || !root.join("program.wasm").is_file() {
        return Err(io::Error::new(
            io::ErrorKind::NotFound,
            "run relift serve-web from the packaged folder containing index.html and program.wasm",
        ));
    }
    let listener = bind(port)?;
    let host = listener.local_addr()?.to_string();
    println!("Open http://{host}/");
    serve(&root, &host, listener.incoming())
}

fn serve(
    root: &Path,
    host: &str,
    incoming: impl Iterator<Item = io::Result<TcpStream>>,
) -> io::Result<()> {
    for stream in incoming {
        let _ = respond(root, host, stream?);
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;
    use std::io::{BufRead, BufReader};
    use std::net::{SocketAddr, TcpStream};
    use std::path::PathBuf;
    use std::sync::Barrier;
    use std::sync::atomic::{AtomicUsize, Ordering};
    use std::thread::{self, JoinHandle};

    const OUTSIDE: &str = "outside package – must not be served";

    struct Package {
        dir: PathBuf,
        root: PathBuf,
        outside: PathBuf,
    }

    impl Package {
        fn new() -> Self {
            static NEXT: AtomicUsize = AtomicUsize::new(0);
            let dir = std::env::temp_dir().join(format!(
                "relift-web-socket-{}-{}",
                std::process::id(),
                NEXT.fetch_add(1, Ordering::Relaxed),
            ));
            fs::create_dir(&dir).unwrap();
            let root = dir.join("package");
            let outside = dir.join("outside.html");
            fs::create_dir(&root).unwrap();
            relift_cache::write_if_changed(&root.join("index.html"), b"viewer").unwrap();
            relift_cache::write_if_changed(&root.join("program.wasm"), b"module").unwrap();
            relift_cache::write_if_changed(&outside, OUTSIDE.as_bytes()).unwrap();
            Self {
                dir,
                root: root.canonicalize().unwrap(),
                outside: outside.canonicalize().unwrap(),
            }
        }

        fn serve(&self, requests: usize) -> (SocketAddr, JoinHandle<()>) {
            let listener = bind(0).unwrap();
            let address = listener.local_addr().unwrap();
            assert!(address.ip().is_loopback());
            let root = self.root.clone();
            let handle = thread::spawn(move || {
                serve(
                    &root,
                    &address.to_string(),
                    listener.incoming().take(requests),
                )
                .unwrap();
            });
            (address, handle)
        }
    }

    impl Drop for Package {
        fn drop(&mut self) {
            fs::remove_dir_all(&self.dir).unwrap();
        }
    }

    fn connect(address: SocketAddr) -> TcpStream {
        let timeout = Duration::from_secs(6);
        let socket = TcpStream::connect_timeout(&address, timeout).unwrap();
        socket.set_read_timeout(Some(timeout)).unwrap();
        socket.set_write_timeout(Some(timeout)).unwrap();
        socket
    }

    fn response(socket: TcpStream) -> (u16, String) {
        let mut reader = BufReader::new(socket);
        let mut status = String::new();
        reader.read_line(&mut status).unwrap();
        assert!(
            status.starts_with("HTTP/1.1 "),
            "missing HTTP response: {status:?}"
        );
        let code = status
            .split_ascii_whitespace()
            .nth(1)
            .unwrap()
            .parse()
            .unwrap();
        let mut policy = (false, false);
        let mut length = None;
        loop {
            let mut line = String::new();
            assert!(
                reader.read_line(&mut line).unwrap() > 0,
                "truncated headers"
            );
            match line.as_str() {
                "\r\n" => break,
                "Cross-Origin-Opener-Policy: same-origin\r\n" => policy.0 = true,
                "Cross-Origin-Embedder-Policy: require-corp\r\n" => policy.1 = true,
                _ => {
                    if let Some(value) = line.strip_prefix("Content-Length: ") {
                        length = Some(value.trim_end().parse::<usize>().unwrap());
                    }
                }
            }
        }
        assert_eq!(policy, (true, true), "{status:?} lacked COOP or COEP");
        let mut body = vec![0; length.unwrap()];
        reader.read_exact(&mut body).unwrap();
        (code, String::from_utf8(body).unwrap())
    }

    fn request(address: SocketAddr, method: &str, target: &str) -> (u16, String) {
        let mut socket = connect(address);
        write!(
            socket,
            "{method} {target} HTTP/1.1\r\nHost: {address}\r\n\r\n"
        )
        .unwrap();
        response(socket)
    }

    fn rejected(result: (u16, String), context: &str) {
        let (code, body) = result;
        assert!(
            (400..500).contains(&code),
            "{context}: received HTTP {code}"
        );
        assert!(
            !body.contains(OUTSIDE),
            "{context}: exposed outside package data"
        );
    }

    fn still_serving(address: SocketAddr) {
        assert_eq!(request(address, "GET", "/"), (200, "viewer".into()));
    }

    #[test]
    fn path_variants_remain_outside_the_allowlist() {
        let package = Package::new();
        let absolute = format!(
            "/{}",
            package.outside.to_string_lossy().trim_start_matches('/')
        );
        let targets = [
            "/../outside.html",
            "/%2e%2e/outside.html",
            "/..%2foutside.html",
            "/..%5coutside.html",
            &absolute,
            "/%252e%252e%252foutside.html",
        ];
        let (address, server) = package.serve(2 * (targets.len() + 1));
        for target in targets
            .iter()
            .copied()
            .chain([format!("http://{address}/index.html").as_str()])
        {
            rejected(request(address, "GET", target), target);
            still_serving(address);
        }
        server.join().unwrap();
    }

    #[cfg(unix)]
    #[test]
    fn allowlisted_symlink_cannot_serve_a_file_outside_the_package() {
        let package = Package::new();
        fs::create_dir(package.root.join("licenses")).unwrap();
        std::os::unix::fs::symlink(
            &package.outside,
            package.root.join("licenses/runtime-NOTICES"),
        )
        .unwrap();
        let (address, server) = package.serve(2);
        rejected(
            request(address, "GET", "/licenses/runtime-NOTICES"),
            "external symlink",
        );
        still_serving(address);
        server.join().unwrap();
    }

    #[test]
    fn request_line_over_64_kib_gets_a_response() {
        let package = Package::new();
        let (address, server) = package.serve(2);
        let mut socket = connect(address);
        let target = format!("/{}", "a".repeat(64 * 1024));
        // The host may close before the client finishes sending the oversized request.
        if let Err(err) = write!(socket, "GET {target} HTTP/1.1\r\nHost: {address}\r\n\r\n") {
            assert!(
                matches!(
                    err.kind(),
                    io::ErrorKind::BrokenPipe | io::ErrorKind::ConnectionReset
                ),
                "{err}"
            );
        }
        rejected(response(socket), "oversized request line");
        still_serving(address);
        server.join().unwrap();
    }

    #[test]
    fn incomplete_headers_time_out_and_release_the_server() {
        let package = Package::new();
        let (address, server) = package.serve(2);
        let mut socket = connect(address);
        write!(
            socket,
            "GET / HTTP/1.1\r\nHost: {address}\r\nX-Incomplete: "
        )
        .unwrap();
        let mut drip = socket.try_clone().unwrap();
        socket
            .set_read_timeout(Some(Duration::from_secs(4)))
            .unwrap();
        let (stop, cancelled) = std::sync::mpsc::channel::<()>();
        let writer = thread::spawn(move || {
            // Keep the socket active past the server's deadline without ever finishing
            // the header. An inactivity-only timeout would keep restarting.
            while let Err(std::sync::mpsc::RecvTimeoutError::Timeout) =
                cancelled.recv_timeout(Duration::from_millis(250))
            {
                if drip.write_all(b"x").is_err() {
                    break;
                }
            }
        });
        let result = response(socket);
        drop(stop);
        writer.join().unwrap();
        assert_eq!(result.0, 408);
        rejected(result, "incomplete headers");
        still_serving(address);
        server.join().unwrap();
    }

    #[test]
    fn non_get_post_is_rejected_without_stopping_the_server() {
        let package = Package::new();
        let (address, server) = package.serve(2);
        rejected(request(address, "POST", "/index.html"), "POST");
        still_serving(address);
        server.join().unwrap();
    }

    #[test]
    fn fifty_parallel_connections_are_rejected_without_stopping_the_server() {
        const CLIENTS: usize = 50;
        let package = Package::new();
        let (address, server) = package.serve(CLIENTS + 1);
        let sockets: Vec<_> = (0..CLIENTS).map(|_| connect(address)).collect();
        let start = &Barrier::new(CLIENTS);
        thread::scope(|scope| {
            for mut socket in sockets {
                scope.spawn(move || {
                    start.wait();
                    write!(
                        socket,
                        "GET /outside.html HTTP/1.1\r\nHost: {address}\r\n\r\n"
                    )
                    .unwrap();
                    rejected(response(socket), "parallel request for a non-package file");
                });
            }
        });
        still_serving(address);
        server.join().unwrap();
    }

    #[test]
    fn web_package_is_isolated_and_does_not_serve_other_files() {
        let root = std::env::temp_dir().join(format!("relift-web-test-{}", std::process::id()));
        std::fs::create_dir_all(root.join("licenses")).unwrap();
        relift_cache::write_if_changed(&root.join("index.html"), b"viewer").unwrap();
        relift_cache::write_if_changed(&root.join("program.wasm"), b"module").unwrap();
        relift_cache::write_if_changed(&root.join("licenses/runtime-NOTICES"), b"notices").unwrap();
        relift_cache::write_if_changed(&root.join("input.gb"), b"private").unwrap();
        let root = root.canonicalize().unwrap();
        let listener = bind(0).unwrap();
        let address = listener.local_addr().unwrap();
        assert!(address.ip().is_loopback());
        let host = address.to_string();
        let thread = std::thread::spawn({
            let root = root.clone();
            move || {
                for stream in listener.incoming().take(7) {
                    respond(&root, &host, stream.unwrap()).unwrap();
                }
            }
        });
        let request = |method: &str, path: &str, host: &str| {
            let mut stream = TcpStream::connect(address).unwrap();
            write!(stream, "{method} {path} HTTP/1.1\r\nHost: {host}\r\n\r\n").unwrap();
            let mut response = String::new();
            stream.read_to_string(&mut response).unwrap();
            response
        };
        let address = address.to_string();
        let page = request("GET", "/?module=program.wasm", &address);
        assert!(page.starts_with("HTTP/1.1 200"), "{page}");
        assert!(page.contains("Cross-Origin-Opener-Policy: same-origin\r\n"));
        assert!(page.contains("Cross-Origin-Embedder-Policy: require-corp\r\n"));
        assert!(page.contains("Cross-Origin-Resource-Policy: same-origin\r\n"));
        assert!(page.ends_with("\r\n\r\nviewer"));
        let wasm = request("HEAD", "/program.wasm", &address);
        assert!(wasm.contains("Content-Type: application/wasm\r\n"));
        assert!(wasm.contains("Content-Length: 6\r\n") && wasm.ends_with("\r\n\r\n"));
        assert!(request("GET", "/licenses/runtime-NOTICES", &address).ends_with("\r\n\r\nnotices"));
        assert!(request("GET", "/input.gb", &address).starts_with("HTTP/1.1 404"));
        assert!(request("GET", "/%2e%2e/index.html", &address).starts_with("HTTP/1.1 404"));
        assert!(request("POST", "/index.html", &address).starts_with("HTTP/1.1 405"));
        assert!(request("GET", "/program.wasm", "untrusted.example").starts_with("HTTP/1.1 400"));
        thread.join().unwrap();
        std::fs::remove_dir_all(root).unwrap();
    }
}
