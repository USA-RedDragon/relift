use std::fs::{self, File};
use std::io::{self, Read};
use std::path::{Path, PathBuf};
use std::time::SystemTime;

use super::{
    BoxError, Built, DEVICE_FILE, FAILED, INTERFACES, Programs, STAMP, TABLE, device_key_hash,
    reason_kind, stamp_of, translate, writer_id,
};
use relift_cache::{lock_file, write_if_changed};

#[cfg(test)]
mod process_tests;

const RECENT: usize = 2;
const LEASE: &str = ".lease";
const REPAIRS: &str = ".repairs";

fn catalog(root: &Path) -> io::Result<File> {
    fs::create_dir_all(root)?;
    let lock = lock_file(&root.join(".catalog"))?;
    lock.lock()?;
    Ok(lock)
}

fn name_is_generation(name: &str) -> bool {
    name.split_once('-').is_some_and(|(stamp, key)| {
        stamp.len() == 16
            && key.len() == 64
            && stamp
                .bytes()
                .chain(key.bytes())
                .all(|b| b.is_ascii_hexdigit())
    })
}

fn is_stage(name: &str) -> bool {
    name.strip_prefix(".building-")
        .and_then(|s| s.split_once('-'))
        .is_some_and(|(pid, serial)| pid.parse::<u32>().is_ok() && serial.parse::<u64>().is_ok())
}

fn lease_path(root: &Path, dir: &Path, device: &[u8; 32]) -> PathBuf {
    root.join(".locks")
        .join(super::hex(device))
        .join(dir.file_name().unwrap())
}

fn check_idle(path: &Path) -> io::Result<()> {
    if path.try_exists()? {
        File::open(path)?.try_lock().map_err(io::Error::from)?;
    }
    Ok(())
}

fn ensure_idle(dir: &Path) -> io::Result<()> {
    let root = dir.parent().ok_or(io::ErrorKind::InvalidInput)?;
    let name = dir.file_name().ok_or(io::ErrorKind::InvalidInput)?;
    let locks = root.join(".locks");
    if !is_stage(&name.to_string_lossy()) && locks.try_exists()? {
        for device in fs::read_dir(locks)? {
            let device = device?;
            if device.file_name() != REPAIRS {
                check_idle(&device.path().join(name))?;
            }
        }
    }
    check_idle(&dir.join(LEASE))
}

fn remove_idle(dir: &Path) -> io::Result<()> {
    ensure_idle(dir)?;
    fs::remove_dir_all(dir)
}

fn device_of(path: &Path) -> Option<[u8; 32]> {
    device_key_hash(&fs::read(path.join(DEVICE_FILE)).ok()?).ok()
}

fn maintain(root: &Path, current: Option<(&Path, &[u8; 32])>) {
    let Ok(entries) = fs::read_dir(root) else {
        return;
    };
    let mut older = Vec::new();
    for entry in entries.flatten() {
        if !entry.file_type().is_ok_and(|t| t.is_dir()) {
            continue;
        }
        let path = entry.path();
        let name = entry.file_name();
        let Some(name) = name.to_str() else { continue };
        if is_stage(name) {
            let _ = remove_idle(&path);
        } else if let Some((current, device)) = current
            && path != current
            && name_is_generation(name)
            && device_of(&path).as_ref() == Some(device)
        {
            let used = lease_path(root, &path, device)
                .metadata()
                .or_else(|_| entry.metadata())
                .and_then(|m| m.modified())
                .ok();
            older.push((used, path));
        }
    }
    older.sort_unstable_by(|a, b| b.cmp(a));
    for (_, path) in older.into_iter().skip(RECENT) {
        let _ = remove_idle(&path);
    }
}

const MANIFEST: &str = "table.manifest";
const FILES: [&str; 7] = [
    "table.pack",
    super::STAMP_FILE,
    DEVICE_FILE,
    FAILED,
    ".translated",
    INTERFACES,
    TABLE,
];
const MAGIC: &[u8; 8] = b"RLGN0002";
const ID_SIZE: usize = 8 + 6 * 8;
const RECORD: usize = ID_SIZE + 32;
const BODY: usize = MAGIC.len() + FILES.len() * RECORD;
const MANIFEST_SIZE: usize = BODY + 32;

#[cfg_attr(unix, path = "generation/unix.rs")]
#[cfg_attr(not(unix), path = "generation/fallback.rs")]
mod file_identity;
use file_identity::identity;

#[cfg(all(test, unix))]
thread_local! { static HASHED: std::cell::Cell<usize> = const { std::cell::Cell::new(0) }; }

#[cfg(all(test, unix))]
fn count_digest() {
    HASHED.with(|n| n.set(n.get() + 1));
}
#[cfg(not(all(test, unix)))]
fn count_digest() {}

fn file_digest(path: &Path, id: &[u8]) -> io::Result<[u8; 32]> {
    count_digest();
    use sha2::{Digest, Sha256};
    let mut file = File::open(path)?;
    let mut hash = Sha256::new();
    let mut left = u64::from_le_bytes(id[..8].try_into().unwrap());
    let mut buf = vec![0; 128 * 1024];
    while left != 0 {
        let n = left.min(buf.len() as u64) as usize;
        file.read_exact(&mut buf[..n])?;
        hash.update(&buf[..n]);
        left -= n as u64;
    }
    if identity(&file)? != id {
        return Err(io::Error::other("shader file changed during validation"));
    }
    Ok(hash.finalize().into())
}

fn manifest(
    dir: &Path,
    expected: Option<&[u8; MANIFEST_SIZE]>,
    full: bool,
) -> io::Result<[u8; MANIFEST_SIZE]> {
    let mut out = [0; MANIFEST_SIZE];
    out[..8].copy_from_slice(MAGIC);
    for (i, name) in FILES.iter().enumerate() {
        let meta = dir.join(name).symlink_metadata()?;
        let at = 8 + RECORD * i;
        let len = meta.len().to_le_bytes();
        if !meta.is_file() || expected.is_some_and(|m| m[at..at + 8] != len) {
            return Err(io::Error::other("missing or truncated generation file"));
        }
        out[at..at + ID_SIZE].copy_from_slice(&identity(&File::open(dir.join(name))?)?);
    }
    if !header(&dir.join(TABLE), b"RLSPV002", 48)
        || !header(&dir.join(INTERFACES), super::INTERFACE_MAGIC, 40)
    {
        return Err(io::Error::other("invalid shader table index"));
    }
    for (i, name) in FILES.iter().enumerate() {
        let at = 8 + RECORD * i;
        let (id, digest) = out[at..at + RECORD].split_at_mut(ID_SIZE);
        if let Some(saved) = expected {
            let (previous, want) = saved[at..at + RECORD].split_at(ID_SIZE);
            if (full || id[8..].iter().all(|&byte| byte == 0) || id != previous)
                && file_digest(&dir.join(name), id)? != want
            {
                return Err(io::Error::other("shader generation digest mismatch"));
            }
            digest.copy_from_slice(want);
        } else {
            digest.copy_from_slice(&file_digest(&dir.join(name), id)?);
        }
    }
    let checksum = super::sha256(&out[..BODY]);
    out[BODY..].copy_from_slice(&checksum);
    Ok(out)
}

const DAMAGED: &str = ".damaged";

pub fn verify_after_startup(
    dir: &Path,
    lease: std::sync::Arc<GenerationLease>,
) -> io::Result<Option<std::thread::JoinHandle<()>>> {
    use std::collections::HashSet;
    use std::sync::{LazyLock, Mutex};
    static STARTED: LazyLock<Mutex<HashSet<PathBuf>>> = LazyLock::new(Mutex::default);
    let dir = fs::canonicalize(dir)?;
    let mut started = STARTED.lock().unwrap_or_else(|e| e.into_inner());
    if started.contains(&dir) {
        return Ok(None);
    }
    let path = dir.clone();
    let worker = std::thread::Builder::new()
        .name("shader-verify".into())
        .spawn(move || {
            let _reader = lease;
            if !intact(&path, true) {
                match fs::create_dir(path.join(DAMAGED)) {
                    Ok(()) => eprintln!(
                        "shader tables damaged in {}; rebuild required",
                        path.display()
                    ),
                    Err(e) if e.kind() == io::ErrorKind::AlreadyExists => (),
                    Err(e) => eprintln!(
                        "cannot mark damaged shader tables in {}: {e}",
                        path.display()
                    ),
                }
            }
        })?;
    started.insert(dir);
    Ok(Some(worker))
}

fn intact(dir: &Path, full: bool) -> bool {
    let mut expected = [0; MANIFEST_SIZE];
    let Ok(mut file) = File::open(dir.join(MANIFEST)) else {
        return false;
    };
    file.metadata()
        .is_ok_and(|m| m.len() == MANIFEST_SIZE as u64)
        && file.read_exact(&mut expected).is_ok()
        && &expected[..8] == MAGIC
        && expected[BODY..] == super::sha256(&expected[..BODY])
        && manifest(dir, Some(&expected), full).is_ok()
}

fn header(path: &Path, magic: &[u8; 8], stride: usize) -> bool {
    let Ok(file) = File::open(path) else {
        return false;
    };
    let Ok(meta) = file.metadata() else {
        return false;
    };
    let len = meta.len();
    let mut file = file;
    let mut bytes = [0; 12];
    if file.read_exact(&mut bytes).is_err() {
        return false;
    }
    let n = u32::from_le_bytes(bytes[8..12].try_into().unwrap());
    let mut payload = 12 + u64::from(n) * stride as u64;
    if magic == b"RLSPV002" && &bytes[..8] == b"RLSPV003" {
        let mut size = [0; 4];
        if file.read_exact(&mut size).is_err() || size == [0; 4] {
            return false;
        }
        payload += 4 + u64::from(u32::from_le_bytes(size)).next_multiple_of(4);
    } else if &bytes[..8] != magic {
        return false;
    }
    if payload > len {
        return false;
    }
    let mut batch = [0; 512 * 48];
    let mut left = n;
    while left != 0 {
        let rows = left.min(512);
        left -= rows;
        let chunk = &mut batch[..rows as usize * stride];
        if file.read_exact(chunk).is_err() {
            return false;
        }
        for bytes in chunk.chunks_exact(stride) {
            let (at, size) = if stride == 48 {
                let at = u64::from_le_bytes(bytes[32..40].try_into().unwrap());
                let stored = u32::from_le_bytes(bytes[40..44].try_into().unwrap());
                if stored == 0 || at % 4 != 0 {
                    return false;
                }
                (at, u64::from(stored).next_multiple_of(4))
            } else {
                let first = u32::from_le_bytes(bytes[32..36].try_into().unwrap());
                let count = u32::from_le_bytes(bytes[36..40].try_into().unwrap());
                (payload + 16 * u64::from(first), 16 * u64::from(count))
            };
            if at < payload || at > len || size > len - at {
                return false;
            }
        }
    }
    true
}

#[test]
fn reuse_requires_identical_contents_even_with_equal_file_lengths() {
    let root = super::tests::scratch("full-digest");
    let dir = root.join(format!("{STAMP}-{:064x}", 1));
    let set = Programs::none();
    let device = br#"{"devices":[{}]}"#;
    drop(publish_generation(&set, device, &dir, 1, &|_, _| true).unwrap());
    let lease = || lease_generation(&set, device, &dir).unwrap();
    assert!(lease().is_some());
    let count = dir.join(".translated");
    assert_eq!(fs::read(&count).unwrap(), b"0");
    write_if_changed(&count, b"1").unwrap();
    assert!(lease().is_none());
    write_if_changed(&count, b"0").unwrap();
    assert!(lease().is_some());
    fs::remove_dir_all(root).unwrap();
}

#[cfg(all(test, unix))]
#[test]
fn unchanged_identity_skips_hashing_but_an_in_place_flip_rehashes_one_file() {
    use std::os::unix::fs::{FileExt, MetadataExt};
    let d = super::tests::scratch("identity-change");
    let dir = d.join(format!("{STAMP}-{:064x}", 1));
    let set = Programs::none();
    let device = br#"{"devices":[{}]}"#;
    drop(publish_generation(&set, device, &dir, 1, &|_, _| true).unwrap());
    HASHED.with(|n| n.set(0));
    assert!(lease_generation(&set, device, &dir).unwrap().is_some());
    assert_eq!(HASHED.with(|n| n.get()), 0, "warm hit read the payload");
    let file = lock_file(&dir.join(".translated")).unwrap();
    let before = file.metadata().unwrap();
    file.write_all_at(b"1", 0).unwrap();
    file.set_modified(SystemTime::UNIX_EPOCH).unwrap();
    let after = file.metadata().unwrap();
    assert_eq!((before.ino(), before.len()), (after.ino(), after.len()));
    assert_ne!(before.modified().unwrap(), after.modified().unwrap());
    assert!(lease_generation(&set, device, &dir).unwrap().is_none());
    assert_eq!(HASHED.with(|n| n.get()), 1);
    file.write_all_at(b"0", 0).unwrap();
    assert!(lease_generation(&set, device, &dir).unwrap().is_some());
    assert_eq!(
        HASHED.with(|n| n.get()),
        2,
        "identical content must survive a metadata change"
    );
    fs::remove_dir_all(d).unwrap();
}

#[cfg(all(test, target_os = "linux"))]
#[test]
fn inherited_descriptors_do_not_extend_a_released_lease() {
    let root = super::tests::scratch("inherited-reader");
    let dir = root.join(format!("{STAMP}-{:064x}", 1));
    let set = Programs::none();
    let device = br#"{"devices":[{}]}"#;
    let publish = || publish_generation(&set, device, &dir, 1, &|_, _| true);
    let (_, first) = publish().unwrap();
    let second = lease_generation(&set, device, &dir).unwrap().unwrap();
    let inherited = (
        first._stable.try_clone().unwrap(),
        first._legacy.try_clone().unwrap(),
    );
    fs::remove_file(dir.join(TABLE)).unwrap();
    drop(first);
    assert!(publish().is_err());
    drop(second);
    drop(publish().unwrap());
    drop(inherited);
    fs::remove_dir_all(root).unwrap();
}

#[test]
fn deletion_cannot_detach_a_reader() {
    let d = super::tests::scratch("deleted-reader");
    let dir = d.join(format!("{STAMP}-{:064x}", 1));
    let set = Programs::none();
    let device = br#"{"devices":[{}]}"#;
    let publish = || publish_generation(&set, device, &dir, 1, &|_, _| true);
    let (_, reader) = publish().unwrap();
    for entry in fs::read_dir(&dir).unwrap() {
        fs::remove_file(entry.unwrap().path()).unwrap();
    }
    assert!(publish().is_err());
    {
        let _catalog = catalog(&d).unwrap();
        assert!(remove_idle(&dir).is_err());
    }
    match fs::remove_dir(&dir) {
        Ok(()) => assert!(publish().is_err()),
        #[cfg(windows)]
        Err(e) if e.kind() == io::ErrorKind::DirectoryNotEmpty => (),
        Err(e) => panic!("could not remove the generation: {e}"),
    }
    drop(reader);
    drop(publish().unwrap());
    fs::remove_dir_all(d).unwrap();
}

#[cfg(all(test, target_os = "linux"))]
#[test]
fn mapped_write_is_caught_after_startup() {
    use std::io::Write;
    use std::process::Stdio;
    use std::sync::Arc;
    let d = super::tests::scratch("mapped-change");
    let dir = d.join(format!("{STAMP}-{:064x}", 1));
    let set = Programs::none();
    let device = br#"{"devices":[{}]}"#;
    let publish = || publish_generation(&set, device, &dir, 1, &|_, _| true);
    drop(publish().unwrap());
    let path = dir.join(INTERFACES);
    let data = super::interface_table(&[([1; 32], vec![[1; 4]])]);
    write_if_changed(&path, &data).unwrap();
    let mut writer = relift_proc::command("python3")
        .args([
            "-c",
            "import mmap,sys
with open(sys.argv[1], 'r+b') as f:
    m = mmap.mmap(f.fileno(), 0)
    m[12] = m[12]
    print('!', flush=True)
    input()
    m[12] ^= 1
",
        ])
        .arg(&path)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .spawn()
        .unwrap();
    writer.stdout.take().unwrap().read_exact(&mut [0]).unwrap();
    let saved = manifest(&dir, None, true).unwrap();
    write_if_changed(&dir.join(MANIFEST), &saved).unwrap();
    let reader = Arc::new(lease_generation(&set, device, &dir).unwrap().unwrap());
    writer.stdin.take().unwrap().write_all(b"\n").unwrap();
    assert!(writer.wait().unwrap().success());
    assert_ne!(fs::read(&path).unwrap(), data);
    assert!(header(&path, super::INTERFACE_MAGIC, 40));
    let at = 8 + RECORD * FILES.iter().position(|&n| n == INTERFACES).unwrap();
    if identity(&File::open(&path).unwrap()).unwrap() == saved[at..at + ID_SIZE] {
        assert!(lease_generation(&set, device, &dir).unwrap().is_some());
    }
    assert!(!dir.join(".damaged").exists());
    verify_after_startup(&dir, reader.clone())
        .unwrap()
        .unwrap()
        .join()
        .unwrap();
    assert!(dir.join(".damaged").exists());
    assert!(
        verify_after_startup(&dir, reader.clone())
            .unwrap()
            .is_none()
    );
    assert!(lease_generation(&set, device, &dir).unwrap().is_none());
    assert!(publish().is_err());
    drop(reader);
    drop(publish().unwrap());
    assert!(!dir.join(".damaged").exists());
    assert!(lease_generation(&set, device, &dir).unwrap().is_some());
    fs::remove_dir_all(d).unwrap();
}

#[test]
fn index_extents_are_checked_independently_of_the_digest() {
    let d = super::tests::scratch("extents");
    let spv = d.join(TABLE);
    let mut frames = super::compressed_head_with_dictionary(
        &[super::Frame {
            key: [0; 32],
            frame_len: 4,
            words: 1,
        }],
        &[],
    );
    frames.extend([0; 4]);
    write_if_changed(&spv, &frames).unwrap();
    assert!(header(&spv, b"RLSPV002", 48));
    frames[44..52].copy_from_slice(&u64::MAX.to_le_bytes());
    write_if_changed(&spv, &frames).unwrap();
    assert!(!header(&spv, b"RLSPV002", 48));
    let mut dict = super::compressed_head_with_dictionary(
        &[super::Frame {
            key: [0; 32],
            frame_len: 4,
            words: 1,
        }],
        &[1; 13],
    );
    dict.extend([0; 4]);
    write_if_changed(&spv, &dict).unwrap();
    assert!(header(&spv, b"RLSPV002", 48));
    dict[12..16].copy_from_slice(&u32::MAX.to_le_bytes());
    write_if_changed(&spv, &dict).unwrap();
    assert!(!header(&spv, b"RLSPV002", 48));
    let iface = d.join(INTERFACES);
    let mut records = super::interface_table(&[([1; 32], vec![[1; 4]]), ([2; 32], vec![[2; 4]])]);
    write_if_changed(&iface, &records).unwrap();
    assert!(header(&iface, super::INTERFACE_MAGIC, 40));
    records[84..88].copy_from_slice(&u32::MAX.to_le_bytes());
    write_if_changed(&iface, &records).unwrap();
    assert!(!header(&iface, super::INTERFACE_MAGIC, 40));
    fs::remove_dir_all(d).unwrap();
}

fn matches(dir: &Path, id: &[u8; 32], device: &[u8; 32]) -> bool {
    dir.symlink_metadata().is_ok_and(|m| m.is_dir())
        && dir.join(DAMAGED).try_exists().is_ok_and(|damaged| !damaged)
        && intact(dir, false)
        && fs::read(dir.join("table.pack")).is_ok_and(|bytes| bytes == id)
        && stamp_of(dir).as_deref() == Some(STAMP)
        && device_of(dir).as_ref() == Some(device)
}

pub struct GenerationLease {
    _stable: File,
    _legacy: File,
}

#[cfg(unix)]
impl Drop for GenerationLease {
    fn drop(&mut self) {
        let _ = self._legacy.unlock();
        let _ = self._stable.unlock();
    }
}

fn reader_lock(path: &Path) -> io::Result<File> {
    lock_file(path)?.set_modified(SystemTime::now())?;
    let file = File::open(path)?;
    file.lock_shared()?;
    Ok(file)
}

fn pin(root: &Path, dir: &Path, device: &[u8; 32]) -> io::Result<GenerationLease> {
    dir.file_name().ok_or(io::ErrorKind::InvalidInput)?;
    let path = lease_path(root, dir, device);
    fs::create_dir_all(path.parent().unwrap())?;
    let lease = GenerationLease {
        _stable: reader_lock(&path)?,
        _legacy: reader_lock(&dir.join(LEASE))?,
    };
    maintain(root, Some((dir, device)));
    Ok(lease)
}

pub fn lease_generation(
    programs: &Programs,
    device: &[u8],
    dir: &Path,
) -> Result<Option<GenerationLease>, BoxError> {
    let root = dir.parent().ok_or("missing generation parent")?;
    let id = programs.identity()?;
    let key = device_key_hash(device)?;
    let _catalog = catalog(root)?;
    if matches(dir, &id, &key) {
        Ok(Some(pin(root, dir, &key)?))
    } else {
        Ok(None)
    }
}

struct Stage(PathBuf);
impl Drop for Stage {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}

pub fn publish_generation(
    programs: &Programs,
    device: &[u8],
    dir: &Path,
    jobs: usize,
    progress: &(dyn Fn(usize, usize) -> bool + Sync),
) -> Result<(Built, GenerationLease), BoxError> {
    let root = dir.parent().ok_or("missing generation parent")?;
    let id = programs.identity()?;
    let key = device_key_hash(device)?;
    let mut catalog_lock = catalog(root)?;
    let reuse = || -> Result<Option<_>, BoxError> {
        if matches(dir, &id, &key)
            && let Some(built) = cached_counts(programs, dir)
        {
            return Ok(Some((built, pin(root, dir, &key)?)));
        }
        Ok(None)
    };
    if let Some(hit) = reuse()? {
        return Ok(hit);
    }
    let _repair = if let Some(name) = dir.file_name().and_then(|n| n.to_str())
        && name_is_generation(name)
    {
        let locks = root.join(".locks").join(REPAIRS);
        fs::create_dir_all(&locks)?;
        let repair = lock_file(&locks.join(name))?;
        drop(catalog_lock);
        repair.lock()?;
        catalog_lock = catalog(root)?;
        if let Some(hit) = reuse()? {
            return Ok(hit);
        }
        Some(repair)
    } else {
        None
    };
    ensure_idle(dir)?;
    let (stage, active) = {
        maintain(root, None);
        let stage = loop {
            let path = root.join(format!(".building-{}", writer_id()));
            match fs::create_dir(&path) {
                Ok(()) => break Stage(path),
                Err(e) if e.kind() == io::ErrorKind::AlreadyExists => continue,
                Err(e) => return Err(e.into()),
            }
        };
        let active = lock_file(&stage.0.join(LEASE))?;
        active.lock()?;
        (stage, active)
    };
    drop(catalog_lock);
    let built = translate(programs, Some(device), &stage.0, jobs, progress)?;
    write_if_changed(&stage.0.join("table.pack"), &id)?;
    write_if_changed(
        &stage.0.join(".translated"),
        built.translated.to_string().as_bytes(),
    )?;
    write_if_changed(&stage.0.join(MANIFEST), &manifest(&stage.0, None, true)?)?;
    let _catalog = catalog(root)?;
    drop(active);
    if !matches(dir, &id, &key) {
        if let Ok(meta) = dir.symlink_metadata() {
            if !meta.is_dir()
                || !dir
                    .file_name()
                    .and_then(|n| n.to_str())
                    .is_some_and(name_is_generation)
            {
                return Err("not a managed generation directory".into());
            }
            remove_idle(dir)?;
        } else {
            ensure_idle(dir)?;
        }
        fs::rename(&stage.0, dir)?;
    }
    let lease = pin(root, dir, &key)?;
    Ok((built, lease))
}

fn cached_counts(programs: &Programs, dir: &Path) -> Option<Built> {
    let translated = fs::read_to_string(dir.join(".translated"))
        .ok()?
        .parse()
        .ok()?;
    let mut refused = std::collections::BTreeMap::new();
    for line in fs::read_to_string(dir.join(FAILED)).ok()?.lines() {
        let (_, why) = line.split_once('\t')?;
        *refused.entry(reason_kind(why)).or_insert(0) += 1;
    }
    Some(Built {
        programs: programs.keys().len(),
        translated,
        refused,
    })
}
