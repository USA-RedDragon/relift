//! The launcher's platform boundary. Every place the app touches files, child
//! processes, user downloads or small persistent settings goes through one of
//! these traits. The native and web builds each supply an implementation at the
//! composition root; no function body forks on the target.

use std::collections::BTreeMap;
use std::io;
use std::path::{Component, Path, PathBuf};
use std::sync::{Arc, Mutex};

pub(super) fn cli_program(cli: &Path) -> io::Result<PathBuf> {
    if cli.is_relative() && cli.components().count() > 1 {
        std::path::absolute(cli)
    } else {
        Ok(cli.to_owned())
    }
}

#[cfg(target_arch = "wasm32")]
mod web;
#[cfg(target_arch = "wasm32")]
pub use web::{
    stored, BrowserAudio, BrowserDisplay, BrowserSite, DownloadSaver, FileDialog, OpfsStore,
    WorkerBuilder, WorkerExec, WorkerPlayer,
};

#[cfg(target_arch = "wasm32")]
pub(crate) use web::component_notices;

#[cfg(target_arch = "wasm32")]
pub(crate) fn locale() -> Option<String> {
    web_sys::window()?.navigator().language()
}

#[cfg(not(target_arch = "wasm32"))]
pub(crate) fn locale() -> Option<String> {
    ["LC_ALL", "LC_MESSAGES", "LANG"]
        .into_iter()
        .filter_map(|key| std::env::var(key).ok())
        .find(|value| !value.is_empty())
}

pub(crate) fn test_run_target(name: &str, rect: egui::Rect) {
    #[cfg(target_arch = "wasm32")]
    web::test_run_target(name, rect);
    #[cfg(not(target_arch = "wasm32"))]
    let _ = (name, rect);
}

#[cfg_attr(target_arch = "wasm32", path = "platform/font_web.rs")]
#[cfg_attr(not(target_arch = "wasm32"), path = "platform/font_native.rs")]
mod font;
#[cfg(target_os = "macos")]
mod macos_path;
mod native;
#[cfg(target_os = "macos")]
pub(crate) use macos_path::resolve_system_alias;
pub(crate) mod notice;
pub(crate) use font::face as font_face;
pub mod picture;
pub mod present;
pub mod profile;
mod staged;
pub(crate) use staged::bundled_inventory;
pub use staged::{Done, Exec, ExecDone, ExecJob, Staged, StagedCli};
pub mod tasks;
pub mod window;
pub use native::{ChildCli, ChildRunner, Disk};

/// Read and write the files the launcher owns: projects, caches, components.
pub trait Files: Send + Sync {
    /// Whether an automatically discovered input may be inspected without a pick.
    fn safe_input(&self, _path: &Path) -> bool {
        true
    }
    /// Native builds need a receipt baseline even when no picker is shown.
    fn reviews_originals(&self) -> bool {
        false
    }
    /// Native receipt identity for a regular file. Worker only.
    fn original_digest(&self, _path: &Path) -> io::Result<Option<String>> {
        Ok(None)
    }
    fn read(&self, path: &Path) -> io::Result<Vec<u8>>;
    fn write(&self, path: &Path, bytes: &[u8]) -> io::Result<()>;
    fn snapshot(&self, path: &Path) -> io::Result<FileBytes> {
        self.read(path).map(FileBytes::from)
    }
    fn stage(&self, path: &Path, bytes: FileBytes) -> io::Result<()> {
        self.write(path, bytes.as_slice())
    }
    /// Publish an ordered batch. The final file is the receipt that makes it visible.
    fn commit(&self, changes: Vec<FileChange>, done: CommitDone) {
        done(changes.iter().try_for_each(|(path, bytes)| match bytes {
            Some(bytes) => self.write(path, bytes),
            None => self.remove(path),
        }));
    }
    /// File and folder names directly under `dir`, sorted.
    fn list(&self, dir: &Path) -> io::Result<Vec<String>>;
    fn len(&self, path: &Path) -> io::Result<u64>;
    /// Up to `max` bytes starting at `offset`; fewer at the end of the file.
    fn read_at(&self, path: &Path, offset: u64, max: usize) -> io::Result<Vec<u8>>;
    fn is_dir(&self, path: &Path) -> bool;
    /// Remove a file or a whole folder; a missing path is not an error.
    fn remove(&self, path: &Path) -> io::Result<()>;

    fn exists(&self, path: &Path) -> bool {
        self.len(path).is_ok() || self.is_dir(path)
    }
}

/// An immutable allocation and its digest travel together, even across replacement.
#[derive(Clone, Debug)]
pub struct FileBytes(Arc<Contents>);

#[derive(Debug, Default)]
struct Contents {
    bytes: Vec<u8>,
    digest: std::sync::OnceLock<String>,
    artwork: std::sync::OnceLock<Option<Arc<egui::ColorImage>>>,
}

impl From<Vec<u8>> for FileBytes {
    fn from(bytes: Vec<u8>) -> Self {
        Self(Arc::new(Contents {
            bytes,
            ..Default::default()
        }))
    }
}

impl PartialEq for FileBytes {
    fn eq(&self, other: &Self) -> bool {
        self.as_slice() == other.as_slice()
    }
}
impl Eq for FileBytes {}

impl FileBytes {
    // A replacement gets a fresh cache; old snapshots keep their own pixels.
    pub(crate) fn artwork(&self, digest: &str) -> Option<Arc<egui::ColorImage>> {
        if self.digest() != digest {
            return None;
        }
        self.0
            .artwork
            .get_or_init(|| crate::backend::browser_artwork(self.as_slice()))
            .clone()
    }

    pub fn as_slice(&self) -> &[u8] {
        &self.0.bytes
    }

    pub(crate) fn digest(&self) -> &str {
        self.0
            .digest
            .get_or_init(|| crate::web_library::hash(self.as_slice()))
    }

    async fn ingest(
        bytes: Vec<u8>,
        mut pause: impl std::ops::AsyncFnMut(),
        current: impl Fn() -> bool,
    ) -> Option<Self> {
        use sha2::{Digest, Sha256};
        if !current() {
            return None;
        }
        let mut hash = Sha256::new();
        // Cold Wasm SHA-256 can take several frame budgets for the first
        // MiB. Slice just that prefix more finely, keeping later yields sparse.
        const MIB: usize = 1024 * 1024;
        let (cold, rest) = bytes.split_at(bytes.len().min(MIB));
        let chunks = cold.chunks(MIB / 8).chain(rest.chunks(MIB));
        for (i, chunk) in chunks.enumerate() {
            if i != 0 {
                pause().await;
                if !current() {
                    return None;
                }
            }
            hash.update(chunk);
        }
        let digest: String = hash.finalize().iter().map(|b| format!("{b:02x}")).collect();
        Some(Self(Arc::new(Contents {
            bytes,
            digest: digest.into(),
            ..Default::default()
        })))
    }
}

/// Files held in memory: the unit-test double and the web build's staging area.
#[derive(Clone, Default)]
pub struct MemFiles(Arc<Mutex<BTreeMap<PathBuf, FileBytes>>>);

fn clean(path: &Path) -> io::Result<PathBuf> {
    let mut out = PathBuf::new();
    for part in path.components() {
        match part {
            Component::Normal(name) => out.push(name),
            Component::CurDir | Component::RootDir => {}
            Component::ParentDir | Component::Prefix(_) => {
                return Err(io::Error::new(
                    io::ErrorKind::PermissionDenied,
                    "path leaves the granted folder",
                ));
            }
        }
    }
    Ok(out)
}

impl MemFiles {
    fn map(&self) -> std::sync::MutexGuard<'_, BTreeMap<PathBuf, FileBytes>> {
        self.0.lock().unwrap_or_else(|e| e.into_inner())
    }
}

impl Files for MemFiles {
    fn read(&self, path: &Path) -> io::Result<Vec<u8>> {
        Ok(self.snapshot(path)?.as_slice().to_vec())
    }
    fn snapshot(&self, path: &Path) -> io::Result<FileBytes> {
        let path = clean(path)?;
        self.map()
            .get(&path)
            .cloned()
            .ok_or_else(|| io::ErrorKind::NotFound.into())
    }
    fn write(&self, path: &Path, bytes: &[u8]) -> io::Result<()> {
        self.stage(path, bytes.to_vec().into())
    }
    fn stage(&self, path: &Path, bytes: FileBytes) -> io::Result<()> {
        let path = clean(path)?;
        if self.is_dir(&path) {
            return Err(io::Error::other("is a folder"));
        }
        self.map().insert(path, bytes);
        Ok(())
    }
    fn list(&self, dir: &Path) -> io::Result<Vec<String>> {
        let dir = clean(dir)?;
        let map = self.map();
        let mut names: Vec<String> = map
            .keys()
            .filter_map(|k| k.strip_prefix(&dir).ok())
            .filter_map(|rest| rest.components().next())
            .map(|c| c.as_os_str().to_string_lossy().into_owned())
            .collect();
        names.dedup();
        if names.is_empty() && !dir.as_os_str().is_empty() {
            return Err(io::ErrorKind::NotFound.into());
        }
        Ok(names)
    }
    fn len(&self, path: &Path) -> io::Result<u64> {
        let path = clean(path)?;
        self.map()
            .get(&path)
            .map(|b| b.as_slice().len() as u64)
            .ok_or_else(|| io::ErrorKind::NotFound.into())
    }
    fn read_at(&self, path: &Path, offset: u64, max: usize) -> io::Result<Vec<u8>> {
        let path = clean(path)?;
        let map = self.map();
        let bytes = map.get(&path).ok_or(io::ErrorKind::NotFound)?.as_slice();
        let start = usize::try_from(offset)
            .unwrap_or(usize::MAX)
            .min(bytes.len());
        Ok(bytes[start..bytes.len().min(start.saturating_add(max))].to_vec())
    }
    fn is_dir(&self, path: &Path) -> bool {
        let Ok(path) = clean(path) else { return false };
        path.as_os_str().is_empty()
            || self
                .map()
                .keys()
                .any(|k| k.starts_with(&path) && *k != path)
    }
    fn remove(&self, path: &Path) -> io::Result<()> {
        let path = clean(path)?;
        self.map().retain(|k, _| !k.starts_with(&path));
        Ok(())
    }
}

/// A missing value removes the file.
pub type FileChange = (PathBuf, Option<Vec<u8>>);
pub type CommitDone = Box<dyn FnOnce(io::Result<()>) + Send>;

/// Ordinary edits write behind. Build publication requires explicit acknowledgement.
pub trait Store: Send + Sync {
    fn put(&self, path: &Path, bytes: &[u8]);
    fn delete(&self, path: &Path);
    /// Acknowledge only after all writes close, stopping at the first failure.
    fn commit(&self, _changes: &[FileChange], done: CommitDone) {
        done(Err(io::ErrorKind::Unsupported.into()));
    }
}

/// Files that live in memory, with the folders named in `keep` mirrored to a [`Store`] so they
/// survive a reload. Staging folders (the chosen source, a call's scratch) are never stored.
pub struct DurableFiles {
    inner: MemFiles,
    store: Arc<dyn Store>,
    keep: Vec<PathBuf>,
}

impl DurableFiles {
    pub fn new<I, P>(inner: MemFiles, store: Arc<dyn Store>, keep: I) -> Self
    where
        I: IntoIterator<Item = P>,
        P: Into<PathBuf>,
    {
        Self {
            inner,
            store,
            keep: keep.into_iter().map(Into::into).collect(),
        }
    }

    fn kept(&self, path: &Path) -> bool {
        self.keep.iter().any(|k| path.starts_with(k))
    }

    /// Put back what the store held at start-up, without storing it again.
    pub fn restore(&self, path: &Path, bytes: &[u8]) {
        let _ = self.inner.write(path, bytes);
    }
}

impl Files for DurableFiles {
    fn snapshot(&self, path: &Path) -> io::Result<FileBytes> {
        self.inner.snapshot(path)
    }
    fn stage(&self, path: &Path, bytes: FileBytes) -> io::Result<()> {
        if self.kept(path) {
            self.write(path, bytes.as_slice())
        } else {
            self.inner.stage(path, bytes)
        }
    }
    fn commit(&self, changes: Vec<FileChange>, done: CommitDone) {
        if !changes
            .iter()
            .all(|(path, _)| self.kept(path) && clean(path).is_ok())
        {
            return done(Err(io::ErrorKind::InvalidInput.into()));
        }
        let inner = self.inner.clone();
        let changes = Arc::new(changes);
        let mirror = changes.clone();
        self.store.commit(
            &changes,
            Box::new(move |result| {
                // Never expose an uncommitted receipt to the Library in this tab.
                done(result.and_then(|()| {
                    mirror.iter().try_for_each(|(path, bytes)| match bytes {
                        Some(bytes) => inner.write(path, bytes),
                        None => inner.remove(path),
                    })
                }));
            }),
        );
    }
    fn read(&self, path: &Path) -> io::Result<Vec<u8>> {
        self.inner.read(path)
    }
    fn write(&self, path: &Path, bytes: &[u8]) -> io::Result<()> {
        self.inner.write(path, bytes)?;
        if self.kept(path) {
            self.store.put(path, bytes);
        }
        Ok(())
    }
    fn list(&self, dir: &Path) -> io::Result<Vec<String>> {
        self.inner.list(dir)
    }
    fn len(&self, path: &Path) -> io::Result<u64> {
        self.inner.len(path)
    }
    fn read_at(&self, path: &Path, offset: u64, max: usize) -> io::Result<Vec<u8>> {
        self.inner.read_at(path, offset, max)
    }
    fn is_dir(&self, path: &Path) -> bool {
        self.inner.is_dir(path)
    }
    fn remove(&self, path: &Path) -> io::Result<()> {
        self.inner.remove(path)?;
        if self.kept(path) {
            self.store.delete(path);
        }
        Ok(())
    }
}

/// One CLI invocation for a [`Runner`].
pub struct Invocation<'a> {
    pub args: &'a [String],
    pub project: Option<&'a Path>,
    /// Called with each output line while the job runs.
    pub observe: Option<&'a (dyn Fn(&str) + Send + Sync)>,
}

/// What a finished invocation did, as observed.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Outcome {
    Success,
    Failed(Option<i32>),
    SpawnFailed(String),
    Cancelled,
}

#[derive(Clone, Debug)]
pub struct Report {
    pub outcome: Outcome,
    pub stdout: Vec<u8>,
    pub stderr: Vec<u8>,
}

/// Runs the relift CLI: a child process natively, a worker in the browser.
pub trait Runner: Send + Sync {
    /// The trusted CLI's file name, which a job's first argument must match.
    fn program(&self) -> String;
    fn run(&self, job: &Invocation<'_>, cancelled: &dyn Fn() -> bool) -> Report;
}

/// What the user is asked to choose.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PickKind {
    File,
    Folder,
}

enum GitSelection {
    Manifest(PathBuf),
    Checkout {
        files: Arc<dyn Files>,
        folder: PathBuf,
        tree: GitTree,
    },
    #[cfg(not(target_arch = "wasm32"))]
    Prepared(crate::ui::source_view::archive::PreparedProject),
}

/// A single checkout. Dropping the handle discards its result without affecting later picks.
#[derive(Default)]
pub struct GitPick {
    result: Arc<Mutex<Option<Result<GitSelection, String>>>>,
}

impl GitPick {
    pub fn ready(result: Result<PathBuf, String>) -> Self {
        Self {
            result: Arc::new(Mutex::new(Some(result.map(GitSelection::Manifest)))),
        }
    }

    /// Returns the selected manifest or error once, and None while waiting.
    pub fn poll(&mut self) -> Result<Option<PathBuf>, String> {
        let selected = self
            .result
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .take()
            .transpose()?;
        match selected {
            None => Ok(None),
            Some(GitSelection::Manifest(path)) => Ok(Some(path)),
            Some(GitSelection::Checkout {
                files,
                folder,
                tree,
            }) => StagedPicker::stage_git(files.as_ref(), &folder, tree).map(Some),
            #[cfg(not(target_arch = "wasm32"))]
            Some(GitSelection::Prepared(project)) => project
                .publish()
                .map(|path| Some(path.join("relift.toml")))
                .map_err(|error| error.to_string()),
        }
    }

    #[cfg(not(target_arch = "wasm32"))]
    fn native_worker(
        &self,
        library: PathBuf,
        download: impl FnOnce() -> io::Result<crate::project_git::Snapshot>,
    ) -> impl FnOnce() {
        let result = Arc::downgrade(&self.result);
        move || {
            if result.strong_count() == 0 {
                return;
            }
            let files = download();
            if result.strong_count() == 0 {
                return;
            }
            // Never rename from the worker: the pick may disappear during staging.
            let prepared = files
                .and_then(|files| crate::ui::source_view::archive::prepare(&library, files))
                .map(GitSelection::Prepared)
                .map_err(|error| error.to_string());
            if let Some(slot) = result.upgrade() {
                *slot.lock().unwrap_or_else(|e| e.into_inner()) = Some(prepared);
            }
        }
    }
}

/// Asks the user for a source. Where the system has a picker of its own (the
/// browser), `start` opens it and `take` hands over the chosen path, already
/// readable through the matching [`Files`]; elsewhere nothing is ever taken.
pub trait Picker: Send + Sync {
    /// Forget a pending dialog selection. To discard a Git result, drop its `GitPick`.
    fn cancel(&self) {}
    fn pick_git(&self, _url: String, _library: Option<PathBuf>) -> GitPick {
        GitPick::ready(Err("Git import is unavailable.".into()))
    }
    fn start(&self, kind: PickKind);
    fn take(&self) -> Option<PathBuf>;
    /// Only a source selection can open an archive. Working files and originals stay opaque.
    fn take_source(&self) -> Result<Option<PathBuf>, String> {
        Ok(self.take())
    }
}

/// A single file name or folder-relative paths including the selected folder.
pub type DeliverFiles = Box<dyn FnOnce(Vec<(String, Vec<u8>)>) + Send>;
pub type PickCurrent = Arc<dyn Fn() -> bool + Send + Sync>;
pub type GitTree = Vec<(String, Vec<u8>)>;
pub type DeliverGit = Box<dyn FnOnce(Result<GitTree, String>) + Send>;

pub trait Chooser: Send + Sync {
    fn open(&self, kind: PickKind, deliver: DeliverFiles);
    /// Asynchronous readers can stop before delivering a superseded selection.
    fn open_while(&self, kind: PickKind, _current: PickCurrent, deliver: DeliverFiles) {
        self.open(kind, deliver);
    }
    fn git(&self, _url: String, deliver: DeliverGit) {
        deliver(Err("Git import is unavailable.".into()));
    }
}

#[derive(Default)]
struct DialogChoice {
    generation: u64,
    path: Option<PathBuf>,
}

/// A [`Picker`] over a [`Chooser`]: the chosen bytes are staged into `Files`
/// under one folder, so everything after the dialog reads them like any file.
pub struct StagedPicker {
    chooser: Box<dyn Chooser>,
    files: Arc<dyn Files>,
    folder: PathBuf,
    chosen: Arc<Mutex<DialogChoice>>,
    git_source: Mutex<Option<PathBuf>>,
}

impl StagedPicker {
    pub fn new(
        chooser: Box<dyn Chooser>,
        files: Arc<dyn Files>,
        folder: impl Into<PathBuf>,
    ) -> Self {
        Self {
            chooser,
            files,
            folder: folder.into(),
            chosen: Arc::default(),
            git_source: Mutex::default(),
        }
    }

    #[cfg(any(test, target_arch = "wasm32"))]
    fn queue_git(&self, tree: Vec<(String, Vec<u8>)>) -> Result<(), String> {
        let mut pending = self.git_source.lock().unwrap_or_else(|e| e.into_inner());
        if pending.is_some() {
            return Err("A Git project is already waiting for selection.".into());
        }
        *pending = Some(Self::stage_git(self.files.as_ref(), &self.folder, tree)?);
        Ok(())
    }

    fn stage_git(files: &dyn Files, folder: &Path, tree: GitTree) -> Result<PathBuf, String> {
        let names = tree.iter().map(|(name, _)| name.as_str());
        crate::project_zip::validate_paths(names.clone())?;
        if !names
            .filter(|name| name.rsplit('/').next() == Some("relift.toml"))
            .eq(["relift.toml"])
        {
            return Err("Expected one root relift.toml in the Git project.".into());
        }
        Self::stage_project(files, folder, tree)
    }

    fn stage_project(
        files: &dyn Files,
        folder: &Path,
        tree: impl IntoIterator<Item = (String, Vec<u8>)>,
    ) -> Result<PathBuf, String> {
        let entries = tree
            .into_iter()
            .map(|(name, bytes)| (format!("project/{name}"), bytes.into()))
            .collect();
        let root = stage_selection(files, folder, PickKind::Folder, entries)
            .ok_or("Could not stage the project.")?;
        Ok(root.join("relift.toml"))
    }
}

fn fresh_project(files: &dyn Files, folder: &Path) -> PathBuf {
    use std::sync::atomic::{AtomicUsize, Ordering};
    static NEXT: AtomicUsize = AtomicUsize::new(1);
    loop {
        let path = folder.join(format!("project-{}", NEXT.fetch_add(1, Ordering::Relaxed)));
        if !files.exists(&path) {
            return path;
        }
    }
}

#[cfg(not(target_arch = "wasm32"))]
fn schedule_pick(task: impl std::future::Future<Output = ()> + 'static) {
    pollster::block_on(task);
}
#[cfg(not(target_arch = "wasm32"))]
async fn pause_pick() {}
#[cfg(target_arch = "wasm32")]
use wasm_bindgen_futures::spawn_local as schedule_pick;
#[cfg(target_arch = "wasm32")]
use web::pause_pick;

fn stage_selection(
    files: &dyn Files,
    folder: &Path,
    kind: PickKind,
    entries: Vec<(String, FileBytes)>,
) -> Option<PathBuf> {
    let valid = |part: &str| !matches!(part, "" | "." | "..") && !part.contains(['\\', ':', '\0']);
    if kind == PickKind::File {
        let [(name, bytes)] = entries.as_slice() else {
            return None;
        };
        let leaf = name.rsplit(['/', '\\']).next()?;
        if !valid(leaf) {
            return None;
        }
        // Keep raw inputs beside their sidecars, but never replace an earlier pick.
        let path = if leaf == "relift.toml" || files.exists(&folder.join(leaf)) {
            fresh_project(files, folder).join(leaf)
        } else {
            folder.join(leaf)
        };
        files.stage(&path, bytes.clone()).ok()?;
        return Some(path);
    }

    // Check the browser's slash-separated names before Path can normalize them.
    // Strip exactly one common folder and never merge with an earlier choice.
    let root = entries.first()?.0.split_once('/')?.0;
    let mut paths = std::collections::BTreeSet::new();
    for (name, _) in &entries {
        let (parent, relative) = name.split_once('/')?;
        if parent != root || !name.split('/').all(valid) || !paths.insert(Path::new(relative)) {
            return None;
        }
    }
    if paths
        .iter()
        .any(|p| p.ancestors().skip(1).any(|dir| paths.contains(dir)))
    {
        return None;
    }
    let project = fresh_project(files, folder);
    let prefix = root.len() + 1;
    for (name, bytes) in entries {
        if files.stage(&project.join(&name[prefix..]), bytes).is_err() {
            let _ = files.remove(&project);
            return None;
        }
    }
    Some(project)
}

#[test]
fn independent_picks_keep_both_files_with_the_same_leaf() {
    let files = MemFiles::default();
    let pick = |byte| {
        stage_selection(
            &files,
            Path::new("input"),
            PickKind::File,
            vec![("cart.gb".into(), vec![byte].into())],
        )
        .unwrap()
    };
    let first = pick(1);
    let second = pick(2);
    assert_ne!(first, second);
    assert_eq!(first, Path::new("input/cart.gb"));
    assert_eq!(second.file_name(), first.file_name());
    assert_eq!(files.read(&first).unwrap(), [1]);
    assert_eq!(files.read(&second).unwrap(), [2]);
}

impl Picker for StagedPicker {
    fn cancel(&self) {
        let mut chosen = self.chosen.lock().unwrap_or_else(|e| e.into_inner());
        chosen.generation = chosen.generation.wrapping_add(1);
        chosen.path = None;
        self.git_source
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .take();
    }

    fn pick_git(&self, url: String, _library: Option<PathBuf>) -> GitPick {
        self.cancel();
        let pick = GitPick::default();
        let result = Arc::downgrade(&pick.result);
        let (files, folder) = (self.files.clone(), self.folder.clone());
        self.chooser.git(
            url,
            Box::new(move |tree| {
                if let Some(slot) = result.upgrade() {
                    // Keep the checkout private until poll accepts it.
                    *slot.lock().unwrap_or_else(|e| e.into_inner()) =
                        Some(tree.map(|tree| GitSelection::Checkout {
                            files,
                            folder,
                            tree,
                        }));
                }
            }),
        );
        pick
    }

    fn start(&self, kind: PickKind) {
        self.cancel();
        let (files, folder, chosen) =
            (self.files.clone(), self.folder.clone(), self.chosen.clone());
        let generation = chosen.lock().unwrap_or_else(|e| e.into_inner()).generation;
        let current = {
            let chosen = chosen.clone();
            move || chosen.lock().unwrap_or_else(|e| e.into_inner()).generation == generation
        };
        self.chooser.open_while(
            kind,
            Arc::new(current.clone()),
            Box::new(move |entries| {
                // The web task can also become stale between scheduling and its first poll.
                if !current() {
                    return;
                }
                schedule_pick(async move {
                    let mut ready = Vec::with_capacity(entries.len());
                    for (name, bytes) in entries {
                        let bytes = if kind == PickKind::File {
                            let Some(input) = FileBytes::ingest(bytes, pause_pick, &current).await
                            else {
                                return;
                            };
                            input
                        } else {
                            bytes.into()
                        };
                        ready.push((name, bytes));
                    }
                    let mut chosen = chosen.lock().unwrap_or_else(|e| e.into_inner());
                    if generation == chosen.generation {
                        chosen.path = stage_selection(files.as_ref(), &folder, kind, ready);
                    }
                });
            }),
        );
    }
    fn take(&self) -> Option<PathBuf> {
        self.chosen
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .path
            .take()
    }

    fn take_source(&self) -> Result<Option<PathBuf>, String> {
        if let Some(path) = self
            .git_source
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .take()
        {
            return Ok(Some(path));
        }
        let Some(path) = self.take() else {
            return Ok(None);
        };
        if !path
            .extension()
            .is_some_and(|ext| ext.eq_ignore_ascii_case("zip"))
            || self.files.is_dir(&path)
        {
            return Ok(Some(path));
        }
        let files = self.files.as_ref();
        let bytes = files.read(&path).map_err(|e| e.to_string())?;
        files.remove(&path).map_err(|e| e.to_string())?;
        let tree = crate::project_zip::unpack(&bytes)?;
        Self::stage_project(files, &self.folder, tree).map(Some)
    }
}

/// No picker of its own: the launcher's path entry is the way in.
pub struct NoPicker;

impl Picker for NoPicker {
    #[cfg(not(target_arch = "wasm32"))]
    fn pick_git(&self, url: String, library: Option<PathBuf>) -> GitPick {
        let Some(library) = library else {
            return GitPick::ready(Err("Choose a project folder in Settings.".into()));
        };
        let pick = GitPick::default();
        let worker = std::thread::Builder::new().name("git-import".into()).spawn(
            pick.native_worker(library, move || {
                crate::project_git::download(&url).map(|(_, files)| files)
            }),
        );
        match worker {
            Ok(_) => pick,
            Err(error) => GitPick::ready(Err(error.to_string())),
        }
    }

    fn start(&self, _: PickKind) {}
    fn take(&self) -> Option<PathBuf> {
        None
    }
}

/// The platform services a view reaches for, chosen once at the composition root.
#[derive(Clone)]
pub struct Services {
    pub files: Arc<dyn Files>,
    pub picker: Arc<dyn Picker>,
    /// The CLI to ask, given the program the launcher was told to use: a child
    /// process of that program natively, the Worker's relift.wasm in the browser.
    pub cli: CliFor,
    /// Builds a program where no process can run; `None` natively.
    pub builder: Option<Arc<dyn Builder>>,
    pub saver: Arc<dyn Saver>,
    pub display: Arc<dyn Display>,
    /// The program's sound: started when the user chooses Run.
    pub audio: Arc<dyn Audio>,
    pub site: Arc<dyn Site>,
    /// Runs built programs; `None` where the platform installs and launches them itself.
    pub player: Option<Arc<dyn Player>>,
}

/// See [`Services::cli`].
pub type CliFor = Arc<dyn Fn(&Path) -> Arc<dyn Cli> + Send + Sync>;

impl Default for Services {
    fn default() -> Self {
        Self {
            files: Arc::new(Disk::ambient()),
            picker: Arc::new(NoPicker),
            cli: Arc::new(|program| Arc::new(ChildCli::new(program))),
            builder: None,
            saver: Arc::new(NoSaver),
            display: Arc::new(NoDisplay),
            audio: Arc::new(NoAudio),
            site: Arc::new(NoSite),
            player: None,
        }
    }
}

/// The services of the running platform: the real disk and no dialog natively;
/// in the browser, staged memory files filled from the browser's file dialog.
#[cfg(not(target_arch = "wasm32"))]
pub fn services() -> Services {
    Services::default()
}

#[cfg(target_arch = "wasm32")]
pub fn services() -> Services {
    let files = Arc::new(DurableFiles::new(
        MemFiles::default(),
        Arc::new(OpfsStore),
        ["library"],
    ));
    for (path, bytes) in stored() {
        files.restore(Path::new(&path), &bytes);
    }
    let staged: Arc<dyn Cli> = Arc::new(StagedCli::new(Arc::new(WorkerExec), files.clone()));
    let picker = Arc::new(StagedPicker::new(
        Box::new(FileDialog),
        files.clone(),
        "input",
    ));
    web::git::register(&picker);
    Services {
        picker,
        files,
        cli: Arc::new(move |_| staged.clone()),
        builder: Some(Arc::new(WorkerBuilder)),
        saver: Arc::new(DownloadSaver),
        display: Arc::new(BrowserDisplay),
        audio: Arc::new(BrowserAudio::default()),
        site: Arc::new(BrowserSite),
        player: Some(Arc::new(WorkerPlayer)),
    }
}

/// One short CLI invocation whose answer the UI waits for.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CliCall {
    pub args: Vec<String>,
    pub cwd: Option<PathBuf>,
}

/// What a finished [`CliCall`] did.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct CliOutput {
    /// The exit status; `None` when it never started or died on a signal.
    pub code: Option<i32>,
    pub stdout: Vec<u8>,
    pub stderr: Vec<u8>,
    pub spawn_error: Option<String>,
}

/// A started call. `poll` returns the output once, on the frame it is ready.
pub trait Pending: Send {
    fn poll(&mut self) -> Option<CliOutput>;
}

/// Asks the relift CLI a question without stalling the frame loop: a child
/// process natively, a Worker in the browser.
pub trait Cli: Send + Sync {
    fn start(&self, call: CliCall) -> Box<dyn Pending>;
}

/// Guest alone cannot distinguish an executable from a library for the same OS.
#[derive(Clone, Copy, Debug, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum BuildKind {
    Game,
    Library,
}

/// One build from a source the launcher holds.
pub struct BuildCall {
    pub input: BuildInput,
    pub kind: BuildKind,
    pub guest: Option<String>,
    /// Verified original inputs by slot, named relative to the worker's project.
    pub originals: BTreeMap<String, String>,
    pub jobs: u32,
}

/// An import and an existing project are mutually exclusive worker inputs.
#[derive(Debug, PartialEq, Eq)]
pub enum BuildInput {
    Raw {
        name: String,
        bytes: FileBytes,
        manual: bool,
    },
    /// Files named relative to the reviewed project, including relift.toml.
    Project(Vec<(String, Vec<u8>)>),
}

impl BuildInput {
    pub(crate) fn project(files: &dyn Files, dir: &Path) -> io::Result<Self> {
        let root = clean(dir)?;
        // The single-file picker flattens unrelated selections into input/.
        // Shared roots never confer permission to read the manifest's siblings.
        if root.as_os_str().is_empty() || root == Path::new("input") || root == Path::new("library")
        {
            let manifest = files.read(&root.join("relift.toml"))?;
            return Ok(Self::Project(vec![("relift.toml".into(), manifest)]));
        }
        let entries = Self::tree(files, &root)?;
        if !entries.iter().any(|(path, _)| path == "relift.toml") {
            return Err(io::Error::other("Missing project manifest: relift.toml."));
        }
        Ok(Self::Project(entries))
    }

    fn tree(files: &dyn Files, root: &Path) -> io::Result<Vec<(String, Vec<u8>)>> {
        let mut pending = vec![String::new()];
        let mut entries = Vec::new();
        while let Some(prefix) = pending.pop() {
            for name in files.list(&root.join(&prefix))? {
                if matches!(name.as_str(), "" | "." | "..") || name.contains(['/', '\\', '\0', ':'])
                {
                    return Err(io::Error::other("Invalid project file name."));
                }
                let relative = format!("{prefix}{name}");
                let path = root.join(&relative);
                if files.is_dir(&path) {
                    pending.push(format!("{relative}/"));
                } else {
                    entries.push((relative, files.read(&path)?));
                }
            }
        }
        entries.sort_by(|a, b| a.0.cmp(&b.0));
        Ok(entries)
    }

    /// Only an explicit pick may add bytes outside the reviewed project.
    pub(crate) fn stage_originals(
        &mut self,
        files: &dyn Files,
        project: &Path,
        resolved: &BTreeMap<String, PathBuf>,
        picked: &BTreeMap<String, PathBuf>,
    ) -> Result<BTreeMap<String, String>, String> {
        let Self::Project(entries) = self else {
            return Err("Originals require an existing project.".into());
        };
        let occupied: std::collections::BTreeSet<_> = entries
            .iter()
            .filter_map(|(name, _)| name.split('/').next())
            .collect();
        let mut suffix = 0;
        let prefix = loop {
            let name = format!(".relift-originals-{suffix}");
            if !occupied.contains(name.as_str()) {
                break name;
            }
            suffix += 1;
        };
        let mut names = BTreeMap::new();
        let mut staged = Vec::new();
        for (index, (slot, path)) in resolved.iter().enumerate() {
            if let Ok(relative) = path.strip_prefix(project) {
                if !relative.as_os_str().is_empty()
                    && entries
                        .iter()
                        .any(|(name, _)| Path::new(name).starts_with(relative))
                {
                    let name = relative
                        .components()
                        .map(|c| c.as_os_str().to_string_lossy())
                        .collect::<Vec<_>>()
                        .join("/");
                    names.insert(slot.clone(), name);
                    continue;
                }
            }
            if picked.get(slot) != Some(path) {
                return Err(format!("Select the original input for {slot}."));
            }
            let path = clean(path).map_err(|e| e.to_string())?;
            let leaf = path
                .file_name()
                .and_then(|s| s.to_str())
                .filter(|s| !s.contains(['\\', ':', '\0']))
                .ok_or("Invalid original file name.")?;
            if path == Path::new("input") || path == Path::new("library") {
                return Err("Select a specific original file or folder.".into());
            }
            let name = format!("{prefix}/{index}/{leaf}");
            if files.is_dir(&path) {
                let tree = Self::tree(files, &path).map_err(|e| e.to_string())?;
                if tree.is_empty() {
                    return Err(format!("Empty original folder for {slot}."));
                }
                staged.extend(
                    tree.into_iter()
                        .map(|(child, bytes)| (format!("{name}/{child}"), bytes)),
                );
            } else {
                staged.push((name.clone(), files.read(&path).map_err(|e| e.to_string())?));
            }
            names.insert(slot.clone(), name);
        }
        entries.extend(staged);
        Ok(names)
    }
}

/// What a running build reports between frames.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum BuildEvent {
    Log(String),
    Done {
        compiler_sha256: String,
        program: Vec<u8>,
        notices: Option<Vec<u8>>,
    },
    Failed(String),
    OutOfMemory(String),
    Cancelled,
}

/// A started build; `poll` returns what happened since the last call.
pub trait PendingBuild: Send {
    fn poll(&mut self) -> Vec<BuildEvent>;
    /// Hold (or release) the build at its next step boundary; the step under way finishes.
    fn pause(&mut self, on: bool);
    /// Whether the worker has reached a gate and acknowledged the hold.
    fn held(&self) -> bool {
        false
    }
    /// Stop the build at its next step boundary.
    fn cancel(&mut self);
}

/// Builds a program where no compiler can be started as a process: the page's
/// build Worker. Natively the CLI runs as a child process and this is unused.
pub trait Builder: Send + Sync {
    /// Installed compiler digest, if known. Never block the calling frame.
    fn compiler_identity(&self) -> Option<String> {
        None
    }
    fn start(&self, call: BuildCall) -> Box<dyn PendingBuild>;
}

/// One RGB frame of a running program.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Frame {
    pub width: usize,
    pub height: usize,
    pub rgb: Vec<u8>,
}

#[cfg(any(test, target_arch = "wasm32"))]
fn browser_frame_size(width: f64, height: f64, rgb_len: usize) -> Option<(usize, usize)> {
    let dimension = |value: f64| {
        let size = value as usize;
        (size > 0 && size as f64 == value).then_some(size)
    };
    let (width, height) = (dimension(width)?, dimension(height)?);
    let pixels = width.checked_mul(height)?;
    (pixels <= isize::MAX as usize / 4 && pixels.checked_mul(3)? == rgb_len)
        .then_some((width, height))
}

#[cfg(test)]
#[test]
fn browser_frame_size_rejects_bad_dimensions_and_mismatched_rgb_length() {
    assert_eq!(browser_frame_size(2., 3., 18), Some((2, 3)));
    for (w, h, n) in [
        (2., 3., 17),
        (2., 3., 19),
        (0., 3., 0),
        (-1., 3., 0),
        (1.5, 3., 9),
        (f64::NAN, 3., 0),
        (2., f64::INFINITY, 0),
        (4_294_967_296., 4_294_967_296., 0),
    ] {
        assert_eq!(browser_frame_size(w, h, n), None, "{w}×{h}, {n} bytes");
    }
}

/// A change to the picture a running program draws over its own: premultiplied RGBA8 of the changed
/// rectangle `x, y, w, h` inside a `width` x `height` area (`width == 0`: the overlay went away).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct OverlayUpdate {
    pub width: u32,
    pub height: u32,
    pub x: u32,
    pub y: u32,
    pub w: u32,
    pub h: u32,
    pub rgba: Vec<u8>,
}

/// A running program: newest frames out, the pad mask in.
pub trait Playing: Send {
    fn frame(&mut self) -> Option<Frame>;
    fn start_error(&self) -> Option<String> {
        None
    }
    fn keys(&mut self, mask: u32);
    fn stop(&mut self);
    /// The area (points) and scale the program draws and takes touches in; said whenever it changes.
    fn view(&mut self, _area: egui::Rect, _pixels_per_point: f32) {}
    /// The next change of the program's overlay (its menu, its on-screen controller).
    fn overlay(&mut self) -> Option<OverlayUpdate> {
        None
    }
    /// Where the program wants its picture inside the area: x, y, width, height in physical pixels.
    fn picture(&self) -> Option<[f32; 4]> {
        None
    }
}

/// Runs a built program where the platform can (the page's run Worker).
pub trait Player: Send + Sync {
    /// `files` are the working files the user chose, mounted read only for this run.
    fn start(&self, program: Vec<u8>, files: Vec<(String, Vec<u8>)>) -> Box<dyn Playing>;
    /// The controller held now, none where the platform reads none.
    fn pad(&self) -> crate::ui::padmap::PadState {
        Default::default()
    }
}

/// Saving is not offered: the platform has no save dialog of its own.
pub struct NoSaver;

impl Saver for NoSaver {
    fn save(&self, _: &str, _: &[u8]) -> io::Result<()> {
        Err(io::Error::other("Saving a copy is not available here."))
    }
}

pub type GameDataDone = Box<dyn FnOnce(io::Result<Vec<(String, Vec<u8>)>>) + Send>;

/// What the site can ask of its host: keep its data, drop its disposable cache.
pub trait Site: Send + Sync {
    fn persist(&self);
    fn clear_cache(&self);
    fn game_data(&self, _program: Vec<u8>, done: GameDataDone) {
        done(Ok(Vec::new()));
    }
}

/// Nothing to ask: a desktop app's data is simply files.
pub struct NoSite;

impl Site for NoSite {
    fn persist(&self) {}
    fn clear_cache(&self) {}
}

/// The window the program is shown in: where the platform can fill the screen with it.
pub trait Display: present::Presenter + Send + Sync {
    /// Whether a program is running (a platform may need to see input events itself while it is).
    fn playing(&self, on: bool);
    /// Whether the window already fills the screen (the page asked, or the browser did on F11).
    fn window_fullscreen(&self) -> bool;
    fn toggle_fullscreen(&self);
    /// Rectangles (points, in the app's canvas) where a tap should enter fullscreen. A browser
    /// only grants it inside the tap itself, so the page must see which taps those are.
    fn fullscreen_targets(&self, _rects: &[egui::Rect]) {}
}

/// No fullscreen of its own to offer.
pub struct NoDisplay;

impl present::Presenter for NoDisplay {
    fn gpu_path(&self) -> present::GpuPath {
        present::chosen()
    }
}

impl Display for NoDisplay {
    fn playing(&self, _: bool) {}
    fn window_fullscreen(&self) -> bool {
        false
    }
    fn toggle_fullscreen(&self) {}
}

/// A program's sound output. Starting is the user's Run choice (a browser lets sound begin only
/// after one); volume and mute persist across runs.
pub trait Audio: Send + Sync {
    fn start(&self);
    fn started(&self) -> bool;
    /// Linear gain, clamped to 0..=1.
    fn set_volume(&self, volume: f32);
    fn volume(&self) -> f32;
    fn set_muted(&self, muted: bool);
    fn muted(&self) -> bool;
}

/// No sound to offer.
pub struct NoAudio;

impl Audio for NoAudio {
    fn start(&self) {}
    fn started(&self) -> bool {
        false
    }
    fn set_volume(&self, _: f32) {}
    fn volume(&self) -> f32 {
        1.0
    }
    fn set_muted(&self, _: bool) {}
    fn muted(&self) -> bool {
        false
    }
}

/// The settings of one sound output, kept as plain atomics: what [`Audio`] reports back.
pub struct AudioState {
    started: std::sync::atomic::AtomicBool,
    muted: std::sync::atomic::AtomicBool,
    volume: std::sync::atomic::AtomicU32,
}

impl Default for AudioState {
    fn default() -> Self {
        Self {
            started: false.into(),
            muted: false.into(),
            volume: 1.0f32.to_bits().into(),
        }
    }
}

impl Audio for AudioState {
    fn start(&self) {
        self.started
            .store(true, std::sync::atomic::Ordering::SeqCst);
    }
    fn started(&self) -> bool {
        self.started.load(std::sync::atomic::Ordering::SeqCst)
    }
    fn set_volume(&self, volume: f32) {
        let volume = if volume.is_nan() {
            0.0
        } else {
            volume.clamp(0.0, 1.0)
        };
        self.volume
            .store(volume.to_bits(), std::sync::atomic::Ordering::SeqCst);
    }
    fn volume(&self) -> f32 {
        f32::from_bits(self.volume.load(std::sync::atomic::Ordering::SeqCst))
    }
    fn set_muted(&self, muted: bool) {
        self.muted.store(muted, std::sync::atomic::Ordering::SeqCst);
    }
    fn muted(&self) -> bool {
        self.muted.load(std::sync::atomic::Ordering::SeqCst)
    }
}

/// Hand a finished file to the user: a save dialog, a browser download.
pub trait Saver: Send + Sync {
    fn save(&self, name: &str, bytes: &[u8]) -> io::Result<()>;
}

/// Small persistent text settings.
pub trait Storage: Send + Sync {
    fn get(&self, key: &str) -> Option<String>;
    fn set(&self, key: &str, value: &str) -> io::Result<()>;
}

/// Settings kept as one file per key in a [`Files`] folder.
pub struct FileStorage<F: Files> {
    files: F,
    dir: PathBuf,
}

impl<F: Files> FileStorage<F> {
    pub fn new(files: F, dir: impl Into<PathBuf>) -> Self {
        Self {
            files,
            dir: dir.into(),
        }
    }
    fn path(&self, key: &str) -> io::Result<PathBuf> {
        if key.is_empty() || key.contains(['/', '\\']) || key.starts_with('.') {
            return Err(io::Error::new(io::ErrorKind::InvalidInput, "bad key"));
        }
        Ok(self.dir.join(key))
    }
}

impl<F: Files> Storage for FileStorage<F> {
    fn get(&self, key: &str) -> Option<String> {
        let bytes = self.files.read(&self.path(key).ok()?).ok()?;
        String::from_utf8(bytes).ok()
    }
    fn set(&self, key: &str, value: &str) -> io::Result<()> {
        self.files.write(&self.path(key)?, value.as_bytes())
    }
}

#[cfg(test)]
mod tests;

#[cfg(test)]
mod original_staging {
    use super::*;

    #[test]
    fn stages_only_picked_external_inputs_without_replacing_sidecars() {
        let files = MemFiles::default();
        for (path, bytes) in [
            ("p/relift.toml", "manifest"),
            ("p/.relift-originals-0/0/cart.bin", "sidecar"),
            ("p/local", "existing"),
            ("a/cart.bin", "one"),
            ("b/cart.bin", "two"),
            ("b/tree/sub/file", "three"),
            ("a/private", "not picked"),
        ] {
            files.write(Path::new(path), bytes.as_bytes()).unwrap();
        }
        let project = Path::new("p");
        let mut input = BuildInput::project(&files, project).unwrap();
        let picked = BTreeMap::from([
            ("first".into(), PathBuf::from("a/cart.bin")),
            ("second".into(), PathBuf::from("b/cart.bin")),
            ("tree".into(), PathBuf::from("b/tree")),
        ]);
        assert!(input
            .stage_originals(&files, project, &picked, &BTreeMap::new())
            .is_err());
        let mut resolved = picked.clone();
        resolved.insert("local".into(), project.join("local"));
        let names = input
            .stage_originals(&files, project, &resolved, &picked)
            .unwrap();
        let BuildInput::Project(entries) = input else {
            panic!()
        };
        assert_eq!(entries.len(), 6);
        let entries: BTreeMap<_, _> = entries.into_iter().collect();
        assert_eq!(entries[".relift-originals-0/0/cart.bin"], b"sidecar");
        assert_eq!(names["local"], "local");
        assert_eq!(entries[&names["first"]], b"one");
        assert_eq!(entries[&names["second"]], b"two");
        assert_eq!(entries[&format!("{}/sub/file", names["tree"])], b"three");
    }
}
