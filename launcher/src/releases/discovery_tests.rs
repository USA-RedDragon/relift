//! Offline contract for a configured second index. No public endpoints are contacted.
use super::*;
use serde_json::json;
use std::io::{BufRead, BufReader, Write};
use std::net::{TcpListener, TcpStream};

// Detached Ed25519 signature over exactly MANIFEST. Only the test public key is retained.
const KEY: [u8; 32] = [
    166, 210, 205, 200, 202, 137, 88, 227, 98, 171, 252, 98, 67, 8, 115, 15, 73, 0, 175, 37, 102,
    248, 73, 122, 125, 139, 42, 9, 189, 83, 145, 74,
];
const SIG: [u8; 64] = [
    248, 167, 206, 199, 142, 129, 97, 190, 119, 185, 216, 158, 29, 113, 245, 160, 83, 61, 31, 242,
    9, 112, 150, 228, 168, 128, 139, 61, 213, 92, 231, 92, 125, 95, 114, 154, 193, 216, 216, 105,
    112, 177, 87, 64, 59, 166, 33, 158, 3, 221, 94, 106, 72, 64, 29, 77, 24, 16, 196, 190, 13, 117,
    79, 11,
];
const MANIFEST: &str = r#"{"schema":1,"component":"cli","tag":"cli-v1.0.0","version":"1.0.0","abi":20,"requires":{"abi":{"min":20,"max":20}},"assets":[{"name":"relift-linux-x64","size":4,"host":"linux-x64","sha256":"9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08","urls":["https://github.com/USA-RedDragon/relift/releases/download/cli-v1.0.0/relift-linux-x64","https://mirror.invalid/cli-v1.0.0/relift-linux-x64"]}]}"#;
const PRIMARY: &str = "/releases?per_page=100&page=1";
const INDEX: &str = "/mirror/index.json";
const META: &str = "/mirror/cli-v1.0.0/manifest.json";
const SIGNATURE: &str = "/mirror/cli-v1.0.0/manifest.json.sig";

fn exercise(
    status: &'static str,
    manifest: &str,
    attempts: usize,
) -> (Vec<Result<Catalog, String>>, Vec<String>) {
    with_signature(status, manifest, attempts, &SIG, &KEY)
}

fn with_signature(
    status: &'static str,
    manifest: &str,
    attempts: usize,
    signature: &[u8],
    key: &[u8; 32],
) -> (Vec<Result<Catalog, String>>, Vec<String>) {
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = listener.local_addr().unwrap();
    let base = format!("http://{addr}");
    let signed: serde_json::Value = serde_json::from_str(MANIFEST).unwrap();
    let index = json!([{"tag_name":"cli-v1.0.0","draft":false,"prerelease":false,"assets":[
        {"name":"relift-linux-x64","size":4,"browser_download_url":signed["assets"][0]["urls"][0]},
        {"name":"manifest.json","size":manifest.len(),"browser_download_url":format!("{base}{META}")},
        {"name":"manifest.json.sig","size":SIG.len(),"browser_download_url":format!("{base}{SIGNATURE}")},
        {"name":"SHA256SUMS","size":83,"browser_download_url":format!("{base}/mirror/cli-v1.0.0/SHA256SUMS")}
    ]}]).to_string();
    let root = tempfile::tempdir().unwrap();
    std::thread::scope(|scope| {
        let server = scope.spawn(move || {
            let mut paths = Vec::new();
            for socket in listener.incoming() {
                let mut socket = socket.unwrap();
                let mut lines = BufReader::new(&socket).lines().map(Result::unwrap);
                let Some(first) = lines.next() else { break };
                for line in lines.take_while(|s| !s.is_empty()) {
                    assert!(!line.to_ascii_lowercase().starts_with("authorization:"));
                }
                let path = first.split_whitespace().nth(1).unwrap();
                paths.push(path.to_owned());
                let (code, body): (&str, &[u8]) = match path {
                    PRIMARY => (status, b"[]"),
                    INDEX => ("200 OK", index.as_bytes()),
                    META => ("200 OK", manifest.as_bytes()),
                    SIGNATURE => ("200 OK", signature),
                    _ => panic!("unexpected discovery request {path}"),
                };
                write!(
                    socket,
                    "HTTP/1.1 {code}\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                    body.len()
                )
                .unwrap();
                socket.write_all(body).unwrap();
            }
            paths
        });
        // An empty connection also stops accept if discovery panics during the test.
        struct Stop(std::net::SocketAddr);
        impl Drop for Stop {
            fn drop(&mut self) {
                let _ = TcpStream::connect(self.0);
            }
        }
        let stop = Stop(addr);
        let results = (0..attempts)
            .map(|_| {
                discover(
                    &format!("{base}/releases"),
                    false,
                    Some(root.path()),
                    Some((&format!("{base}{INDEX}"), key)),
                )
            })
            .collect();
        drop(stop);
        (results, server.join().unwrap())
    })
}

fn available(status: &'static str, attempts: usize) {
    let (results, paths) = exercise(status, MANIFEST, attempts);
    for result in results {
        let catalog = result.unwrap_or_else(|e| {
            panic!("{status}: expected signed fallback, got {e}; requests {paths:?}")
        });
        let [row] = catalog.components.as_slice() else {
            panic!("expected one CLI")
        };
        assert_eq!(row.id(), "relift-cli-linux-x64");
        assert_eq!(row.version, "1.0.0");
        assert_eq!(
            row.url,
            "https://github.com/USA-RedDragon/relift/releases/download/cli-v1.0.0/relift-linux-x64"
        );
        assert_eq!(
            row.mirrors,
            ["https://mirror.invalid/cli-v1.0.0/relift-linux-x64"]
        );
        assert_eq!(
            row.sha256.as_deref(),
            Some("9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08")
        );
    }
    assert_eq!(&paths[..2], [PRIMARY, INDEX]);
    assert_eq!(
        paths.iter().filter(|p| *p == PRIMARY).count(),
        1,
        "respect persisted backoff"
    );
    assert!(paths.iter().any(|p| p == SIGNATURE));
}

#[test]
fn outage() {
    available("503 Service Unavailable", 1);
}

#[cfg(not(any(target_arch = "wasm32", target_os = "android")))]
#[test]
fn signed_mirror_discovery_without_curl() {
    if crate::test_without_path("releases::discovery_tests::signed_mirror_discovery_without_curl") {
        available("503 Service Unavailable", 1);
    }
}
#[test]
fn exhausted() {
    available("403 Forbidden\r\nX-RateLimit-Remaining: 0", 2);
}
#[test]
fn retry_after() {
    available("429 Too Many Requests\r\nRetry-After: 120", 2);
}
#[test]
fn healthy_empty_primary_is_authoritative() {
    let (rows, paths) = exercise("200 OK", MANIFEST, 1);
    assert!(rows[0].as_ref().unwrap().components.is_empty());
    assert_eq!(paths, [PRIMARY]);
}
#[test]
fn authentication_error_does_not_switch_sources() {
    let (rows, paths) = exercise("401 Unauthorized", MANIFEST, 1);
    assert!(rows[0].is_err());
    assert_eq!(paths, [PRIMARY]);
}

#[test]
fn changed_digest_invalidates_signature() {
    let (rows, paths) = exercise(
        "503 Service Unavailable",
        &MANIFEST.replace("9f86d081", "af86d081"),
        1,
    );
    assert!(rows[0].is_err());
    assert!(
        paths.iter().any(|p| p == SIGNATURE),
        "must reach signature verification: {paths:?}"
    );
}
#[test]
fn forbidden_without_rate_limit_is_authoritative() {
    let (rows, paths) = exercise("403 Forbidden", MANIFEST, 2);
    assert!(rows.iter().all(Result::is_err));
    assert_eq!(paths, [PRIMARY, PRIMARY]);
}

#[test]
fn missing_truncated_or_corrupt_signature_fails_closed() {
    let mut corrupt = SIG;
    corrupt[0] ^= 1;
    for signature in [&SIG[..0], &SIG[..63], &corrupt[..]] {
        let (rows, paths) = with_signature("503 Service Unavailable", MANIFEST, 1, signature, &KEY);
        assert!(rows[0].as_ref().unwrap_err().contains("signature"));
        assert_eq!(paths, [PRIMARY, INDEX, META, SIGNATURE]);
    }
}

#[test]
fn different_public_key_fails_closed() {
    let mut other = KEY;
    other[31] ^= 128;
    let (rows, paths) = with_signature("503 Service Unavailable", MANIFEST, 1, &SIG, &other);
    assert!(rows[0].as_ref().unwrap_err().contains("signature"));
    assert_eq!(paths, [PRIMARY, INDEX, META, SIGNATURE]);
}
