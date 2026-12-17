//! Real backend behind the UI interface: a library scanned from explicit paths and a build
//! queue run by a worker thread through one explicit trusted CLI. No fake data.
use std::collections::BTreeMap;
use std::fs::File;
use std::io::{self, Read, Seek, SeekFrom};
use std::path::PathBuf;
use std::sync::atomic::AtomicBool;
use std::sync::{Arc, Mutex, OnceLock};

use base64::{engine::general_purpose::STANDARD, Engine};
use egui::ColorImage;

use crate::jobs::{BuildQueue, JobState};
use crate::library::{Entry, LibrarySource};
use crate::queue::{QueueEvent, QueueSink};
use crate::scan::{self, Library};
use crate::worker::CliAdapter;

/// Builds that may run at the same time; the rest wait in the queue.
const CONCURRENT_BUILDS: usize = 2;

pub struct Backend {
    pub extra_libraries: Option<PathBuf>,
    paths: Vec<PathBuf>,
    catalog: Arc<Catalog>,
    queue: Arc<Mutex<BuildQueue>>,
    explicit_cli: bool,
    cli: Option<PathBuf>,
    cancel: Arc<AtomicBool>,
    running: BTreeMap<String, std::process::Child>,
    /// Every request the UI raised, for inspection and tests.
    pub events: Vec<QueueEvent>,
}

impl Backend {
    /// Scans `paths` (directories or binaries) now.
    pub fn new(paths: Vec<PathBuf>, cli: Option<PathBuf>) -> Self {
        let catalog = Arc::new(Catalog::scan(&paths));
        Self {
            extra_libraries: None,
            paths,
            catalog,
            queue: Arc::new(Mutex::new(BuildQueue::with_limit(CONCURRENT_BUILDS))),
            explicit_cli: cli.is_some(),
            cli: cli.map(|p| {
                if p.is_relative() && p.components().count() > 1 {
                    std::path::absolute(&p).unwrap_or(p)
                } else {
                    p
                }
            }),
            cancel: Arc::default(),
            running: BTreeMap::new(),
            events: Vec::new(),
        }
    }
    /// Reap finished games without blocking the window event loop.
    pub fn poll_games(&mut self) {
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
        let doc = scan::read_document(&mut image).map_err(io::Error::other)?;
        if relift_info::Info::from_bytes(&doc).map_err(io::Error::other)? != build.info {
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
            .args(crate::options::launch_args(&path))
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
        if !self.explicit_cli && self.cli() != components.installed_cli() {
            self.cli = components.installed_cli().map(Into::into);
        }
    }

    /// The explicit or installed relift binary, if any.
    pub fn cli(&self) -> Option<&std::path::Path> {
        self.cli.as_deref()
    }
    pub fn rescan(&mut self) {
        self.catalog = Arc::new(Catalog::scan(&self.paths));
    }
    pub fn library(&self) -> &Library {
        &self.catalog.lib
    }
    pub fn queue(&self) -> Arc<Mutex<BuildQueue>> {
        self.queue.clone()
    }
    /// Enqueues a CLI invocation (`invocation[0]` must be the CLI's file name).
    pub fn enqueue(&self, game: &str, version: &str, invocation: &[String]) -> crate::jobs::JobId {
        self.queue
            .lock()
            .unwrap()
            .enqueue(game, version, invocation, &[])
    }
    pub fn stop_builds(&self) {
        self.cancel
            .store(true, std::sync::atomic::Ordering::Release);
    }
    /// Runs queued jobs on worker threads, up to `CONCURRENT_BUILDS` at once, until none is ready.
    pub fn start_worker(&self) -> Option<std::thread::JoinHandle<()>> {
        let cli = self.cli.clone()?;
        let (q, cancel) = (self.queue.clone(), self.cancel.clone());
        Some(std::thread::spawn(move || loop {
            let (id, job) = {
                let mut g = q.lock().unwrap();
                let Some(id) = g.start_next() else { break };
                let job = g.job_mut(id).expect("started job");
                job.progress.started = Some(std::time::Instant::now());
                (id, job.clone())
            };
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
            let library = job.request.as_ref().and_then(|r| r.library.as_ref());
            let built = library.map(|project| project.capture(&cli)).transpose();
            let mut receipt = None;
            let mut host_result = None;
            for (index, args) in commands.iter().enumerate() {
                if let Err(e) = &built {
                    result = JobState::Failed(e.to_string());
                    break;
                }
                if cancelled() {
                    result = JobState::Cancelled;
                    break;
                }
                let mut ad = CliAdapter::new(&cli);
                if let Some(request) = &job.request {
                    let queue = q.clone();
                    let host = request.host_dir.clone();
                    let local = args.windows(2).any(|w| w == ["--target", "host"]);
                    if let Some(inputs) = request.inputs.as_ref().filter(|_| local) {
                        match crate::rebuild::Receipt::capture(
                            &cli,
                            &request.project,
                            inputs.clone(),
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
                            if let Some(output) = line.strip_prefix("output: ").filter(|_| local) {
                                let path = PathBuf::from(output);
                                if host.is_some() && path.parent() == host.as_deref() {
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
                    Ok(Some((_, rep))) => match single.jobs()[0].state() {
                        JobState::Failed(message) => JobState::Failed(format!(
                            "{message}: {}",
                            String::from_utf8_lossy(&rep.stderr).trim()
                        )),
                        state => state.clone(),
                    },
                    _ => JobState::Failed("Could not start relift.".into()),
                };
                if result == JobState::Done && args.windows(2).any(|w| w == ["--target", "host"]) {
                    host_result = Some(q.lock().unwrap().job(id).unwrap().progress.clone());
                }
                if result != JobState::Done {
                    break;
                }
            }
            if result == JobState::Done && !cancelled() {
                if let (Some(project), Ok(Some(before))) = (library, built) {
                    if let Err(e) = project.publish(&before) {
                        result = JobState::Failed(e.to_string());
                    }
                }
                if let (Some(request), Some(current)) = (&job.request, host_result) {
                    match publish_host(request, &current).and_then(|exe| {
                        if let Some(receipt) = receipt {
                            receipt.publish(&request.project)?;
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
            g.job_mut(id).unwrap().progress.finished = Some(std::time::Instant::now());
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

fn publish_host(
    request: &crate::BuildRequest,
    progress: &crate::jobs::Progress,
) -> io::Result<Option<PathBuf>> {
    let source = request
        .host_dir
        .as_deref()
        .ok_or_else(|| io::Error::other("missing build directory"))?;
    let target = request.project.join("build/host");
    std::fs::create_dir_all(&target)?;
    let source = source.canonicalize()?;
    let publish = |path: &std::path::Path| -> io::Result<PathBuf> {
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
        if dest != path {
            use std::io::Write;
            if dest.is_symlink() {
                return Err(io::Error::other("output cannot be a symbolic link"));
            }
            let mut input = File::open(path)?;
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
        Ok(dest)
    };
    let package = progress
        .lines
        .iter()
        .rev()
        .find_map(|s| s.strip_prefix("appimage: "));
    if let Some(p) = package {
        publish(std::path::Path::new(p))?;
    }
    if package.is_none() && progress.executable.is_none() {
        return Err(io::Error::other("relift reported no output"));
    }
    if cfg!(windows) && progress.executable.is_some() {
        crate::publish_notices::copy(&source.join("licenses"), &target.join("licenses"))?;
    }
    progress.executable.as_deref().map(publish).transpose()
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
    fn project(&self, id: &str) -> Option<PathBuf> {
        self.catalog.project(id)
    }
    fn artwork(&self, id: &str) -> Option<Arc<ColorImage>> {
        self.catalog.artwork(id)
    }

    fn entries(&self) -> Vec<Entry> {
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

impl QueueSink for Backend {
    fn submit(&mut self, request: &crate::BuildRequest) -> Result<crate::JobId, String> {
        let cli = self
            .cli
            .as_ref()
            .and_then(|p| p.file_name())
            .ok_or("Select a relift executable.")?;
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
            queue.job_mut(id).unwrap().request = Some(request.clone());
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
    fn cancel_job(&mut self, id: crate::JobId) {
        let _ = self.queue.lock().unwrap().request_cancel(id);
    }
    fn register_output(&mut self, path: &std::path::Path) -> Option<(String, Option<String>)> {
        if !self.paths.iter().any(|p| p == path) {
            self.paths.push(path.to_owned());
        }
        self.rescan();
        self.library()
            .entries
            .iter()
            .find(|entry| entry.latest().path == path)
            .map(|entry| {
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
            if let Err(error) = self.launch(id) {
                eprintln!("cannot launch {id}: {error}");
            }
        }
        self.events.push(event);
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

/// Entries copied out of the backend so the UI can borrow the sink mutably at the same time.
pub struct Snapshot(pub Vec<Entry>, Arc<Catalog>);
impl LibrarySource for Snapshot {
    fn project(&self, id: &str) -> Option<PathBuf> {
        self.1.project(id)
    }
    fn artwork(&self, id: &str) -> Option<Arc<ColorImage>> {
        self.1.artwork(id)
    }

    fn entries(&self) -> Vec<Entry> {
        self.0.clone()
    }
}
impl Backend {
    pub fn entries_snapshot(&self) -> Snapshot {
        Snapshot(LibrarySource::entries(self), self.catalog.clone())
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
    stamp: Option<FileStamp>,
    entry: usize,
    image: OnceLock<Option<Arc<ColorImage>>>,
}

impl Catalog {
    fn project(&self, id: &str) -> Option<PathBuf> {
        let entry = &self.lib.entries[self.slots.get(id)?.entry];
        crate::rebuild::project(&entry.latest().path).map(PathBuf::from)
    }
    fn scan(paths: &[PathBuf]) -> Self {
        let lib = scan::scan(paths);
        let slots = lib
            .entries
            .iter()
            .enumerate()
            .map(|(entry, game)| {
                let slot = CatalogSlot {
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
    if image.size != [128, 128] {
        return false;
    }
    let paper = egui::Color32::from_gray(240);
    let Some(&ink) = image.pixels.iter().find(|&&p| p != paper) else {
        return false;
    };
    if ink.a() != 255
        || ![ink.r(), ink.g(), ink.b()]
            .iter()
            .all(|v| (64..192).contains(v))
    {
        return false;
    }
    image.pixels.iter().enumerate().all(|(i, &pixel)| {
        let (x, y) = (i % 128, i / 128);
        if !(14..114).contains(&x) || !(14..114).contains(&y) {
            return pixel == paper;
        }
        let cell = (x - 14) / 20;
        let sample = (14 + (y - 14) / 20 * 20) * 128 + 14 + cell.min(4 - cell) * 20;
        (pixel == paper || pixel == ink) && pixel == image.pixels[sample]
    })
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

#[cfg(test)]
mod tests {
    use super::*;
    use relift_info::Icon;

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
    fn reviewed_output_is_published_under_the_project() {
        let project = std::env::temp_dir().join(format!("launcher-publish-{}", std::process::id()));
        let host = project.join("cache/host");
        std::fs::create_dir_all(&host).unwrap();
        let backend = Backend::new(vec![], Some("/bin/sh".into()));
        crate::fixture_file(project.join("relift.toml"), b"[game]\nguest='gb'\n").unwrap();
        let request=crate::BuildRequest {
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
        "#).unwrap();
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
            let _ = ctx.run_ui(raw, |ui| launcher.show(ui, &snapshot, &mut backend));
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
        assert_eq!(image.size, [1024, 1]);
        assert_eq!(
            image.pixels[0],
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
            image.size,
            image.pixels.len()
        );
        assert_eq!(image.pixels.len(), image.width() * image.height());
        assert!(Arc::ptr_eq(&image, &backend.artwork(&entry.id).unwrap()));
    }
}
