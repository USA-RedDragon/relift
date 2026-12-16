//! The download service: a queue of files fetched on worker threads, a few at a time.
//!
//! Every number it reports is measured: bytes that reached the partial file, the elapsed time of
//! this run and the rate those two give. A file is verified against its sha256 when the release
//! provides one, written as `<name>.part` while it downloads (so it can be resumed after a
//! pause, a cancel-then-retry or a restart) and renamed into place only when complete.
use sha2::{Digest, Sha256};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::Arc;
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

/// How many files download at once unless the user chooses otherwise.
pub const DEFAULT_SIMULTANEOUS: usize = 3;
/// The most the selector offers.
pub const MAX_SIMULTANEOUS: usize = 8;
/// A rate is quoted only after this long, so a first burst is never extrapolated.
const RATE_AFTER: Duration = Duration::from_secs(2);

/// One file to fetch.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Item {
    pub name: String,
    pub url: String,
    /// Bytes the release says the file has, when it says.
    pub size: Option<u64>,
    /// Lowercase hex sha256 the release publishes, when it does.
    pub sha256: Option<String>,
    /// Other places with the same bytes, tried in order when `url` fails or its file does not
    /// match the size and checksum.
    pub mirrors: Vec<String>,
    pub dest: PathBuf,
}

/// Where the bytes come from. `open` returns the body starting at byte `start`.
pub trait Transport: Send + Sync + 'static {
    fn open(&self, url: &str, start: u64) -> Result<Box<dyn Read + Send>, String>;
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct DownloadId(pub u64);

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum State {
    Queued,
    Active,
    /// Stopped by the user; the partial file is kept and Resume continues from it.
    Paused,
    /// Told to stop and waiting for its worker to let go of the slot.
    Cancelling,
    Done,
    Failed(String),
    Cancelled,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Why {
    Pause,
    Cancel,
}

enum Outcome {
    Done,
    Stopped,
    Failed(String),
}

struct Entry {
    component: Option<crate::Component>,
    id: DownloadId,
    item: Item,
    state: State,
    got: Arc<AtomicU64>,
    stop: Arc<AtomicBool>,
    why: Why,
    handle: Option<JoinHandle<Outcome>>,
    run_started: Option<Instant>,
    run_base: u64,
}

/// What the UI shows for one file.
#[derive(Clone, Debug, PartialEq)]
pub struct View {
    pub id: DownloadId,
    pub name: String,
    pub state: State,
    pub got: u64,
    pub size: Option<u64>,
    /// Measured bytes per second of this run, once it has run for a couple of seconds.
    pub rate: Option<u64>,
}

pub struct DownloadQueue {
    transport: Arc<dyn Transport>,
    limit: usize,
    entries: Vec<Entry>,
    next: u64,
}

fn part_path(dest: &Path) -> PathBuf {
    let mut name = dest.file_name().unwrap_or_default().to_os_string();
    name.push(".part");
    dest.with_file_name(name)
}

pub(crate) fn sha256_of(path: &Path) -> std::io::Result<String> {
    let mut file = std::fs::File::open(path)?;
    let mut hash = Sha256::new();
    let mut buf = vec![0u8; 1 << 16];
    loop {
        let n = file.read(&mut buf)?;
        if n == 0 {
            break;
        }
        hash.update(&buf[..n]);
    }
    Ok(hash.finalize().iter().map(|b| format!("{b:02x}")).collect())
}

/// How one source went: a verdict, or a failure another source may not share.
enum Attempt {
    Final(Outcome),
    Retry(String),
}

/// Fetches `item` from its address, then from each mirror in turn when a source cannot be
/// reached or sends bytes that fail the size or checksum. A mirror never changes what is
/// accepted: the same size and checksum apply to every source. Runs on a worker thread.
fn run(
    transport: &dyn Transport,
    item: &Item,
    component: Option<&crate::Component>,
    got: &AtomicU64,
    stop: &AtomicBool,
) -> Outcome {
    let mut last = String::new();
    for (n, url) in std::iter::once(&item.url).chain(&item.mirrors).enumerate() {
        if n > 0 {
            let _ = std::fs::remove_file(part_path(&item.dest));
        }
        match run_from(transport, url, item, component, got, stop) {
            Attempt::Final(outcome) => return outcome,
            Attempt::Retry(why) => last = why,
        }
    }
    Outcome::Failed(last)
}

fn run_from(
    transport: &dyn Transport,
    url: &str,
    item: &Item,
    component: Option<&crate::Component>,
    got: &AtomicU64,
    stop: &AtomicBool,
) -> Attempt {
    use Attempt::{Final, Retry};
    let part = part_path(&item.dest);
    let have = std::fs::metadata(&part).map_or(0, |m| m.len());
    // A partial file longer than the whole file cannot be a prefix of it: start again.
    let start = match item.size {
        Some(size) if have > size => 0,
        _ => have,
    };
    got.store(start, Ordering::Relaxed);
    let complete = item.size == Some(start);
    if !complete {
        let mut body = match transport.open(url, start) {
            Ok(b) => b,
            Err(e) => return Retry(e),
        };
        let mut out = match relift_cache::resume_partial(&part, start) {
            Ok(f) => f,
            Err(e) => {
                return Final(Outcome::Failed(format!(
                    "Could not write {}: {e}",
                    part.display()
                )))
            }
        };
        let mut buf = vec![0u8; 1 << 16];
        loop {
            if stop.load(Ordering::Relaxed) {
                return Final(Outcome::Stopped);
            }
            match body.read(&mut buf) {
                Ok(0) => break,
                Ok(n) => {
                    if let Err(e) = out.write_all(&buf[..n]) {
                        return Final(Outcome::Failed(format!("Could not write the file: {e}")));
                    }
                    got.fetch_add(n as u64, Ordering::Relaxed);
                }
                Err(e)
                    if matches!(
                        e.kind(),
                        std::io::ErrorKind::Interrupted | std::io::ErrorKind::WouldBlock
                    ) => {}
                Err(e) => return Retry(format!("The download was interrupted: {e}")),
            }
        }
        if let Err(e) = out.flush() {
            return Final(Outcome::Failed(format!("Could not write the file: {e}")));
        }
    }
    let len = std::fs::metadata(&part).map_or(0, |m| m.len());
    let wrong_size = item.size.is_some_and(|s| s != len);
    let wrong_hash = match (&item.sha256, wrong_size) {
        (Some(want), false) => match sha256_of(&part) {
            Ok(have) => !have.eq_ignore_ascii_case(want),
            Err(e) => return Final(Outcome::Failed(format!("Could not check the file: {e}"))),
        },
        _ => false,
    };
    if wrong_size || wrong_hash {
        // A part that fails its check is never kept: a retry starts from nothing.
        let _ = std::fs::remove_file(&part);
        return Retry(if wrong_hash {
            "The file did not match its checksum, so it was discarded.".into()
        } else {
            "The file is not the size the release lists, so it was discarded.".into()
        });
    }
    if let Some(c) = component {
        let result = crate::components::install::publish(c, &part, &item.dest, stop);
        if result.is_err() && stop.load(Ordering::Relaxed) {
            return Final(Outcome::Stopped);
        }
        let _ = std::fs::remove_file(part);
        return Final(match result {
            Ok(()) => Outcome::Done,
            Err(e) => Outcome::Failed(format!("Could not install {}: {e}", item.name)),
        });
    }
    Final(match std::fs::rename(&part, &item.dest) {
        Ok(()) => Outcome::Done,
        Err(e) => Outcome::Failed(format!("Could not move the file into place: {e}")),
    })
}

impl DownloadQueue {
    pub fn new(transport: Arc<dyn Transport>, limit: usize) -> Self {
        Self {
            transport,
            limit: limit.clamp(1, MAX_SIMULTANEOUS),
            entries: Vec::new(),
            next: 0,
        }
    }

    pub fn limit(&self) -> usize {
        self.limit
    }

    pub fn set_limit(&mut self, limit: usize) {
        self.limit = limit.clamp(1, MAX_SIMULTANEOUS);
        self.tick();
    }

    /// Adds a file at the end of the queue. A file already queued or running is not added twice.
    pub fn add(&mut self, item: Item) -> DownloadId {
        self.enqueue(item, None)
    }

    pub(crate) fn add_component(&mut self, root: &Path, c: &crate::Component) -> DownloadId {
        self.enqueue(crate::components::item(root, c), Some(c.clone()))
    }

    fn enqueue(&mut self, item: Item, component: Option<crate::Component>) -> DownloadId {
        if let Some(e) = self.entries.iter().find(|e| {
            e.item.dest == item.dest
                && matches!(
                    e.state,
                    State::Queued | State::Active | State::Paused | State::Cancelling
                )
        }) {
            return e.id;
        }
        let id = DownloadId(self.next);
        self.next += 1;
        self.entries.push(Entry {
            id,
            item,
            component,
            state: State::Queued,
            got: Arc::new(AtomicU64::new(0)),
            stop: Arc::new(AtomicBool::new(false)),
            why: Why::Pause,
            handle: None,
            run_started: None,
            run_base: 0,
        });
        self.tick();
        id
    }

    fn entry(&mut self, id: DownloadId) -> Option<&mut Entry> {
        self.entries.iter_mut().find(|e| e.id == id)
    }

    /// Stops the file and keeps what it has; Resume continues from there.
    pub fn pause(&mut self, id: DownloadId) {
        if let Some(e) = self.entry(id) {
            match e.state {
                State::Queued => e.state = State::Paused,
                State::Active => {
                    e.why = Why::Pause;
                    e.stop.store(true, Ordering::Relaxed);
                }
                _ => {}
            }
        }
        self.tick();
    }

    pub fn resume(&mut self, id: DownloadId) {
        if let Some(e) = self.entry(id) {
            if e.state == State::Paused {
                e.state = State::Queued;
            }
        }
        self.tick();
    }

    /// Cancels a file and removes its partial data. An active file keeps its slot until its
    /// worker has stopped.
    pub fn cancel(&mut self, id: DownloadId) {
        if let Some(e) = self.entry(id) {
            match e.state {
                State::Queued | State::Paused => {
                    e.state = State::Cancelled;
                    let _ = std::fs::remove_file(part_path(&e.item.dest));
                }
                State::Active => {
                    e.why = Why::Cancel;
                    e.state = State::Cancelling;
                    e.stop.store(true, Ordering::Relaxed);
                }
                _ => {}
            }
        }
        self.tick();
    }

    pub fn pause_all(&mut self) {
        let ids: Vec<_> = self.entries.iter().map(|e| e.id).collect();
        for id in ids {
            self.pause(id);
        }
    }

    pub fn resume_all(&mut self) {
        let ids: Vec<_> = self.entries.iter().map(|e| e.id).collect();
        for id in ids {
            self.resume(id);
        }
    }

    /// Retries a failed file from the start.
    pub fn retry(&mut self, id: DownloadId) {
        if let Some(e) = self.entry(id) {
            if matches!(e.state, State::Failed(_) | State::Cancelled) {
                e.state = State::Queued;
            }
        }
        self.tick();
    }

    /// Collects finished workers and starts queued files into free slots. Call it often.
    pub fn tick(&mut self) {
        for e in &mut self.entries {
            let finished = e.handle.as_ref().is_some_and(JoinHandle::is_finished);
            if !finished {
                continue;
            }
            let outcome = e.handle.take().map(|h| {
                h.join()
                    .unwrap_or(Outcome::Failed("The download stopped.".into()))
            });
            e.run_started = None;
            e.state = match outcome {
                Some(Outcome::Done) => State::Done,
                Some(Outcome::Failed(why)) => State::Failed(why),
                Some(Outcome::Stopped) | None => {
                    if e.why == Why::Cancel {
                        let _ = std::fs::remove_file(part_path(&e.item.dest));
                        State::Cancelled
                    } else {
                        State::Paused
                    }
                }
            };
        }
        let busy = |e: &Entry| e.handle.is_some();
        while self.entries.iter().filter(|e| busy(e)).count() < self.limit {
            let Some(e) = self.entries.iter_mut().find(|e| e.state == State::Queued) else {
                break;
            };
            e.stop.store(false, Ordering::Relaxed);
            e.state = State::Active;
            let have = std::fs::metadata(part_path(&e.item.dest)).map_or(0, |m| m.len());
            e.got.store(have, Ordering::Relaxed);
            e.run_base = have;
            e.run_started = Some(Instant::now());
            let (transport, item, got, stop) = (
                self.transport.clone(),
                e.item.clone(),
                e.got.clone(),
                e.stop.clone(),
            );
            let component = e.component.clone();
            e.handle = Some(std::thread::spawn(move || {
                run(transport.as_ref(), &item, component.as_ref(), &got, &stop)
            }));
        }
    }

    pub fn views(&self) -> Vec<View> {
        self.entries
            .iter()
            .map(|e| {
                let got = e.got.load(Ordering::Relaxed);
                let rate = e.run_started.and_then(|t| {
                    let secs = t.elapsed();
                    (secs >= RATE_AFTER).then(|| {
                        (got.saturating_sub(e.run_base) as f64 / secs.as_secs_f64()) as u64
                    })
                });
                View {
                    id: e.id,
                    name: e.item.name.clone(),
                    state: e.state.clone(),
                    got: if e.state == State::Done {
                        e.item.size.unwrap_or(got)
                    } else {
                        got
                    },
                    size: e.item.size,
                    rate,
                }
            })
            .collect()
    }

    /// Files that still have bytes to fetch (queued, running, paused or stopping).
    pub fn unfinished(&self) -> usize {
        self.entries
            .iter()
            .filter(|e| {
                matches!(
                    e.state,
                    State::Queued | State::Active | State::Paused | State::Cancelling
                )
            })
            .count()
    }

    /// Drops finished, failed and cancelled files from the list.
    pub fn clear_finished(&mut self) {
        self.entries.retain(|e| {
            matches!(
                e.state,
                State::Queued | State::Active | State::Paused | State::Cancelling
            )
        });
    }

    /// Stops every worker and keeps the partial files; used when the launcher quits.
    pub fn stop_all(&mut self) {
        for e in &mut self.entries {
            e.why = Why::Pause;
            e.stop.store(true, Ordering::Relaxed);
        }
        for e in &mut self.entries {
            if let Some(h) = e.handle.take() {
                let _ = h.join();
            }
        }
    }
}

/// Whole-queue numbers, from the same measured bytes.
#[derive(Debug, PartialEq)]
pub struct Totals {
    pub got: u64,
    /// Only when every unfinished file's size is known.
    pub size: Option<u64>,
    pub rate: Option<u64>,
}

pub fn totals(views: &[View]) -> Totals {
    let open: Vec<&View> = views
        .iter()
        .filter(|v| {
            matches!(
                v.state,
                State::Queued | State::Active | State::Paused | State::Cancelling | State::Done
            )
        })
        .collect();
    let got = open.iter().map(|v| v.got).sum();
    let size = open.iter().map(|v| v.size).sum::<Option<u64>>();
    let rates: Vec<u64> = open
        .iter()
        .filter(|v| v.state == State::Active)
        .filter_map(|v| v.rate)
        .collect();
    let active = open.iter().filter(|v| v.state == State::Active).count();
    // A total rate only when every running file has one: a partial sum would overstate the wait.
    let rate = (active > 0 && rates.len() == active).then(|| rates.iter().sum());
    Totals { got, size, rate }
}

/// Milliseconds left at the measured rate, or `None` while there is no rate or no known size.
pub fn eta_ms(t: &Totals) -> Option<u64> {
    let (size, rate) = (t.size?, t.rate?);
    let left = size.saturating_sub(t.got);
    (rate > 0 && left > 0).then(|| left.saturating_mul(1000) / rate)
}

/// Sizes in plain words: 12 MB, 1.4 GB.
pub fn bytes(n: u64) -> String {
    const MB: f64 = 1_000_000.0;
    let x = n as f64;
    if x >= 1000. * MB {
        format!("{:.1} GB", x / (1000. * MB))
    } else if x >= 10. * MB {
        format!("{:.0} MB", x / MB)
    } else if x >= MB {
        format!("{:.1} MB", x / MB)
    } else if n >= 1000 {
        format!("{:.0} kB", x / 1000.)
    } else {
        format!("{n} bytes")
    }
}

/// Reads `file://` URLs and plain paths from disk. This is what fixtures and offline kits use.
pub struct FileTransport;

fn local_path(url: &str) -> PathBuf {
    PathBuf::from(url.strip_prefix("file://").unwrap_or(url))
}

impl Transport for FileTransport {
    fn open(&self, url: &str, start: u64) -> Result<Box<dyn Read + Send>, String> {
        let path = local_path(url);
        let mut file = std::fs::File::open(&path)
            .map_err(|e| format!("Could not open {}: {e}", path.display()))?;
        std::io::Seek::seek(&mut file, std::io::SeekFrom::Start(start))
            .map_err(|e| format!("Could not read {}: {e}", path.display()))?;
        Ok(Box::new(file))
    }
}

/// Fetches http and https through the system `curl`, which relift already uses for its one other
/// download. Resuming sends a byte range; a server that ignores it is caught by the size and
/// checksum checks, which discard the part.
#[cfg(not(target_os = "android"))]
pub struct CurlTransport;

#[cfg(not(target_os = "android"))]
struct CurlBody {
    child: std::process::Child,
    out: std::process::ChildStdout,
}

#[cfg(not(target_os = "android"))]
impl Read for CurlBody {
    fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
        self.out.read(buf)
    }
}

#[cfg(not(target_os = "android"))]
impl Drop for CurlBody {
    fn drop(&mut self) {
        // Our own curl child: stopping it ends the transfer at once.
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

#[cfg(not(target_os = "android"))]
impl Transport for CurlTransport {
    fn open(&self, url: &str, start: u64) -> Result<Box<dyn Read + Send>, String> {
        if !(url.starts_with("https://") || url.starts_with("http://")) {
            return Err("This address is not a web link.".into());
        }
        let mut cmd = relift_proc::command("curl");
        cmd.args([
            "-q",
            "--globoff",
            "--user-agent",
            "relift-launcher",
            "--fail",
            "--silent",
            "--show-error",
            "--location",
        ])
        .args([
            "--connect-timeout",
            "20",
            "--speed-limit",
            "1",
            "--speed-time",
            "30",
        ]);
        if url.starts_with("https://") {
            cmd.args(["--proto", "=https"]);
        } else {
            cmd.args(["--noproxy", "*", "--max-redirs", "0"]);
        }
        if start > 0 {
            cmd.args(["--range", &format!("{start}-")]);
        }
        let mut child = cmd
            .arg(url)
            .stdout(std::process::Stdio::piped())
            .stderr(std::process::Stdio::null())
            .spawn()
            .map_err(|e| format!("curl could not start: {e}"))?;
        let out = child.stdout.take().ok_or("curl gave no output")?;
        Ok(Box::new(CurlBody { child, out }))
    }
}

/// Picks the transport by address: web links through curl, anything else from disk.
pub struct AnyTransport;

impl Transport for AnyTransport {
    fn open(&self, url: &str, start: u64) -> Result<Box<dyn Read + Send>, String> {
        if url.starts_with("http://") || url.starts_with("https://") {
            #[cfg(target_os = "android")]
            {
                crate::android::open(url, start)
            }
            #[cfg(not(target_os = "android"))]
            {
                CurlTransport.open(url, start)
            }
        } else {
            FileTransport.open(url, start)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::HashMap;
    use std::sync::Mutex;

    /// Serves in-memory files. A body holds back (reads nothing) until `release` is set, so a test
    /// can see how many downloads run at once.
    struct Fake {
        files: HashMap<String, Vec<u8>>,
        release: Arc<AtomicBool>,
        opened: Mutex<Vec<(String, u64)>>,
        live: AtomicU64,
        peak: AtomicU64,
    }

    struct Body {
        data: std::io::Cursor<Vec<u8>>,
        release: Arc<AtomicBool>,
        fake: Arc<Fake>,
    }

    impl Read for Body {
        fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
            if !self.release.load(Ordering::Relaxed) {
                std::thread::sleep(Duration::from_millis(5));
                return Err(std::io::Error::from(std::io::ErrorKind::WouldBlock));
            }
            self.data.read(buf)
        }
    }

    impl Drop for Body {
        fn drop(&mut self) {
            self.fake.live.fetch_sub(1, Ordering::SeqCst);
        }
    }

    struct Shared(Arc<Fake>);

    impl Transport for Shared {
        fn open(&self, url: &str, start: u64) -> Result<Box<dyn Read + Send>, String> {
            let f = &self.0;
            f.opened.lock().unwrap().push((url.into(), start));
            let data = f.files.get(url).ok_or("no such file")?;
            let now = f.live.fetch_add(1, Ordering::SeqCst) + 1;
            f.peak.fetch_max(now, Ordering::SeqCst);
            let mut cursor = std::io::Cursor::new(data.clone());
            cursor.set_position(start);
            Ok(Box::new(Body {
                data: cursor,
                release: f.release.clone(),
                fake: f.clone(),
            }))
        }
    }

    fn hex(data: &[u8]) -> String {
        Sha256::digest(data)
            .iter()
            .map(|b| format!("{b:02x}"))
            .collect()
    }

    struct Rig {
        dir: PathBuf,
        fake: Arc<Fake>,
        queue: DownloadQueue,
    }

    fn rig(name: &str, count: usize, limit: usize) -> Rig {
        let dir =
            std::env::temp_dir().join(format!("relift-launcher-dl-{}-{name}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let files = (0..count)
            .map(|i| (format!("u{i}"), vec![i as u8 + 1; 200_000]))
            .collect();
        let fake = Arc::new(Fake {
            files,
            release: Arc::new(AtomicBool::new(false)),
            opened: Mutex::default(),
            live: AtomicU64::new(0),
            peak: AtomicU64::new(0),
        });
        let queue = DownloadQueue::new(Arc::new(Shared(fake.clone())), limit);
        Rig { dir, fake, queue }
    }

    impl Rig {
        fn item(&self, i: usize) -> Item {
            let data = &self.fake.files[&format!("u{i}")];
            Item {
                name: format!("file {i}"),
                url: format!("u{i}"),
                size: Some(data.len() as u64),
                sha256: Some(hex(data)),
                mirrors: vec![],
                dest: self.dir.join(format!("f{i}")),
            }
        }
        fn until(&mut self, what: &str, done: impl Fn(&[View]) -> bool) -> Vec<View> {
            for _ in 0..1000 {
                self.queue.tick();
                let v = self.queue.views();
                if done(&v) {
                    return v;
                }
                std::thread::sleep(Duration::from_millis(5));
            }
            panic!("timed out waiting for: {what}: {:?}", self.queue.views());
        }
    }

    fn count(v: &[View], s: &State) -> usize {
        v.iter().filter(|x| &x.state == s).count()
    }

    #[test]
    fn three_downloads_run_at_once_by_default() {
        assert_eq!(DEFAULT_SIMULTANEOUS, 3);
        let mut r = rig("cap3", 5, DEFAULT_SIMULTANEOUS);
        for i in 0..5 {
            let item = r.item(i);
            r.queue.add(item);
        }
        let v = r.until("three active", |v| count(v, &State::Active) == 3);
        assert_eq!(count(&v, &State::Queued), 2);
        std::thread::sleep(Duration::from_millis(60));
        assert_eq!(r.fake.peak.load(Ordering::SeqCst), 3, "never a fourth");
        r.fake.release.store(true, Ordering::Relaxed);
        r.until("all done", |v| count(v, &State::Done) == 5);
        assert_eq!(r.fake.peak.load(Ordering::SeqCst), 3);
        for i in 0..5 {
            assert_eq!(
                std::fs::read(r.dir.join(format!("f{i}"))).unwrap(),
                r.fake.files[&format!("u{i}")]
            );
        }
    }

    #[test]
    fn the_selector_changes_how_many_run_at_once() {
        let mut r = rig("limit", 4, 1);
        for i in 0..4 {
            let item = r.item(i);
            r.queue.add(item);
        }
        r.until("one active", |v| count(v, &State::Active) == 1);
        r.queue.set_limit(2);
        r.until("two active", |v| count(v, &State::Active) == 2);
        assert_eq!(r.queue.limit(), 2);
        r.queue.set_limit(99);
        assert_eq!(r.queue.limit(), MAX_SIMULTANEOUS);
        r.queue.stop_all();
    }

    #[test]
    fn cancelling_one_frees_its_slot_for_the_next_queued_file() {
        let mut r = rig("cancel", 4, 3);
        let ids: Vec<_> = (0..4)
            .map(|i| {
                let item = r.item(i);
                r.queue.add(item)
            })
            .collect();
        r.until("three active", |v| count(v, &State::Active) == 3);
        r.queue.cancel(ids[0]);
        let v = r.until("the fourth took the slot", |v| {
            v[3].state == State::Active && v[0].state == State::Cancelled
        });
        assert_eq!(count(&v, &State::Active), 3);
        assert!(
            !part_path(&r.dir.join("f0")).exists(),
            "partial data removed"
        );
        r.queue.stop_all();
    }

    #[test]
    fn a_checksum_mismatch_fails_the_item_and_discards_the_file() {
        let mut r = rig("sum", 2, 3);
        let mut bad = r.item(0);
        bad.sha256 = Some(hex(b"something else"));
        r.queue.add(bad);
        let good = r.item(1);
        r.queue.add(good);
        r.fake.release.store(true, Ordering::Relaxed);
        let v = r.until("both finished", |v| {
            v.iter()
                .all(|x| matches!(x.state, State::Done | State::Failed(_)))
        });
        assert!(
            matches!(&v[0].state, State::Failed(m) if m.contains("checksum")),
            "{:?}",
            v[0].state
        );
        assert_eq!(v[1].state, State::Done);
        assert!(
            !r.dir.join("f0").exists(),
            "a file that fails its check is not installed"
        );
        assert!(
            !part_path(&r.dir.join("f0")).exists(),
            "and its part is not kept"
        );
        assert!(r.dir.join("f1").exists());
    }

    #[test]
    fn a_file_without_a_published_checksum_is_accepted_by_size() {
        let mut r = rig("nosum", 1, 3);
        let mut item = r.item(0);
        item.sha256 = None;
        r.queue.add(item);
        r.fake.release.store(true, Ordering::Relaxed);
        r.until("done", |v| v[0].state == State::Done);
    }

    #[test]
    fn resuming_continues_from_the_partial_size() {
        let mut r = rig("resume", 1, 3);
        let item = r.item(0);
        let whole = r.fake.files["u0"].clone();
        crate::fixture_file(part_path(&item.dest), &whole[..70_000]).unwrap();
        r.queue.add(item);
        r.fake.release.store(true, Ordering::Relaxed);
        r.until("done", |v| v[0].state == State::Done);
        assert_eq!(
            *r.fake.opened.lock().unwrap(),
            vec![("u0".to_string(), 70_000)],
            "asked the server only for the rest"
        );
        assert_eq!(std::fs::read(r.dir.join("f0")).unwrap(), whole);
    }

    #[test]
    fn pause_keeps_the_partial_file_and_resume_continues_from_it() {
        let mut r = rig("pause", 1, 3);
        let item = r.item(0);
        let whole = r.fake.files["u0"].clone();
        let id = r.queue.add(item);
        r.until("active", |v| v[0].state == State::Active);
        r.fake.release.store(true, Ordering::Relaxed);
        // Let some bytes land, then pause before the end can be reached.
        r.queue.pause(id);
        let v = r.until("paused or done", |v| {
            matches!(v[0].state, State::Paused | State::Done)
        });
        if v[0].state == State::Paused {
            let kept = std::fs::metadata(part_path(&r.dir.join("f0")))
                .unwrap()
                .len();
            r.queue.resume(id);
            r.until("done", |v| v[0].state == State::Done);
            let opened = r.fake.opened.lock().unwrap().clone();
            assert_eq!(opened.last().unwrap().1, kept);
        }
        assert_eq!(std::fs::read(r.dir.join("f0")).unwrap(), whole);
    }

    #[test]
    fn a_part_longer_than_the_file_is_not_trusted() {
        let mut r = rig("long", 1, 3);
        let item = r.item(0);
        crate::fixture_file(part_path(&item.dest), vec![9u8; 300_000]).unwrap();
        r.queue.add(item);
        r.fake.release.store(true, Ordering::Relaxed);
        r.until("done", |v| v[0].state == State::Done);
        assert_eq!(r.fake.opened.lock().unwrap()[0].1, 0);
    }

    #[test]
    fn the_same_file_is_never_queued_twice() {
        let mut r = rig("dup", 1, 3);
        let a = r.item(0);
        let b = r.item(0);
        assert_eq!(r.queue.add(a), r.queue.add(b));
        assert_eq!(r.queue.views().len(), 1);
        r.queue.stop_all();
    }

    #[test]
    fn totals_use_only_measured_rates_and_known_sizes() {
        let v = |state: State, got: u64, size: Option<u64>, rate: Option<u64>| View {
            id: DownloadId(0),
            name: String::new(),
            state,
            got,
            size,
            rate,
        };
        let views = vec![
            v(State::Active, 1_000_000, Some(5_000_000), Some(500_000)),
            v(State::Active, 0, Some(5_000_000), Some(500_000)),
            v(State::Queued, 0, Some(10_000_000), None),
        ];
        let t = totals(&views);
        assert_eq!(
            t,
            Totals {
                got: 1_000_000,
                size: Some(20_000_000),
                rate: Some(1_000_000)
            }
        );
        assert_eq!(eta_ms(&t), Some(19_000));
        // A running file with no rate yet means no estimate rather than a guess.
        let young = vec![
            v(State::Active, 10, Some(100), Some(5)),
            v(State::Active, 0, Some(100), None),
        ];
        assert_eq!(totals(&young).rate, None);
        assert_eq!(eta_ms(&totals(&young)), None);
        // A finished queue has nothing left to wait for, whatever rate it measured.
        let finished = vec![v(State::Done, 5_000_000, Some(5_000_000), None)];
        let mut t = totals(&finished);
        t.rate = Some(1_000_000);
        assert_eq!(eta_ms(&t), None, "a completed queue has no time left");
        // An unknown size means no total and no estimate.
        let unknown = vec![v(State::Active, 10, None, Some(5))];
        assert_eq!(totals(&unknown).size, None);
        assert_eq!(eta_ms(&totals(&unknown)), None);
    }

    #[test]
    fn sizes_are_in_plain_words() {
        assert_eq!(bytes(512), "512 bytes");
        assert_eq!(bytes(38_000), "38 kB");
        assert_eq!(bytes(18_000_000), "18 MB");
        assert_eq!(bytes(1_500_000), "1.5 MB");
        assert_eq!(bytes(1_400_000_000), "1.4 GB");
    }

    #[test]
    fn the_file_transport_reads_from_an_offset() {
        let dir =
            std::env::temp_dir().join(format!("relift-launcher-dl-{}-ft", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let src = dir.join("src.bin");
        crate::fixture_file(&src, b"0123456789").unwrap();
        let mut body = FileTransport
            .open(&format!("file://{}", src.display()), 4)
            .unwrap();
        let mut s = String::new();
        body.read_to_string(&mut s).unwrap();
        assert_eq!(s, "456789");
        assert!(FileTransport.open("file:///no/such/file", 0).is_err());
    }

    #[test]
    fn a_mirror_serves_a_file_the_main_address_cannot_or_gets_wrong() {
        let mut r = rig("mirror", 3, 1);
        r.fake.release.store(true, Ordering::Relaxed);
        let good = r.fake.files["u1"].clone();
        let mut files = r.fake.files.clone();
        files.insert("wrong".into(), vec![9; good.len()]);
        files.insert("mirror".into(), good.clone());
        let fake = Arc::new(Fake {
            files,
            release: r.fake.release.clone(),
            opened: Mutex::default(),
            live: AtomicU64::new(0),
            peak: AtomicU64::new(0),
        });
        r.queue = DownloadQueue::new(Arc::new(Shared(fake.clone())), 1);
        r.fake = fake;
        let dir = r.dir.clone();
        let item = |url: &str, mirrors: &[&str], dest: &str| Item {
            name: dest.into(),
            url: url.into(),
            size: Some(good.len() as u64),
            sha256: Some(hex(&good)),
            mirrors: mirrors.iter().map(|m| m.to_string()).collect(),
            dest: dir.join(dest),
        };
        for (url, mirrors, dest, state) in [
            ("missing", vec!["mirror"], "a", State::Done),
            ("wrong", vec!["mirror"], "b", State::Done),
            (
                "wrong",
                vec!["wrong"],
                "c",
                State::Failed("The file did not match its checksum, so it was discarded.".into()),
            ),
            ("missing", vec![], "d", State::Failed("no such file".into())),
        ] {
            r.queue.add(item(url, &mirrors, dest));
            let v = r.until(dest, |v| {
                v.iter()
                    .all(|x| !matches!(x.state, State::Queued | State::Active))
            });
            assert_eq!(v.last().unwrap().state, state, "{dest}");
            if state == State::Done {
                assert_eq!(std::fs::read(r.dir.join(dest)).unwrap(), good);
            } else {
                assert!(!r.dir.join(dest).exists());
            }
        }
        let opened = r.fake.opened.lock().unwrap().clone();
        assert_eq!(
            opened.iter().map(|(u, _)| u.as_str()).collect::<Vec<_>>(),
            ["missing", "mirror", "wrong", "mirror", "wrong", "wrong", "missing"]
        );
    }
}
