//! Only the trusted local build worker can associate a package with a document.
//! Never read a receipt from an imported project or ask an AppImage for metadata.
use super::{native_executable, scan};
use sha2::{Digest, Sha256};
use std::collections::BTreeMap;
use std::fs::File;
use std::io::{self, Read, Seek};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};

#[derive(Clone, serde::Serialize, serde::Deserialize)]
pub(super) struct Record {
    sha256: [u8; 32],
    document: String,
}

#[derive(Default, Clone)]
pub(super) struct Packages {
    index: Option<PathBuf>,
    records: Arc<Mutex<BTreeMap<PathBuf, Record>>>,
}

pub(super) fn digest(image: &mut File) -> io::Result<[u8; 32]> {
    image.rewind()?;
    let mut hash = Sha256::new();
    let mut buf = vec![0; 1 << 20];
    loop {
        let n = image.read(&mut buf)?;
        if n == 0 {
            break;
        }
        hash.update(&buf[..n]);
    }
    Ok(hash.finalize().into())
}

impl Record {
    pub(super) fn capture(
        path: &Path,
        elf: &mut File,
        app: &Path,
        image: &mut File,
    ) -> io::Result<Option<Self>> {
        if !cfg!(target_os = "linux")
            || app.extension().is_none_or(|v| v != "AppImage")
            || app.with_extension("") != path
        {
            return Ok(None);
        }
        image.rewind()?;
        elf.rewind()?;
        if !native_executable(image)? || !native_executable(elf)? {
            return Ok(None);
        }
        image.rewind()?;
        let mut magic = [0; 11];
        image.read_exact(&mut magic)?;
        if &magic[8..] != b"AI\x02" {
            return Ok(None);
        }
        let Ok(doc) = scan::read_document(elf) else {
            return Ok(None);
        };
        if scan::build_of(path, &doc).is_err() {
            return Ok(None);
        }
        Ok(Some(Self {
            sha256: digest(image)?,
            document: String::from_utf8(doc).map_err(io::Error::other)?,
        }))
    }
}

impl Packages {
    pub(super) fn load(index: PathBuf) -> Self {
        let records = std::fs::read(&index)
            .ok()
            .and_then(|bytes| serde_json::from_slice(&bytes).ok())
            .unwrap_or_default();
        Self {
            index: Some(index),
            records: Arc::new(Mutex::new(records)),
        }
    }

    pub(super) fn publish(&self, exe: &Path, record: Option<Record>) -> io::Result<()> {
        if !cfg!(target_os = "linux") {
            return Ok(());
        }
        let exe = std::path::absolute(exe)?;
        let mut name = exe.as_os_str().to_owned();
        name.push(".AppImage");
        let path = PathBuf::from(name);
        // A fresh ELF-only build supersedes the previous fallback, too.
        let mut records = self.records.lock().unwrap();
        if record.is_none() && !records.contains_key(&path) {
            return Ok(());
        }
        let mut next = records.clone();
        if let Some(record) = record {
            next.insert(path, record);
        } else {
            next.remove(&path);
        }
        if let Some(index) = &self.index {
            std::fs::create_dir_all(index.parent().unwrap())?;
            relift_cache::write_if_changed(index, &serde_json::to_vec(&next)?)?;
        }
        *records = next;
        Ok(())
    }

    pub(super) fn candidates(&self) -> BTreeMap<PathBuf, (scan::Build, Option<[u8; 32]>)> {
        let records = self.records.lock().unwrap().clone();
        records
            .into_iter()
            .filter_map(|(path, record)| {
                if !path.is_absolute()
                    || path.extension()? != "AppImage"
                    || record.document.len() as u64 > scan::MAX_DOCUMENT
                {
                    return None;
                }
                // An external ELF may have returned after startup filtered its missing path.
                // Re-inspect it normally, even if the package itself has since disappeared.
                let exe = path.with_extension("");
                if exe.symlink_metadata().is_ok_and(|m| m.is_file()) {
                    if let Ok(build) = scan::inspect(&exe) {
                        return Some((exe, (build, None)));
                    }
                }
                if !path.symlink_metadata().ok()?.is_file() {
                    return None;
                }
                let mut image = File::open(&path).ok()?;
                if digest(&mut image).ok()? != record.sha256 {
                    return None;
                }
                let mut build = scan::build_of(&path, record.document.as_bytes()).ok()?;
                build.modified = Some(image.metadata().ok()?.modified().ok()?);
                Some((path, (build, Some(record.sha256))))
            })
            .collect()
    }
}
