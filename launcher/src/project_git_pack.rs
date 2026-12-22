//! Read Git pack v2/v3 whole objects and offset/reference deltas.
use flate2::bufread::ZlibDecoder;
use sha1::{Digest, Sha1};
use std::{
    collections::{BTreeMap, HashMap, HashSet},
    io::{self, Read},
};

type Id = [u8; 20];
type Objects = HashMap<Id, (&'static str, Vec<u8>)>;

fn invalid() -> io::Error {
    io::Error::other("Invalid or oversized Git pack or tree")
}

fn parse_id(raw: &[u8]) -> io::Result<Id> {
    let mut id = [0; 20];
    if raw.len() != 40 || !raw.iter().all(u8::is_ascii_hexdigit) {
        return Err(invalid());
    }
    for (byte, pair) in id.iter_mut().zip(raw.as_chunks::<2>().0) {
        *byte = u8::from_str_radix(std::str::from_utf8(pair).map_err(|_| invalid())?, 16)
            .map_err(|_| invalid())?;
    }
    Ok(id)
}

#[derive(Clone, Copy, Eq, Hash, PartialEq)]
enum Base {
    Offset(usize),
    Object(Id),
}

fn byte(data: &mut &[u8]) -> io::Result<u8> {
    data.split_off_first().copied().ok_or_else(invalid)
}

// Object headers start with four size bits; delta lengths start with seven.
fn size(data: &mut &[u8], mut b: u8, mut shift: u32) -> io::Result<usize> {
    let mut value = usize::from(b) & ((1 << shift) - 1);
    while b & 128 != 0 {
        b = byte(data)?;
        let part = usize::from(b & 127);
        if shift >= usize::BITS || part > usize::MAX >> shift {
            return Err(invalid());
        }
        value |= part << shift;
        shift += 7;
    }
    Ok(value)
}

fn base_offset(data: &mut &[u8], offset: usize) -> io::Result<usize> {
    // Unlike object sizes, OFS_DELTA uses a biased big-endian encoding.
    let mut b = byte(data)?;
    let mut distance = usize::from(b & 127);
    while b & 128 != 0 {
        b = byte(data)?;
        distance = distance
            .checked_add(1)
            .and_then(|n| n.checked_mul(128))
            .and_then(|n| n.checked_add(usize::from(b & 127)))
            .ok_or_else(invalid)?;
    }
    offset
        .checked_sub(distance)
        .filter(|&pos| pos >= 12 && pos < offset)
        .ok_or_else(invalid)
}

fn delta(base: &[u8], mut ops: &[u8]) -> io::Result<Vec<u8>> {
    let first = byte(&mut ops)?;
    if size(&mut ops, first, 7)? != base.len() {
        return Err(invalid());
    }
    let first = byte(&mut ops)?;
    let length = size(&mut ops, first, 7)?;
    let mut result = Vec::new();
    while !ops.is_empty() {
        let op = byte(&mut ops)?;
        let chunk = match op {
            0 => return Err(invalid()),
            1..=127 => ops.split_off(..usize::from(op)).ok_or_else(invalid)?,
            _ => {
                // Only the flagged little-endian bytes are present.
                let mut fields = [0; 7];
                for (i, field) in fields.iter_mut().enumerate() {
                    if op & (1 << i) != 0 {
                        *field = byte(&mut ops)?;
                    }
                }
                let start = u32::from_le_bytes(fields[..4].try_into().unwrap()) as usize;
                let count = u32::from_le_bytes([fields[4], fields[5], fields[6], 0]) as usize;
                let count = if count == 0 { 65536 } else { count };
                base.get(start..)
                    .and_then(|tail| tail.get(..count))
                    .ok_or_else(invalid)?
            }
        };
        if chunk.len() > length - result.len() {
            return Err(invalid());
        }
        // Do not reserve an untrusted declared length up front.
        result.try_reserve(chunk.len()).map_err(io::Error::other)?;
        result.extend_from_slice(chunk);
    }
    if result.len() != length {
        return Err(invalid());
    }
    Ok(result)
}

fn inflate(data: &mut &[u8], length: usize, retain: bool) -> io::Result<Vec<u8>> {
    let mut decoder = ZlibDecoder::new(*data);
    let bytes = read_body(&mut decoder, length, retain)?;
    *data = decoder.into_inner();
    Ok(bytes)
}

fn read_body(decoder: &mut impl Read, mut remaining: usize, retain: bool) -> io::Result<Vec<u8>> {
    let mut bytes = Vec::new();
    let mut buf = [0; 65536];
    loop {
        let n = decoder.read(&mut buf)?;
        if n == 0 {
            break;
        }
        remaining = remaining.checked_sub(n).ok_or_else(invalid)?;
        if retain {
            bytes.try_reserve(n).map_err(io::Error::other)?;
            bytes.extend_from_slice(&buf[..n]);
        }
    }
    if remaining != 0 {
        return Err(invalid());
    }
    Ok(bytes)
}

struct Delta<'a> {
    offset: usize,
    program: &'a [u8],
    size: usize,
}

fn unpack(pack: &[u8]) -> io::Result<Objects> {
    if pack.len() < 32 || !pack.starts_with(b"PACK\0\0\0") || !matches!(pack[7], 2 | 3) {
        return Err(invalid());
    }
    let (body, checksum) = pack.split_at(pack.len() - 20);
    if Sha1::digest(body).as_slice() != checksum {
        return Err(invalid());
    }
    let count = u32::from_be_bytes(body[8..12].try_into().unwrap());

    let mut data = &body[12..];
    let mut objects = HashMap::new();

    let mut waiting: HashMap<Base, Vec<Delta<'_>>> = HashMap::new();
    let mut ready = Vec::new();
    for _ in 0..count {
        let offset = body.len() - data.len();
        let header = byte(&mut data)?;
        let len = size(&mut data, header, 4)?;
        let base = match (header >> 4) & 7 {
            kind @ 1..=4 => {
                let kind = ["commit", "tree", "blob", "tag"][usize::from(kind - 1)];
                let bytes = inflate(&mut data, len, true)?;
                ready.try_reserve(1).map_err(io::Error::other)?;
                ready.push((offset, kind, bytes));
                continue;
            }
            6 => Base::Offset(base_offset(&mut data, offset)?),
            7 => Base::Object(
                data.split_off(..20)
                    .ok_or_else(invalid)?
                    .try_into()
                    .unwrap(),
            ),
            _ => return Err(invalid()),
        };
        // A pack has no compressed lengths. Walk the zlib stream to find
        // its end but retain only a borrowed slice until its base is ready.
        let compressed = data;
        inflate(&mut data, len, false)?;
        waiting.try_reserve(1).map_err(io::Error::other)?;
        let siblings = waiting.entry(base).or_default();
        siblings.try_reserve(1).map_err(io::Error::other)?;
        siblings.push(Delta {
            offset,
            program: &compressed[..compressed.len() - data.len()],
            size: len,
        });
    }
    if !data.is_empty() {
        return Err(invalid());
    }

    // A REF_DELTA can precede its base. Resolve each edge once, without
    // recursing on pack-controlled chain depth or scanning for missing IDs.
    while let Some((offset, kind, bytes)) = ready.pop() {
        let id: Id = Sha1::new()
            .chain_update(format!("{kind} {}\0", bytes.len()))
            .chain_update(&bytes)
            .finalize()
            .into();
        for key in [Base::Object(id), Base::Offset(offset)] {
            if let Some(children) = waiting.remove(&key) {
                ready
                    .try_reserve(children.len())
                    .map_err(io::Error::other)?;
                for mut child in children {
                    let ops = inflate(&mut child.program, child.size, true)?;
                    ready.push((child.offset, kind, delta(&bytes, &ops)?));
                }
            }
        }
        objects.try_reserve(1).map_err(io::Error::other)?;
        objects.insert(id, (kind, bytes));
    }
    if !waiting.is_empty() {
        return Err(invalid());
    }
    Ok(objects)
}

fn object<'a>(objects: &'a Objects, id: &Id, kind: &str) -> io::Result<&'a Vec<u8>> {
    objects
        .get(id)
        .filter(|(k, _)| *k == kind)
        .map(|(_, v)| v)
        .ok_or_else(invalid)
}

pub(super) fn snapshot(pack: &[u8], commit: &str) -> io::Result<BTreeMap<String, Vec<u8>>> {
    let objects = unpack(pack)?;
    checkout(commit, |id, kind| object(&objects, id, kind))
}

fn loose_object(compressed: &[u8], id: &Id, kind: &str) -> io::Result<Vec<u8>> {
    let mut decoder = ZlibDecoder::new(compressed);
    // The longest valid header is "commit " + 20 decimal digits + NUL.
    let mut header = [0; 28];
    for byte in &mut header {
        decoder.read_exact(std::slice::from_mut(byte))?;
        if *byte == 0 {
            break;
        }
    }
    let end = header.iter().position(|&b| b == 0).ok_or_else(invalid)?;
    let length = std::str::from_utf8(&header[..end])
        .ok()
        .and_then(|s| s.strip_prefix(kind))
        .and_then(|s| s.strip_prefix(' '))
        .and_then(|n| n.parse::<usize>().ok())
        .ok_or_else(invalid)?;
    if &header[..=end] != format!("{kind} {length}\0").as_bytes() {
        return Err(invalid());
    }
    let bytes = read_body(&mut decoder, length, true)?;
    let actual: Id = Sha1::new()
        .chain_update(&header[..=end])
        .chain_update(&bytes)
        .finalize()
        .into();
    if !decoder.into_inner().is_empty() || actual != *id {
        return Err(invalid());
    }
    Ok(bytes)
}

fn hex_id(id: &Id) -> String {
    use std::fmt::Write;
    let mut hex = String::with_capacity(40);
    for byte in id {
        write!(hex, "{byte:02x}").unwrap();
    }
    hex
}

fn loose_path(id: &Id) -> String {
    let hex = hex_id(id);
    format!("{}/{}", &hex[..2], &hex[2..])
}

// `git update-server-info` advertises pack files, not arbitrary URL paths.
fn pack_ids(list: &[u8]) -> io::Result<std::vec::IntoIter<Id>> {
    let mut ids = Vec::new();
    let mut seen = HashSet::new();
    for line in list.split(|&b| b == b'\n') {
        let line = line.strip_suffix(b"\r").unwrap_or(line);
        if line.is_empty() {
            continue;
        }
        let hex = line
            .strip_prefix(b"P pack-")
            .and_then(|s| s.strip_suffix(b".pack"))
            .filter(|s| !s.iter().any(u8::is_ascii_uppercase))
            .ok_or_else(invalid)?;
        let id = parse_id(hex)?;
        seen.try_reserve(1).map_err(io::Error::other)?;
        if seen.insert(id) {
            ids.try_reserve(1).map_err(io::Error::other)?;
            ids.push(id);
        }
    }
    Ok(ids.into_iter())
}

pub(super) fn static_snapshot(
    commit: &str,
    mut get: impl FnMut(&str) -> io::Result<Vec<u8>>,
) -> io::Result<super::Snapshot> {
    use std::rc::Rc;
    let mut cache = HashMap::new();
    let mut packs = None;
    checkout(commit, |id, kind| {
        if !cache.contains_key(id) {
            match get(&loose_path(id)) {
                Ok(compressed) => {
                    let bytes = loose_object(&compressed, id, kind)?;
                    cache.try_reserve(1).map_err(io::Error::other)?;
                    cache.insert(*id, (kind, Rc::new(bytes)));
                }
                Err(e) if e.kind() == io::ErrorKind::NotFound => {
                    // A tree can span loose objects and several independent packs.
                    // Stop as soon as the missing object is available.
                    if packs.is_none() {
                        packs = Some(pack_ids(&get("info/packs")?)?);
                    }
                    for checksum in packs.iter_mut().flatten() {
                        let bytes = get(&format!("pack/pack-{}.pack", hex_id(&checksum)))?;
                        if !bytes.ends_with(&checksum) {
                            return Err(invalid());
                        }
                        let objects = unpack(&bytes)?;
                        cache.try_reserve(objects.len()).map_err(io::Error::other)?;
                        for (key, (ty, data)) in objects {
                            cache.entry(key).or_insert_with(|| (ty, Rc::new(data)));
                        }
                        if cache.contains_key(id) {
                            break;
                        }
                    }
                }
                Err(e) => return Err(e),
            }
        }
        cache
            .get(id)
            .filter(|(ty, _)| *ty == kind)
            .map(|(_, bytes)| Rc::clone(bytes))
            .ok_or_else(invalid)
    })
}

fn checkout<T: std::ops::Deref<Target = Vec<u8>>>(
    commit: &str,
    mut load: impl FnMut(&Id, &'static str) -> io::Result<T>,
) -> io::Result<super::Snapshot> {
    let raw = load(&parse_id(commit.as_bytes())?, "commit")?;
    let root = raw
        .strip_prefix(b"tree ")
        .filter(|r| r.get(40) == Some(&b'\n'))
        .ok_or_else(invalid)?;
    let mut pending = vec![(parse_id(&root[..40])?, String::new())];
    let mut files = BTreeMap::new();
    while let Some((tree, prefix)) = pending.pop() {
        let mut names = HashSet::new();
        let tree = load(&tree, "tree")?;
        let mut data = tree.as_slice();
        while !data.is_empty() {
            let end = data.iter().position(|b| *b == 0).ok_or_else(invalid)?;
            let (mode, name) = std::str::from_utf8(&data[..end])
                .map_err(|_| invalid())?
                .split_once(' ')
                .ok_or_else(invalid)?;
            names.try_reserve(1).map_err(io::Error::other)?;
            if name.contains('/')
                || matches!(name, "." | "..")
                || name.eq_ignore_ascii_case(".git")
                || crate::project_zip::unsafe_component(name)
                || !names.insert(name.to_lowercase())
            {
                return Err(invalid());
            }
            let child: Id = data
                .get(end + 1..end + 21)
                .ok_or_else(invalid)?
                .try_into()
                .unwrap();
            data = &data[end + 21..];
            let mut path = String::new();
            path.try_reserve(
                prefix
                    .len()
                    .checked_add(name.len())
                    .and_then(|n| n.checked_add(1))
                    .ok_or_else(invalid)?,
            )
            .map_err(io::Error::other)?;
            path.push_str(&prefix);
            path.push_str(name);
            match mode {
                "40000" => {
                    path.push('/');
                    pending.try_reserve(1).map_err(io::Error::other)?;
                    pending.push((child, path));
                }
                "100644" | "100755" => {
                    if path.ends_with("/relift.toml") {
                        return Err(invalid());
                    }
                    let bytes = load(&child, "blob")?;
                    let mut copy = Vec::new();
                    copy.try_reserve_exact(bytes.len())
                        .map_err(io::Error::other)?;
                    copy.extend_from_slice(&bytes);
                    files.insert(path, copy);
                }
                _ => return Err(io::Error::other("Git links and submodules are unsupported")),
            }
        }
    }
    if !files.contains_key("relift.toml") {
        return Err(io::Error::other("Missing root relift.toml"));
    }
    Ok(files)
}

#[cfg(test)]
mod tests {
    use super::*;
    use flate2::{write::ZlibEncoder, Compression};
    use std::io::Write;

    #[cfg(not(target_os = "android"))]
    #[test]
    fn static_git_import_from_loopback_without_curl() {
        use std::io::{BufRead, BufReader};
        use std::net::TcpListener;

        if !crate::test_without_path(
            "project_git::pack::tests::static_git_import_from_loopback_without_curl",
        ) {
            return;
        }
        let contents = b"[project]\nname = 'fixture'\n";
        let blob = [format!("blob {}\0", contents.len()).as_bytes(), contents].concat();
        let entries = [b"100644 relift.toml\0", Sha1::digest(&blob).as_slice()].concat();
        let tree = [format!("tree {}\0", entries.len()).as_bytes(), &entries].concat();
        let body = format!("tree {}\n", hex_id(&Sha1::digest(&tree).into()));
        let commit = format!("commit {}\0{body}", body.len());
        let commit_id = hex_id(&Sha1::digest(&commit).into());
        let mut routes = HashMap::from([
            (
                "/repo/info/refs?service=git-upload-pack".to_owned(),
                format!("{commit_id}\trefs/heads/main\n").into_bytes(),
            ),
            ("/repo/HEAD".to_owned(), b"ref: refs/heads/main\n".to_vec()),
        ]);
        for raw in [&blob, &tree, commit.as_bytes()] {
            routes.insert(
                format!("/repo/objects/{}", loose_path(&Sha1::digest(raw).into())),
                loose(raw),
            );
        }
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let url = format!("http://{}/repo", listener.local_addr().unwrap());
        let server = std::thread::spawn(move || {
            while !routes.is_empty() {
                let mut socket = listener.accept().unwrap().0;
                let lines: Vec<_> = BufReader::new(&socket)
                    .lines()
                    .map(Result::unwrap)
                    .take_while(|line| !line.is_empty())
                    .collect();
                let request = lines[0]
                    .strip_prefix("GET ")
                    .unwrap()
                    .strip_suffix(" HTTP/1.1")
                    .unwrap();
                let body = routes.remove(request).unwrap();
                write!(
                    socket,
                    "HTTP/1.1 200 OK\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                    body.len()
                )
                .unwrap();
                socket.write_all(&body).unwrap();
            }
        });
        let (actual, files) = super::super::download(&url).expect("loopback Git import");
        server.join().unwrap();
        assert_eq!(actual, commit_id);
        assert_eq!(files["relift.toml"], contents);
    }

    #[cfg(not(target_os = "android"))]
    #[test]
    fn smart_git_import_from_loopback_without_curl() {
        use std::io::{BufRead, BufReader, Read};
        use std::net::TcpListener;

        if !crate::test_without_path(
            "project_git::pack::tests::smart_git_import_from_loopback_without_curl",
        ) {
            return;
        }
        let mut tree = b"100644 relift.toml\0".to_vec();
        tree.extend_from_slice(&Sha1::digest(b"blob 3\0abc"));
        let tree_id = Sha1::new()
            .chain_update(format!("tree {}\0", tree.len()))
            .chain_update(&tree)
            .finalize();
        let commit = format!("tree {}\n", hex_id(&tree_id.into()));
        let id = hex_id(&Sha1::digest(format!("commit {}\0{commit}", commit.len())).into());
        let head = format!("{id} HEAD\0shallow\n");
        let advert = format!(
            "001e# service=git-upload-pack\n0000{:04x}{head}0000",
            head.len() + 4
        );
        let request_body = format!("0032want {id}\n000ddeepen 1\n00000009done\n");
        let mut response_body = b"00000008NAK\n".to_vec();
        response_body.extend(pack(&[
            entry(0x10, &[], commit.as_bytes()),
            entry(0x20, &[], &tree),
            entry(0x30, &[], b"abc"),
        ]));
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let url = format!("http://{}/repo", listener.local_addr().unwrap());
        let server = std::thread::spawn(move || {
            let mut socket = listener.accept().unwrap().0;
            let lines: Vec<_> = BufReader::new(&socket)
                .lines()
                .map(Result::unwrap)
                .take_while(|line| !line.is_empty())
                .collect();
            assert_eq!(
                lines[0],
                "GET /repo/info/refs?service=git-upload-pack HTTP/1.1"
            );
            write!(
                socket,
                "HTTP/1.1 200 OK\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{advert}",
                advert.len()
            )
            .unwrap();
            drop(socket);
            let mut socket = listener.accept().unwrap().0;
            let mut reader = BufReader::new(&socket);
            let headers: Vec<_> = reader
                .by_ref()
                .lines()
                .map(Result::unwrap)
                .take_while(|line| !line.is_empty())
                .collect();
            assert_eq!(headers[0], "POST /repo/git-upload-pack HTTP/1.1");
            for header in [
                "content-type: application/x-git-upload-pack-request",
                "accept: application/x-git-upload-pack-result",
            ] {
                assert!(headers.iter().any(|line| line.eq_ignore_ascii_case(header)));
            }
            let mut body = vec![0; request_body.len()];
            reader.read_exact(&mut body).unwrap();
            assert_eq!(body, request_body.as_bytes());
            write!(
                socket,
                "HTTP/1.1 200 OK\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                response_body.len()
            )
            .unwrap();
            socket.write_all(&response_body).unwrap();
        });
        let (actual, files) = super::super::download(&url).expect("loopback smart Git import");
        server.join().unwrap();
        assert_eq!(actual, id);
        assert_eq!(files["relift.toml"], b"abc");
    }

    fn loose(raw: &[u8]) -> Vec<u8> {
        let mut encoder = ZlibEncoder::new(Vec::new(), Compression::fast());
        encoder.write_all(raw).unwrap();
        encoder.finish().unwrap()
    }

    #[test]
    fn loose_objects_require_exact_header_size_hash_and_stream() {
        let raw = b"blob 3\0abc";
        let id = Sha1::digest(raw).into();
        let mut compressed = loose(raw);
        assert_eq!(loose_object(&compressed, &id, "blob").unwrap(), b"abc");
        assert!(loose_object(&compressed, &id, "tree").is_err());
        assert!(loose_object(&compressed, &[0; 20], "blob").is_err());
        assert!(loose_object(&compressed[..compressed.len() - 1], &id, "blob").is_err());
        compressed.push(0);
        assert!(loose_object(&compressed, &id, "blob").is_err());
        for raw in [
            b"blob 03\0abc".as_slice(),
            b"blob 2\0abc",
            b"blob 4\0abc",
            b"blob 0",
        ] {
            assert!(loose_object(&loose(raw), &Sha1::digest(raw).into(), "blob").is_err());
        }
    }

    #[test]
    fn loose_checkout_fetches_shared_blob_once_and_skips_history() {
        let blob = b"blob 3\0abc";
        let blob_id = Sha1::digest(blob);
        let mut entries = Vec::new();
        for name in ["relift.toml", "other"] {
            entries.extend_from_slice(format!("100644 {name}\0").as_bytes());
            entries.extend_from_slice(&blob_id);
        }
        let tree = [format!("tree {}\0", entries.len()).into_bytes(), entries].concat();
        let body = format!(
            "tree {}\nparent {}\n",
            hex_id(&Sha1::digest(&tree).into()),
            "1".repeat(40)
        );
        let commit = format!("commit {}\0{body}", body.len());
        let mut objects = HashMap::new();
        for raw in [blob.as_slice(), tree.as_slice(), commit.as_bytes()] {
            objects.insert(loose_path(&Sha1::digest(raw).into()), loose(raw));
        }
        let commit_id = hex_id(&Sha1::digest(commit).into());
        let mut mixed = objects.clone();
        let files =
            static_snapshot(&commit_id, |id| objects.remove(id).ok_or_else(invalid)).unwrap();
        assert!(objects.is_empty());
        assert_eq!(files["relift.toml"], b"abc");
        assert_eq!(files["other"], b"abc");

        // A loose commit and tree can still refer to an older packed blob.
        let missing = loose_path(&blob_id.into());
        mixed.remove(&missing);
        let bytes = pack(&[entry(0x30, &[], b"abc")]);
        let checksum = hex_id(&bytes[bytes.len() - 20..].try_into().unwrap());
        let name = format!("pack-{checksum}.pack");
        mixed.insert("info/packs".into(), format!("P {name}\n\n").into_bytes());
        mixed.insert(format!("pack/{name}"), bytes);
        let packed = static_snapshot(&commit_id, |path| {
            if path == missing {
                return Err(io::ErrorKind::NotFound.into());
            }
            mixed.remove(path).ok_or_else(invalid)
        })
        .unwrap();
        assert_eq!(packed, files);
        assert!(mixed.is_empty());
    }

    #[test]
    fn static_pack_only_checkout_resumes_across_packs() {
        let mut tree = b"100644 relift.toml\0".to_vec();
        tree.extend_from_slice(&Sha1::digest(b"blob 3\0abc"));
        let tree_id = Sha1::new()
            .chain_update(format!("tree {}\0", tree.len()))
            .chain_update(&tree)
            .finalize();
        let body = format!("tree {}\n", hex_id(&tree_id.into()));
        let commit = Sha1::digest(format!("commit {}\0{body}", body.len()));
        let mut remote = HashMap::new();
        let mut list = String::new();
        for bytes in [
            pack(&[entry(0x10, &[], body.as_bytes()), entry(0x20, &[], &tree)]),
            pack(&[entry(0x30, &[], b"abc")]),
        ] {
            let checksum = hex_id(&bytes[bytes.len() - 20..].try_into().unwrap());
            let name = format!("pack-{checksum}.pack");
            list.push_str(&format!("P {name}\nP {name}\n"));
            remote.insert(format!("pack/{name}"), bytes);
        }
        remote.insert("info/packs".into(), list.into_bytes());
        let files = static_snapshot(&hex_id(&commit.into()), |path| {
            if path.starts_with("pack/") || path == "info/packs" {
                return remote.remove(path).ok_or_else(invalid);
            }
            Err(io::ErrorKind::NotFound.into())
        })
        .unwrap();
        assert_eq!(files["relift.toml"], b"abc");
        assert!(remote.is_empty());
    }

    #[test]
    fn static_packs_require_canonical_names_and_matching_trailers() {
        for name in [
            "../other",
            "pack-123.pack",
            "pack-ffffffffffffffffffffffffffffffffffffffff.idx",
        ] {
            assert!(pack_ids(format!("P {name}\n").as_bytes()).is_err());
        }
        let wrong = "0".repeat(40);
        let other = "1".repeat(40);
        let files = static_snapshot(&wrong, |path| match path {
            "info/packs" => Ok(format!("P pack-{wrong}.pack\nP pack-{other}.pack\n").into_bytes()),
            _ if path == format!("pack/pack-{wrong}.pack") => Ok(pack(&[])),
            _ if path.starts_with("pack/") => panic!("continued after mismatched trailer"),
            _ => Err(io::ErrorKind::NotFound.into()),
        });
        assert!(files.is_err());
    }

    fn entry(header: u8, base: &[u8], data: &[u8]) -> Vec<u8> {
        assert!(data.len() < 2048);
        let mut bytes = vec![header | (data.len() & 15) as u8];
        if data.len() >= 16 {
            bytes[0] |= 128;
            bytes.push((data.len() >> 4) as u8);
        }
        bytes.extend_from_slice(base);
        let mut encoder = ZlibEncoder::new(bytes, Compression::fast());
        encoder.write_all(data).unwrap();
        encoder.finish().unwrap()
    }

    fn pack(entries: &[Vec<u8>]) -> Vec<u8> {
        let mut bytes = b"PACK\0\0\0\x02".to_vec();
        bytes.extend_from_slice(&(entries.len() as u32).to_be_bytes());
        for e in entries {
            bytes.extend_from_slice(e);
        }
        bytes.extend_from_slice(&Sha1::digest(&bytes));
        bytes
    }

    #[test]
    fn forward_ref_and_offset_deltas_inherit_base_type() {
        let abc = Sha1::digest(b"blob 3\0abc");
        let abcd = entry(0x70, &abc, &[3, 4, 0x90, 3, 1, b'd']);
        let bcd = entry(0x60, &[abcd.len() as u8], &[4, 3, 0x91, 1, 3]);
        let objects = unpack(&pack(&[abcd, bcd, entry(0x30, &[], b"abc")])).unwrap();
        let id = Sha1::digest(b"blob 3\0bcd").into();
        assert_eq!(object(&objects, &id, "blob").unwrap(), b"bcd");
        assert!(object(&objects, &id, "tree").is_err());
    }

    #[test]
    fn reject_truncated_delta_zlib_footer() {
        let mut diff = entry(0x70, &Sha1::digest(b"blob 3\0abc"), &[3, 2, 0x90, 2]);
        diff.pop();
        assert!(unpack(&pack(&[entry(0x30, &[], b"abc"), diff])).is_err());
    }

    #[test]
    fn reject_invalid_delta_instructions_and_missing_bases() {
        for ops in [
            &[2, 3, 0x90, 3][..],
            &[3, 3, 0],
            &[3, 3, 0x91, 2, 3],
            &[3, 3, 3, 65],
            &[3, 2, 0x90, 3],
            &[3, 4, 0x90, 3],
            &[3, 3, 0x90],
            &[3, 128],
            &[128; 12],
        ] {
            assert!(delta(b"abc", ops).is_err(), "{ops:?}");
        }
        let missing = entry(0x70, &[0; 20], &[3, 2, 0x90, 2]);
        assert!(unpack(&pack(&[missing])).is_err());
        for distance in [0, 1, 127] {
            let diff = entry(0x60, &[distance], &[3, 2, 0x90, 2]);
            assert!(unpack(&pack(&[entry(0x30, &[], b"abc"), diff])).is_err());
        }
    }

    #[test]
    fn copy_with_omitted_length_takes_64_kib() {
        let base = vec![7; 65536];
        assert_eq!(
            delta(&base, &[128, 128, 4, 128, 128, 4, 0x80]).unwrap(),
            base
        );
    }

    #[test]
    fn version_three_uses_the_same_delta_encoding() {
        let base = entry(0x30, &[], b"abc");
        let diff = entry(0x60, &[base.len() as u8], &[3, 2, 0x90, 2]);
        let mut bytes = pack(&[base, diff]);
        bytes.truncate(bytes.len() - 20);
        bytes[7] = 3;
        bytes.extend_from_slice(&Sha1::digest(&bytes));
        let objects = unpack(&bytes).unwrap();
        let id = Sha1::digest(b"blob 2\0ab").into();
        assert_eq!(object(&objects, &id, "blob").unwrap(), b"ab");
    }
}
