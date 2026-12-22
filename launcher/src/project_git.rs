//! Anonymous smart or static HTTP snapshot. No Git executable, checkout or repository metadata.
use std::io::{self, Read};
use std::path::{Path, PathBuf};

#[path = "project_git_pack.rs"]
mod pack;

#[derive(Debug)]
pub struct GitProject {
    pub project: PathBuf,
    pub commit: String,
}

fn validate(url: &str) -> io::Result<()> {
    let rest = url.strip_prefix("https://").or_else(|| {
        url.strip_prefix("http://")
            .filter(|s| s.starts_with("127.0.0.1:") || s.starts_with("localhost:"))
    });
    if !rest
        .and_then(|r| r.split_once('/'))
        .is_some_and(|(host, path)| !host.is_empty() && !path.is_empty() && !host.contains('%'))
        || url.contains(['@', '?', '#', '\\'])
        || url.chars().any(|c| c.is_control() || c.is_whitespace())
    {
        return Err(io::Error::other(
            "Expected an anonymous HTTPS Git repository URL",
        ));
    }
    Ok(())
}

fn request(url: &str, want: Option<&str>) -> io::Result<Vec<u8>> {
    use relift_http::{agent, Options, Route};
    let agent = agent(
        url,
        "relift-launcher",
        Options {
            route: Route::Environment,
            redirects: 0,
            deadline: None,
        },
    )?;
    let response = if let Some(id) = want {
        agent
            .post(url)
            .header("Content-Type", "application/x-git-upload-pack-request")
            .header("Accept", "application/x-git-upload-pack-result")
            .send(format!("0032want {id}\n000ddeepen 1\n00000009done\n").as_bytes())
    } else {
        agent.get(url).call()
    }
    .map_err(io::Error::other)?;
    match response.status().as_u16() {
        200 => (),
        404 => return Err(io::Error::new(io::ErrorKind::NotFound, "Git HTTP 404")),
        code => {
            return Err(io::Error::other(format!(
                "Git HTTP request failed (HTTP {code}); use a direct repository URL"
            )))
        }
    }
    let mut reader = response.into_body().into_reader();
    let mut data = Vec::new();
    let mut buf = [0; 65536];
    loop {
        let n = reader.read(&mut buf)?;
        if n == 0 {
            return Ok(data);
        }
        data.try_reserve(n).map_err(io::Error::other)?;
        data.extend_from_slice(&buf[..n]);
    }
}

fn head(refs: &[u8]) -> io::Result<String> {
    let err = || io::Error::other("Git server must advertise shallow SHA-1 HEAD");
    let first = refs
        .strip_prefix(b"001e# service=git-upload-pack\n0000")
        .ok_or_else(err)?;
    let len = usize::from_str_radix(
        std::str::from_utf8(first.get(..4).ok_or_else(err)?).map_err(|_| err())?,
        16,
    )
    .map_err(|_| err())?;
    let line = first.get(4..len).ok_or_else(err)?;
    let id = line.get(..40).ok_or_else(err)?;
    let caps = line[40..].strip_prefix(b" HEAD\0").ok_or_else(err)?;
    if !id.iter().all(u8::is_ascii_hexdigit)
        || !caps.split(u8::is_ascii_whitespace).any(|c| c == b"shallow")
    {
        return Err(err());
    }
    String::from_utf8(id.to_vec()).map_err(io::Error::other)
}

fn static_head(refs: &[u8], head: &[u8]) -> io::Result<String> {
    let err = || io::Error::other("Git remote has no SHA-1 default HEAD");
    // Ref names are bytes, not Unicode text. Strip line endings only.
    let head = head.strip_suffix(b"\n").unwrap_or(head);
    let head = head.strip_suffix(b"\r").unwrap_or(head);
    // A symbolic HEAD is a lookup key only. Never append server text to a URL.
    let id = if let Some(name) = head.strip_prefix(b"ref: ") {
        refs.split(|&b| b == b'\n')
            .find_map(|line| {
                let line = line.strip_suffix(b"\r").unwrap_or(line);
                let (id, key) = line.split_at_checked(40)?;
                (key.strip_prefix(b"\t")? == name).then_some(id)
            })
            .ok_or_else(err)?
    } else {
        head
    };
    if id.len() != 40 || !id.iter().all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f')) {
        return Err(err());
    }
    String::from_utf8(id.to_vec()).map_err(|_| err())
}

/// Pin the remote default commit and open its regular files in the project library.
pub fn fetch(url: &str, library: &Path) -> io::Result<GitProject> {
    let (commit, files) = download(url)?;
    let project = crate::ui::source_view::archive::prepare(library, files)?.publish()?;
    Ok(GitProject { project, commit })
}

pub(crate) type Snapshot = std::collections::BTreeMap<String, Vec<u8>>;

pub(crate) fn download(url: &str) -> io::Result<(String, Snapshot)> {
    let url = url.trim_end_matches('/');
    validate(url)?;
    let refs = request(&format!("{url}/info/refs?service=git-upload-pack"), None)?;
    if !refs.starts_with(b"001e# service=git-upload-pack") {
        let commit = static_head(&refs, &request(&format!("{url}/HEAD"), None)?)?;
        let files = pack::static_snapshot(&commit, |path| {
            request(&format!("{url}/objects/{path}"), None)
        })?;
        return Ok((commit, files));
    }
    let commit = head(&refs)?;
    let body = request(&format!("{url}/git-upload-pack"), Some(&commit))?;
    let prefix = format!("0034shallow {commit}00000008NAK\n");
    let bytes = body
        .strip_prefix(prefix.as_bytes())
        .or_else(|| body.strip_prefix(b"00000008NAK\n"))
        .ok_or_else(|| io::Error::other("Git server refused shallow fetch"))?;
    let files = pack::snapshot(bytes, &commit)?;
    Ok((commit, files))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn static_head_preserves_ref_bytes() {
        let id = "09bb19aeb185bddc45954d14ae0906d5895a25b1";
        let refs = format!(
            "{}\trefs/heads/stable\n{id}\trefs/heads/stable\u{a0}\n",
            "1".repeat(40)
        );
        let head = "ref: refs/heads/stable\u{a0}\n".as_bytes();
        assert_eq!(static_head(refs.as_bytes(), head).unwrap(), id);
        let mut refs = refs.into_bytes();
        refs.extend_from_slice(id.as_bytes());
        refs.extend_from_slice(b"\trefs/heads/other\xff\n");
        assert_eq!(static_head(&refs, head).unwrap(), id);
    }

    #[test]
    fn static_head_resolves_exact_ref_or_detached_id() {
        let id = "09bb19aeb185bddc45954d14ae0906d5895a25b1";
        let refs = format!(
            "{}\trefs/heads/main\n{id}\trefs/heads/stable\n",
            "1".repeat(40)
        );
        assert_eq!(
            static_head(refs.as_bytes(), b"ref: refs/heads/stable\n").unwrap(),
            id
        );
        assert_eq!(static_head(b"", id.as_bytes()).unwrap(), id);
        assert!(static_head(refs.as_bytes(), b"ref: stable").is_err());
        assert!(static_head(b"", "../x".repeat(10).as_bytes()).is_err());
        assert!(static_head(b"bad\trefs/heads/main", b"ref: refs/heads/main").is_err());
    }
}
