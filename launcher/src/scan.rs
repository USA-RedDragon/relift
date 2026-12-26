//! The launcher's library backend: finds built relift binaries, reads their
//! embedded self-description (`relift-info`, never running the file), gives
//! each game a stable identity and merges copies of one game.
//!
//! No UI and no build logic. Entry points: [`scan`] (directories → [`Library`])
//! and [`inspect`] (one file → [`Entry`]).

use std::collections::BTreeMap;
use std::fmt;
use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};
use std::time::SystemTime;

use relift_info::embed::{ELF_SECTION, MACHO_SECTION, PE_SECTION};
use relift_info::{section, Info};
use serde::{Deserialize, Serialize};

pub(crate) fn is_library(path: &Path) -> bool {
    let name = path
        .file_name()
        .unwrap_or_default()
        .to_string_lossy()
        .to_ascii_lowercase();
    [".dll", ".so", ".dylib"]
        .iter()
        .any(|ext| name.ends_with(ext))
        || name.contains(".so.")
}

/// How deep below a scanned directory binaries are looked for.
pub const MAX_DEPTH: usize = 6;

/// A stable id of one game: 16 hex digits of FNV-1a over the platform and
/// the title id. Updates, patches and rebuilds of a game keep it. A document
/// with no title id falls back to the platform plus its module build ids (or
/// its titles when it has no modules); that fallback changes with the code.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord, Hash, Serialize, Deserialize)]
pub struct GameId(pub String);

impl fmt::Display for GameId {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.0)
    }
}

/// Why a file is not a library entry.
#[derive(Debug)]
pub enum Error {
    /// The file could not be read.
    Io(std::io::Error),
    /// Not an ELF, Mach-O or PE image, or a damaged one.
    Image(section::Error),
    /// An image of a relift binary without its description.
    NoMetadata,
    /// The embedded document is not valid info JSON.
    BadDocument(String),
    /// The binary is a tool, not a game.
    NotAGame,
    /// The document names no game (no platform, no title id, no modules).
    NoIdentity,
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Io(e) => write!(f, "cannot read: {e}"),
            Error::Image(e) => write!(f, "{e}"),
            Error::NoMetadata => f.write_str("no relift metadata in the binary"),
            Error::BadDocument(e) => write!(f, "malformed relift metadata: {e}"),
            Error::NotAGame => f.write_str("not a game"),
            Error::NoIdentity => f.write_str("metadata names no game"),
        }
    }
}

impl std::error::Error for Error {}

/// One built binary of a game. Copies with the same version, patch and
/// modules are merged into one build.
#[derive(Clone, Debug)]
pub struct Build {
    /// The newest copy.
    pub path: PathBuf,
    /// Other copies of this build, by path.
    pub duplicates: Vec<PathBuf>,
    /// The game's version, when known.
    pub version: Option<String>,
    /// The patch applied, as `name:hash`, when there is one.
    pub patch: Option<String>,
    /// Modification time of `path`.
    pub modified: Option<SystemTime>,
    /// The whole document.
    pub info: Info,
}

/// One game in the library.
#[derive(Clone, Debug)]
pub struct Entry {
    /// Stable identity.
    pub id: GameId,
    /// Display title (best available language, else the title id).
    pub title: String,
    /// Guest platform.
    pub platform: String,
    /// The game's title id, when it has one.
    pub title_id: Option<String>,
    /// Builds of the game, newest first.
    pub builds: Vec<Build>,
}

impl Entry {
    /// The newest build.
    #[must_use]
    pub fn latest(&self) -> &Build {
        &self.builds[0]
    }
}

/// A file that looked like a relift binary but could not be used.
#[derive(Debug)]
pub struct Problem {
    /// The file.
    pub path: PathBuf,
    /// Why.
    pub error: Error,
}

/// The result of a scan.
#[derive(Debug, Default)]
pub struct Library {
    /// One entry per game, sorted by title then id.
    pub entries: Vec<Entry>,
    /// Unusable relift binaries (damaged image or metadata), sorted by path.
    pub problems: Vec<Problem>,
}

impl Library {
    /// The entry with `id`.
    #[must_use]
    pub fn get(&self, id: &GameId) -> Option<&Entry> {
        self.entries.iter().find(|e| &e.id == id)
    }
}

fn fnv(key: &str) -> GameId {
    let mut h: u64 = 0xcbf2_9ce4_8422_2325;
    for b in key.bytes() {
        h = (h ^ u64::from(b)).wrapping_mul(0x0100_0000_01b3);
    }
    GameId(format!("{h:016x}"))
}

/// The identity of a document.
///
/// # Errors
///
/// [`Error::NotAGame`] or [`Error::NoIdentity`].
pub fn identity(info: &Info) -> Result<GameId, Error> {
    let i = &info.identity;
    if !i.is_game() {
        return Err(Error::NotAGame);
    }
    if i.platform.is_empty() && i.title_id.is_none() && i.modules.is_empty() {
        return Err(Error::NoIdentity);
    }
    let mut key = format!("p={}\n", i.platform);
    if let Some(t) = &i.title_id {
        key.push_str(&format!("t={t}\n"));
    } else if i.modules.is_empty() {
        let names: Vec<_> = i.names.iter().collect();
        key.push_str(&format!("n={names:?}\n"));
    } else {
        let mut mods: Vec<String> = i
            .modules
            .iter()
            .map(|m| format!("{}={}", m.name, m.build_id))
            .collect();
        mods.sort();
        for m in mods {
            key.push_str(&format!("m={m}\n"));
        }
    }
    Ok(fnv(&key))
}

fn build_key(info: &Info) -> String {
    let i = &info.identity;
    let mut mods: Vec<String> = i
        .modules
        .iter()
        .map(|m| format!("{}={}", m.name, m.build_id))
        .collect();
    mods.sort();
    format!(
        "{:?}|{:?}|{}",
        i.version,
        i.patch.as_ref().map(|p| (&p.name, &p.hash)),
        mods.join(",")
    )
}

/// The largest document a binary may hold.
pub const MAX_DOCUMENT: u64 = 64 << 20;

fn bad(what: &'static str) -> Error {
    Error::Image(section::Error::Malformed(what))
}

fn read_at(f: &mut File, len: u64, off: u64, n: u64) -> Result<Vec<u8>, Error> {
    if off.checked_add(n).is_none_or(|e| e > len) {
        return Err(bad("a table outside the file"));
    }
    f.seek(SeekFrom::Start(off)).map_err(Error::Io)?;
    let mut v = vec![0u8; usize::try_from(n).map_err(|_| bad("a table too large"))?];
    f.read_exact(&mut v).map_err(Error::Io)?;
    Ok(v)
}

fn u16le(b: &[u8], at: usize) -> u64 {
    b.get(at..at + 2)
        .map_or(0, |x| u64::from(u16::from_le_bytes([x[0], x[1]])))
}

fn u32le(b: &[u8], at: usize) -> u64 {
    b.get(at..at + 4).map_or(0, |x| {
        u64::from(u32::from_le_bytes([x[0], x[1], x[2], x[3]]))
    })
}

fn u64le(b: &[u8], at: usize) -> u64 {
    b.get(at..at + 8).map_or(0, |x| {
        u64::from_le_bytes([x[0], x[1], x[2], x[3], x[4], x[5], x[6], x[7]])
    })
}

fn cstr(b: &[u8]) -> &[u8] {
    &b[..b.iter().position(|&c| c == 0).unwrap_or(b.len())]
}

/// Finds the document of an open file by reading only the headers and the
/// section itself (at most [`MAX_DOCUMENT`] bytes), never the whole image.
/// Accepts the same ELF, Mach-O and PE layouts as
/// [`relift_info::section::read`].
///
/// # Errors
///
/// [`Error::Image`], [`Error::NoMetadata`] or [`Error::Io`].
pub fn read_document(f: &mut File) -> Result<Vec<u8>, Error> {
    let len = f.metadata().map_err(Error::Io)?.len();
    let head = read_at(f, len, 0, len.min(0x40))?;
    let (off, size) = if head.starts_with(b"\x7fELF") {
        elf_span(f, len, &head)?
    } else if head.starts_with(&[0xcf, 0xfa, 0xed, 0xfe]) {
        macho_span(f, len)?
    } else if head.starts_with(b"MZ") {
        pe_span(f, len, &head)?
    } else {
        return Err(Error::Image(section::Error::UnknownFormat));
    };
    if size > MAX_DOCUMENT {
        return Err(bad("a document too large"));
    }
    read_at(f, len, off, size)
}

fn elf_span(f: &mut File, len: u64, h: &[u8]) -> Result<(u64, u64), Error> {
    if h.get(4) != Some(&2) || h.get(5) != Some(&1) {
        return Err(Error::Image(section::Error::UnknownFormat));
    }
    let (shoff, ent, num, stri) = (
        u64le(h, 0x28),
        u16le(h, 0x3a),
        u16le(h, 0x3c),
        u16le(h, 0x3e),
    );
    if ent < 0x40 || num == 0 || stri >= num {
        return Err(bad("an ELF section table"));
    }
    let table = read_at(f, len, shoff, num * ent)?;
    let sh = |i: u64| &table[usize::try_from(i * ent).unwrap_or(0)..];
    let (so, ss) = (u64le(sh(stri), 0x18), u64le(sh(stri), 0x20));
    if ss > MAX_DOCUMENT {
        return Err(bad("an ELF string table"));
    }
    let names = read_at(f, len, so, ss)?;
    for i in 0..num {
        let n = usize::try_from(u32le(sh(i), 0)).unwrap_or(usize::MAX);
        if names.get(n..).map(cstr) == Some(ELF_SECTION.as_bytes()) {
            return Ok((u64le(sh(i), 0x18), u64le(sh(i), 0x20)));
        }
    }
    Err(Error::NoMetadata)
}

fn macho_span(f: &mut File, len: u64) -> Result<(u64, u64), Error> {
    let hdr = read_at(f, len, 0, len.min(0x20))?;
    let mut at = 0x20u64;
    for _ in 0..u32le(&hdr, 0x10) {
        let c = read_at(f, len, at, 8)?;
        let (cmd, size) = (u32le(&c, 0), u32le(&c, 4));
        if size < 8 {
            return Err(bad("a Mach-O load command"));
        }
        if cmd == 0x19 {
            let seg = read_at(f, len, at, size.max(0x48))?;
            for s in 0..u32le(&seg, 0x40) {
                let h = 0x48 + usize::try_from(s).unwrap_or(0) * 0x50;
                if seg.get(h..h + 0x50).map(|n| cstr(&n[..16])) == Some(MACHO_SECTION.as_bytes()) {
                    return Ok((u32le(&seg, h + 0x30), u64le(&seg, h + 0x28)));
                }
            }
        }
        at += size;
    }
    Err(Error::NoMetadata)
}

fn pe_span(f: &mut File, len: u64, h: &[u8]) -> Result<(u64, u64), Error> {
    let pe = u32le(h, 0x3c);
    let hdr = read_at(f, len, pe, 0x18)?;
    if !hdr.starts_with(b"PE\0\0") {
        return Err(bad("a PE header"));
    }
    let (n, opt) = (u16le(&hdr, 6), u16le(&hdr, 20));
    let table = read_at(f, len, pe + 0x18 + opt, n * 0x28)?;
    for i in 0..usize::try_from(n).unwrap_or(0) {
        let s = &table[i * 0x28..(i + 1) * 0x28];
        if cstr(&s[..8]) == PE_SECTION.as_bytes() {
            return Ok((u32le(s, 0x14), u32le(s, 0x10)));
        }
    }
    Err(Error::NoMetadata)
}

/// Reads one binary's description from its bytes, without running it.
///
/// # Errors
///
/// See [`Error`].
#[cfg(test)]
pub fn inspect_bytes(path: &Path, image: &[u8]) -> Result<Build, Error> {
    if is_library(path) {
        return Err(Error::NotAGame);
    }
    let doc = section::read(image).map_err(|e| match e {
        section::Error::NoSection => Error::NoMetadata,
        e => Error::Image(e),
    })?;
    build_of(path, doc)
}

pub(crate) fn build_of(path: &Path, doc: &[u8]) -> Result<Build, Error> {
    let info = Info::from_bytes(doc).map_err(|e| Error::BadDocument(e.to_string()))?;
    identity(&info)?;
    Ok(Build {
        path: path.to_path_buf(),
        duplicates: Vec::new(),
        version: info.identity.version.clone(),
        patch: info
            .identity
            .patch
            .as_ref()
            .map(|p| format!("{}:{}", p.name, p.hash)),
        modified: None,
        info,
    })
}

/// Reads one binary file's description, reading only its headers and
/// document.
///
/// # Errors
///
/// See [`Error`].
pub fn inspect(path: &Path) -> Result<Build, Error> {
    if is_library(path) {
        return Err(Error::NotAGame);
    }
    let mut f = File::open(path).map_err(Error::Io)?;
    let doc = read_document(&mut f)?;
    let mut b = build_of(path, &doc)?;
    b.modified = f.metadata().and_then(|m| m.modified()).ok();
    Ok(b)
}

fn title_of(info: &Info, path: &Path) -> String {
    let i = &info.identity;
    i.title(&["en-US", "en-GB", "en"])
        .map(str::to_string)
        .or_else(|| i.title_id.clone())
        .unwrap_or_else(|| {
            path.file_stem()
                .map_or_else(String::new, |s| s.to_string_lossy().into_owned())
        })
}

fn walk(dir: &Path, depth: usize, out: &mut Vec<PathBuf>) {
    let Ok(rd) = std::fs::read_dir(dir) else {
        return;
    };
    let mut items: Vec<_> = rd.filter_map(Result::ok).collect();
    items.sort_by_key(std::fs::DirEntry::file_name);
    for it in items {
        let Ok(t) = it.file_type() else { continue };
        let p = it.path();
        if t.is_dir() {
            if depth < MAX_DEPTH {
                walk(&p, depth + 1, out);
            }
        } else if t.is_file() || (t.is_symlink() && p.is_file()) {
            out.push(p);
        }
    }
}

fn is_image_magic(path: &Path) -> bool {
    let mut b = [0u8; 4];
    File::open(path)
        .and_then(|mut f| f.read_exact(&mut b))
        .is_ok()
        && (b == *b"\x7fELF" || b == [0xcf, 0xfa, 0xed, 0xfe] || b[..2] == *b"MZ")
}

/// Scans `dirs` (a file path is inspected directly). Files that are not
/// executable images, images without relift metadata and non-game tools are
/// skipped; relift binaries that cannot be read go to [`Library::problems`].
/// Builds of one game are grouped under one entry (newest first); copies of
/// one build are merged.
#[must_use]
pub fn scan(dirs: &[PathBuf]) -> Library {
    scan_with(dirs, BTreeMap::new())
}

pub(crate) fn scan_with(dirs: &[PathBuf], mut supplemental: BTreeMap<PathBuf, Build>) -> Library {
    let mut files = Vec::new();
    for d in dirs {
        if d.is_dir() {
            walk(d, 0, &mut files);
        } else {
            files.push(d.clone());
        }
    }
    files.extend(supplemental.keys().cloned());
    files.sort();
    files.dedup();
    let mut games: BTreeMap<GameId, Entry> = BTreeMap::new();
    let mut copies: BTreeMap<(GameId, String), Vec<Build>> = BTreeMap::new();
    let mut lib = Library::default();
    for p in files {
        if !is_image_magic(&p) {
            continue;
        }
        let found = supplemental
            .remove(&p)
            .map_or_else(|| inspect(&p), Ok)
            .and_then(|b| identity(&b.info).map(|id| (id, b)));
        match found {
            Ok((_, b))
                if crate::guest_catalog::IMPORTED_ONLY_GUESTS
                    .iter()
                    .any(|&(key, can_run)| key == b.info.identity.platform && !can_run) => {}
            Ok((id, b)) => {
                games.entry(id.clone()).or_insert_with(|| Entry {
                    id: id.clone(),
                    title: title_of(&b.info, &p),
                    platform: b.info.identity.platform.clone(),
                    title_id: b.info.identity.title_id.clone(),
                    builds: Vec::new(),
                });
                copies.entry((id, build_key(&b.info))).or_default().push(b);
            }
            Err(Error::NoMetadata | Error::NotAGame) => {}
            Err(error) => lib.problems.push(Problem { path: p, error }),
        }
    }
    for ((id, _), mut group) in copies {
        group.sort_by(|a, b| {
            b.modified
                .cmp(&a.modified)
                .then_with(|| a.path.cmp(&b.path))
        });
        let mut best = group.remove(0);
        best.duplicates = group.into_iter().map(|c| c.path).collect();
        if let Some(e) = games.get_mut(&id) {
            e.builds.push(best);
        }
    }
    for e in games.values_mut() {
        e.builds.sort_by(|a, b| {
            b.modified
                .cmp(&a.modified)
                .then_with(|| a.path.cmp(&b.path))
        });
    }
    lib.entries = games.into_values().collect();
    lib.entries
        .sort_by(|a, b| a.title.cmp(&b.title).then_with(|| a.id.cmp(&b.id)));
    lib.problems.sort_by(|a, b| a.path.cmp(&b.path));
    lib
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;

    /// A 64-bit little-endian ELF with one section holding `doc`.
    fn elf(section_name: &str, doc: &[u8]) -> Vec<u8> {
        let strtab = format!("\0{section_name}\0");
        let data_off = 0x40;
        let str_off = data_off + doc.len();
        let sh_off = (str_off + strtab.len() + 7) & !7;
        let mut b = vec![0u8; sh_off + 3 * 0x40];
        b[..4].copy_from_slice(b"\x7fELF");
        b[4] = 2;
        b[5] = 1;
        b[0x28..0x30].copy_from_slice(&(sh_off as u64).to_le_bytes());
        b[0x3a..0x3c].copy_from_slice(&0x40u16.to_le_bytes());
        b[0x3c..0x3e].copy_from_slice(&3u16.to_le_bytes());
        b[0x3e..0x40].copy_from_slice(&2u16.to_le_bytes());
        b[data_off..data_off + doc.len()].copy_from_slice(doc);
        b[str_off..str_off + strtab.len()].copy_from_slice(strtab.as_bytes());
        let h1 = sh_off + 0x40;
        b[h1..h1 + 4].copy_from_slice(&1u32.to_le_bytes());
        b[h1 + 0x18..h1 + 0x20].copy_from_slice(&(data_off as u64).to_le_bytes());
        b[h1 + 0x20..h1 + 0x28].copy_from_slice(&(doc.len() as u64).to_le_bytes());
        let h2 = sh_off + 0x80;
        b[h2 + 0x18..h2 + 0x20].copy_from_slice(&(str_off as u64).to_le_bytes());
        b[h2 + 0x20..h2 + 0x28].copy_from_slice(&(strtab.len() as u64).to_le_bytes());
        b
    }

    fn doc(title_id: &str, name: &str, version: &str) -> Vec<u8> {
        let mut i = Info::new("0.1.0");
        i.identity.platform = "switch".into();
        i.identity.title_id = Some(title_id.into());
        i.identity.version = Some(version.into());
        i.identity.names.insert("en-US".into(), name.into());
        i.to_bytes()
    }

    fn dir(name: &str) -> PathBuf {
        let d =
            std::env::temp_dir().join(format!("relift-library-test-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    fn id_of(d: &[u8]) -> GameId {
        identity(&Info::from_bytes(d).unwrap()).unwrap()
    }

    #[test]
    fn shared_libraries_are_not_game_tiles_even_with_game_metadata() {
        let d = tempfile::tempdir().unwrap();
        for name in ["libgame.so", "libgame.so.1", "game.dll", "game.dylib"] {
            let path = d.path().join(name);
            crate::fixture_file(&path, elf(ELF_SECTION, &doc("AAAA", "Game", "1"))).unwrap();
            assert!(matches!(inspect(&path), Err(Error::NotAGame)), "{name}");
        }
    }

    #[test]
    fn build_only_ios_output_cannot_register_for_launch() {
        use crate::QueueSink as _;

        let root = tempfile::tempdir().unwrap();
        let path = root.path().join("game");
        let mut backend = crate::Backend::startup(vec![], None, None, None);
        let mut info = Info::from_bytes(&doc("AAAA", "Game", "1")).unwrap();
        info.identity.platform = "ios".into();
        crate::fixture_file(&path, elf(ELF_SECTION, &info.to_bytes())).unwrap();
        assert!(backend.register_output(&path).is_none());
        assert!(backend.library().entries.is_empty());
        let mut cold = crate::Backend::startup(vec![path.clone()], None, None, None);
        assert!(cold.library().entries.is_empty());

        info.identity.platform = "gb".into();
        crate::fixture_file(&path, elf(ELF_SECTION, &info.to_bytes())).unwrap();
        let (id, _) = cold.register_output(&path).expect("Game Boy can launch");
        assert_eq!(cold.library().entries.len(), 1);
        assert_eq!(cold.library().entries[0].id.to_string(), id);
    }

    #[test]
    fn startup_restores_default_library_unless_overridden() {
        let home = tempfile::tempdir().unwrap();
        let root = home.path().join("library");
        let host = root.join("project/build/host");
        std::fs::create_dir_all(&host).unwrap();
        crate::fixture_file(
            host.join("game"),
            elf(ELF_SECTION, &doc("AAAA", "Game", "1")),
        )
        .unwrap();
        let open =
            |paths, profile| crate::Backend::startup(paths, None, profile, Some(root.clone()));
        let normal = open(vec![], None);
        assert_eq!(normal.paths(), std::slice::from_ref(&root));
        assert_eq!(normal.library().entries.len(), 1);
        let other = home.path().join("other");
        let explicit = open(vec![other.clone()], Some("library"));
        assert_eq!(explicit.paths(), &[other]);
        assert!(explicit.library().entries.is_empty());
        assert_eq!(
            open(vec![], Some("library")).paths(),
            &[PathBuf::from("library")]
        );
    }

    #[test]
    fn startup_retains_only_registered_external_files() {
        use crate::{Backend, QueueSink};
        let home = tempfile::tempdir().unwrap();
        let root = home.path().join("data/library");
        let game = home.path().join("game");
        let invalid = home.path().join("invalid");
        let other = home.path().join("other");
        crate::fixture_file(&game, elf(ELF_SECTION, &doc("AAAA", "Game", "1"))).unwrap();
        crate::fixture_file(&other, elf(ELF_SECTION, &doc("BBBB", "Other", "1"))).unwrap();
        crate::fixture_file(&invalid, b"invalid").unwrap();
        let open = |paths, profile| Backend::startup(paths, None, profile, Some(root.clone()));
        let mut first = open(vec![], None);
        assert!(first.register_output(&invalid).is_none());
        let registered = first.register_output(&game).unwrap();
        assert_eq!(first.register_output(&game).unwrap(), registered);
        drop(first);
        crate::fixture_file(&invalid, elf(ELF_SECTION, &doc("CCCC", "Invalid", "1"))).unwrap();
        let mut next = open(vec![], None);
        assert_eq!(next.library().entries.len(), 1);
        assert_eq!(next.library().entries[0].id.to_string(), registered.0);
        assert_eq!(next.paths(), &[root.clone(), game.clone()]);
        assert!(open(vec![root.clone()], None).library().entries.is_empty());
        assert!(open(vec![], Some("library")).library().entries.is_empty());
        std::fs::remove_file(&game).unwrap();
        std::fs::create_dir(&game).unwrap();
        std::fs::rename(other, game.join("unrelated")).unwrap();
        next.rescan();
        assert!(next.library().entries.is_empty());
        assert!(open(vec![], None).library().entries.is_empty());
    }

    #[test]
    fn artwork_is_shared_with_snapshots_and_refreshed_on_rescan() {
        use crate::{Backend, LibrarySource};
        use std::sync::Arc;

        let d = dir("artwork");
        let path = d.join("game");
        let mut info = Info::from_bytes(&doc("0100AAAA", "Game A", "1.0")).unwrap();
        // One RGB pixel (30, 60, 90), encoded as a PNG in the binary's metadata.
        info.identity.icon = Some(relift_info::Icon {
            format: "png".into(),
            width: 1,
            height: 1,
            data: "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVR4nGOQs4kCAAEwALVkUZVDAAAAAElFTkSuQmCC".into(),
        });
        crate::fixture_file(&path, elf(ELF_SECTION, &info.to_bytes())).unwrap();
        let mut backend = Backend::new(vec![path.clone()], None);
        let snapshot = backend.entries_snapshot();
        let id = &snapshot.entries()[0].id;
        let art = snapshot.artwork(id).expect("embedded PNG");
        assert_eq!(art.resolution(), [1, 1]);
        assert_eq!(art.pixels(), [egui::Color32::from_rgb(30, 60, 90)]);
        assert!(Arc::ptr_eq(&art, &backend.artwork(id).unwrap()));
        assert!(snapshot.artwork("unknown").is_none());
        info.identity.icon = None;
        crate::fixture_file(&path, elf(ELF_SECTION, &info.to_bytes())).unwrap();
        backend.rescan();
        assert!(backend.entries_snapshot().artwork(id).is_none());
        assert!(Arc::ptr_eq(&art, &snapshot.artwork(id).unwrap()));
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn identity_survives_updates_and_patches_but_not_other_games() {
        let a1 = doc("0100AAAA", "Game A", "1.0");
        assert_eq!(id_of(&a1), id_of(&doc("0100AAAA", "Game A", "1.1")));
        let mut patched = Info::from_bytes(&a1).unwrap();
        patched.identity.patch = Some(relift_info::Patch {
            name: "p".into(),
            kind: "k".into(),
            hash: "h".into(),
        });
        assert_eq!(id_of(&a1), identity(&patched).unwrap());
        assert_ne!(id_of(&a1), id_of(&doc("0100BBBB", "Game A", "1.0")));
        assert_eq!(id_of(&a1).0.len(), 16);
    }

    #[test]
    fn real_embedded_bytes_agree_with_the_in_memory_reader() {
        let img = elf(ELF_SECTION, &doc("0100AAAA", "Game A", "1.0"));
        let d = dir("agree");
        let p = d.join("a");
        crate::fixture_file(&p, &img).unwrap();
        assert_eq!(
            read_document(&mut File::open(&p).unwrap()).unwrap(),
            section::read(&img).unwrap()
        );
        let b = inspect(&p).unwrap();
        assert_eq!(b.version.as_deref(), Some("1.0"));
        assert_eq!(inspect_bytes(&p, &img).unwrap().version, b.version);
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn missing_and_malformed_metadata_are_errors() {
        let d = dir("bad");
        let w = |n: &str, b: &[u8]| {
            let p = d.join(n);
            crate::fixture_file(&p, b).unwrap();
            p
        };
        assert!(matches!(
            inspect(&w("n", &elf(".text", b"x"))),
            Err(Error::NoMetadata)
        ));
        assert!(matches!(
            inspect(&w("b", &elf(ELF_SECTION, b"{not json"))),
            Err(Error::BadDocument(_))
        ));
        let mut cut = elf(ELF_SECTION, &doc("1", "x", "1"));
        cut.truncate(0x30);
        assert!(matches!(inspect(&w("c", &cut)), Err(Error::Image(_))));
        assert!(matches!(inspect(&w("t", b"text")), Err(Error::Image(_))));
        let mut tool = Info::new("0.1.0");
        tool.identity.game = Some(false);
        tool.identity.platform = "switch".into();
        assert!(matches!(
            inspect(&w("x", &elf(ELF_SECTION, &tool.to_bytes()))),
            Err(Error::NotAGame)
        ));
        let empty = Info::new("0.1.0");
        assert!(matches!(
            inspect(&w("e", &elf(ELF_SECTION, &empty.to_bytes()))),
            Err(Error::NoIdentity)
        ));
        assert!(matches!(inspect(&d.join("missing")), Err(Error::Io(_))));
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn a_huge_sparse_file_is_read_without_loading_it() {
        let d = dir("sparse");
        let small = elf(ELF_SECTION, &doc("0100AAAA", "Big", "1.0"));
        let p = d.join("big");
        {
            let mut f = File::create_new(&p).unwrap();
            f.set_len(3 << 30).unwrap();
            let sh_off = u64::from_le_bytes(small[0x28..0x30].try_into().unwrap());
            let tail = (3u64 << 30) - (small.len() as u64 - sh_off);
            let mut big = small.clone();
            let moved = tail;
            big[0x28..0x30].copy_from_slice(&moved.to_le_bytes());
            f.write_all(&big[..usize::try_from(sh_off).unwrap()])
                .unwrap();
            f.seek(SeekFrom::Start(moved)).unwrap();
            f.write_all(&big[usize::try_from(sh_off).unwrap()..])
                .unwrap();
        }
        assert_eq!(std::fs::metadata(&p).unwrap().len(), 3 << 30);
        let rss_before = rss_kb();
        let b = inspect(&p).unwrap();
        assert_eq!(b.version.as_deref(), Some("1.0"));
        assert!(rss_kb() < rss_before + 64 * 1024);
        std::fs::remove_dir_all(&d).unwrap();
    }

    fn rss_kb() -> u64 {
        std::fs::read_to_string("/proc/self/statm")
            .ok()
            .and_then(|s| s.split_whitespace().nth(1)?.parse::<u64>().ok())
            .map_or(0, |pages| pages * 4)
    }

    #[test]
    fn scan_groups_builds_dedups_copies_and_reports_problems() {
        let d = dir("scan");
        let a1 = elf(ELF_SECTION, &doc("0100AAAA", "Game A", "1.0"));
        let a2 = elf(ELF_SECTION, &doc("0100AAAA", "Game A", "1.1"));
        let b = elf(ELF_SECTION, &doc("0100BBBB", "Another", "1.0"));
        std::fs::create_dir_all(d.join("sub/deep")).unwrap();
        crate::fixture_file(d.join("a1"), &a1).unwrap();
        crate::fixture_file(d.join("sub/deep/a1copy"), &a1).unwrap();
        crate::fixture_file(d.join("a2"), &a2).unwrap();
        crate::fixture_file(d.join("b"), &b).unwrap();
        crate::fixture_file(d.join("broken"), elf(ELF_SECTION, b"{oops")).unwrap();
        crate::fixture_file(d.join("plain.txt"), "hello").unwrap();
        crate::fixture_file(d.join("other-exe"), elf(".text", b"x")).unwrap();
        let lib = scan(std::slice::from_ref(&d));
        let titles: Vec<_> = lib.entries.iter().map(|e| e.title.as_str()).collect();
        assert_eq!(titles, ["Another", "Game A"]);
        let ga = &lib.entries[1];
        assert_eq!(ga.builds.len(), 2);
        let dups: usize = ga.builds.iter().map(|b| b.duplicates.len()).sum();
        assert_eq!(dups, 1);
        assert_eq!(lib.problems.len(), 1);
        assert!(lib.problems[0].path.ends_with("broken"));
        assert!(lib.get(&ga.id).is_some());
        assert_eq!(scan(std::slice::from_ref(&d)).entries[1].id, ga.id);
        std::fs::remove_dir_all(&d).unwrap();
    }
}
