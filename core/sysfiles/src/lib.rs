//! The system files a guest takes from the user's own console, and the one
//! list per guest that names them.
//!
//! A slot says what the file is, whether the build needs it, which sizes it
//! may have, which dumps are known good, the `[game]` key of `relift.toml`
//! that names it and any built-in replacement used when no file is selected.
//! The command, launchers and stages can use these lists; a guest adds its
//! list in [`lists`]. relift ships none of the user-supplied files.

pub mod lists;

use sha2::{Digest, Sha256};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};

/// The sizes a slot's file may have.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Sizes {
    /// Any of these sizes in bytes.
    OneOf(&'static [usize]),
    /// Any nonempty file up to this many bytes.
    UpTo(usize),
    /// Any nonempty file.
    Any,
}

impl Sizes {
    /// Whether a file of `len` bytes is accepted.
    #[must_use]
    pub fn accepts(self, len: usize) -> bool {
        match self {
            Sizes::OneOf(sizes) => sizes.contains(&len),
            Sizes::UpTo(max) => len > 0 && len <= max,
            Sizes::Any => len > 0,
        }
    }

    /// The sizes for people: "1 KiB or 2 KiB", "up to 8 KiB".
    #[must_use]
    pub fn describe(self) -> String {
        match self {
            Sizes::OneOf(sizes) => sizes
                .iter()
                .map(|&n| size_name(n))
                .collect::<Vec<_>>()
                .join(" or "),
            Sizes::UpTo(max) => format!("up to {}", size_name(max)),
            Sizes::Any => "any size".into(),
        }
    }
}

fn size_name(n: usize) -> String {
    if n >= 1024 && n.is_multiple_of(1024) {
        format!("{} KiB", n / 1024)
    } else {
        format!("{n} bytes")
    }
}

/// One system file a guest takes.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct SystemFile {
    /// The slot's name on the command line and the key of `[game]` in
    /// `relift.toml` that names the file (`bios` is `game.bios`).
    pub key: &'static str,
    /// The file's name for people ("BIOS").
    pub name: &'static str,
    /// What the file is for, in a sentence.
    pub what: &'static str,
    /// Whether a build cannot start without the file.
    pub required: bool,
    /// The sizes the file may have.
    pub sizes: Sizes,
    /// SHA-256 digests (lower-case hex) of dumps known to be good.
    pub pins: &'static [&'static str],
    /// The built-in replacement, if any.
    pub fallback: Option<&'static str>,
    /// The file's name in the project's import directory.
    pub staged: &'static str,
}

impl SystemFile {
    /// The `[game]` key holding the file's SHA-256 pin.
    #[must_use]
    pub fn pin_key(&self) -> String {
        format!("{}_sha256", self.key)
    }

    /// The `relift.toml` key, `game.<key>`.
    #[must_use]
    pub fn toml_key(&self) -> String {
        format!("game.{}", self.key)
    }
}

/// How a slot stands for a project.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Status {
    /// The file is there and its checksum matches the project's pin.
    Present,
    /// The file is there and the project has no checksum to check it against.
    Unpinned,
    /// A required file is not there.
    Missing,
    /// An optional file is not there and the built-in file is used.
    Fallback,
    /// No optional file was selected and there is no built-in replacement.
    Absent,
    /// The file is there and is not the one the project pins, or is not an
    /// accepted size.
    Mismatch,
}

impl Status {
    /// Whether the slot stops the build from starting.
    #[must_use]
    pub fn blocks(self, slot: &SystemFile) -> bool {
        match self {
            Status::Missing => slot.required,
            Status::Mismatch => true,
            Status::Present | Status::Unpinned | Status::Fallback | Status::Absent => false,
        }
    }
}

/// The SHA-256 of `bytes` as lower-case hex.
#[must_use]
pub fn sha256_hex(bytes: &[u8]) -> String {
    use std::fmt::Write;
    Sha256::digest(bytes)
        .iter()
        .fold(String::with_capacity(64), |mut s, b| {
            let _ = write!(s, "{b:02x}");
            s
        })
}

/// A check of a file against its slot.
///
/// # Errors
///
/// The size is not one the slot accepts, or the project's pin differs.
pub fn check(slot: &SystemFile, bytes: &[u8], pin: Option<&str>) -> Result<Status, String> {
    if !slot.sizes.accepts(bytes.len()) {
        return Err(format!(
            "the {} is {} bytes; it must be {}",
            slot.name,
            bytes.len(),
            slot.sizes.describe()
        ));
    }
    match pin {
        Some(pin) if pin.eq_ignore_ascii_case(&sha256_hex(bytes)) => Ok(Status::Present),
        Some(_) => Err(format!(
            "the {} does not match game.{}",
            slot.name,
            slot.pin_key()
        )),
        None => Ok(Status::Unpinned),
    }
}

/// The status of the slot for a project: the file's bytes when the project
/// has one (`None` when it is absent), and the pin in `relift.toml`.
#[must_use]
pub fn status(slot: &SystemFile, bytes: Option<&[u8]>, pin: Option<&str>) -> Status {
    match bytes {
        None if slot.required => Status::Missing,
        None if slot.fallback.is_some() => Status::Fallback,
        None => Status::Absent,
        Some(bytes) => check(slot, bytes, pin).unwrap_or(Status::Mismatch),
    }
}

/// The first required slot that stops a build, or any mismatch, among
/// `slots` given each one's status, by name.
#[must_use]
pub fn blockers(slots: &[(&SystemFile, Status)]) -> Vec<&'static str> {
    slots
        .iter()
        .filter(|(slot, status)| status.blocks(slot))
        .map(|(slot, _)| slot.name)
        .collect()
}

/// The slot of `list` named `key`.
///
/// # Errors
///
/// The guest's list has no such slot: a stage may take only what its list
/// names.
pub fn slot(list: &'static [SystemFile], key: &str) -> Result<&'static SystemFile, String> {
    list.iter()
        .find(|s| s.key == key)
        .ok_or_else(|| format!("game.{key} is not a system file of this guest"))
}

/// A system file read for a build.
#[derive(Clone)]
pub struct Loaded {
    /// The file's bytes.
    pub bytes: Vec<u8>,
    /// Where they were read from: the bound or named file, or the project's
    /// copy when that is gone.
    pub path: PathBuf,
    /// The file's SHA-256 when the project has no pin for it yet, to record.
    pub record: Option<String>,
}

impl std::fmt::Debug for Loaded {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("Loaded")
            .field("path", &self.path)
            .field("record", &self.record)
            .finish_non_exhaustive()
    }
}

type LoadError = Box<dyn std::error::Error + Send + Sync>;

/// Reads the file of `slot` for a build: the file bound for this run, else
/// the one `game.<key>` names (`named`), else `None`. The file is checked
/// against the slot's sizes and the project's pin (`pin`, 64 hex digits).
/// A manifest-selected file is copied into `dir` under the slot's staged name
/// and may be reused when the original is gone. A bound file is transient.
///
/// # Errors
///
/// The name is empty, the file cannot be read, its size is not accepted,
/// or the pin is malformed or differs.
pub fn load(
    slot: &SystemFile,
    named: Option<&str>,
    pin: Option<&str>,
    bound: Option<&Path>,
    dir: &Path,
) -> Result<Option<Loaded>, String> {
    load_checked(slot, named, pin, bound, dir, |_, _| Ok(()))
        .map(|loaded| loaded.map(|(file, ())| file))
        .map_err(|error| error.to_string())
}

/// Checks the file's guest-specific format before publishing the staged copy.
///
/// # Errors
/// The selection cannot be loaded or staged, or the format check rejects it.
pub fn load_checked<T>(
    slot: &SystemFile,
    named: Option<&str>,
    pin: Option<&str>,
    bound: Option<&Path>,
    dir: &Path,
    check_format: impl FnOnce(&[u8], &Path) -> Result<T, LoadError>,
) -> Result<Option<(Loaded, T)>, LoadError> {
    let path = match (bound, named) {
        (Some(path), _) => path.to_path_buf(),
        (None, Some("")) => {
            return Err(format!(
                "relift.toml: game.{} must be the nonempty path of the {}",
                slot.key, slot.name
            )
            .into());
        }
        (None, Some(name)) => PathBuf::from(name),
        (None, None) => return Ok(None),
    };
    if let Some(pin) = pin
        && !(pin.len() == 64 && pin.bytes().all(|b| b.is_ascii_hexdigit()))
    {
        return Err(format!("relift.toml: game.{} must be 64 hex digits", slot.pin_key()).into());
    }
    let staged = dir.join(slot.staged);
    let (source, metadata, from_copy) = match std::fs::metadata(&path) {
        Ok(metadata) => (path.as_path(), metadata, false),
        Err(e)
            if bound.is_none() && e.kind() == std::io::ErrorKind::NotFound && staged.is_file() =>
        {
            let metadata =
                std::fs::metadata(&staged).map_err(|e| format!("{}: {e}", staged.display()))?;
            (staged.as_path(), metadata, true)
        }
        Err(e) => {
            return Err(format!("relift.toml: game.{} {}: {e}", slot.key, path.display()).into());
        }
    };
    let read_error = |e| format!("relift.toml: game.{} {}: {e}", slot.key, source.display());
    let size_error = |len| {
        format!(
            "relift.toml: game.{} {}: the {} is {} bytes; it must be {}",
            slot.key,
            source.display(),
            slot.name,
            len,
            slot.sizes.describe()
        )
    };
    if !metadata.is_file() {
        return Err(format!(
            "relift.toml: game.{} {} is not a file",
            slot.key,
            source.display()
        )
        .into());
    }
    let len = metadata.len();
    if !usize::try_from(len).is_ok_and(|len| slot.sizes.accepts(len)) {
        return Err(size_error(len).into());
    }
    let limit = match slot.sizes {
        Sizes::OneOf(sizes) => sizes.iter().copied().max(),
        Sizes::UpTo(max) => Some(max),
        Sizes::Any => None,
    };
    let mut file = std::fs::File::open(source).map_err(read_error)?;
    let mut bytes = Vec::new();
    match limit {
        Some(max) => file
            .take((max as u64).saturating_add(1))
            .read_to_end(&mut bytes),
        None => file.read_to_end(&mut bytes),
    }
    .map_err(read_error)?;
    if !slot.sizes.accepts(bytes.len()) {
        return Err(size_error(bytes.len() as u64).into());
    }
    let sha = sha256_hex(&bytes);
    if pin.is_some_and(|p| !p.eq_ignore_ascii_case(&sha)) {
        return Err(format!(
            "relift.toml: game.{} {} does not match game.{}",
            slot.key,
            path.display(),
            slot.pin_key()
        )
        .into());
    }
    let checked = check_format(&bytes, &path)?;
    if bound.is_none() && !from_copy {
        std::fs::create_dir_all(dir).map_err(|e| format!("{}: {e}", dir.display()))?;
        relift_cache::StreamWriter::new(&staged)
            .and_then(|mut writer| {
                writer.write_all(&bytes)?;
                writer.finish()
            })
            .map_err(|e| format!("{}: {e}", staged.display()))?;
    }
    Ok(Some((
        Loaded {
            bytes,
            path,
            record: (bound.is_none() && pin.is_none()).then_some(sha),
        },
        checked,
    )))
}

#[cfg(test)]
mod tests {
    use super::*;

    const BIOS: SystemFile = SystemFile {
        key: "bios",
        name: "BIOS",
        what: "w",
        required: true,
        sizes: Sizes::OneOf(&[1024, 2048]),
        pins: &[],
        fallback: None,
        staged: "bios.bin",
    };
    const FONT: SystemFile = SystemFile {
        required: false,
        fallback: Some("the font built into relift"),
        sizes: Sizes::Any,
        ..BIOS
    };

    #[test]
    fn sizes_are_checked() {
        assert!(Sizes::OneOf(&[1024]).accepts(1024));
        assert!(!Sizes::OneOf(&[1024]).accepts(1025));
        assert!(
            Sizes::UpTo(8).accepts(8) && !Sizes::UpTo(8).accepts(9) && !Sizes::UpTo(8).accepts(0)
        );
        assert!(Sizes::Any.accepts(1) && !Sizes::Any.accepts(0));
        assert_eq!(Sizes::OneOf(&[1024, 2048]).describe(), "1 KiB or 2 KiB");
        assert_eq!(Sizes::UpTo(512).describe(), "up to 512 bytes");
    }

    #[test]
    fn status_follows_file_and_pin() {
        let file = vec![7u8; 1024];
        let pin = sha256_hex(&file);
        assert_eq!(status(&BIOS, Some(&file), Some(&pin)), Status::Present);
        assert_eq!(
            status(&BIOS, Some(&file), Some(&pin.to_uppercase())),
            Status::Present
        );
        assert_eq!(status(&BIOS, Some(&file), None), Status::Unpinned);
        assert_eq!(
            status(&BIOS, Some(&file), Some(&"0".repeat(64))),
            Status::Mismatch
        );
        assert_eq!(status(&BIOS, Some(&[0u8; 3]), None), Status::Mismatch);
        assert_eq!(status(&BIOS, None, None), Status::Missing);
        assert_eq!(status(&FONT, None, None), Status::Fallback);
    }

    #[test]
    fn an_optional_file_without_a_replacement_is_not_a_fallback() {
        let optional = SystemFile {
            required: false,
            ..BIOS
        };
        let absent = status(&optional, None, None);
        assert_eq!(absent, Status::Absent);
        assert!(!absent.blocks(&optional));
    }

    #[test]
    fn only_required_missing_and_mismatch_block() {
        assert!(Status::Missing.blocks(&BIOS));
        assert!(!Status::Missing.blocks(&FONT));
        assert!(!Status::Fallback.blocks(&FONT));
        assert!(Status::Mismatch.blocks(&FONT));
        assert!(!Status::Unpinned.blocks(&BIOS));
        assert_eq!(
            blockers(&[(&BIOS, Status::Missing), (&FONT, Status::Fallback)]),
            ["BIOS"]
        );
    }

    #[test]
    fn a_stage_takes_only_what_its_list_names() {
        let list = crate::lists::ODYSSEY2;
        assert!(slot(list, "bios").is_ok() && slot(list, "charset").is_ok());
        assert!(slot(list, "font").is_err());
        assert!(slot(crate::lists::N64, "bios").is_err());
    }

    #[test]
    fn load_stages_checks_and_falls_back_to_the_copy() {
        let tmp = tempfile::tempdir().unwrap();
        let dir = tmp.path().join("import");
        let file = tmp.path().join("b.bin");
        relift_cache::write_if_changed(&file, &vec![7u8; 1024]).unwrap();
        let name = file.to_str().unwrap();
        let pin = sha256_hex(&vec![7u8; 1024]);
        assert!(load(&BIOS, None, None, None, &dir).unwrap().is_none());
        let got = load(&BIOS, Some(name), None, None, &dir).unwrap().unwrap();
        assert_eq!(got.record.as_deref(), Some(pin.as_str()));
        assert_eq!(std::fs::read(dir.join("bios.bin")).unwrap().len(), 1024);
        let got = load(&BIOS, Some(name), Some(&pin), None, &dir)
            .unwrap()
            .unwrap();
        assert!(got.record.is_none());
        std::fs::remove_file(&file).unwrap();
        let got = load(&BIOS, Some(name), Some(&pin), None, &dir)
            .unwrap()
            .unwrap();
        assert_eq!(got.bytes.len(), 1024);
        let bad = "0".repeat(64);
        assert!(load(&BIOS, Some(name), Some(&bad), None, &dir).is_err());
        assert!(load(&BIOS, Some(name), Some("xyz"), None, &dir).is_err());
        assert!(load(&BIOS, Some(""), None, None, &dir).is_err());
        let other = tmp.path().join("c.bin");
        relift_cache::write_if_changed(&other, &[1u8; 3]).unwrap();
        assert!(load(&BIOS, None, None, Some(&other), &dir).is_err());
        assert!(
            load(
                &BIOS,
                Some("/nonexistent/x"),
                None,
                None,
                &tmp.path().join("none")
            )
            .is_err()
        );
    }

    #[test]
    fn rejecting_candidate_keeps_the_staged_copy() {
        let tmp = tempfile::tempdir().unwrap();
        let import = tmp.path().join("import");
        let source = tmp.path().join("arbitrary-name");
        let accepted = [7; 1024];
        let name = source.to_str().unwrap();
        relift_cache::write_if_changed(&source, &accepted).unwrap();
        load(&BIOS, Some(name), None, None, &import).unwrap();
        relift_cache::write_if_changed(&source, &[9; 1024]).unwrap();
        let result = load_checked(&BIOS, Some(name), None, None, &import, |_, _| {
            Err::<(), _>("wrong format".into())
        });
        assert_eq!(result.unwrap_err().to_string(), "wrong format");
        assert!(std::fs::read(import.join("bios.bin")).unwrap() == accepted);
    }

    #[test]
    fn an_explicit_binding_does_not_replace_or_pin_the_manifest_selection() {
        let tmp = tempfile::tempdir().unwrap();
        let import = tmp.path().join("import");
        let source = tmp.path().join("manifest-source");
        let manifest = [7; 1024];
        relift_cache::write_if_changed(&source, &manifest).unwrap();
        let name = source.to_str().unwrap();
        load(&BIOS, Some(name), None, None, &import).unwrap();
        let override_path = tmp.path().join("override-source");
        let override_bytes = [9; 1024];
        relift_cache::write_if_changed(&override_path, &override_bytes).unwrap();
        let selected = load(&BIOS, Some(name), None, Some(&override_path), &import)
            .unwrap()
            .unwrap();
        assert!(selected.bytes == override_bytes);
        assert!(selected.record.is_none());
        std::fs::remove_file(&source).unwrap();
        let selected = load(&BIOS, Some(name), None, None, &import)
            .unwrap()
            .unwrap();
        assert!(selected.bytes == manifest);
    }

    #[test]
    fn an_explicit_missing_binding_does_not_reuse_the_staged_copy() {
        let tmp = tempfile::tempdir().unwrap();
        let source = tmp.path().join("arbitrary-name");
        relift_cache::write_if_changed(&tmp.path().join("bios.bin"), &[7; 1024]).unwrap();
        assert!(load(&BIOS, None, None, Some(&source), tmp.path()).is_err());
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn validates_metadata_before_reading_named_or_staged_files() {
        let tmp = tempfile::tempdir().unwrap();
        let pseudo = Path::new("/proc/self/cmdline");
        assert_eq!(std::fs::metadata(pseudo).unwrap().len(), 0);
        assert!(!std::fs::read(pseudo).unwrap().is_empty());
        let missing = tmp.path().join("missing-font");
        std::os::unix::fs::symlink(pseudo, tmp.path().join(FONT.staged)).unwrap();
        for named in [pseudo, &missing] {
            let error = load(&FONT, named.to_str(), None, None, tmp.path()).unwrap_err();
            assert!(error.contains("0 bytes"), "{error}");
        }
    }

    #[test]
    fn digest_is_sha256() {
        assert_eq!(
            sha256_hex(b"abc"),
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
        );
    }
}
