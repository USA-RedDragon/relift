//! Real backend behind the UI interface: a library scanned from explicit paths and a build
//! queue run by a worker thread through one explicit trusted CLI. No fake data.
use std::collections::{BTreeMap, BTreeSet};
use std::fs::File;
use std::io::{self, Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};
use std::sync::atomic::AtomicBool;
use std::sync::{Arc, Mutex, OnceLock};

use base64::{engine::general_purpose::STANDARD, Engine};
use egui::ColorImage;

use crate::jobs::{BuildQueue, JobId, JobState};
use crate::library::{Entry, LibrarySource};
use crate::queue::{QueueEvent, QueueSink};
use crate::scan::{self, Library};
use crate::worker::CliAdapter;

/// Builds that may run at the same time; the rest wait in the queue.
const CONCURRENT_BUILDS: usize = 2;

mod packages;

pub struct Backend {
    packages: packages::Packages,
    pub extra_libraries: Option<PathBuf>,
    paths: Vec<PathBuf>,
    external_index: Option<PathBuf>,
    catalog: Arc<Catalog>,
    queue: Arc<Mutex<BuildQueue>>,
    explicit_cli: bool,
    cli: Option<PathBuf>,
    component_root: Option<PathBuf>,
    rust_libraries: Vec<crate::components::Component>,
    cancel: Arc<AtomicBool>,
    running: BTreeMap<String, std::process::Child>,
    /// Where builds run when no process can be started (the page's Worker), and where they land.
    web: Option<(
        Arc<dyn crate::platform::Builder>,
        Arc<dyn crate::platform::Files>,
    )>,
    web_waiting: BTreeMap<JobId, (crate::platform::BuildCall, crate::web_library::Pending)>,
    building: Vec<(
        crate::JobId,
        Box<dyn crate::platform::PendingBuild>,
        crate::web_library::Pending,
    )>,
    saving: Vec<(crate::JobId, std::sync::mpsc::Receiver<io::Result<PathBuf>>)>,
    stored_launch: Option<String>,
    /// Every request the UI raised, for inspection and tests.
    pub events: Vec<QueueEvent>,
}

/// A detached snapshot of a browser build's bundled mods and player choices.
pub struct BrowserMods {
    pub(crate) saved: crate::web_library::SavedMods,
    pub(crate) values: crate::options::Values,
}

impl BrowserMods {
    pub(crate) fn open(files: &dyn crate::platform::Files, id: &str) -> io::Result<Option<Self>> {
        use crate::platform::{Files, MemFiles};
        let Some(saved) = crate::web_library::saved_mods(files, id)? else {
            return Ok(None);
        };
        if saved.catalog.is_empty() {
            return Ok(None);
        }
        let snapshot = Arc::new(MemFiles::default());
        let root = std::path::Path::new("library").join(id);
        if let Some(bytes) = &saved.options {
            snapshot.write(&root.join(".relift-mods/options.json"), bytes)?;
        }
        let values = crate::options::Values::open_in(snapshot, &root)?;
        Ok(Some(BrowserMods { saved, values }))
    }

    /// Visible keys, labels and effective selections in inventory order.
    pub fn rows(&self) -> impl Iterator<Item = (&str, &str, bool)> {
        self.saved.catalog.iter().map(|item| {
            (
                item.key.as_str(),
                item.label.as_str(),
                self.values.is_on(item),
            )
        })
    }
}

#[cfg(windows)]
fn cli_candidate(path: PathBuf) -> PathBuf {
    use std::ffi::OsString;
    if path.extension().is_some() {
        path
    } else {
        let mut name: OsString = path.into_os_string();
        name.push(".exe");
        name.into()
    }
}

#[cfg(not(any(windows, target_arch = "wasm32")))]
fn cli_candidate(path: PathBuf) -> PathBuf {
    path
}

#[cfg(unix)]
fn is_cli_file(metadata: &std::fs::Metadata) -> bool {
    use std::os::unix::fs::PermissionsExt;
    metadata.is_file() && metadata.permissions().mode() & 0o111 != 0
}

#[cfg(not(any(unix, target_arch = "wasm32")))]
fn is_cli_file(metadata: &std::fs::Metadata) -> bool {
    metadata.is_file()
}

#[cfg(target_arch = "wasm32")]
fn resolve_cli(_: &Path) -> Option<PathBuf> {
    crate::platform::profile::CURRENT.cli.map(Into::into)
}

#[cfg(not(target_arch = "wasm32"))]
fn resolve_cli(path: &Path) -> Option<PathBuf> {
    let candidate = |path| {
        let path = std::path::absolute(cli_candidate(path)).ok()?;
        path.metadata().ok().filter(is_cli_file).map(|_| path)
    };
    if !matches!(
        path.components().next(),
        Some(std::path::Component::Normal(_))
    ) || path.components().count() != 1
    {
        return candidate(path.to_owned());
    }
    std::env::split_paths(&std::env::var_os("PATH")?).find_map(|dir| candidate(dir.join(path)))
}

impl Backend {
    /// Compare the selected browser build with a known compiler, without updating it.
    /// Native entries and receipts without a known compiler return `None`.
    pub fn browser_compiler_changed(&self, id: &str, digest: &str) -> io::Result<Option<bool>> {
        let Some((_, files)) = &self.web else {
            return Ok(None);
        };
        if !crate::web_library::valid_compiler_sha256(digest) {
            return Err(io::ErrorKind::InvalidInput.into());
        }
        Ok(crate::web_library::compiler_sha256(files.as_ref(), id)?.map(|saved| saved != digest))
    }

    /// Read the published inventory without consulting a native project or the picker.
    /// Unsupported builds return `None`; receipt and storage errors propagate.
    pub fn browser_mods(&self, id: &str) -> io::Result<Option<BrowserMods>> {
        let Some((_, files)) = &self.web else {
            return Ok(None);
        };
        BrowserMods::open(files.as_ref(), id)
    }

    /// Replace a browser build's bundled switch overrides with a JSON object of booleans.
    /// Pass all explicit switches, including hidden ones, not the entire settings file.
    /// Validation errors are immediate. Only the store's acknowledgement makes the
    /// returned executable path current.
    pub fn save_browser_mods(
        &self,
        id: &str,
        options: &[u8],
    ) -> io::Result<std::sync::mpsc::Receiver<io::Result<PathBuf>>> {
        let Some((_, files)) = &self.web else {
            return Err(io::ErrorKind::Unsupported.into());
        };
        crate::web_library::save_mods(files.as_ref(), id, options)
    }

    /// Open the launcher's library, honoring command-line paths before the platform profile.
    pub fn startup(
        mut paths: Vec<PathBuf>,
        cli: Option<PathBuf>,
        profile: Option<&str>,
        default_root: Option<PathBuf>,
    ) -> Self {
        if paths.is_empty() {
            paths.extend(profile.map(PathBuf::from));
        }
        let Some(root) = default_root.filter(|_| paths.is_empty()) else {
            return Self::new(paths, cli);
        };
        let index = root.with_file_name("library-outputs.json");
        paths.push(root);
        paths.extend(
            Self::external_files(&index)
                .into_iter()
                .filter(|p| p.is_file()),
        );
        let packages = packages::Packages::load(index.with_file_name("library-appimages.json"));
        let mut backend = Self::with_packages(paths, cli, packages);
        backend.external_index = Some(index);
        backend
    }

    fn external_files(index: &std::path::Path) -> BTreeSet<PathBuf> {
        let mut files = std::fs::read(index)
            .ok()
            .and_then(|bytes| serde_json::from_slice::<BTreeSet<PathBuf>>(&bytes).ok())
            .unwrap_or_default();
        files.retain(|p| p.is_absolute());
        files
    }

    fn remember_output(&self, path: &std::path::Path) -> io::Result<()> {
        let Some(index) = &self.external_index else {
            return Ok(());
        };
        let file = std::path::absolute(path)?;
        if file.starts_with(&self.paths[0]) {
            return Ok(());
        }
        let mut files = Self::external_files(index);
        if files.insert(file) {
            std::fs::create_dir_all(index.parent().unwrap())?;
            relift_cache::write_if_changed(index, &serde_json::to_vec(&files)?)?;
        }
        Ok(())
    }

    /// Scans `paths` (directories or binaries) now.
    pub fn new(paths: Vec<PathBuf>, cli: Option<PathBuf>) -> Self {
        Self::with_packages(paths, cli, packages::Packages::default())
    }
    fn with_packages(
        paths: Vec<PathBuf>,
        cli: Option<PathBuf>,
        packages: packages::Packages,
    ) -> Self {
        let catalog = Arc::new(Catalog::scan(&paths, &packages));
        Self {
            packages,
            extra_libraries: None,
            paths,
            external_index: None,
            catalog,
            queue: Arc::new(Mutex::new(BuildQueue::with_limit(CONCURRENT_BUILDS))),
            explicit_cli: cli.is_some(),
            cli: cli.as_deref().and_then(resolve_cli),
            component_root: None,
            rust_libraries: Vec::new(),
            cancel: Arc::default(),
            running: BTreeMap::new(),
            web: None,
            web_waiting: BTreeMap::new(),
            building: Vec::new(),
            saving: Vec::new(),
            stored_launch: None,
            events: Vec::new(),
        }
    }
    /// Build in `builder` instead of a child process, saving results into `files`.
    pub fn use_builder(
        &mut self,
        builder: Arc<dyn crate::platform::Builder>,
        files: Arc<dyn crate::platform::Files>,
    ) {
        self.cli = crate::platform::profile::Profile::WEB.cli.map(Into::into);
        self.explicit_cli = true;
        self.web = Some((builder, files));
    }

    fn start_web_jobs(&mut self, builder: &dyn crate::platform::Builder) {
        while !self.web_waiting.is_empty() {
            let id = {
                let mut queue = self.queue.lock().unwrap();
                let Some(id) = queue.start_next_matching(|id| self.web_waiting.contains_key(&id))
                else {
                    break;
                };
                queue.job_mut(id).unwrap().progress.started = Some(web_time::Instant::now());
                id
            };
            let (call, receipt) = self.web_waiting.remove(&id).unwrap();
            self.building.push((id, builder.start(call), receipt));
        }
    }

    /// Advance page builds by what happened since the last frame.
    fn poll_builds(&mut self) {
        use crate::platform::BuildEvent;
        let Some((builder, files)) = self.web.clone() else {
            return;
        };
        let mut finished = Vec::new();
        for (id, pending, receipt) in &mut self.building {
            if pending.held() {
                let mut queue = self.queue.lock().unwrap();
                let pause = &mut queue.job_mut(*id).unwrap().progress.pause;
                if *pause == crate::jobs::BuildPause::Requested {
                    *pause = crate::jobs::BuildPause::Held;
                }
            }
            for event in pending.poll() {
                let mut queue = self.queue.lock().unwrap();
                match event {
                    BuildEvent::Log(line) if line.starts_with("progress: ") => {
                        let done_of = line["progress: ".len()..].split_once(" of ");
                        if let Some((done, total)) =
                            done_of.and_then(|(a, b)| Some((a.parse().ok()?, b.parse().ok()?)))
                        {
                            queue.job_mut(*id).unwrap().progress.observe_stage(
                                crate::jobs::Stage {
                                    row: "browser".into(),
                                    stage: "build".into(),
                                    done: Some(done),
                                    total: Some(total),
                                    weights: None,
                                },
                            );
                        }
                    }
                    BuildEvent::Log(line) if line.starts_with("runtime: ") => {
                        if let Some(request) = queue.job_mut(*id).unwrap().request.as_mut() {
                            request.runtime = line["runtime: ".len()..].to_owned();
                        }
                    }
                    BuildEvent::Log(line) if line.starts_with("resume: ") => {
                        queue.job_mut(*id).unwrap().progress.resume_saved = line == "resume: saved";
                    }
                    BuildEvent::Log(line) => {
                        let progress = &mut queue.job_mut(*id).unwrap().progress;
                        if !progress.event(&line) {
                            if progress.lines.len() >= 100 {
                                progress.lines.pop_front();
                            }
                            progress.lines.push_back(line);
                        }
                    }
                    BuildEvent::Done {
                        program,
                        notices,
                        compiler_sha256,
                    } => {
                        let job = queue.job_mut(*id).unwrap();
                        let request = job.request.clone();
                        let out = request.as_ref().map(|r| {
                            let stem = if r
                                .commands
                                .iter()
                                .any(|args| args.first().is_some_and(|v| v == "import"))
                            {
                                r.source
                                    .as_ref()
                                    .and_then(|s| s.file_stem())
                                    .unwrap_or_default()
                                    .to_string_lossy()
                            } else {
                                std::borrow::Cow::Borrowed(r.title.as_str())
                            };
                            r.project
                                .join("build")
                                .join(crate::web_library::output_name(&stem))
                        });
                        match out.map(|path| {
                            receipt.set_compiler(compiler_sha256)?;
                            receipt.publish(files.as_ref(), &path, &program, notices.as_deref())
                        }) {
                            Some(Ok(commit)) => self.saving.push((*id, commit)),
                            Some(Err(e)) => {
                                let _ = queue.fail(*id, &format!("Could not save the build: {e}"));
                            }
                            None => {
                                let _ = queue.fail(*id, "Nothing to save.");
                            }
                        }
                        finished.push(*id);
                    }
                    BuildEvent::Failed(why) => {
                        let _ = queue.fail(*id, &why);
                        finished.push(*id);
                    }
                    BuildEvent::OutOfMemory(why) => {
                        if queue.fail(*id, &why).is_ok() {
                            queue.job_mut(*id).unwrap().progress.out_of_memory = true;
                        }
                        finished.push(*id);
                    }
                    BuildEvent::Cancelled => {
                        let _ = queue.request_cancel(*id);
                        let _ = queue.acknowledge_cancel(*id);
                        finished.push(*id);
                    }
                }
            }
        }
        self.building.retain(|(id, ..)| !finished.contains(id));
        self.saving.retain(|(id, commit)| {
            use std::sync::mpsc::TryRecvError;
            let result = match commit.try_recv() {
                Err(TryRecvError::Empty) => return true,
                Err(TryRecvError::Disconnected) => Err(io::Error::other("Storage stopped.")),
                Ok(result) => result,
            };
            let mut queue = self.queue.lock().unwrap();
            match result {
                Ok(path) => {
                    let job = queue.job_mut(*id).unwrap();
                    job.progress.executable = Some(path);
                    job.progress.finished = Some(web_time::Instant::now());
                    let _ = queue.complete(*id);
                }
                Err(e) => {
                    let _ = queue.fail(*id, &format!("Could not save the build: {e}"));
                }
            }
            false
        });
        self.start_web_jobs(builder.as_ref());
    }

    /// Reap finished games without blocking the window event loop.
    pub fn poll_games(&mut self) {
        self.poll_builds();
        self.running.retain(|id, child| match child.try_wait() {
            Ok(None) => true,
            Ok(Some(status)) => {
                eprintln!("game {id}: {status}");
                false
            }
            Err(error) => {
                eprintln!("cannot check game {id}: {error}");
                false
            }
        });
    }

    fn launch(&mut self, id: &str) -> std::io::Result<()> {
        self.poll_games();
        if self.running.contains_key(id) {
            return Err(std::io::Error::other("game is already running"));
        }
        let slot = self
            .catalog
            .slots
            .get(id)
            .ok_or_else(|| io::Error::other("game is no longer in the library"))?;
        // Launch exactly the build shown on the tile. Never substitute another copy.
        let build = self.library().entries[slot.entry].latest();
        if !build.path.symlink_metadata()?.is_file() {
            return Err(io::Error::other("expected a regular build file"));
        }
        let path = build.path.canonicalize()?;
        let mut image = File::open(&path)?;
        let metadata = image.metadata()?;
        if Some(metadata.modified()?) != build.modified
            || slot.stamp.as_ref() != Some(&FileStamp::from(&metadata))
        {
            return Err(io::Error::other("build changed; rescan the library"));
        }
        if !native_executable(&mut image)?
            || (cfg!(windows)
                && !path
                    .extension()
                    .is_some_and(|s| s.eq_ignore_ascii_case("exe")))
        {
            return Err(io::Error::new(
                io::ErrorKind::Unsupported,
                "build is not an executable for this host",
            ));
        }
        let matches = if let Some(expected) = slot.package_digest {
            packages::digest(&mut image)? == expected
        } else {
            let doc = scan::read_document(&mut image).map_err(io::Error::other)?;
            relift_info::Info::from_bytes(&doc).map_err(io::Error::other)? == build.info
        };
        if !matches {
            return Err(io::Error::other(
                "build metadata changed; rescan the library",
            ));
        }
        // Keep the checked image pinned across spawn even if a rebuild replaces its path.
        #[cfg(target_os = "linux")]
        let mut command = {
            use std::os::fd::AsRawFd;
            use std::os::unix::process::CommandExt;
            let mut command = relift_proc::command(format!("/proc/self/fd/{}", image.as_raw_fd()));
            command.arg0(&path);
            command
        };
        #[cfg(not(target_os = "linux"))]
        let mut command = relift_proc::command(&path);
        if let Some(dir) = &self.extra_libraries {
            command
                .env("RELIFT_FSR4_DIR", dir)
                .env("RELIFT_XESS_DIR", dir);
        }
        if let Some(dir) = crate::ui::game_profile(id) {
            if let Err(e) = std::fs::create_dir_all(&dir) {
                eprintln!("Could not create the game profile folder: {e}");
            } else {
                command.env("RELIFT_PROFILE_FILE", dir.join("profile.json"));
            }
        }
        let child = command
            .current_dir(
                path.parent()
                    .ok_or_else(|| io::Error::other("no build directory"))?,
            )
            .args(crate::options::checked_launch_args(&path, &build.info)?)
            .stdin(std::process::Stdio::null())
            .spawn()?;
        self.running.insert(id.to_owned(), child);
        Ok(())
    }

    pub fn paths(&self) -> &[PathBuf] {
        &self.paths
    }
    /// Follow component installs and removals unless --cli fixed the executable.
    pub fn select_cli(&mut self, components: &crate::Manager) {
        #[cfg(not(target_arch = "wasm32"))]
        {
            self.component_root = components.component_root().map(Path::to_path_buf);
            self.rust_libraries = components.catalog().map_or_else(
                |_| Vec::new(),
                |catalog| {
                    catalog
                        .components
                        .iter()
                        .filter(|c| c.rustlib.is_some())
                        .cloned()
                        .collect()
                },
            );
        }
        if !self.explicit_cli && self.cli() != components.installed_cli() {
            self.cli = components.installed_cli().and_then(resolve_cli);
        }
    }

    /// The explicit or installed relift binary, if any.
    pub fn cli(&self) -> Option<&std::path::Path> {
        self.cli.as_deref()
    }
    pub fn rescan(&mut self) {
        if self.external_index.is_some() {
            // Only the default root may be walked, even if an output became a directory.
            let root = self.paths[0].clone();
            self.paths.retain(|p| p == &root || p.is_file());
        }
        self.catalog = Arc::new(Catalog::scan(&self.paths, &self.packages));
    }
    pub fn library(&self) -> &Library {
        &self.catalog.lib
    }
    pub fn queue(&self) -> Arc<Mutex<BuildQueue>> {
        self.queue.clone()
    }
    /// Enqueues a CLI invocation (`invocation[0]` must be the CLI's file name).
    pub fn enqueue(&self, game: &str, version: &str, invocation: &[String]) -> crate::jobs::JobId {
        let mut queue = self.queue.lock().unwrap();
        let id = queue.enqueue(game, version, invocation, &[]);
        queue.job_mut(id).unwrap().cli.clone_from(&self.cli);
        id
    }
    pub fn stop_builds(&self) {
        self.cancel
            .store(true, std::sync::atomic::Ordering::Release);
    }
    /// Runs queued jobs on worker threads, up to `CONCURRENT_BUILDS` at once, until none is ready.
    pub fn start_worker(&self) -> Option<crate::platform::tasks::Task<()>> {
        if self.web.is_some() {
            return None;
        }
        let packages = self.packages.clone();
        let component_root = self.component_root.clone();
        let rust_libraries = self.rust_libraries.clone();
        let (q, cancel) = (self.queue.clone(), self.cancel.clone());
        Some(crate::platform::tasks::spawn(move || 'jobs: loop {
            let (id, job) = {
                let mut g = q.lock().unwrap();
                let Some(id) = g.start_next() else { break };
                let job = g.job_mut(id).expect("started job");
                job.progress.started = Some(web_time::Instant::now());
                (id, job.clone())
            };
            let Some(cli) = job.cli.clone() else {
                let _ = q.lock().unwrap().fail(id, "Select a relift executable.");
                continue;
            };
            let mut tools = component_root
                .as_deref()
                .map(|root| {
                    crate::components::Tool::ALL
                        .into_iter()
                        .filter_map(|tool| {
                            Some((
                                tool.variable(),
                                tool.installed(root, &crate::components::own_host())?
                                    .into_os_string(),
                            ))
                        })
                        .collect::<Vec<_>>()
                })
                .unwrap_or_default();
            if let Some((root, version)) = component_root
                .as_deref()
                .filter(|_| crate::components::own_host() == "linux-x64")
                .and_then(|root| Some((root, installed_cli_version(root, &cli)?)))
            {
                tools.push(("RELIFT_RUSTLIB_MANAGED", "1".into()));
                tools.extend(
                    crate::components::Tool::RUST_LIBS
                        .into_iter()
                        .filter_map(|tool| {
                            match job
                                .resumed_archives
                                .iter()
                                .chain(&rust_libraries)
                                .find(|c| {
                                    c.version == version
                                        && c.host == "linux-x64"
                                        && c.native_tool() == Some(tool)
                                }) {
                                Some(component) => component.archive_env(root),
                                None => tool.receipt_env(root, "linux-x64", version),
                            }
                        }),
                );
            }
            let mut result = JobState::Done;
            let commands = job.request.as_ref().map_or_else(
                || vec![job.invocation().to_vec()],
                |r| {
                    r.commands
                        .iter()
                        .map(|args| {
                            let mut inv = vec![job.invocation()[0].clone()];
                            inv.extend_from_slice(args);
                            inv
                        })
                        .collect()
                },
            );
            let cancelled = || {
                cancel.load(std::sync::atomic::Ordering::Acquire)
                    || q.lock()
                        .unwrap()
                        .job(id)
                        .is_some_and(|job| *job.state() == JobState::Cancelling)
            };
            let originals = match job.request.as_ref().map(native_originals).transpose() {
                Ok(paths) => paths.unwrap_or_default(),
                Err(message) => {
                    let mut guard = q.lock().unwrap();
                    guard.job_mut(id).unwrap().progress.finished = Some(web_time::Instant::now());
                    if guard
                        .job(id)
                        .is_some_and(|job| *job.state() == JobState::Cancelling)
                    {
                        let _ = guard.acknowledge_cancel(id);
                    } else {
                        let _ = guard.fail(id, &message);
                    }
                    continue;
                }
            };
            let library = job.request.as_ref().and_then(|r| r.library.as_ref());
            let built = library
                .map(|project| project.capture(&cli, &originals))
                .transpose();
            let mut receipt = None;
            let mut host_result = None;
            for (index, args) in commands.iter().enumerate().skip(job.resume_command) {
                if let Err(e) = &built {
                    result = JobState::Failed(e.to_string());
                    break;
                }
                if cancelled() {
                    result = JobState::Cancelled;
                    break;
                }
                let target = build_link_target(args);
                let native_link = target == Some("host");
                let child_tools = tools
                    .iter()
                    .filter(|(name, _)| {
                        native_link
                            || !name.ends_with("_COMPONENT") && *name != "RELIFT_RUSTLIB_MANAGED"
                    })
                    .cloned()
                    .chain(component_root.as_deref().and_then(|root| {
                        let tool = crate::components::Tool::ScreenFx;
                        let native_host = crate::components::own_host();
                        let host = match target? {
                            "host" => native_host.as_str(),
                            target => target,
                        };
                        rust_libraries
                            .iter()
                            .find(|offer| {
                                offer.native_tool() == Some(tool)
                                    && offer.host == host
                                    && tool.accepts_version(&offer.version)
                            })?
                            .archive_env(root)
                    }))
                    .collect();
                let runner = crate::platform::ChildRunner::new(&cli)
                    .with_originals(originals.clone())
                    .with_tools(child_tools);
                #[cfg(any(unix, windows))]
                let runner = runner.with_pause(Box::new({
                    let queue = q.clone();
                    move |hold| {
                        use crate::jobs::BuildPause;
                        let mut queue = queue.lock().unwrap();
                        let Some(job) = queue.job_mut(id).filter(|j| j.can_pause()) else {
                            return;
                        };
                        let state = &mut job.progress.pause;
                        if hold(*state != BuildPause::Running) && *state == BuildPause::Requested {
                            *state = BuildPause::Held;
                        }
                    }
                }));
                let mut ad = CliAdapter::with_runner(Arc::new(runner), &cli);
                if let Some(request) = &job.request {
                    let queue = q.clone();
                    let host = request.host_dir.clone();
                    let local = args.windows(2).any(|w| w == ["--target", "host"]);
                    if let Some(inputs) = request
                        .inputs
                        .as_ref()
                        .filter(|i| !local && i.reviewed_files)
                    {
                        if let Err(e) = inputs
                            .verify_selection(&request.project, &originals)
                            .and_then(|()| inputs.verify_reviewed_files(&request.project))
                        {
                            result = JobState::Failed(e.to_string());
                            break;
                        }
                    }
                    if let Some(inputs) = request.inputs.as_ref().filter(|_| local) {
                        match crate::rebuild::Receipt::capture_with_originals(
                            &cli,
                            &request.project,
                            inputs.clone(),
                            &originals,
                        ) {
                            Ok(r) => receipt = Some(r),
                            Err(e) => {
                                result = JobState::Failed(e.to_string());
                                break;
                            }
                        }
                    }
                    {
                        let mut guard = q.lock().unwrap();
                        let progress = &mut guard.job_mut(id).unwrap().progress;
                        progress.command = index;
                        if local {
                            progress.appimage = None;
                            progress.executable = None;
                        }
                        progress.stage = None;
                        progress.stage_started = None;
                    }
                    ad = ad.in_project(
                        request.project.clone(),
                        Arc::new(move |line| {
                            let mut queue = queue.lock().unwrap();
                            let progress = &mut queue.job_mut(id).unwrap().progress;
                            if progress.event(line) {
                                return;
                            }
                            if let Some(package) = line.strip_prefix("appimage: ").filter(|_| local)
                            {
                                progress.appimage = Some(PathBuf::from(package));
                            }
                            if let Some(output) = line.strip_prefix("output: ").filter(|_| local) {
                                let path = PathBuf::from(output);
                                if path.parent().zip(host.as_deref()).is_some_and(
                                    |(parent, host)| {
                                        #[cfg(target_os = "macos")]
                                        let (parent, host) = (
                                            crate::platform::resolve_system_alias(parent),
                                            crate::platform::resolve_system_alias(host),
                                        );
                                        parent == host
                                    },
                                ) {
                                    progress.executable = Some(path);
                                }
                            }
                            if progress.lines.len() >= 100 {
                                progress.lines.pop_front();
                            }
                            progress.lines.push_back(line.chars().take(2048).collect());
                        }),
                    );
                }
                let mut single = BuildQueue::new();
                single.enqueue("", "", args, &[]);
                result = match ad.run_until(&mut single, cancelled) {
                    Ok(Some((_, rep))) => {
                        if let Some(tool) = late_archive::missing(&rep).filter(|tool| {
                            native_link
                                && tools
                                    .iter()
                                    .any(|(key, _)| *key == "RELIFT_RUSTLIB_MANAGED")
                                && !job
                                    .resumed_archives
                                    .iter()
                                    .any(|offer| offer.native_tool() == Some(*tool))
                                && !tools.iter().any(|(key, _)| *key == tool.variable())
                                && !cancelled()
                        }) {
                            if q.lock().unwrap().wait_for_archive(id, tool, index).is_ok() {
                                continue 'jobs;
                            }
                        }
                        match single.jobs()[0].state() {
                            JobState::Failed(message) => JobState::Failed(format!(
                                "{message}: {}",
                                String::from_utf8_lossy(&rep.stderr).trim()
                            )),
                            state => state.clone(),
                        }
                    }
                    _ => JobState::Failed("Could not start relift.".into()),
                };
                if result == JobState::Done && args.windows(2).any(|w| w == ["--target", "host"]) {
                    host_result = Some(q.lock().unwrap().job(id).unwrap().progress.clone());
                }
                if result != JobState::Done {
                    break;
                }
            }
            if result == JobState::Done && (library.is_some() || host_result.is_some()) {
                let mut queue = q.lock().unwrap();
                if cancel.load(std::sync::atomic::Ordering::Acquire)
                    || queue.begin_publication(id).is_err()
                {
                    result = JobState::Cancelled;
                }
            }
            if result == JobState::Done {
                if let (Some(project), Ok(Some(before))) = (library, built) {
                    if let Err(e) = project.publish(&before) {
                        result = JobState::Failed(e.to_string());
                    }
                }
                if let (Some(request), Some(current)) = (&job.request, host_result) {
                    match publish_host(request, &current).and_then(|(exe, record)| {
                        if let Some(receipt) = receipt {
                            receipt.publish(&request.project)?;
                        }
                        if result == JobState::Done {
                            if let Some(path) = &exe {
                                packages.publish(path, record)?;
                            }
                        }
                        Ok(exe)
                    }) {
                        Ok(exe) => q.lock().unwrap().job_mut(id).unwrap().progress.executable = exe,
                        Err(e) => {
                            result = JobState::Failed(format!("Could not save the build: {e}"))
                        }
                    }
                }
            }
            let mut g = q.lock().unwrap();
            g.job_mut(id).unwrap().progress.finished = Some(web_time::Instant::now());
            if g.job(id).unwrap().state() == &JobState::Cancelling {
                let _ = g.acknowledge_cancel(id);
                continue;
            }
            let _ = match result {
                JobState::Done => g.complete(id),
                JobState::Cancelled => g.request_cancel(id).and_then(|_| g.acknowledge_cancel(id)),
                JobState::Failed(message) => g.fail(id, &message),
                _ => g.fail(id, "Unexpected worker state"),
            };
        }))
    }
}

fn build_link_target(args: &[String]) -> Option<&str> {
    let mut target = None;
    let mut args = args.iter().map(String::as_str);
    while let Some(arg) = args.next() {
        if arg == "--" {
            break;
        }
        let selected = if arg == "--target" {
            Some(args.next()?)
        } else {
            arg.strip_prefix("--target=")
        };
        if let Some(selected) = selected {
            if selected.is_empty() || target.is_some_and(|current| current != selected) {
                return None;
            }
            target = Some(selected);
        }
    }
    Some(target.unwrap_or("host"))
}

#[test]
fn screenfx_worker_uses_only_the_build_link_target() {
    let target = |args: &[&str]| {
        let args: Vec<_> = args.iter().map(ToString::to_string).collect();
        build_link_target(&args).map(str::to_owned)
    };
    assert_eq!(target(&["build"]).as_deref(), Some("host"));
    assert_eq!(
        target(&["build", "--target", "ios-arm64"]).as_deref(),
        Some("ios-arm64")
    );
    assert_eq!(
        target(&["build", "--target=android-arm64"]).as_deref(),
        Some("android-arm64")
    );
    assert!(target(&["build", "--target", "host", "--target=android-arm64"]).is_none());
    assert!(target(&["build", "--target"]).is_none());
}

fn installed_cli_version<'a>(root: &Path, cli: &'a Path) -> Option<&'a str> {
    let root = std::path::absolute(root).ok()?;
    let mut p = cli.strip_prefix(root).ok()?.iter();
    if p.next()? != "relift-cli-linux-x64" {
        return None;
    }
    let version = p.next()?.to_str()?;
    crate::components::version_key(version)?;
    (p.next()? == "relift-linux-x64" && p.next().is_none()).then_some(version)
}

fn publish_host(
    request: &crate::BuildRequest,
    progress: &crate::jobs::Progress,
) -> io::Result<(Option<PathBuf>, Option<packages::Record>)> {
    let source = request
        .host_dir
        .as_deref()
        .ok_or_else(|| io::Error::other("missing build directory"))?;
    if !source.symlink_metadata()?.is_dir() {
        return Err(io::Error::other("unexpected build directory"));
    }
    let build = request.project.join("build");
    let target = build.join("host");
    publish_dir(&build)?;
    publish_dir(&target)?;
    let source = source.canonicalize()?;
    let publish = |path: &std::path::Path| -> io::Result<(PathBuf, File)> {
        let inside = path
            .parent()
            .and_then(|parent| parent.canonicalize().ok())
            .is_some_and(|parent| parent == source);
        if !inside || !path.symlink_metadata()?.is_file() {
            return Err(io::Error::other("unexpected build output"));
        }
        let dest = target.join(
            path.file_name()
                .ok_or_else(|| io::Error::other("missing filename"))?,
        );
        let mut input = File::open(path)?;
        if dest != path {
            use std::io::Write;
            if dest.is_symlink() {
                return Err(io::Error::other("output cannot be a symbolic link"));
            }
            let mut out = relift_cache::StreamWriter::new(&dest)?;
            let mut buffer = vec![0; 1 << 20];
            loop {
                let n = input.read(&mut buffer)?;
                if n == 0 {
                    break;
                }
                out.write_all(&buffer[..n])?;
            }
            out.finish()?;
            std::fs::set_permissions(&dest, input.metadata()?.permissions())?;
        }
        Ok((dest, input))
    };
    let package = progress.appimage.as_deref().map(publish).transpose()?;
    if package.is_none() && progress.executable.is_none() {
        return Err(io::Error::other("relift reported no output"));
    }
    if progress.executable.is_some() {
        publish_fonts(&source.join("fonts"), &target.join("fonts"))?;
        crate::publish_notices::copy(&source.join("licenses"), &target.join("licenses"))?;
    }
    let Some((path, mut elf)) = progress.executable.as_deref().map(publish).transpose()? else {
        return Ok((None, None));
    };
    // Use the same open inputs that were copied, never reopen a replaceable destination.
    let record = if let Some((app, mut image)) = package {
        packages::Record::capture(&path, &mut elf, &app, &mut image)?
    } else {
        None
    };
    Ok((Some(path), record))
}

/// Check each output directory before creating anything beneath it.
fn publish_dir(path: &std::path::Path) -> io::Result<()> {
    match path.symlink_metadata() {
        Ok(meta) if meta.is_dir() => Ok(()),
        Ok(_) => Err(io::Error::other("unexpected output directory")),
        Err(e) if e.kind() == io::ErrorKind::NotFound => std::fs::create_dir(path),
        Err(e) => Err(e),
    }
}

/// Native runtimes load fonts relative to the executable, not the build cache.
/// Match the CLI's flat .ttf install; leave cache stamps and unrelated files alone.
fn publish_fonts(source: &std::path::Path, target: &std::path::Path) -> io::Result<()> {
    use std::fs;
    match source.symlink_metadata() {
        Ok(meta) if !meta.is_dir() => return Err(io::Error::other("unexpected font directory")),
        Ok(_) => {}
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(()),
        Err(e) => return Err(e),
    }
    publish_dir(target)?;
    for entry in fs::read_dir(source)? {
        let entry = entry?;
        if !entry.file_type()?.is_file() {
            return Err(io::Error::other("unexpected font source"));
        }
        if entry.path().extension().is_some_and(|ext| ext == "ttf") {
            let dest = target.join(entry.file_name());
            match dest.symlink_metadata() {
                Ok(meta) if !meta.is_file() => {
                    return Err(io::Error::other("unexpected font output"))
                }
                Err(e) if e.kind() != io::ErrorKind::NotFound => return Err(e),
                _ => {}
            }
            relift_cache::write_if_changed(&dest, &fs::read(entry.path())?)?;
        }
    }
    Ok(())
}

/// `identity.platform` names the guest, not the machine that can run the image.
fn native_executable(image: &mut File) -> io::Result<bool> {
    let mut h = [0; 64];
    image.read_exact(&mut h)?;
    let arch = std::env::consts::ARCH;
    let compatible = match std::env::consts::OS {
        "linux" if h.starts_with(b"\x7fELF\x02\x01") => {
            let kind = u16::from_le_bytes([h[16], h[17]]);
            let machine = u16::from_le_bytes([h[18], h[19]]);
            matches!(kind, 2 | 3) && matches!((arch, machine), ("x86_64", 62) | ("aarch64", 183))
        }
        "macos" if h.starts_with(&[0xcf, 0xfa, 0xed, 0xfe]) => {
            let cpu = u32::from_le_bytes([h[4], h[5], h[6], h[7]]);
            h[12..16] == 2u32.to_le_bytes()
                && matches!(
                    (arch, cpu),
                    ("x86_64", 0x01000007) | ("aarch64", 0x0100000c)
                )
        }
        "windows" if h.starts_with(b"MZ") => {
            let pe = u32::from_le_bytes([h[60], h[61], h[62], h[63]]);
            image.seek(SeekFrom::Start(u64::from(pe)))?;
            image.read_exact(&mut h[..24])?;
            let machine = u16::from_le_bytes([h[4], h[5]]);
            let flags = u16::from_le_bytes([h[22], h[23]]);
            h.starts_with(b"PE\0\0") && flags & 0x2002 == 2 // executable, not DLL
                && matches!((arch, machine), ("x86_64", 0x8664) | ("aarch64", 0xaa64))
        }
        _ => false,
    };
    Ok(compatible)
}

impl LibrarySource for Backend {
    fn build_info(&self, id: &str) -> Option<&relift_info::Info> {
        self.catalog.build_info(id)
    }
    fn project(&self, id: &str) -> Option<PathBuf> {
        self.catalog.project(id)
    }
    fn artwork(&self, id: &str) -> Option<Arc<ColorImage>> {
        if self.web.is_some() {
            return self.entries_snapshot().artwork(id);
        }
        self.catalog.artwork(id)
    }

    fn entries(&self) -> Vec<Entry> {
        if let Some((_, files)) = &self.web {
            return crate::web_library::entries(files.as_ref());
        }
        self.library()
            .entries
            .iter()
            .map(|e| {
                let b = e.latest();
                let detail = format!(
                    "{} {} {} ({} build{})",
                    e.platform,
                    e.title_id.as_deref().unwrap_or(""),
                    b.version.as_deref().unwrap_or(""),
                    e.builds.len(),
                    if e.builds.len() == 1 { "" } else { "s" }
                );
                Entry {
                    id: e.id.to_string(),
                    title: e.title.clone(),
                    detail,
                }
            })
            .collect()
    }
}

/// Resolve every requirement again at the point of use. A selected replacement
/// must pass verification even when a usable cached copy exists.
fn checked_originals(
    files: &dyn crate::platform::Files,
    request: &crate::BuildRequest,
) -> Result<BTreeMap<String, PathBuf>, String> {
    let importing = request
        .commands
        .iter()
        .any(|args| args.first().is_some_and(|v| v == "import"));
    resolve_project_originals(
        files,
        (!importing).then_some(request.project.as_path()),
        &request.originals,
    )
}

pub(crate) fn resolve_project_originals(
    files: &dyn crate::platform::Files,
    project: Option<&Path>,
    originals: &BTreeMap<String, PathBuf>,
) -> Result<BTreeMap<String, PathBuf>, String> {
    let mut picked = originals.clone();
    let mut resolved = BTreeMap::new();
    if let Some(project) = project {
        let mut inputs = crate::project_inputs(files, project).map_err(|e| e.to_string())?;
        let mut index = 0;
        while index < inputs.len() {
            let requirement = &inputs[index];
            let selected = picked.remove(&requirement.key);
            index += 1;
            if requirement.key == "game.rom" && requirement.sha256.is_none() && selected.is_none() {
                continue;
            }
            let key = requirement.key.clone();
            let path =
                crate::nds_input::resolve_slot(files, &mut inputs, index - 1, selected.as_deref())
                    .map_err(|e| format!("{key}: {e}"))?;
            resolved.insert(key, path);
        }
    }
    if let Some(key) = picked.keys().next() {
        return Err(format!(
            "Unknown original input {key}: no matching requirement or SHA-256 pin."
        ));
    }
    Ok(resolved)
}

fn native_originals(request: &crate::BuildRequest) -> Result<BTreeMap<String, PathBuf>, String> {
    let mut originals = checked_originals(&crate::platform::Disk::ambient(), request)?;
    for path in originals.values_mut() {
        *path = std::path::absolute(&*path).map_err(|e| e.to_string())?;
    }
    Ok(originals)
}

impl Backend {
    fn submit_web(
        &mut self,
        builder: &dyn crate::platform::Builder,
        files: &dyn crate::platform::Files,
        request: &crate::BuildRequest,
        replacing: Option<&str>,
    ) -> Result<crate::JobId, String> {
        use crate::platform::{BuildCall, BuildInput, BuildKind};
        use crate::web_library::Pending;
        let command = |verb: &str| {
            request
                .commands
                .iter()
                .find(|args| args.first().is_some_and(|v| v == verb))
        };
        if command("build").is_none() {
            return Err("Choose a target.".into());
        }
        let resolved = checked_originals(files, request)?;
        let mut originals = BTreeMap::new();
        let (kind, guest);
        let input = if let Some(args) = command("import") {
            kind = BuildKind::Game;
            let source = request.source.as_ref().ok_or("Choose a source.")?;
            let manual = args.windows(2).skip(2).find(|pair| pair[0] == "--guest");
            guest = manual.map(|pair| pair[1].clone()).or_else(|| {
                crate::inspect_in(files, source)
                    .ok()
                    .and_then(|info| info.detected)
                    .map(str::to_owned)
            });
            let name = source
                .file_name()
                .ok_or("Choose a source.")?
                .to_string_lossy()
                .into_owned();
            let bytes = files.snapshot(source).map_err(|e| e.to_string())?;
            crate::web_library::check_raw_owner(files, &request.project, &name, &bytes)
                .map_err(|e| e.to_string())?;
            BuildInput::Raw {
                name,
                bytes,
                manual: manual.is_some(),
            }
        } else {
            let mut input =
                BuildInput::project(files, &request.project).map_err(|e| e.to_string())?;
            let BuildInput::Project(entries) = &mut input else {
                unreachable!()
            };
            let doc = entries
                .iter()
                .find(|(p, _)| p == "relift.toml")
                .and_then(|(_, bytes)| toml::from_slice::<toml::Table>(bytes).ok())
                .ok_or("Invalid project manifest: relift.toml.")?;
            let section = if let Some(library) = doc.get("library") {
                kind = BuildKind::Library;
                // A collection can contain different guests; never pick one arbitrarily.
                match library.as_array().map(Vec::as_slice) {
                    Some([single]) => Some(single),
                    Some(_) => None,
                    None => Some(library),
                }
            } else {
                kind = BuildKind::Game;
                doc.get("game")
            };
            guest = section
                .and_then(|s| s.get("guest")?.as_str())
                .map(str::to_owned);
            originals =
                input.stage_originals(files, &request.project, &resolved, &request.originals)?;
            input
        };
        // The result uses the reviewed kind. Never enqueue a different artifact
        // if a project was replaced between review and submission.
        if kind != request.kind {
            return Err("The build type changed. Review the project again.".into());
        }
        let mut call = BuildCall {
            input,
            kind,
            guest,
            originals,
            jobs: request.web_jobs,
        };
        let receipt = match replacing {
            Some(id) => {
                // Hash the same snapshot we submit. Never edit the picker or discard
                // other .relift-mods files: they can be sources or pinned originals.
                if let Some(order) = crate::web_library::replacement_order(files, id, &call)
                    .map_err(|e| e.to_string())?
                {
                    const ORDER: &str = ".relift-mods/bundled-order.json";
                    let BuildInput::Project(entries) = &mut call.input else {
                        return Err("Bundled mod order requires a project.".into());
                    };
                    if call.originals.values().any(|name| name == ORDER)
                        || entries.iter().any(|(name, _)| {
                            name == ".relift-mods"
                                || name.starts_with(".relift-mods/bundled-order.json/")
                        })
                    {
                        return Err("Bundled mod order conflicts with a project input.".into());
                    }
                    let bytes = serde_json::to_vec_pretty(&order).map_err(|e| e.to_string())?;
                    if let Some((_, existing)) = entries.iter_mut().find(|(name, _)| name == ORDER)
                    {
                        *existing = bytes;
                    } else {
                        entries.push((ORDER.into(), bytes));
                    }
                }
                Pending::replacement(files, &request.project, &request.title, &call, id)
                    .map_err(|e| e.to_string())?
            }
            None => Pending::capture(files, &request.project, &request.title, &call),
        };
        let id = {
            let mut queue = self.queue.lock().unwrap();
            let id = queue.enqueue(&request.title, "", &["relift".to_owned()], &[]);
            queue.job_mut(id).unwrap().request = Some(request.clone());
            id
        };
        self.web_waiting.insert(id, (call, receipt));
        self.start_web_jobs(builder);
        Ok(id)
    }
}

#[path = "backend/late_archive.rs"]
mod late_archive;

impl QueueSink for Backend {
    fn late_archive(
        &mut self,
        manager: &mut crate::Manager,
        answer: Option<(crate::JobId, crate::Component)>,
    ) -> Option<(crate::JobId, crate::Component)> {
        self.poll_late_archive(manager, answer)
    }
    fn browser_update(&self, id: &str) -> bool {
        let Some((builder, _)) = &self.web else {
            return false;
        };
        builder.compiler_identity().is_some_and(|digest| {
            matches!(self.browser_compiler_changed(id, &digest), Ok(Some(true)))
        })
    }

    fn submit_replacement(
        &mut self,
        id: &str,
        request: &crate::BuildRequest,
    ) -> Result<crate::JobId, String> {
        let (builder, files) = self
            .web
            .clone()
            .ok_or("No browser replacement worker is connected.")?;
        self.submit_web(builder.as_ref(), files.as_ref(), request, Some(id))
    }

    fn submit(&mut self, request: &crate::BuildRequest) -> Result<crate::JobId, String> {
        if let Some((builder, files)) = self.web.clone() {
            return self.submit_web(builder.as_ref(), files.as_ref(), request, None);
        }
        let cli = self
            .cli
            .as_ref()
            .and_then(|p| p.file_name())
            .ok_or("Select a relift executable.")?;
        // A reviewed regular file has already passed the background check.
        // Leave its full ELF/pin revalidation to the worker, not the UI.
        if !request
            .inputs
            .as_ref()
            .is_some_and(|inputs| inputs.reviewed_files)
        {
            native_originals(request)?;
        }
        let mut invocation = vec![cli.to_string_lossy().into_owned()];
        invocation.extend_from_slice(
            request
                .commands
                .iter()
                .find(|a| a.first().is_some_and(|a| a == "build"))
                .ok_or("Choose a target.")?,
        );
        let id = {
            let mut queue = self.queue.lock().unwrap();
            let id = queue.enqueue(&request.title, "", &invocation, &[]);
            let job = queue.job_mut(id).unwrap();
            job.request = Some(request.clone());
            job.cli.clone_from(&self.cli);
            id
        };
        self.start_worker();
        Ok(id)
    }
    fn job(&self, id: crate::JobId) -> Option<crate::Job> {
        self.queue.lock().unwrap().job(id).cloned()
    }
    fn jobs(&self) -> Vec<crate::Job> {
        self.queue.lock().unwrap().jobs().to_vec()
    }
    fn move_job_up(&mut self, id: crate::JobId) -> bool {
        self.queue.lock().unwrap().move_up(id).unwrap_or(false)
    }
    fn remove_job(&mut self, id: crate::JobId) -> bool {
        let removed = self.queue.lock().unwrap().remove(id).is_ok();
        if removed {
            self.web_waiting.remove(&id);
        }
        removed
    }
    fn dismiss_job(&mut self, id: crate::JobId) -> bool {
        let Ok(job) = self.queue.lock().unwrap().dismiss(id) else {
            return false;
        };
        if let Some(path) = job.progress.executable {
            let _ = self.register_output(&path);
        }
        true
    }
    fn can_pause_job(&self, id: crate::JobId) -> bool {
        let supported = if self.web.is_some() {
            self.building.iter().any(|(job, ..)| *job == id)
        } else {
            cfg!(any(unix, windows)) && self.cli.is_some()
        };
        supported
            && self
                .queue
                .lock()
                .unwrap()
                .job(id)
                .is_some_and(crate::Job::can_pause)
    }
    fn pause_job(&mut self, id: crate::JobId, on: bool) {
        use crate::jobs::BuildPause;
        if !self.can_pause_job(id) {
            return;
        }
        let mut queue = self.queue.lock().unwrap();
        let Some(job) = queue.job_mut(id).filter(|j| j.can_pause()) else {
            return;
        };
        if let Some((_, pending, _)) = self.building.iter_mut().find(|(job, ..)| *job == id) {
            pending.pause(on);
        }
        if !on {
            job.progress.pause = BuildPause::Running;
        } else if job.progress.pause == BuildPause::Running {
            job.progress.pause = BuildPause::Requested;
        }
    }
    fn cancel_job(&mut self, id: crate::JobId) {
        // The worker is gone and publication has passed the cancellation point.
        if self.saving.iter().any(|(job, _)| *job == id) {
            return;
        }
        if let Some(at) = self.building.iter().position(|(job, ..)| *job == id) {
            let (_, mut pending, _) = self.building.remove(at);
            pending.cancel();
            let mut queue = self.queue.lock().unwrap();
            let _ = queue.request_cancel(id);
            let _ = queue.acknowledge_cancel(id);
            return;
        }
        if self.queue.lock().unwrap().request_cancel(id).is_ok() {
            self.web_waiting.remove(&id);
        }
    }
    fn register_output(&mut self, path: &std::path::Path) -> Option<(String, Option<String>)> {
        if self.web.is_some() || !path.is_file() {
            return None;
        }
        if !self.paths.iter().any(|p| p == path) {
            self.paths.push(path.to_owned());
        }
        self.rescan();
        self.library()
            .entries
            .iter()
            .find(|entry| entry.latest().path == path)
            .map(|entry| {
                if let Err(error) = self.remember_output(path) {
                    eprintln!("cannot save library output {}: {error}", path.display());
                }
                (
                    entry.id.to_string(),
                    entry
                        .latest()
                        .info
                        .identity
                        .title(&["en-US", "en-GB", "en"])
                        .map(str::to_owned),
                )
            })
    }
    fn send(&mut self, event: QueueEvent) {
        eprintln!("queue event: {event:?}");
        if let QueueEvent::Launch(id) = &event {
            if self.web.is_some() {
                self.stored_launch = Some(id.clone());
            } else if let Err(error) = self.launch(id) {
                eprintln!("cannot launch {id}: {error}");
            }
        }
        self.events.push(event);
    }
    fn take_stored_launch(&mut self) -> Option<String> {
        self.stored_launch.take()
    }
    fn playing(&self) -> bool {
        !self.running.is_empty()
    }
    fn pending(&self) -> usize {
        let q = self.queue.lock().unwrap();
        q.jobs()
            .iter()
            .filter(|j| {
                matches!(
                    j.state(),
                    JobState::Waiting | JobState::Active | JobState::Cancelling
                )
            })
            .count()
    }
}

type BrowserPrograms = BTreeMap<String, (crate::platform::FileBytes, String)>;

/// Entries copied out of the backend so the UI can borrow the sink mutably at the same time.
pub struct Snapshot(pub Vec<Entry>, Arc<Catalog>, Option<BrowserPrograms>);
impl LibrarySource for Snapshot {
    fn build_info(&self, id: &str) -> Option<&relift_info::Info> {
        self.1.build_info(id)
    }
    fn project(&self, id: &str) -> Option<PathBuf> {
        self.1.project(id)
    }
    fn artwork(&self, id: &str) -> Option<Arc<ColorImage>> {
        if let Some(programs) = &self.2 {
            let (program, digest) = programs.get(id)?;
            return program.artwork(digest);
        }
        self.1.artwork(id)
    }

    fn entries(&self) -> Vec<Entry> {
        self.0.clone()
    }
}
impl Backend {
    pub fn entries_snapshot(&self) -> Snapshot {
        if let Some((_, files)) = &self.web {
            let mut programs = BrowserPrograms::new();
            let entries = crate::web_library::scan(files.as_ref(), |id, path, digest| {
                if let Ok(program) = files.snapshot(path) {
                    programs.insert(id.to_owned(), (program, digest));
                }
            });
            return Snapshot(entries, self.catalog.clone(), Some(programs));
        }
        Snapshot(LibrarySource::entries(self), self.catalog.clone(), None)
    }
}

/// Snapshots share the scan and its lazily decoded icons. Cache misses too:
/// a malformed icon must not trigger another decode on every paint.
struct Catalog {
    lib: Library,
    slots: BTreeMap<String, CatalogSlot>,
}

// A rebuild can preserve the original mtime and the entire embedded document.
#[derive(PartialEq, Eq)]
struct FileStamp {
    len: u64,
    #[cfg(unix)]
    unix: (u64, u64, i64, i64),
    #[cfg(windows)]
    created: u64,
}

impl From<&std::fs::Metadata> for FileStamp {
    fn from(meta: &std::fs::Metadata) -> Self {
        #[cfg(unix)]
        use std::os::unix::fs::MetadataExt;
        #[cfg(windows)]
        use std::os::windows::fs::MetadataExt;
        Self {
            len: meta.len(),
            #[cfg(unix)]
            unix: (meta.dev(), meta.ino(), meta.ctime(), meta.ctime_nsec()),
            #[cfg(windows)]
            created: meta.creation_time(),
        }
    }
}

struct CatalogSlot {
    package_digest: Option<[u8; 32]>,
    stamp: Option<FileStamp>,
    entry: usize,
    image: OnceLock<Option<Arc<ColorImage>>>,
}

impl Catalog {
    fn build_info(&self, id: &str) -> Option<&relift_info::Info> {
        Some(&self.lib.entries[self.slots.get(id)?.entry].latest().info)
    }

    fn project(&self, id: &str) -> Option<PathBuf> {
        let entry = &self.lib.entries[self.slots.get(id)?.entry];
        crate::rebuild::project(&entry.latest().path).map(PathBuf::from)
    }
    fn scan(paths: &[PathBuf], packages: &packages::Packages) -> Self {
        let mut digests = BTreeMap::new();
        let builds = packages
            .candidates()
            .into_iter()
            .map(|(path, (build, digest))| {
                if let Some(digest) = digest {
                    digests.insert(path.clone(), digest);
                }
                (path, build)
            })
            .collect();
        let lib = scan::scan_with(paths, builds);
        let slots = lib
            .entries
            .iter()
            .enumerate()
            .map(|(entry, game)| {
                let slot = CatalogSlot {
                    package_digest: digests.get(&game.latest().path).copied(),
                    stamp: game
                        .latest()
                        .path
                        .symlink_metadata()
                        .ok()
                        .as_ref()
                        .map(FileStamp::from),
                    entry,
                    image: OnceLock::new(),
                };
                (game.id.to_string(), slot)
            })
            .collect();
        Self { lib, slots }
    }

    fn artwork(&self, id: &str) -> Option<Arc<ColorImage>> {
        let slot = self.slots.get(id)?;
        slot.image
            .get_or_init(|| {
                self.lib.entries[slot.entry]
                    .builds
                    .iter()
                    .filter_map(|b| b.info.identity.icon.as_ref())
                    .filter_map(decode_icon)
                    .find(|image| !legacy_identicon(image))
                    .map(Arc::new)
            })
            .clone()
    }
}

/// Old packages embedded a 5×5 mirrored identicon instead of leaving
/// missing art empty. Match the generator’s complete cell geometry and
/// palette, not just dimensions or a pair of colors.
fn legacy_identicon(image: &ColorImage) -> bool {
    if image.resolution() != [128, 128] {
        return false;
    }
    let paper = egui::Color32::from_gray(240);
    let Some(&ink) = image.pixels().iter().find(|&&p| p != paper) else {
        return false;
    };
    if ink.a() != 255
        || ![ink.r(), ink.g(), ink.b()]
            .iter()
            .all(|v| (64..192).contains(v))
    {
        return false;
    }
    image.pixels().iter().enumerate().all(|(i, &pixel)| {
        let (x, y) = (i % 128, i / 128);
        if !(14..114).contains(&x) || !(14..114).contains(&y) {
            return pixel == paper;
        }
        let cell = (x - 14) / 20;
        let sample = (14 + (y - 14) / 20 * 20) * 128 + 14 + cell.min(4 - cell) * 20;
        (pixel == paper || pixel == ink) && pixel == image.pixels()[sample]
    })
}

pub(crate) fn browser_artwork(program: &[u8]) -> Option<Arc<ColorImage>> {
    let info = browser_info(program)?;
    decode_icon(info.identity.icon.as_ref()?)
        .filter(|image| !legacy_identicon(image))
        .map(Arc::new)
}

/// wasm-ld emits .relift_info as a separate active data segment. Never search
/// arbitrary ROM bytes, debug strings or code for JSON, or run the program.
pub(crate) fn browser_info(program: &[u8]) -> Option<relift_info::Info> {
    fn leb(bytes: &mut &[u8]) -> Option<usize> {
        let mut value = 0u32;
        for shift in (0..32).step_by(7) {
            let byte = bytes.split_off_first()?;
            if shift == 28 && *byte > 15 {
                return None;
            }
            value |= u32::from(byte & 127) << shift;
            if byte & 128 == 0 {
                return Some(value as usize);
            }
        }
        None
    }
    fn block<'a>(bytes: &mut &'a [u8]) -> Option<&'a [u8]> {
        let len = leb(bytes)?;
        bytes.split_off(..len)
    }
    let mut sections = program.strip_prefix(b"\0asm\x01\0\0\0")?;
    loop {
        let kind = *sections.split_off_first()?;
        let mut data = block(&mut sections)?;
        if kind != 11 {
            continue;
        }
        for _ in 0..leb(&mut data)? {
            data = data.strip_prefix(&[0, 0x41])?; // memory 0, i32.const
            leb(&mut data)?;
            data = data.strip_prefix(&[0x0b])?;
            let doc = block(&mut data)?;
            if doc.len() <= 8 << 20 && doc.starts_with(br#"{"relift":{"protocol":"#) {
                return relift_info::Info::from_bytes(doc).ok();
            }
        }
        return None;
    }
}

/// Current relift builds normalize imported art to PNG. Treat older, unknown
/// formats as absent rather than guessing layout or looking up arbitrary paths.
fn decode_icon(icon: &relift_info::Icon) -> Option<ColorImage> {
    if icon.format != "png" || icon.data.len() > 6 << 20 {
        return None;
    }
    let bytes = STANDARD.decode(&icon.data).ok()?;
    let mut decoder = png::Decoder::new(std::io::Cursor::new(bytes));
    decoder.set_limits(png::Limits { bytes: 8 << 20 });
    decoder.set_ignore_text_chunk(true);
    decoder.set_ignore_iccp_chunk(true);
    decoder.set_transformations(
        png::Transformations::normalize_to_color8() | png::Transformations::ALPHA,
    );
    let (w, h) = decoder.read_header_info().ok()?.size();
    // Check the actual header before allocating pixel storage; metadata may
    // omit dimensions (zero), but it must not contradict the PNG.
    if !(1..=1024).contains(&w)
        || !(1..=1024).contains(&h)
        || (icon.width != 0 && icon.width != w)
        || (icon.height != 0 && icon.height != h)
    {
        return None;
    }
    let mut reader = decoder.read_info().ok()?;
    if reader.info().animation_control.is_some() {
        return None;
    }
    let mut pixels = vec![0; reader.output_buffer_size()?];
    let frame = reader.next_frame(&mut pixels).ok()?;
    reader.finish().ok()?;
    let size = [w as usize, h as usize];
    match frame.color_type {
        png::ColorType::Rgba => Some(ColorImage::from_rgba_unmultiplied(size, &pixels)),
        png::ColorType::GrayscaleAlpha => {
            let colors = pixels
                .as_chunks::<2>()
                .0
                .iter()
                .map(|p| egui::Color32::from_rgba_unmultiplied(p[0], p[0], p[0], p[1]))
                .collect();
            Some(ColorImage::new(size, colors))
        }
        _ => None,
    }
}

#[cfg(all(test, unix))]
mod input_binding;
#[cfg(all(test, not(target_arch = "wasm32")))]
mod multi_input;
#[cfg(all(test, target_os = "linux"))]
mod nds_e2e;

#[cfg(test)]
mod tests {
    use super::*;
    use relift_info::Icon;

    #[cfg(unix)]
    #[test]
    fn an_explicit_cli_name_is_resolved_before_submission() {
        let backend = Backend::new(vec![], Some("sh".into()));
        let cli = backend.cli().unwrap();
        assert!(cli.is_absolute() && cli.is_file(), "{cli:?}");
    }

    #[cfg(unix)]
    #[test]
    fn a_waiting_job_keeps_the_cli_selected_at_submission() {
        let mut backend = Backend::new(vec![], Some("/bin/sh".into()));
        let id = backend.enqueue("test", "", &["sh".into(), "-c".into(), "true".into()]);
        backend.cli = Some("/unavailable/sh".into());
        backend.start_worker().unwrap().join().unwrap();
        assert_eq!(backend.job(id).unwrap().state(), &JobState::Done);
    }

    #[cfg(unix)]
    #[test]
    fn cancelling_one_build_releases_the_next() {
        let backend = Backend::new(vec![], Some("/bin/sh".into()));
        let first = backend.enqueue("one", "", &["sh".into(), "-c".into(), "sleep 1".into()]);
        let next = backend.enqueue("two", "", &["sh".into(), "-c".into(), "true".into()]);
        let worker = backend.start_worker().unwrap();
        while backend.job(first).unwrap().state() == &JobState::Waiting {
            std::thread::yield_now();
        }
        backend.queue.lock().unwrap().request_cancel(first).unwrap();
        worker.join().unwrap();
        assert_eq!(backend.job(first).unwrap().state(), &JobState::Cancelled);
        assert_eq!(backend.job(next).unwrap().state(), &JobState::Done);
    }

    #[cfg(unix)]
    #[test]
    fn nds_existing_project_passes_verified_relative_rom_to_build() {
        use relift_nds_formats::checksum::{hex, sha256};
        let dir = tempfile::tempdir().unwrap();
        let shared = dir.path().join("shared");
        std::fs::create_dir(&shared).unwrap();
        let project = shared.as_path();
        let ran = dir.path().join("ran");
        let manifest = project.join("relift.toml");
        let rom = project.join("input/game.nds");
        let recipe = format!("jobs = 2\n[game]\nguest='nds'\nrom='input/game.nds'\nrom_sha256='{}'\n[nds]\nmax_ticks=42\n[[mods.bundled]]\nname='keep'\n", hex(&sha256(b"original")));
        crate::fixture_file(&manifest, &recipe).unwrap();
        std::fs::create_dir(project.join("input")).unwrap();
        crate::fixture_file(&rom, b"original").unwrap();
        let backend = Backend::new(vec![], Some(input_binding::probe()));
        let mut request = crate::BuildRequest {
            cache_namespace: None,
            source: None,
            originals: Default::default(),
            kind: crate::platform::BuildKind::Game,
            web_jobs: 0,
            library: None,
            inputs: Some(crate::Inputs::new(project, "nds", None, None, vec![]).unwrap()),
            title: "test".into(),
            project: project.into(),
            host_dir: None,
            target_ms: vec![],
            targets: String::new(),
            runtime: String::new(),
            commands: vec![vec!["build".into()]],
        };
        let build = |request: crate::BuildRequest| {
            let id = backend.enqueue("test", "", &["input-probe.sh".into(), "build".into()]);
            backend.queue.lock().unwrap().job_mut(id).unwrap().request = Some(request);
            backend.start_worker().unwrap().join().unwrap();
            backend.job(id).unwrap().state().clone()
        };
        assert_eq!(build(request.clone()), JobState::Done);
        let picked = project.join("another copy.nds");
        crate::fixture_file(&picked, b"original").unwrap();
        let automatic = format!("--original\ngame.rom\n{}\nbuild\n", rom.display());
        assert_eq!(std::fs::read_to_string(&ran).unwrap(), automatic);
        request.originals.insert("game.rom".into(), picked.clone());
        assert_eq!(build(request.clone()), JobState::Done);
        let explicit = format!(
            "{automatic}--original\ngame.rom\n{}\nbuild\n",
            picked.display()
        );
        assert_eq!(std::fs::read_to_string(&ran).unwrap(), explicit);
        assert_eq!(std::fs::read(picked).unwrap(), b"original");
        let wrong = project.join("wrong.nds");
        crate::fixture_file(&wrong, b"modified").unwrap();
        request.originals.insert("game.rom".into(), wrong);
        assert!(matches!(build(request.clone()), JobState::Failed(e) if e.contains("SHA-256")));
        assert_eq!(std::fs::read_to_string(&manifest).unwrap(), recipe);
        // Legacy local projects can still use the CLI's own import, but an
        // unpinned selection must not be passed to a build.
        crate::fixture_file(&manifest, "[game]\nguest='nds'\nimport_dir='local'\n").unwrap();
        assert!(matches!(build(request.clone()), JobState::Failed(e) if e.contains("SHA-256")));
        request.originals.clear();
        assert_eq!(build(request.clone()), JobState::Done);
        crate::fixture_file(&manifest, "[game]\nguest='nds'\nrom_sha256='bad'\n").unwrap();
        assert!(matches!(build(request.clone()), JobState::Failed(e) if e.contains("SHA-256")));
        request.commands.insert(0, vec!["import".into()]);
        assert_eq!(build(request), JobState::Done);
        assert_eq!(
            std::fs::read_to_string(&ran).unwrap(),
            format!("{explicit}build\nimport\nbuild\n")
        );
        assert_eq!(std::fs::read(rom).unwrap(), b"original");
    }

    fn native_build(root: &std::path::Path) -> (crate::BuildRequest, crate::jobs::Progress) {
        let host = root.join("cache/host");
        std::fs::create_dir(root.join("project")).unwrap();
        std::fs::create_dir_all(&host).unwrap();
        let executable = host.join("game");
        crate::fixture_file(&executable, b"native").unwrap();
        let request = crate::BuildRequest {
            cache_namespace: None,
            source: None,
            originals: Default::default(),
            kind: crate::platform::BuildKind::Game,
            web_jobs: 0,
            library: None,
            inputs: None,
            title: "test".into(),
            project: root.join("project"),
            host_dir: Some(host),
            target_ms: vec![],
            targets: "host".into(),
            runtime: String::new(),
            commands: vec![],
        };
        let progress = crate::jobs::Progress {
            executable: Some(executable),
            ..Default::default()
        };
        (request, progress)
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn published_appimage_recovers_after_elf_move() {
        use std::fs;
        let dir = tempfile::tempdir().unwrap();
        let (mut request, progress) = native_build(dir.path());
        crate::fixture_file(request.project.join("relift.toml"), b"[game]\nguest='gb'\n").unwrap();
        let (probe, _, id) = probe("published-appimage");
        let source = progress.executable.unwrap();
        fs::rename(&probe, &source).unwrap();
        // A runnable sentinel with a Type 2 header and no outer info section.
        let package = source.with_extension("AppImage");
        let mut bytes = fs::read(&source).unwrap();
        bytes[8..11].copy_from_slice(b"AI\x02");
        let pos = bytes
            .windows(12)
            .position(|w| w == b".relift_info")
            .unwrap();
        bytes[pos + 1] = b'x';
        crate::fixture_file(&package, &bytes).unwrap();
        fs::set_permissions(&package, source.metadata().unwrap().permissions()).unwrap();
        fs::remove_dir_all(probe.parent().unwrap()).unwrap();
        let start = || {
            Backend::startup(
                vec![],
                Some("/bin/sh".into()),
                None,
                Some(dir.path().join("library")),
            )
        };
        let mut backend = start();
        request.commands = vec![vec![
            "-c".into(),
            format!(
                "printf 'output: %s\\nappimage: %s\\n' '{}' '{}'",
                source.display(),
                package.display()
            ),
            "build".into(),
            "--target".into(),
            "host".into(),
        ]];
        let job = backend.enqueue("test", "", &["sh".into(), "build".into()]);
        backend.queue.lock().unwrap().job_mut(job).unwrap().request = Some(request);
        backend.start_worker().unwrap().join().unwrap();
        let done = backend.job(job).unwrap();
        assert_eq!(done.state(), &JobState::Done);
        let exe = done.progress.executable.unwrap();
        let app = exe.with_extension("AppImage");
        let marker = exe.with_file_name("result");
        File::open(&app)
            .unwrap()
            .set_modified(std::time::SystemTime::now())
            .unwrap();
        assert_eq!(backend.register_output(&exe).unwrap().0, id);
        assert_eq!(start().library().entries[0].latest().path, exe);
        fs::rename(&exe, dir.path().join("moved")).unwrap();
        backend.rescan();
        assert_eq!(backend.library().entries.len(), 1);
        let mut cold = start();
        assert_eq!(cold.library().entries[0].latest().path, app);
        assert!(!marker.exists());
        fs::rename(dir.path().join("moved"), &exe).unwrap();
        backend.rescan();
        assert_eq!(backend.library().entries[0].latest().path, exe);
        fs::rename(&exe, dir.path().join("moved")).unwrap();
        cold.launch(&id).unwrap();
        assert!(cold.running.remove(&id).unwrap().wait().unwrap().success());
        assert!(marker.exists());
        fs::rename(&app, dir.path().join("actual")).unwrap();
        std::os::unix::fs::symlink(dir.path().join("actual"), &app).unwrap();
        assert!(start().library().entries.is_empty());
        fs::remove_file(&app).unwrap();
        bytes[12] ^= 1;
        crate::fixture_file(&app, bytes).unwrap();
        assert!(cold.launch(&id).is_err());
        assert!(start().library().entries.is_empty());
    }

    #[test]
    fn published_fonts_survive_a_cold_start_without_the_build_cache() {
        use std::fs;
        let dir = tempfile::tempdir().unwrap();
        let (request, progress) = native_build(dir.path());
        let source = request.host_dir.as_ref().unwrap().join("fonts");
        let target = request.project.join("build/host/fonts");
        fs::create_dir(&source).unwrap();
        crate::fixture_file(source.join("0.ttf"), b"menu\0font").unwrap();
        crate::fixture_file(source.join("4.ttf"), b"shared font").unwrap();
        crate::fixture_file(source.join("fallback.stamp"), b"cache only").unwrap();
        fs::create_dir_all(&target).unwrap();
        crate::fixture_file(target.join("0.ttf"), b"stale").unwrap();
        crate::fixture_file(target.join("custom.ttf"), b"keep").unwrap();

        let exe = publish_host(&request, &progress).unwrap().0.unwrap();
        fs::rename(dir.path().join("cache"), dir.path().join("offline")).unwrap();
        assert_eq!(exe, request.project.join("build/host/game"));
        let fonts = exe.parent().unwrap().join("fonts");
        assert_eq!(fs::read(fonts.join("0.ttf")).unwrap(), b"menu\0font");
        assert_eq!(fs::read(fonts.join("4.ttf")).unwrap(), b"shared font");
        assert_eq!(fs::read(fonts.join("custom.ttf")).unwrap(), b"keep");
        assert!(!fonts.join("fallback.stamp").exists());
    }

    #[cfg(unix)]
    #[test]
    fn published_fonts_refuse_links_before_replacing_the_executable() {
        use std::{fs, os::unix::fs::symlink};
        for link in [
            "cache/host",
            "cache/host/fonts",
            "cache/host/fonts/0.ttf",
            "project/build/host/fonts",
            "project/build/host/fonts/0.ttf",
            "project/build/host",
            "project/build",
        ] {
            let dir = tempfile::tempdir().unwrap();
            let root = dir.path();
            let (request, progress) = native_build(root);
            let source = root.join("cache/host/fonts");
            let target = root.join("project/build/host");
            fs::create_dir(&source).unwrap();
            crate::fixture_file(source.join("0.ttf"), b"menu").unwrap();
            fs::create_dir_all(target.join("fonts")).unwrap();
            crate::fixture_file(target.join("fonts/0.ttf"), b"old").unwrap();
            crate::fixture_file(target.join("game"), b"previous").unwrap();
            let outside = root.join("outside");
            fs::rename(root.join(link), &outside).unwrap();
            symlink(&outside, root.join(link)).unwrap();
            assert!(
                publish_host(&request, &progress).is_err(),
                "accepted {link}"
            );
            assert_eq!(fs::read(target.join("game")).unwrap(), b"previous");
            assert_eq!(fs::read(target.join("fonts/0.ttf")).unwrap(), b"old");
        }
    }

    #[cfg(unix)]
    #[test]
    fn reviewed_output_is_published_under_the_project() {
        let project = std::env::temp_dir().join(format!("launcher-publish-{}", std::process::id()));
        let host = project.join("cache/host");
        std::fs::create_dir_all(&host).unwrap();
        let backend = Backend::new(vec![], Some("/bin/sh".into()));
        crate::fixture_file(project.join("relift.toml"), b"[game]\nguest='gb'\n").unwrap();
        let request=crate::BuildRequest {
            cache_namespace: None,
source: None,
            originals: Default::default(),
            kind: crate::platform::BuildKind::Game,
            web_jobs: 0,
library:None,
            inputs:Some(crate::Inputs::new(&project,"gb",None,None,vec![]).unwrap()),
            title:"test".into(),project:project.clone(),host_dir:Some(host),target_ms:vec![],
            targets:String::new(),runtime:String::new(),commands:vec![vec!["-c".into(),r#"printf 'test' > cache/host/check.AppImage; printf 'appimage: %s/cache/host/check.AppImage\n' "$PWD""#.into(),"build".into(),"--target".into(),"host".into()]],
        };
        let id = backend.enqueue("test", "", &["sh".into(), "build".into()]);
        backend.queue.lock().unwrap().job_mut(id).unwrap().request = Some(request);
        backend.start_worker().unwrap().join().unwrap();
        assert_eq!(backend.job(id).unwrap().state(), &JobState::Done);
        let output = project.join("build/host/check.AppImage");
        assert_eq!(std::fs::read(&output).unwrap(), b"test");
        let saved = crate::rebuild::load(&project)
            .unwrap()
            .expect("published build receipt");
        assert_eq!(saved.inputs.guest, "gb");
        let mut request = backend.job(id).unwrap().request.unwrap();
        request.commands[0][1] = "exit 1".into();
        let id = backend.enqueue("test", "", &["sh".into(), "build".into()]);
        backend.queue.lock().unwrap().job_mut(id).unwrap().request = Some(request);
        backend.start_worker().unwrap().join().unwrap();
        assert!(matches!(
            backend.job(id).unwrap().state(),
            JobState::Failed(_)
        ));
        assert_eq!(std::fs::read(output).unwrap(), b"test");
        assert_eq!(
            crate::rebuild::load(&project).unwrap().unwrap().inputs,
            saved.inputs
        );
        std::fs::remove_dir_all(project).unwrap();
    }

    #[cfg(target_os = "linux")]
    fn probe(name: &str) -> (PathBuf, Backend, String) {
        probe_with_mods(name, "")
    }

    #[cfg(target_os = "linux")]
    fn probe_with_mods(name: &str, extra: &str) -> (PathBuf, Backend, String) {
        let dir = std::env::temp_dir().join(format!("relift-{name}-{}", std::process::id()));
        std::fs::create_dir(&dir).unwrap();
        let source = dir.join("probe.c");
        let binary = dir.join("probe ; not a command");
        crate::fixture_file(&source, r#"
            #include <stdio.h>
            #include <stdlib.h>
            #define DOC "{\"identity\":{\"platform\":\"gb\",\"title_id\":\"probe\"},\"command\":\"not-a-program\",\"args\":[\"unexpected\"]}"
            __attribute__((section(".relift_info"), used))
            const char info[sizeof(DOC)-1] = DOC;
            int main(int argc, char **argv) {
                const char *profile = getenv("RELIFT_PROFILE_FILE");
                if (profile) {
                    FILE *f = fopen("profile-path", "w");
                    if (!f) return 1;
                    fputs(profile, f);
                    fclose(f);
                }
                FILE *out = fopen("result", "a");
                if (!out) return 1;
                fprintf(out, "%d\n", argc);
                return fclose(out);
            }
        "#.replace(r#"[\"unexpected\"]}"#, &format!(r#"[\"unexpected\"]{extra}}}"#))).unwrap();
        assert!(relift_proc::command("cc")
            .arg(&source)
            .arg("-o")
            .arg(&binary)
            .status()
            .unwrap()
            .success());
        let backend = Backend::new(vec![dir], None);
        let id = backend.entries_snapshot().0[0].id.clone();
        (binary, backend, id)
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn desktop_launch_checks_untouched_defaults_and_saved_switches() {
        let extra = r#", "mods":{"bundled":["mod.addon","mod.base","mod.other"]},
          "settings":{"game":[{"key":"mod.addon","type":"bool","default":true},
          {"key":"mod.base","type":"bool","default":false},
          {"key":"mod.other","type":"bool","default":false}]}"#
            .replace('\n', "")
            .replace('"', "\\\"");
        let (binary, _, id) = probe_with_mods("mod-launch", &extra);
        let root = binary.parent().unwrap();
        let dir = root.join("build/host");
        std::fs::create_dir_all(&dir).unwrap();
        std::fs::rename(&binary, dir.join("game")).unwrap();
        crate::fixture_file(
            root.join("relift.toml"),
            br#"
            [[mods.bundled]]
            name='base'
            hidden=true
            default=true
            [[mods.bundled]]
            name='addon'
            requires=['base']
            [[mods.bundled]]
            name='other'
            exclusive=['addon']
        "#,
        )
        .unwrap();
        let mut backend = Backend::new(vec![dir.clone()], None);
        let path = root.join(".relift-mods/options.json");
        std::fs::create_dir_all(path.parent().unwrap()).unwrap();
        for (saved, reason) in [
            (None, "requires mod.base"),
            (
                Some(r#"{"mod.addon":"true","mod.base":false}"#),
                "boolean for mod.addon",
            ),
            (
                Some(r#"{"mod.base":false,"mod.addon":true}"#),
                "requires mod.base",
            ),
            (
                Some(r#"{"mod.base":true,"mod.other":true}"#),
                "conflicts with mod.addon",
            ),
        ] {
            if let Some(json) = saved {
                crate::fixture_file(&path, json).unwrap();
            }
            let result = backend.launch(&id);
            if let Some(child) = backend.running.get_mut(&id) {
                child.wait().unwrap();
            }
            assert!(!dir.join("result").exists(), "launched with {saved:?}");
            assert!(result.unwrap_err().to_string().contains(reason));
            assert_eq!(std::fs::read_to_string(&path).ok().as_deref(), saved);
        }
        crate::fixture_file(&path, br#"{"mod.base":true}"#).unwrap();
        backend.launch(&id).unwrap();
        assert!(backend
            .running
            .get_mut(&id)
            .unwrap()
            .wait()
            .unwrap()
            .success());
        assert_eq!(std::fs::read_to_string(dir.join("result")).unwrap(), "3\n");
        std::fs::remove_dir_all(root).unwrap();
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn launch_only_runs_selected_image_without_metadata_arguments() {
        let (binary, mut backend, id) = probe("launch");
        let dir = binary.parent().unwrap();
        backend.rescan();
        backend.send(QueueEvent::Launch("unknown".into()));
        assert!(backend.running.is_empty());
        assert!(!dir.join("result").exists());
        let ctx = egui::Context::default();
        let mut launcher = crate::Launcher::default();
        let pos = egui::pos2(90., 210.);
        for pressed in [None, None, Some(true), Some(false)] {
            let mut raw = egui::RawInput {
                screen_rect: Some(egui::Rect::from_min_size(
                    egui::Pos2::ZERO,
                    egui::vec2(1280., 800.),
                )),
                ..Default::default()
            };
            if let Some(pressed) = pressed {
                raw.events.push(egui::Event::PointerMoved(pos));
                raw.events.push(egui::Event::PointerButton {
                    pos,
                    button: egui::PointerButton::Primary,
                    pressed,
                    modifiers: Default::default(),
                });
            }
            let snapshot = backend.entries_snapshot();
            let _ = crate::test_frame(&ctx, raw, |ui| launcher.show(ui, &snapshot, &mut backend));
        }
        assert_eq!(backend.events[1..], [QueueEvent::Launch(id.clone())]);
        assert!(backend
            .running
            .get_mut(&id)
            .unwrap()
            .wait()
            .unwrap()
            .success());
        backend.poll_games();
        assert!(backend.running.is_empty());
        assert_eq!(std::fs::read_to_string(dir.join("result")).unwrap(), "1\n");
        let profile = std::fs::read_to_string(dir.join("profile-path"))
            .expect("launch must set the game profile path");
        assert!(std::path::Path::new(&profile)
            .ends_with(format!("launcher-profiles/{id}/profile.json")));
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn launch_refuses_replaced_or_missing_build() {
        let (binary, mut backend, id) = probe("stale");
        let modified = binary.metadata().unwrap().modified().unwrap();
        let mut bytes = std::fs::read(&binary).unwrap();
        let offset = bytes.windows(7).position(|w| w == b"\"probe\"").unwrap();
        bytes[offset + 1] = b'X';
        crate::fixture_file(&binary, bytes).unwrap();
        std::fs::File::open(&binary)
            .unwrap()
            .set_modified(modified)
            .unwrap();
        backend.send(QueueEvent::Launch(id.clone()));
        assert!(backend.running.is_empty(), "ran a different game");
        std::fs::remove_file(&binary).unwrap();
        assert!(backend.launch(&id).is_err());
        std::fs::remove_dir_all(binary.parent().unwrap()).unwrap();
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn launch_refuses_new_inode_with_same_time_and_description() {
        let (binary, mut backend, id) = probe("replaced");
        let modified = binary.metadata().unwrap().modified().unwrap();
        let copy = binary.with_extension("copy");
        crate::fixture_file(&copy, std::fs::read(&binary).unwrap()).unwrap();
        std::fs::set_permissions(&copy, binary.metadata().unwrap().permissions()).unwrap();
        std::fs::File::open(&copy)
            .unwrap()
            .set_modified(modified)
            .unwrap();
        std::fs::rename(copy, &binary).unwrap();
        let result = backend.launch(&id);
        if let Some(child) = backend.running.get_mut(&id) {
            child.wait().unwrap();
        }
        std::fs::remove_dir_all(binary.parent().unwrap()).unwrap();
        assert!(result.is_err(), "replaced file was executed");
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn launch_rejects_foreign_cpu_before_spawn() {
        let (binary, mut backend, id) = probe("foreign");
        let mut bytes = std::fs::read(&binary).unwrap();
        bytes[18..20].copy_from_slice(&0xffff_u16.to_le_bytes());
        let perms = binary.metadata().unwrap().permissions();
        crate::fixture_file(&binary, bytes).unwrap();
        std::fs::set_permissions(&binary, perms).unwrap();
        backend.rescan();
        let error = backend.launch(&id).unwrap_err();
        std::fs::remove_dir_all(binary.parent().unwrap()).unwrap();
        assert_eq!(error.kind(), std::io::ErrorKind::Unsupported);
    }

    fn gray_icon(width: u32) -> Icon {
        let mut png = Vec::new();
        let mut encoder = png::Encoder::new(&mut png, width, 1);
        encoder.set_color(png::ColorType::GrayscaleAlpha);
        let mut writer = encoder.write_header().unwrap();
        writer
            .write_image_data(&[120, 80].repeat(width as usize))
            .unwrap();
        writer.finish().unwrap();
        Icon {
            format: "png".into(),
            width: 0,
            height: 0,
            data: STANDARD.encode(png),
        }
    }

    #[test]
    fn artwork_checks_png_dimensions_even_when_metadata_omits_them() {
        let mut icon = gray_icon(1024);
        let image = decode_icon(&icon).unwrap();
        assert_eq!(image.resolution(), [1024, 1]);
        assert_eq!(
            image.pixels()[0],
            egui::Color32::from_rgba_unmultiplied(120, 120, 120, 80)
        );
        assert!(decode_icon(&gray_icon(1025)).is_none());
        icon.height = 2;
        assert!(decode_icon(&icon).is_none());
    }

    #[test]
    fn artwork_rejects_corrupt_or_unsupported_icons() {
        let mut icon = gray_icon(1);
        icon.format = "raw".into();
        assert!(decode_icon(&icon).is_none());
        icon.format = "png".into();
        icon.data.truncate(icon.data.len() - 16); // IEND missing
        assert!(decode_icon(&icon).is_none());
        icon.data = "!bad base64!".into();
        assert!(decode_icon(&icon).is_none());
        icon.data = STANDARD.encode(b"not a PNG");
        assert!(decode_icon(&icon).is_none());
        icon.data = "A".repeat((6 << 20) + 4);
        assert!(decode_icon(&icon).is_none());
    }

    #[test]
    #[ignore = "set RELIFT_LEGACY_ART to an older relift build with a generated icon"]
    fn old_generated_icons_use_the_cover_fallback() {
        let path = std::env::var_os("RELIFT_LEGACY_ART").unwrap();
        let backend = Backend::new(vec![path.into()], None);
        let snapshot = backend.entries_snapshot();
        assert_eq!(snapshot.0.len(), 1);
        assert!(snapshot.artwork(&snapshot.0[0].id).is_none());
    }
    #[test]
    #[ignore = "set RELIFT_ARTWORK_BINARY to a local relift binary with embedded artwork"]
    fn artwork_from_local_binary() {
        let binary = std::env::var_os("RELIFT_ARTWORK_BINARY").unwrap();
        let backend = Backend::new(vec![binary.into()], None);
        let snapshot = backend.entries_snapshot();
        assert_eq!(snapshot.0.len(), 1);
        let entry = &snapshot.0[0];
        let image = snapshot.artwork(&entry.id).expect("embedded icon");
        println!(
            "{} {} {:?} pixels={}",
            entry.title,
            entry.detail,
            image.resolution(),
            image.pixels().len()
        );
        assert_eq!(image.pixels().len(), image.width() * image.height());
        assert!(Arc::ptr_eq(&image, &backend.artwork(&entry.id).unwrap()));
    }

    struct Scripted(std::sync::Mutex<Vec<crate::platform::BuildEvent>>);

    struct Feed(Vec<crate::platform::BuildEvent>);

    impl crate::platform::PendingBuild for Feed {
        fn pause(&mut self, _: bool) {}
        fn cancel(&mut self) {}
        fn poll(&mut self) -> Vec<crate::platform::BuildEvent> {
            if self.0.is_empty() {
                return vec![];
            }
            vec![self.0.remove(0)]
        }
    }

    impl crate::platform::Builder for Scripted {
        fn start(
            &self,
            call: crate::platform::BuildCall,
        ) -> Box<dyn crate::platform::PendingBuild> {
            assert_eq!(
                call.input,
                crate::platform::BuildInput::Raw {
                    name: "pad.gb".into(),
                    bytes: b"rom".to_vec().into(),
                    manual: false,
                }
            );
            let events = std::mem::take(&mut *self.0.lock().unwrap());
            Box::new(Feed(events))
        }
    }

    fn web_request(files: &crate::platform::MemFiles) -> crate::BuildRequest {
        use crate::platform::Files;
        files
            .write(std::path::Path::new("input/pad.gb"), b"rom")
            .unwrap();
        // Even a fresh import has a settings manifest by the time review runs.
        files
            .write("library/pad/relift.toml".as_ref(), b"")
            .unwrap();
        crate::BuildRequest {
            cache_namespace: None,
            library: None,
            inputs: None,
            title: "Pad".into(),
            project: "library/pad".into(),
            commands: vec![
                vec!["import".into(), "input/pad.gb".into()],
                vec!["build".into(), "--target".into(), "wasm32-wasip1".into()],
            ],
            target_ms: vec![],
            host_dir: None,
            targets: "WebAssembly".into(),
            runtime: String::new(),
            source: Some("input/pad.gb".into()),
            originals: Default::default(),
            kind: crate::platform::BuildKind::Game,
            web_jobs: 0,
        }
    }

    #[derive(Default)]
    struct Capture(std::sync::Mutex<Option<crate::platform::BuildCall>>);

    impl crate::platform::Builder for Capture {
        fn start(
            &self,
            call: crate::platform::BuildCall,
        ) -> Box<dyn crate::platform::PendingBuild> {
            *self.0.lock().unwrap() = Some(call);
            Box::new(Feed(vec![]))
        }
    }

    #[test]
    fn web_library_uses_its_own_guest_and_both_bindings() {
        use crate::platform::{Files, MemFiles};
        let files = MemFiles::default();
        let mut request = web_request(&files);
        request.commands.remove(0);
        request.project = "input/demo".into();
        request.kind = crate::platform::BuildKind::Library;
        let recipe =
            b"[library]\nguest='linux'\nnamespace='demo'\nroot='bin/demo.so'\nabi='api.toml'\n";
        files
            .write(&request.project.join("relift.toml"), recipe)
            .unwrap();
        for (slot, name, bytes) in [
            ("library.root", "input/demo.so", b"\x7fELFdemo".as_slice()),
            (
                "library.abi",
                "input/demo.toml",
                b"namespace='demo'\n[exports]\nadd='u64(u64,u64)'\n",
            ),
        ] {
            files.write(name.as_ref(), bytes).unwrap();
            request.originals.insert(slot.into(), name.into());
        }
        let builder = Capture::default();
        let mut backend = Backend::new(vec![], None);
        let mut stale = request.clone();
        stale.kind = crate::platform::BuildKind::Game;
        assert!(backend.submit_web(&builder, &files, &stale, None).is_err());
        assert!(builder.0.lock().unwrap().is_none());
        let id = backend
            .submit_web(&builder, &files, &request, None)
            .unwrap();
        let call = builder.0.lock().unwrap().take().unwrap();
        assert_eq!(backend.job(id).unwrap().request.unwrap().kind, call.kind);
        assert_eq!(call.guest.as_deref(), Some("linux"));
        assert_eq!(call.kind, crate::platform::BuildKind::Library);
        let crate::platform::BuildInput::Project(entries) = call.input else {
            panic!()
        };
        assert_eq!(entries.len(), 3);
        assert!(entries.contains(&("relift.toml".into(), recipe.to_vec())));
        for (slot, path) in request.originals {
            assert!(entries.contains(&(call.originals[&slot].clone(), files.read(&path).unwrap())));
        }
    }

    #[test]
    fn web_manual_guest_overrides_raw_source_detection() {
        let files = crate::platform::MemFiles::default();
        let mut request = web_request(&files);
        request.commands[0].extend(["--guest".into(), "sms".into()]);
        let builder = Capture::default();
        let mut backend = Backend::new(vec![], None);
        backend
            .submit_web(&builder, &files, &request, None)
            .unwrap();
        let call = builder.0.lock().unwrap().take().unwrap();
        assert_eq!(call.guest.as_deref(), Some("sms"));
        assert!(matches!(
            call.input,
            crate::platform::BuildInput::Raw { manual: true, .. }
        ));
    }

    #[test]
    fn web_raw_capture_rejects_a_replacement_after_continue() {
        use crate::platform::{Files, MemFiles};
        let files = MemFiles::default();
        let mut request = web_request(&files);
        files.remove(&request.project).unwrap();
        let source = request.source.as_deref().unwrap();
        let library = request.project.parent().unwrap();
        let id = crate::web_library::raw_folder(&files, library, "pad", source).unwrap();
        assert_eq!(request.project, library.join(id));
        let builder = Capture::default();
        let mut backend = Backend::new(vec![], None);
        backend
            .submit_web(&builder, &files, &request, None)
            .unwrap();
        let first = builder.0.lock().unwrap().take().unwrap();
        files.write(source, b"new").unwrap();
        assert!(backend
            .submit_web(&builder, &files, &request, None)
            .is_err());
        assert!(builder.0.lock().unwrap().is_none());
        let crate::platform::BuildInput::Raw { bytes, .. } = first.input else {
            panic!()
        };
        assert_eq!(bytes.as_slice(), b"rom");
        request.project =
            library.join(crate::web_library::raw_folder(&files, library, "pad", source).unwrap());
        backend
            .submit_web(&builder, &files, &request, None)
            .unwrap();
    }

    fn check_web_pick(guest: &str, slot: &str, picked: &str, recipe: &[u8], bytes: &[u8]) {
        use crate::platform::{BuildInput, Files, MemFiles};
        let files = MemFiles::default();
        let mut request = web_request(&files);
        request.commands.remove(0);
        request.project = "input".into();
        request.source = Some(request.project.clone());
        request.originals = [(slot.into(), picked.into())].into();
        files.write("input/relift.toml".as_ref(), recipe).unwrap();
        files.write(picked.as_ref(), bytes).unwrap();
        let builder = Capture::default();
        let mut backend = Backend::new(vec![], None);
        backend
            .submit_web(&builder, &files, &request, None)
            .unwrap();
        let call = builder.0.lock().unwrap().take().unwrap();
        assert_eq!(call.guest.as_deref(), Some(guest));
        assert_eq!(call.kind, crate::platform::BuildKind::Game);
        assert_eq!(call.originals.len(), 1);
        let staged = &call.originals[slot];
        assert_ne!(staged, picked);
        let BuildInput::Project(entries) = call.input else {
            panic!()
        };
        assert_eq!(entries.len(), 2);
        assert!(entries.contains(&(staged.clone(), bytes.to_vec())));
        assert!(entries.contains(&("relift.toml".into(), recipe.to_vec())));
        files.write(picked.as_ref(), b"bad").unwrap();
        assert!(backend
            .submit_web(&builder, &files, &request, None)
            .is_err());
        assert!(builder.0.lock().unwrap().is_none());
    }

    #[test]
    fn web_fresh_projects_are_not_implicit_replacements() {
        use crate::platform::{
            BuildCall, BuildEvent, BuildInput, Builder, Files, MemFiles, PendingBuild,
        };
        use crate::web_library::{entries, hash, open, published_root};

        struct ProjectBuilder;
        impl Builder for ProjectBuilder {
            fn start(&self, call: BuildCall) -> Box<dyn PendingBuild> {
                assert_eq!(call.originals["game.rom"], "pixels.nds");
                let BuildInput::Project(files) = call.input else {
                    panic!("expected a reviewed project");
                };
                let first_byte = |name| files.iter().find(|(path, _)| path == name).unwrap().1[0];
                Box::new(Feed(vec![BuildEvent::Done {
                    compiler_sha256: hash(b"compiler"),
                    program: vec![first_byte("pixels.nds"), first_byte("c/palette.c")],
                    notices: None,
                }]))
            }
        }

        let files = Arc::new(MemFiles::default());
        let mut request = web_request(files.as_ref());
        request.commands.remove(0);
        request.title = "Pixels".into();
        let mut backend = Backend {
            queue: Arc::new(Mutex::new(BuildQueue::with_limit(1))),
            ..Backend::new(vec![], None)
        };
        backend.use_builder(Arc::new(ProjectBuilder), files.clone());
        let mut queued = Vec::new();
        for (index, (rom, palette)) in [("abc", "blue"), ("abc", "green"), ("xyz", "green")]
            .into_iter()
            .enumerate()
        {
            request.project = format!("input/project-{index}").into();
            request.source = Some(request.project.clone());
            let recipe = format!(
                "[game]\nguest='nds'\ntitle='Pixels'\nrom='pixels.nds'\nrom_sha256='{}'\n",
                hash(rom.as_bytes())
            );
            for (path, value) in [
                ("relift.toml", recipe.as_str()),
                ("pixels.nds", rom),
                (".relift-originals-0/0/pixels.nds", "abc"),
                ("c/palette.c", palette),
            ] {
                files
                    .write(&request.project.join(path), value.as_bytes())
                    .unwrap();
            }
            let id = backend.submit(&request).unwrap();
            let expected = if index == 0 {
                JobState::Active
            } else {
                JobState::Waiting
            };
            assert_eq!(backend.job(id).unwrap().state(), &expected);
            queued.push((id, request.project.clone()));
        }

        let mut ids = Vec::new();
        for (id, project) in queued {
            assert_eq!(backend.job(id).unwrap().state(), &JobState::Active);
            backend.poll_games();
            let job = backend.job(id).unwrap();
            assert_eq!(job.state(), &JobState::Done);
            let output = job.progress.executable.unwrap();
            let root = published_root(&output).unwrap();
            ids.push(root.file_name().unwrap().to_str().unwrap().to_owned());
            files.remove(&project).unwrap();
        }
        assert_eq!(entries(files.as_ref()).len(), 3);
        for (id, program) in ids.iter().zip([b"ab", b"ag", b"xg"]) {
            assert_eq!(open(files.as_ref(), id).unwrap().program, *program);
        }
    }

    #[test]
    fn web_ds_binds_the_picker_without_sending_unrelated_files() {
        let recipe = b"[game]\nguest='nds'\nrom_sha256='ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad'\n";
        check_web_pick("nds", "game.rom", "input/picked.nds", recipe, b"abc");
    }

    #[test]
    fn web_replacement_checks_the_original_before_queueing_and_keeps_the_entry() {
        use crate::platform::{BuildEvent, Files, MemFiles};
        #[derive(Default)]
        struct Builds(Mutex<Vec<crate::platform::BuildCall>>);
        impl crate::platform::Builder for Builds {
            fn start(
                &self,
                call: crate::platform::BuildCall,
            ) -> Box<dyn crate::platform::PendingBuild> {
                let mut calls = self.0.lock().unwrap();
                calls.push(call);
                Box::new(Feed(vec![BuildEvent::Done {
                    compiler_sha256: crate::web_library::hash(b"compiler"),
                    program: format!("build {}", calls.len()).into_bytes(),
                    notices: None,
                }]))
            }
        }
        let files = Arc::new(MemFiles::default());
        let mut request = web_request(&files);
        request.commands.remove(0);
        request.project = "input".into();
        request.source = Some(request.project.clone());
        request.originals = [("game.rom".into(), "input/picked.nds".into())].into();
        let stage = |bytes: &[u8], revision: &str| {
            let hash = crate::web_library::hash(bytes);
            let recipe = format!("[game]\nguest='nds'\nrom_sha256='{hash}'\n# {revision}\n");
            files
                .write("input/relift.toml".as_ref(), recipe.as_bytes())
                .unwrap();
            files.write("input/picked.nds".as_ref(), bytes).unwrap();
        };
        let builder = Arc::new(Builds::default());
        let mut backend = Backend::new(vec![], None);
        backend.use_builder(builder.clone(), files.clone());
        stage(b"abc", "first");
        backend.submit(&request).unwrap();
        backend.poll_games();
        let id = backend.entries().pop().unwrap().id;
        let program = || {
            crate::web_library::open(files.as_ref(), &id)
                .unwrap()
                .program
        };

        // This picker satisfies its own manifest, but not the selected receipt.
        stage(b"xyz", "changed");
        assert!(backend.submit_replacement(&id, &request).is_err());
        assert_eq!(backend.jobs().len(), 1);
        assert_eq!(builder.0.lock().unwrap().len(), 1);
        assert_eq!(program(), b"build 1");

        // A changed recipe would ordinarily publish under a different id.
        stage(b"abc", "changed");
        let job = backend.submit_replacement(&id, &request).unwrap();
        backend.poll_games();
        assert_eq!(backend.job(job).unwrap().state(), &JobState::Done);
        assert_eq!(backend.entries().len(), 1);
        assert_eq!(backend.entries()[0].id, id);
        assert_eq!(program(), b"build 2");
    }

    #[test]
    fn web_replacement_materializes_saved_order_only_in_the_worker_snapshot() {
        use crate::platform::{BuildInput, Files, MemFiles};
        use crate::web_library::{entries, save_order, saved_mods};
        const ORDER: &str = ".relift-mods/bundled-order.json";
        const ROM: &str = ".relift-mods/archive/pixels.nds";
        let files = MemFiles::default();
        let mut request = web_request(&files);
        request.commands.remove(0);
        request.project = "input/project".into();
        request.source = Some(request.project.clone());
        request.originals = [("game.rom".into(), request.project.join(ROM))].into();
        let recipe = format!(
            "[game]\nguest='nds'\nrom_sha256='{}'\n\
             [[mods.bundled]]\nname='first'\nsource='.relift-mods/custom/first.c'\n\
             [[mods.bundled]]\nname='second'\nsource='second.c'\n",
            crate::web_library::hash(b"abc")
        );
        let keep = [
            ("relift.toml", recipe.as_str()),
            (ROM, "abc"),
            (".relift-mods/custom/first.c", "#include \"value.h\""),
            (".relift-mods/custom/value.h", "#define VALUE 1"),
            (".relift-mods/custom/helper.c", "int helper;"),
            (".relift-mods/local/bundled-order.json", "decoy"),
            ("second.c", "int second;"),
        ];
        for (path, text) in keep {
            files
                .write(&request.project.join(path), text.as_bytes())
                .unwrap();
        }
        let order = request.project.join(ORDER);
        files.write(&order, br#"["first","second"]"#).unwrap();
        let builder = Capture::default();
        let submit = |target| {
            let mut backend = Backend::new(vec![], None);
            backend
                .submit_web(&builder, &files, &request, target)
                .unwrap();
            (
                builder.0.lock().unwrap().take().unwrap(),
                backend.building.pop().unwrap().2,
            )
        };
        let (_, mut first) = submit(None);
        first
            .publish(&files, "game.wasm".as_ref(), b"program", None)
            .unwrap()
            .try_recv()
            .unwrap()
            .unwrap();
        let id = entries(&files).remove(0).id;
        let desired = ["second".to_owned(), "first".to_owned()];
        save_order(&files, &id, &desired)
            .unwrap()
            .try_recv()
            .unwrap()
            .unwrap();
        let saved = saved_mods(&files, &id).unwrap().unwrap();
        assert_eq!(saved.built_order, ["first", "second"]);
        assert_eq!(saved.desired_order, desired);
        for picked in [Some(br#"["first","second"]"#.as_slice()), None] {
            if let Some(bytes) = picked {
                files.write(&order, bytes).unwrap();
            } else {
                files.remove(&order).unwrap();
            }
            let (call, mut pending) = submit(Some(&id));
            assert_eq!(call.originals["game.rom"], ROM);
            let BuildInput::Project(snapshot) = &call.input else {
                panic!()
            };
            assert_eq!(snapshot.len(), keep.len() + 1);
            for (name, text) in keep {
                assert!(snapshot.contains(&(name.to_owned(), text.as_bytes().to_vec())));
            }
            let bytes = &snapshot.iter().find(|(name, _)| name == ORDER).unwrap().1;
            assert_eq!(
                serde_json::from_slice::<Vec<String>>(bytes).unwrap(),
                ["second", "first"]
            );
            assert_eq!(files.read(&order).ok().as_deref(), picked);
            pending
                .publish(&files, "game.wasm".as_ref(), b"rebuilt", None)
                .unwrap()
                .try_recv()
                .unwrap()
                .unwrap();
            let saved = saved_mods(&files, &id).unwrap().unwrap();
            assert_eq!(saved.built_order, desired);
            assert_eq!(saved.desired_order, desired);
            let receipt: serde_json::Value = serde_json::from_slice(
                &files
                    .read(
                        &PathBuf::from("library")
                            .join(&id)
                            .join("build/browser.json"),
                    )
                    .unwrap(),
            )
            .unwrap();
            assert_eq!(receipt["inputs"][ORDER], crate::web_library::hash(bytes));
        }
    }

    #[test]
    fn web_linux_binds_the_picked_program() {
        let recipe = b"[game]\nguest='linux'\nprogram='missing'\n";
        check_web_pick(
            "linux",
            "game.program",
            "input/picked.elf",
            recipe,
            b"\x7fELF",
        );
    }

    const LEGACY_PROJECT: &[u8] = b"[game]\nguest='gb'\ntitle='Pad'\n";

    #[test]
    fn web_profile_keeps_the_worker_cli_and_submits_without_a_process() {
        let profile = crate::platform::profile::Profile::WEB;
        let files = Arc::new(crate::platform::MemFiles::default());
        let request = web_request(&files);
        let builder = Arc::new(Capture::default());
        let mut backend =
            Backend::startup(vec![], profile.cli.map(Into::into), profile.library, None);
        backend.use_builder(builder.clone(), files);
        backend.select_cli(&crate::Manager::default());
        assert_eq!(backend.cli(), Some(std::path::Path::new("relift")));
        backend.submit(&request).unwrap();
        assert!(builder.0.lock().unwrap().is_some());
    }

    #[cfg(unix)]
    #[test]
    fn desktop_profile_pins_a_path_command_across_component_sync() {
        let profile = crate::platform::profile::Profile::DESKTOP;
        let mut backend = Backend::startup(vec![], Some("sh".into()), profile.library, None);
        backend.select_cli(&crate::Manager::default());
        let cli = backend.cli().unwrap();
        assert!(cli.is_absolute() && cli.is_file());
        assert_eq!(cli.file_name().unwrap(), "sh");
    }

    #[test]
    fn web_project_submits_only_the_reviewed_folder() {
        use crate::platform::{Files, MemFiles};
        let files = MemFiles::default();
        let mut request = web_request(&files);
        request.commands.remove(0);
        request.project = "input/chosen".into();
        request.source = Some(request.project.clone());
        request.web_jobs = 3;
        files
            .write(&request.project.join("relift.toml"), LEGACY_PROJECT)
            .unwrap();
        files
            .write(&request.project.join("mods/a/data"), b"mod")
            .unwrap();
        files
            .write("input/chosen-other/relift.toml".as_ref(), b"other")
            .unwrap();
        let builder = std::sync::Arc::new(Capture::default());
        let mut backend = Backend::new(vec![], None);
        backend.use_builder(builder.clone(), std::sync::Arc::new(files));
        backend.submit(&request).unwrap();
        let call = builder.0.lock().unwrap().take().unwrap();
        assert_eq!(call.jobs, 3);
        assert!(call.originals.is_empty());
        assert_eq!(
            call.input,
            crate::platform::BuildInput::Project(vec![
                ("mods/a/data".into(), b"mod".to_vec()),
                ("relift.toml".into(), LEGACY_PROJECT.to_vec()),
            ])
        );
    }

    #[test]
    fn web_project_from_single_picker_never_sends_other_picks() {
        use crate::platform::{BuildInput, Files, MemFiles};
        let files = MemFiles::default();
        let mut request = web_request(&files);
        request.commands.remove(0);
        request.project = "./input".into();
        request.source = Some(request.project.clone());
        files
            .write("input/relift.toml".as_ref(), LEGACY_PROJECT)
            .unwrap();
        files.write("input/other/mod".as_ref(), b"private").unwrap();
        let builder = std::sync::Arc::new(Capture::default());
        let mut backend = Backend::new(vec![], None);
        backend.use_builder(builder.clone(), std::sync::Arc::new(files));
        backend.submit(&request).unwrap();
        let call = builder.0.lock().unwrap().take().unwrap();
        assert!(call.originals.is_empty());
        assert_eq!(
            call.input,
            BuildInput::Project(vec![("relift.toml".into(), LEGACY_PROJECT.to_vec())])
        );
    }

    #[test]
    fn web_project_requires_its_own_manifest_before_queueing() {
        use crate::platform::{Files, MemFiles};
        let files = MemFiles::default();
        let mut request = web_request(&files);
        request.commands.remove(0);
        request.source = None;
        request.project = "input/chosen".into();
        files
            .write(&request.project.join("nested/relift.toml"), b"other")
            .unwrap();
        let builder = std::sync::Arc::new(Capture::default());
        let mut backend = Backend::new(vec![], None);
        backend.use_builder(builder.clone(), std::sync::Arc::new(files));
        assert!(backend
            .submit(&request)
            .unwrap_err()
            .contains("relift.toml"));
        assert!(backend.jobs().is_empty());
        assert!(builder.0.lock().unwrap().is_none());
    }

    #[test]
    fn web_project_output_uses_a_single_title_leaf_and_keeps_duplicate_titles_separate() {
        use crate::platform::{BuildEvent, Files, MemFiles};
        use std::sync::Arc;
        struct Built(Vec<u8>);
        impl crate::platform::Builder for Built {
            fn start(
                &self,
                _: crate::platform::BuildCall,
            ) -> Box<dyn crate::platform::PendingBuild> {
                Box::new(Feed(vec![BuildEvent::Done {
                    compiler_sha256: crate::web_library::hash(b"compiler"),
                    program: self.0.clone(),
                    notices: None,
                }]))
            }
        }
        let files = MemFiles::default();
        let mut backend = Backend::new(vec![], None);
        let mut published = Vec::new();
        for (i, (title, leaf)) in [
            ("Lake Circuit 1.2", "Lake Circuit 1.2.wasm"),
            ("Lake Circuit 1.2", "Lake Circuit 1.2.wasm"),
            (r"島: A/B\C!", "島_ A_B_C!.wasm"),
        ]
        .into_iter()
        .enumerate()
        {
            let mut request = web_request(&files);
            request.commands.remove(0);
            request.project = format!("input/project-{i}").into();
            request.source = Some(request.project.clone());
            request.title = title.into();
            let recipe = format!("[game]\nguest='nds'\ntitle='{title}'\n# edition {i}\n");
            files
                .write(&request.project.join("relift.toml"), recipe.as_bytes())
                .unwrap();
            let program = format!("edition {i}").into_bytes();
            backend.use_builder(Arc::new(Built(program.clone())), Arc::new(files.clone()));
            let id = backend.submit(&request).unwrap();
            backend.poll_games();
            let out = backend.job(id).unwrap().progress.executable.unwrap();
            assert_eq!(out.file_name().unwrap(), leaf);
            let key = out
                .strip_prefix("library")
                .unwrap()
                .iter()
                .next()
                .unwrap()
                .to_str()
                .unwrap();
            published.push((key.to_owned(), title, program));
        }
        assert_eq!(crate::web_library::entries(&files).len(), published.len());
        for (key, title, program) in published {
            let game = crate::web_library::open(&files, &key).unwrap();
            assert_eq!(game.title, title);
            assert_eq!(game.program, program);
        }
    }

    mod browser_library_mods;

    fn saved_browser_build(
        guest: &str,
        kind: crate::platform::BuildKind,
        bundled: &str,
        options: Option<&str>,
    ) -> (Backend, String, Arc<crate::platform::MemFiles>) {
        use crate::platform::{BuildCall, BuildInput, Files, MemFiles};
        use std::path::Path;
        let files = Arc::new(MemFiles::default());
        let source = Path::new("input/project");
        let recipe = format!("[game]\nguest='{guest}'\n{bundled}");
        files
            .write(&source.join("relift.toml"), recipe.as_bytes())
            .unwrap();
        if let Some(json) = options {
            files
                .write(&source.join(".relift-mods/options.json"), json.as_bytes())
                .unwrap();
        }
        let call = BuildCall {
            guest: Some(guest.into()),
            kind,
            input: BuildInput::Project(vec![("relift.toml".into(), recipe.into_bytes())]),
            originals: BTreeMap::new(),
            jobs: 1,
        };
        crate::web_library::Pending::capture(files.as_ref(), source, "Demo", &call)
            .publish(files.as_ref(), Path::new("demo.wasm"), b"program", None)
            .unwrap()
            .try_recv()
            .unwrap()
            .unwrap();
        files.remove(source).unwrap();
        assert!(!files.is_dir(source));
        let mut backend = Backend::new(vec![], None);
        backend.use_builder(Arc::new(Scripted(Mutex::default())), files.clone());
        let id = backend.entries().pop().unwrap().id;
        assert!(backend.project(&id).is_none());
        (backend, id, files)
    }

    #[test]
    fn browser_compiler_changed_tracks_the_selected_generation() {
        use crate::platform::{BuildEvent, Files, MemFiles};
        // Two WASI compiler payloads that produced byte-identical programs.
        let old = "3bf8982a6137f7da5f4e8903d6c9dbc312239af0ed27ef8d0bd5a88f899d4632";
        let new = "649ce9a905e897c31dd17b4e69e967e603d736c46fb9e6a5d3472b1eba741c04";
        let files = Arc::new(MemFiles::default());
        let mut backend = Backend::new(vec![], None);
        let publish = |backend: &mut Backend, digest: &str| {
            let event = BuildEvent::Done {
                compiler_sha256: digest.into(),
                program: b"same program".to_vec(),
                notices: None,
            };
            backend.use_builder(Arc::new(Scripted(Mutex::new(vec![event]))), files.clone());
            let job = backend.submit(&web_request(&files)).unwrap();
            backend.poll_games();
            assert_eq!(backend.entries().len(), 1);
            assert_eq!(backend.entries()[0].id, "pad");
            backend
                .job(job)
                .unwrap()
                .progress
                .executable
                .clone()
                .unwrap()
        };
        let first = publish(&mut backend, old);
        let path = std::path::Path::new("library/pad/build/browser.json");
        let before = files.read(path).unwrap();
        assert_eq!(
            backend.browser_compiler_changed("pad", new).unwrap(),
            Some(true)
        );
        assert_eq!(
            backend.browser_compiler_changed("pad", old).unwrap(),
            Some(false)
        );
        for invalid in [String::new(), new.to_uppercase(), "g".repeat(64)] {
            assert_eq!(
                backend
                    .browser_compiler_changed("pad", &invalid)
                    .unwrap_err()
                    .kind(),
                io::ErrorKind::InvalidInput
            );
        }
        assert_eq!(files.read(path).unwrap(), before);
        assert_eq!(
            crate::web_library::open(files.as_ref(), "pad")
                .unwrap()
                .program,
            b"same program"
        );
        assert_ne!(first, publish(&mut backend, new));
        assert_eq!(
            backend.browser_compiler_changed("pad", new).unwrap(),
            Some(false)
        );
    }

    #[test]
    fn browser_compiler_changed_leaves_legacy_builds_playable_offline() {
        let digest = crate::web_library::hash(b"compiler");
        let native = Backend::new(vec![], None);
        assert_eq!(
            native.browser_compiler_changed("demo", &digest).unwrap(),
            None
        );
        let (backend, id, files) =
            saved_browser_build("gb", crate::platform::BuildKind::Game, "", None);
        assert_eq!(
            backend.browser_compiler_changed(&id, &digest).unwrap(),
            None
        );
        assert_eq!(
            crate::web_library::open(files.as_ref(), &id)
                .unwrap()
                .program,
            b"program"
        );
        assert!(backend
            .browser_compiler_changed("missing", &digest)
            .is_err());
    }

    #[test]
    fn browser_artwork_follows_the_verified_program_without_picker_files() {
        use crate::platform::{Files, MemFiles};
        use std::path::Path;
        let files = Arc::new(MemFiles::default());
        let root = Path::new("library/demo/build");
        let mut info = relift_info::Info::new("test");
        info.identity.icon = Some(gray_icon(2));
        let doc = info.to_bytes();
        // wasm-ld puts .relift_info in its own active data segment.
        let leb = |n: usize| {
            assert!((128..16384).contains(&n));
            [n as u8 | 128, (n >> 7) as u8]
        };
        let mut program = b"\0asm\x01\0\0\0\x05\x03\x01\0\x01\x0b".to_vec();
        program.extend(leb(doc.len() + 7));
        program.extend([1, 0, 0x41, 0, 0x0b]);
        program.extend(leb(doc.len()));
        program.extend(doc);
        let path = root.join("old.wasm");
        files.write(&path, &program).unwrap();
        let receipt = serde_json::json!({
            "inputs": {}, "originals": {}, "executable": "old.wasm",
            "program": crate::web_library::hash(&program)
        });
        files
            .write(
                &root.join("browser.json"),
                &serde_json::to_vec(&receipt).unwrap(),
            )
            .unwrap();
        let mut backend = Backend::new(vec![], None);
        backend.use_builder(Arc::new(Scripted(Mutex::default())), files.clone());
        let snapshot = backend.entries_snapshot();
        assert_eq!(snapshot.0[0].title, "old");
        let art = snapshot.artwork("demo").expect("embedded browser icon");
        assert_eq!(art.resolution(), [2, 1]);
        assert!(Arc::ptr_eq(&art, &backend.artwork("demo").unwrap()));
        program.push(0);
        files.write(&path, &program).unwrap();
        assert!(backend.entries_snapshot().artwork("demo").is_none());
        assert!(Arc::ptr_eq(&art, &snapshot.artwork("demo").unwrap()));
    }

    #[test]
    fn browser_mods_read_saved_switches_after_source_removal() {
        use crate::platform::BuildKind;
        let bundled = "[[mods.bundled]]\nname='speed'\nlabel='Fast'\ndefault=true\n";
        for guest in ["gb", "gba", "nds", "n64"] {
            for (options, enabled) in [
                (None, true),
                (Some("{}"), true),
                (Some(r#"{"mod.speed":false}"#), false),
            ] {
                let (backend, id, _) =
                    saved_browser_build(guest, BuildKind::Game, bundled, options);
                let mods = backend
                    .browser_mods(&id)
                    .unwrap()
                    .expect("saved bundled mods");
                assert_eq!(
                    mods.rows().collect::<Vec<_>>(),
                    [("mod.speed", "Fast", enabled)]
                );
            }
        }
    }

    #[test]
    fn browser_mods_require_a_supported_game_with_visible_switches() {
        use crate::platform::BuildKind::{Game, Library};
        let bundled = "[[mods.bundled]]\nname='speed'\n";
        let hidden = "[[mods.bundled]]\nname='base'\nhidden=true\n";
        for (guest, kind, recipe) in [
            ("linux", Game, bundled),
            ("gb", Library, bundled),
            ("nds", Game, ""),
            ("gb", Game, hidden),
        ] {
            let (backend, id, _) = saved_browser_build(guest, kind, recipe, None);
            assert!(
                backend.browser_mods(&id).unwrap().is_none(),
                "{guest}: {recipe}"
            );
        }
        let native = Backend::new(vec![], None);
        assert!(native.browser_mods("demo").unwrap().is_none());
    }

    #[derive(Default)]
    struct Delayed(Mutex<Option<crate::platform::CommitDone>>);
    impl crate::platform::Store for Delayed {
        fn commit(&self, _: &[crate::platform::FileChange], done: crate::platform::CommitDone) {
            *self.0.lock().unwrap() = Some(done);
        }
        fn put(&self, _: &std::path::Path, _: &[u8]) {}
        fn delete(&self, _: &std::path::Path) {}
    }

    #[test]
    fn save_browser_mods_waits_for_the_store_and_forwards_its_result() {
        use crate::platform::{BuildKind, DurableFiles};
        use std::sync::mpsc::TryRecvError;

        let bundled = "[[mods.bundled]]\nname='speed'\ndefault=true\n";
        for guest in ["gb", "gba", "nds", "n64"] {
            let (mut backend, id, mem) = saved_browser_build(guest, BuildKind::Game, bundled, None);
            let store = Arc::new(Delayed::default());
            let files = Arc::new(DurableFiles::new(
                (*mem).clone(),
                store.clone(),
                ["library"],
            ));
            backend.use_builder(Arc::new(Scripted(Mutex::default())), files);
            let enabled = || {
                let mods = backend.browser_mods(&id).unwrap().unwrap();
                let (_, _, on) = mods.rows().next().unwrap();
                on
            };
            for success in [false, true] {
                let saved = backend
                    .save_browser_mods(&id, br#"{"mod.speed":false}"#)
                    .unwrap();
                assert!(matches!(saved.try_recv(), Err(TryRecvError::Empty)));
                assert!(enabled());
                let done = store.0.lock().unwrap().take().unwrap();
                if success {
                    done(Ok(()));
                    let path = saved.try_recv().unwrap().unwrap();
                    assert!(path.ends_with("demo.wasm"));
                    assert!(!enabled());
                } else {
                    done(Err(io::Error::other("quota")));
                    assert_eq!(saved.try_recv().unwrap().unwrap_err().to_string(), "quota");
                    assert!(enabled());
                }
            }
        }
    }

    #[test]
    fn save_browser_mods_accepts_nested_switches_not_the_entire_values_file() {
        use crate::platform::{BuildKind, Files, MemFiles};
        use serde_json::{json, Value};
        use std::path::Path;

        let recipe = "[[mods.bundled]]\nname='speed'\n\
                      [[mods.bundled]]\nname='turbo'\nmod='speed'\n";
        let initial = r#"{"picture.upscaler":"xess"}"#;
        let (backend, id, _) = saved_browser_build("gb", BuildKind::Game, recipe, Some(initial));
        let mods = backend.browser_mods(&id).unwrap().unwrap();
        let turbo = mods
            .saved
            .catalog
            .iter()
            .find(|m| m.key == "mod.speed")
            .unwrap()
            .options
            .iter()
            .find(|opt| opt.key == "mod.turbo")
            .unwrap();
        let files = Arc::new(MemFiles::default());
        let root = Path::new("snapshot");
        files
            .write(&root.join(".relift-mods/options.json"), initial.as_bytes())
            .unwrap();
        let mut values = crate::options::Values::open_in(files.clone(), root).unwrap();
        values.set(turbo, true.into()).unwrap();
        let mixed = files.read(values.path()).unwrap();
        let expected = json!({"mod.turbo":true, "picture.upscaler":"xess"});
        assert_eq!(serde_json::from_slice::<Value>(&mixed).unwrap(), expected);
        assert!(backend.save_browser_mods(&id, &mixed).is_err());
        backend
            .save_browser_mods(&id, br#"{"mod.turbo":true}"#)
            .unwrap()
            .try_recv()
            .unwrap()
            .unwrap();
        let after = backend.browser_mods(&id).unwrap().unwrap();
        let saved = after.saved.options.unwrap();
        assert_eq!(serde_json::from_slice::<Value>(&saved).unwrap(), expected);
    }

    #[test]
    fn save_browser_mods_reports_immediate_errors() {
        let native = Backend::new(vec![], None);
        assert_eq!(
            native.save_browser_mods("demo", b"{}").unwrap_err().kind(),
            io::ErrorKind::Unsupported
        );
        let bundled = "[[mods.bundled]]\nname='speed'\n";
        let (backend, id, _) =
            saved_browser_build("gb", crate::platform::BuildKind::Game, bundled, None);
        let err = backend
            .save_browser_mods(&id, br#"{"mod.unknown":true}"#)
            .unwrap_err();
        assert_eq!(err.kind(), io::ErrorKind::InvalidInput);
        assert!(err.to_string().contains("mod.unknown"));
    }

    #[test]
    fn web_build_waits_for_the_library_commit() {
        use crate::platform::{BuildEvent, DurableFiles, MemFiles};
        use std::{
            io,
            sync::{Arc, Mutex},
        };
        for success in [true, false] {
            let store = Arc::new(Delayed::default());
            let mem = MemFiles::default();
            let files = Arc::new(DurableFiles::new(mem.clone(), store.clone(), ["library"]));
            let builder = Arc::new(Scripted(Mutex::new(vec![BuildEvent::Done {
                compiler_sha256: crate::web_library::hash(b"compiler"),
                program: b"\0asm built".to_vec(),
                notices: None,
            }])));
            let mut backend = Backend::new(vec![], None);
            backend.use_builder(builder, files.clone());
            let id = backend.submit(&web_request(&mem)).unwrap();
            backend.poll_games();
            assert_eq!(backend.job(id).unwrap().state(), &JobState::Active);
            assert!(backend.job(id).unwrap().progress.executable.is_none());
            assert!(crate::web_library::entries(files.as_ref()).is_empty());
            let done = store.0.lock().unwrap().take().unwrap();
            done(if success {
                Ok(())
            } else {
                Err(io::Error::other("quota"))
            });
            backend.poll_games();
            let job = backend.job(id).unwrap();
            assert_eq!(job.progress.executable.is_some(), success);
            assert_eq!(
                crate::web_library::entries(files.as_ref()).len(),
                usize::from(success)
            );
            if success {
                assert_eq!(job.state(), &JobState::Done);
            } else {
                assert!(matches!(job.state(), JobState::Failed(e) if e.contains("quota")));
            }
        }
    }

    #[test]
    fn a_web_build_runs_in_the_builder_and_lands_its_wasm_in_files() {
        use crate::platform::{BuildEvent, Files, MemFiles};
        let files = MemFiles::default();
        let builder = std::sync::Arc::new(Scripted(std::sync::Mutex::new(vec![
            BuildEvent::Log("Preparing tools".into()),
            BuildEvent::Done {
                compiler_sha256: crate::web_library::hash(b"compiler"),
                program: b"\0asm built".to_vec(),
                notices: Some(b"Fixture bundled notice".to_vec()),
            },
        ])));
        let mut backend = Backend::new(vec![], None);
        backend.use_builder(builder, std::sync::Arc::new(files.clone()));
        let id = backend.submit(&web_request(&files)).unwrap();
        let state = |b: &Backend| b.job(id).unwrap().state().clone();
        assert_eq!(state(&backend), JobState::Active);
        backend.poll_games();
        assert_eq!(state(&backend), JobState::Active);
        assert_eq!(
            backend
                .job(id)
                .unwrap()
                .progress
                .lines
                .back()
                .map(String::as_str),
            Some("Preparing tools")
        );
        backend.poll_games();
        assert_eq!(state(&backend), JobState::Done);
        let out = backend
            .job(id)
            .unwrap()
            .progress
            .executable
            .clone()
            .unwrap();
        assert!(out.starts_with("library/pad/build"));
        assert!(out.ends_with("pad.wasm"));
        let record: serde_json::Value = serde_json::from_slice(
            &files
                .read(std::path::Path::new("library/pad/build/browser.json"))
                .unwrap(),
        )
        .unwrap();
        assert_eq!(
            record["compiler_sha256"],
            crate::web_library::hash(b"compiler")
        );
        assert_eq!(
            crate::web_library::open(&files, "pad").unwrap().program,
            b"\0asm built"
        );
        assert_eq!(files.read(&out).unwrap(), b"\0asm built");
        assert_eq!(
            files
                .read(&out.with_file_name("licenses").join("runtime-NOTICES"))
                .unwrap(),
            b"Fixture bundled notice"
        );
    }

    #[test]
    fn a_failed_web_build_fails_its_job_with_the_reason() {
        use crate::platform::{BuildEvent, MemFiles};
        let files = MemFiles::default();
        let builder =
            std::sync::Arc::new(Scripted(std::sync::Mutex::new(vec![BuildEvent::Failed(
                "clang: boom".into(),
            )])));
        let mut backend = Backend::new(vec![], None);
        backend.use_builder(builder, std::sync::Arc::new(files.clone()));
        let id = backend.submit(&web_request(&files)).unwrap();
        backend.poll_games();
        assert_eq!(
            backend.job(id).unwrap().state(),
            &JobState::Failed("clang: boom".into())
        );
    }

    #[test]
    fn a_runtime_line_from_the_builder_names_the_pack_the_build_used() {
        use crate::platform::{BuildEvent, MemFiles};
        let files = MemFiles::default();
        let builder = std::sync::Arc::new(Scripted(std::sync::Mutex::new(vec![BuildEvent::Log(
            "runtime: Game Boy runtime 0.1.0 · wasm32-wasip1 pack".into(),
        )])));
        let mut backend = Backend::new(vec![], None);
        backend.use_builder(builder, std::sync::Arc::new(files.clone()));
        let id = backend.submit(&web_request(&files)).unwrap();
        backend.poll_games();
        let job = backend.job(id).unwrap();
        assert_eq!(
            job.request.unwrap().runtime,
            "Game Boy runtime 0.1.0 · wasm32-wasip1 pack"
        );
        assert!(
            job.progress.lines.is_empty(),
            "a status line, not build log"
        );
    }

    #[derive(Clone)]
    struct Held {
        seen: std::sync::Arc<std::sync::Mutex<Vec<String>>>,
        ack: std::sync::Arc<std::sync::atomic::AtomicBool>,
    }
    impl crate::platform::PendingBuild for Held {
        fn poll(&mut self) -> Vec<crate::platform::BuildEvent> {
            vec![crate::platform::BuildEvent::Log("progress: 3 of 12".into())]
        }
        fn pause(&mut self, on: bool) {
            self.seen.lock().unwrap().push(format!("pause {on}"));
        }
        fn held(&self) -> bool {
            self.ack.load(std::sync::atomic::Ordering::Relaxed)
        }
        fn cancel(&mut self) {
            self.seen.lock().unwrap().push("cancel".into());
        }
    }

    struct HeldBuilder(Held);

    impl crate::platform::Builder for HeldBuilder {
        fn start(&self, _: crate::platform::BuildCall) -> Box<dyn crate::platform::PendingBuild> {
            Box::new(self.0.clone())
        }
    }

    #[test]
    fn a_browser_waiting_build_starts_in_user_order_after_the_live_build() {
        use crate::platform::MemFiles;
        let files = MemFiles::default();
        let request = web_request(&files);
        let held = Held {
            seen: Default::default(),
            ack: Default::default(),
        };
        let mut backend = Backend::new(vec![], None);
        backend.use_builder(Arc::new(HeldBuilder(held)), Arc::new(files));
        let first = backend.submit(&request).unwrap();
        let second = backend.submit(&request).unwrap();
        let third = backend.submit(&request).unwrap();
        let active =
            |backend: &Backend| backend.building.iter().map(|job| job.0).collect::<Vec<_>>();
        assert_eq!(
            active(&backend),
            [first],
            "waiting builds must not start a browser Worker"
        );
        assert_eq!(*backend.job(second).unwrap().state(), JobState::Waiting);
        assert_eq!(*backend.job(third).unwrap().state(), JobState::Waiting);
        backend.move_job_up(third);
        backend.cancel_job(first);
        backend.poll_games();
        assert_eq!(active(&backend), [third]);
        assert_eq!(*backend.job(second).unwrap().state(), JobState::Waiting);
    }

    #[cfg(unix)]
    #[test]
    fn a_native_build_holds_the_process_group_resumes_and_cancels() {
        use crate::jobs::BuildPause;
        use std::time::{Duration, Instant};

        let scratch = tempfile::tempdir().unwrap();
        let beats = scratch.path().join("beats");
        let mut backend = Backend::new(vec![], Some("/bin/sh".into()));
        let id = backend.enqueue(
            "pulse",
            "",
            &[
                "sh".into(),
                "-c".into(),
                "sh -c 'while :; do printf x >> \"$1\"; sleep .02; done' child \"$1\" & wait"
                    .into(),
                "shell".into(),
                beats.to_str().unwrap().into(),
            ],
        );
        struct CleanWorker {
            task: Option<crate::platform::tasks::Task<()>>,
            cancel: std::sync::Arc<std::sync::atomic::AtomicBool>,
        }
        impl Drop for CleanWorker {
            fn drop(&mut self) {
                if let Some(task) = self.task.take() {
                    self.cancel
                        .store(true, std::sync::atomic::Ordering::Release);
                    let _ = task.join();
                }
            }
        }
        let mut worker = CleanWorker {
            task: backend.start_worker(),
            cancel: backend.cancel.clone(),
        };
        let until = |test: &dyn Fn() -> bool, reason| {
            let deadline = Instant::now() + Duration::from_secs(3);
            while !test() {
                assert!(Instant::now() < deadline, "{reason}");
                std::thread::yield_now();
            }
        };
        let bytes = || std::fs::metadata(&beats).map_or(0, |m| m.len());
        let held = |backend: &Backend| backend.job(id).unwrap().progress.pause == BuildPause::Held;
        until(&|| bytes() > 0, "fixture child never wrote its heartbeat");
        backend.pause_job(id, true);
        until(
            &|| held(&backend),
            "native worker never acknowledged the requested hold",
        );
        let (tx, rx) = std::sync::mpsc::channel::<()>();
        assert!(rx.recv_timeout(Duration::from_millis(40)).is_err());
        let stopped = bytes();
        assert!(rx.recv_timeout(Duration::from_millis(180)).is_err());
        assert_eq!(bytes(), stopped, "the child process ran during a hold");
        drop(tx);
        backend.pause_job(id, false);
        until(&|| bytes() > stopped, "resume did not release the child");
        backend.pause_job(id, true);
        until(&|| held(&backend), "the second hold was not acknowledged");
        backend.cancel_job(id);
        worker.task.take().unwrap().join().unwrap();
        assert_eq!(*backend.job(id).unwrap().state(), JobState::Cancelled);
    }

    #[cfg(windows)]
    #[test]
    #[ignore]
    fn windows_build_cpu_fixture() {
        use std::process::Stdio;
        let exe = std::env::current_exe().unwrap();
        if exe.file_name().unwrap() != "cpu-fixture.exe" {
            return;
        }
        let dir = exe.parent().unwrap();
        let child = if std::env::var_os("RELIFT_TEST_CPU_LEAF").is_none() {
            let child = relift_proc::command(&exe)
                .args([
                    "--exact",
                    "backend::tests::windows_build_cpu_fixture",
                    "--ignored",
                ])
                .env("RELIFT_TEST_CPU_LEAF", "1")
                .stdout(Stdio::null())
                .stderr(Stdio::null())
                .spawn()
                .unwrap();
            relift_cache::write_if_changed(
                &dir.join("leaf.pid"),
                child.id().to_string().as_bytes(),
            )
            .unwrap();
            relift_cache::write_if_changed(
                &dir.join("root.pid"),
                std::process::id().to_string().as_bytes(),
            )
            .unwrap();
            Some(child)
        } else {
            None
        };
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(30);
        while std::time::Instant::now() < deadline {
            std::hint::spin_loop();
        }
        if let Some(mut child) = child {
            assert!(child.wait().unwrap().success());
        }
    }

    #[cfg(windows)]
    #[test]
    fn a_windows_build_holds_descendant_cpu_resumes_and_cancels() {
        use crate::jobs::BuildPause;
        use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle};
        use std::time::{Duration, Instant};
        use windows_sys::Win32::Foundation::{FILETIME, WAIT_OBJECT_0};
        use windows_sys::Win32::System::Threading::{
            GetProcessTimes, OpenProcess, WaitForSingleObject, PROCESS_QUERY_LIMITED_INFORMATION,
            PROCESS_SYNCHRONIZE,
        };

        let scratch = tempfile::tempdir().unwrap();
        let exe = scratch.path().join("cpu-fixture.exe");
        let current = std::env::current_exe().unwrap();
        if std::fs::hard_link(&current, &exe).is_err() {
            relift_cache::write_if_changed(&exe, &std::fs::read(current).unwrap()).unwrap();
        }
        let mut backend = Backend::new(vec![], Some(exe.clone()));
        let id = backend.enqueue(
            "cpu fixture",
            "",
            &[
                exe.file_name().unwrap().to_string_lossy().into_owned(),
                "--exact".into(),
                "backend::tests::windows_build_cpu_fixture".into(),
                "--ignored".into(),
            ],
        );
        struct CleanWorker {
            task: Option<crate::platform::tasks::Task<()>>,
            cancel: std::sync::Arc<std::sync::atomic::AtomicBool>,
        }
        impl Drop for CleanWorker {
            fn drop(&mut self) {
                if let Some(task) = self.task.take() {
                    self.cancel
                        .store(true, std::sync::atomic::Ordering::Release);
                    let _ = task.join();
                }
            }
        }
        let mut worker = CleanWorker {
            task: backend.start_worker(),
            cancel: backend.cancel.clone(),
        };
        let until = |test: &dyn Fn() -> bool, reason| {
            let deadline = Instant::now() + Duration::from_secs(5);
            while !test() {
                assert!(Instant::now() < deadline, "{reason}");
                std::thread::sleep(Duration::from_millis(10));
            }
        };
        let process = |leaf| {
            let path = scratch.path().join(leaf);
            let pid = || std::fs::read_to_string(&path).ok()?.parse::<u32>().ok();
            until(&|| pid().is_some(), "fixture did not report its process ID");
            unsafe {
                let raw = OpenProcess(
                    PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SYNCHRONIZE,
                    0,
                    pid().unwrap(),
                );
                assert!(!raw.is_null(), "{}", std::io::Error::last_os_error());
                OwnedHandle::from_raw_handle(raw)
            }
        };
        let root = process("root.pid");
        let leaf = process("leaf.pid");
        let cpu = |process: &OwnedHandle| {
            let [mut created, mut exited, mut kernel, mut user] = [FILETIME::default(); 4];
            assert_ne!(
                unsafe {
                    GetProcessTimes(
                        process.as_raw_handle(),
                        &mut created,
                        &mut exited,
                        &mut kernel,
                        &mut user,
                    )
                },
                0
            );
            let ticks =
                |t: FILETIME| (u64::from(t.dwHighDateTime) << 32) | u64::from(t.dwLowDateTime);
            ticks(kernel) + ticks(user)
        };
        let times = || [cpu(&root), cpu(&leaf)];
        let advances =
            |before: [u64; 2]| times().into_iter().zip(before).all(|(now, old)| now > old);
        let held = |backend: &Backend| backend.job(id).unwrap().progress.pause == BuildPause::Held;
        let running = times();
        until(
            &|| advances(running),
            "both fixture processes must consume CPU before pause",
        );
        assert!(
            backend.can_pause_job(id),
            "Windows native jobs must expose Pause"
        );
        backend.pause_job(id, true);
        until(
            &|| held(&backend),
            "Windows worker did not acknowledge Pause",
        );
        std::thread::sleep(Duration::from_millis(50));
        let stopped = times();
        std::thread::sleep(Duration::from_millis(250));
        assert_eq!(
            times(),
            stopped,
            "root or descendant consumed CPU while paused"
        );
        eprintln!("root and descendant CPU ticks unchanged during pause: {stopped:?}");
        backend.pause_job(id, false);
        until(
            &|| advances(stopped),
            "Resume did not restart both processes",
        );
        eprintln!(
            "root and descendant CPU ticks advanced after resume: {:?}",
            times()
        );
        backend.pause_job(id, true);
        until(
            &|| held(&backend),
            "Windows worker did not acknowledge the second Pause",
        );
        backend.cancel_job(id);
        for process in [&root, &leaf] {
            assert_eq!(
                unsafe { WaitForSingleObject(process.as_raw_handle(), 5000) },
                WAIT_OBJECT_0
            );
        }
        worker.task.take().unwrap().join().unwrap();
        assert_eq!(*backend.job(id).unwrap().state(), JobState::Cancelled);
    }

    #[test]
    fn a_web_build_pauses_and_resumes_between_steps_and_cancels() {
        use crate::{jobs::BuildPause, platform::MemFiles};
        let files = MemFiles::default();
        let seen: std::sync::Arc<std::sync::Mutex<Vec<String>>> = Default::default();
        let ack: std::sync::Arc<std::sync::atomic::AtomicBool> = Default::default();
        let mut backend = Backend::new(vec![], None);
        backend.use_builder(
            std::sync::Arc::new(HeldBuilder(Held {
                seen: seen.clone(),
                ack: ack.clone(),
            })),
            std::sync::Arc::new(files.clone()),
        );
        let id = backend.submit(&web_request(&files)).unwrap();
        backend.poll_games();
        let progress = backend.job(id).unwrap().progress;
        assert_eq!(
            progress
                .stage
                .as_ref()
                .and_then(crate::jobs::Stage::fraction),
            Some(0.25),
        );
        assert!(progress.stage_started.is_some());
        let state = |backend: &Backend| backend.job(id).unwrap().progress.pause;
        assert_eq!(state(&backend), BuildPause::Running);
        backend.pause_job(id, true);
        assert_eq!(state(&backend), BuildPause::Requested);
        backend.poll_games();
        assert_eq!(state(&backend), BuildPause::Requested);
        ack.store(true, std::sync::atomic::Ordering::Relaxed);
        backend.poll_games();
        assert_eq!(state(&backend), BuildPause::Held);
        backend.pause_job(id, false);
        backend.poll_games();
        assert_eq!(
            state(&backend),
            BuildPause::Running,
            "ignore any stale hold on resume"
        );
        backend.cancel_job(id);
        assert_eq!(
            *seen.lock().unwrap(),
            ["pause true", "pause false", "cancel"]
        );
        assert_eq!(backend.job(id).unwrap().state(), &JobState::Cancelled);
    }
}
