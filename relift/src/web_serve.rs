//! Local HTTP host for the standalone Wasm game package.

use std::fs::File;
use std::io::{self, BufRead, BufReader, Read, Write};
use std::net::{Ipv4Addr, TcpListener, TcpStream};
use std::path::Path;
use std::time::Duration;

fn bind(port: u16) -> io::Result<TcpListener> {
    TcpListener::bind((Ipv4Addr::LOCALHOST, port))
}

fn headers(out: &mut TcpStream, status: &str, media: &str, size: u64) -> io::Result<()> {
    write!(
        out,
        "HTTP/1.1 {status}\r\nConnection: close\r\nContent-Type: {media}\r\nContent-Length: {size}\r\n\
        Cross-Origin-Opener-Policy: same-origin\r\nCross-Origin-Embedder-Policy: require-corp\r\n\
        Cross-Origin-Resource-Policy: same-origin\r\nX-Content-Type-Options: nosniff\r\n\r\n"
    )
}

fn respond(root: &Path, host: &str, mut stream: TcpStream) -> io::Result<()> {
    stream.set_read_timeout(Some(Duration::from_secs(2)))?;
    stream.set_write_timeout(Some(Duration::from_secs(5)))?;
    let mut input = BufReader::new((&stream).take(8192));
    let mut request = String::new();
    input.read_line(&mut request)?;
    if request.is_empty() {
        return Ok(());
    }
    let fields: Vec<_> = request.split_ascii_whitespace().collect();
    let [method, target, "HTTP/1.1" | "HTTP/1.0"] = fields[..] else {
        return headers(&mut stream, "400 Bad Request", "text/plain", 0);
    };
    let mut line = String::new();
    let mut host_valid = false;
    loop {
        line.clear();
        input.read_line(&mut line)?;
        if line == "\r\n" || line == "\n" {
            break;
        }
        if let Some((name, value)) = line.split_once(':')
            && name.eq_ignore_ascii_case("host")
        {
            if host_valid || value.trim() != host {
                return headers(&mut stream, "400 Bad Request", "text/plain", 0);
            }
            host_valid = true;
        }
        if line.is_empty() {
            return headers(&mut stream, "400 Bad Request", "text/plain", 0);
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
        io::copy(&mut file, &mut stream)?;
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
    for stream in listener.incoming() {
        let _ = respond(&root, &host, stream?);
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::net::TcpStream;

    #[test]
    fn web_package_is_isolated_and_does_not_serve_other_files() {
        let root = std::env::temp_dir().join(format!("relift-web-test-{}", std::process::id()));
        std::fs::create_dir_all(root.join("licenses")).unwrap();
        std::fs::write(root.join("index.html"), b"viewer").unwrap();
        std::fs::write(root.join("program.wasm"), b"module").unwrap();
        std::fs::write(root.join("licenses/runtime-NOTICES"), b"notices").unwrap();
        std::fs::write(root.join("input.gb"), b"private").unwrap();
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
