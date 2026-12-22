//! The download service: a queue of files fetched on worker threads, a few at a time.
//!
//! Every number it reports is measured: bytes that reached the partial file, the elapsed time of
//! this run and the rate those two give. A file is verified against its sha256 when the release
//! provides one, written as `<name>.part` while it downloads (so it can be resumed after a
//! pause, a cancel-then-retry or a restart) and renamed into place only when complete.
use crate::platform::tasks::{spawn, Task};
use sha2::{Digest, Sha256};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::Arc;
use std::time::Duration;
use web_time::Instant;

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

type Body = Box<dyn Read + Send>;
type Opened = (Body, u64);

/// Where the bytes come from. `open` returns the body starting at byte `start`.
pub trait Transport: Send + Sync + 'static {
    fn open(&self, url: &str, start: u64) -> Result<Body, String>;

    fn open_resumable(&self, url: &str, start: u64) -> Result<Opened, String> {
        self.open(url, start).map(|body| (body, start))
    }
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
    handle: Option<Task<Outcome>>,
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

fn component_notice_from(
    transport: &dyn Transport,
    url: &str,
    notice: &crate::components::ComponentNotice,
    stop: &AtomicBool,
) -> Result<Vec<u8>, String> {
    if !(1..=crate::components::CLI_NOTICE_MAX).contains(&notice.size) {
        return Err("invalid size".into());
    }
    let mut read = transport.open(url, 0)?.take(notice.size + 1);
    let mut bytes = Vec::new();
    let mut buffer = [0; 8192];
    loop {
        if stop.load(Ordering::Relaxed) {
            return Err("stopped".into());
        }
        match read.read(&mut buffer) {
            Ok(0) => break,
            Ok(n) => bytes.extend_from_slice(&buffer[..n]),
            Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
            Err(e) => return Err(e.to_string()),
        }
    }
    let hash: String = Sha256::digest(&bytes)
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect();
    if bytes.len() as u64 != notice.size || !hash.eq_ignore_ascii_case(&notice.sha256) {
        return Err("the bytes do not match their signed size and checksum".into());
    }
    Ok(bytes)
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
        let (mut body, offset) = match transport.open_resumable(url, start) {
            Ok(opened) => opened,
            Err(e) => return Retry(e),
        };
        got.store(offset, Ordering::Relaxed);
        let mut out = match relift_cache::resume_partial(&part, offset) {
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
        let notice = if let Some(notice) = &c.notice {
            let mut bytes = None;
            let mut last = String::new();
            for source in std::iter::once(&notice.url).chain(&notice.mirrors) {
                let result = component_notice_from(transport, source, notice, stop);
                if stop.load(Ordering::Relaxed) {
                    return Final(Outcome::Stopped);
                }
                match result {
                    Ok(notice) => {
                        bytes = Some(notice);
                        break;
                    }
                    Err(error) => last = error,
                }
            }
            let Some(bytes) = bytes else {
                return Final(Outcome::Failed(format!(
                    "Could not verify the component license notice: {last}."
                )));
            };
            Some(bytes)
        } else {
            None
        };
        let result =
            crate::components::install::publish(c, &part, &item.dest, notice.as_deref(), stop);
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
            let finished = e.handle.as_ref().is_some_and(Task::is_finished);
            if !finished {
                continue;
            }
            Self::finish(e);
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
            e.handle = Some(spawn(move || {
                run(transport.as_ref(), &item, component.as_ref(), &got, &stop)
            }));
        }
    }

    fn finish(e: &mut Entry) {
        let Some(handle) = e.handle.take() else {
            return;
        };
        e.run_started = None;
        e.state = match handle.join() {
            Some(Outcome::Done) => State::Done,
            Some(Outcome::Failed(why)) => State::Failed(why),
            Some(Outcome::Stopped) if e.why == Why::Cancel => {
                let _ = std::fs::remove_file(part_path(&e.item.dest));
                State::Cancelled
            }
            Some(Outcome::Stopped) => State::Paused,
            None => State::Failed("The download stopped.".into()),
        };
    }

    #[cfg(not(target_arch = "wasm32"))]
    pub(crate) fn wait_for(&mut self, id: DownloadId) -> Option<State> {
        self.tick();
        let entry = self.entry(id)?;
        Self::finish(entry);
        Some(entry.state.clone())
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

#[cfg(not(any(target_arch = "wasm32", target_os = "android")))]
fn open_http(url: &str, start: u64) -> Result<Opened, String> {
    use relift_http::{agent, Options, Route};
    let secure = url.starts_with("https://");
    let agent = agent(
        url,
        "relift-launcher",
        Options {
            route: if secure {
                Route::Environment
            } else {
                Route::Direct
            },
            redirects: if secure { 50 } else { 0 },
            deadline: None,
        },
    )
    .map_err(|e| e.to_string())?;
    let mut req = agent.get(url);
    if start != 0 {
        req = req.header("Range", format!("bytes={start}-"));
    }
    let mut response = req.call().map_err(|e| e.to_string())?;
    let mut requested = start;
    if start != 0 && response.status().as_u16() == 416 {
        drop(response);
        response = agent.get(url).call().map_err(|e| e.to_string())?;
        requested = 0;
    }
    let offset = match response.status().as_u16() {
        200..=205 | 207..=299 => 0,
        206 if requested != 0 && valid_range(response.headers(), requested) => requested,
        code => return Err(format!("Could not download the file (HTTP {code}).")),
    };
    Ok((Box::new(response.into_body().into_reader()), offset))
}

#[cfg(not(any(target_arch = "wasm32", target_os = "android")))]
fn valid_range(headers: &relift_http::http::HeaderMap, start: u64) -> bool {
    use relift_http::http::header::{CONTENT_LENGTH, CONTENT_RANGE};
    let range = || {
        let range = headers
            .get(CONTENT_RANGE)?
            .to_str()
            .ok()?
            .strip_prefix("bytes ")?;
        let (bounds, size) = range.split_once('/')?;
        let (first, last) = bounds.split_once('-')?;
        let first = first.parse::<u64>().ok()?;
        let last = last.parse::<u64>().ok()?;
        let end = last.checked_add(1)?;
        let count = end.checked_sub(first)?;
        Some(
            first == start
                && count != 0
                && (size == "*" || size.parse() == Ok(end))
                && headers.get(CONTENT_LENGTH).is_none_or(|value| {
                    value.to_str().ok().and_then(|s| s.parse().ok()) == Some(count)
                }),
        )
    };
    range() == Some(true)
}

/// Picks the transport by address: web links through HTTP, anything else from disk.
pub struct AnyTransport;

impl Transport for AnyTransport {
    fn open(&self, url: &str, start: u64) -> Result<Body, String> {
        let (body, offset) = self.open_resumable(url, start)?;
        if offset != start {
            return Err("The server does not support resuming this download.".into());
        }
        Ok(body)
    }

    fn open_resumable(&self, url: &str, start: u64) -> Result<Opened, String> {
        if url.starts_with("http://") || url.starts_with("https://") {
            #[cfg(target_os = "android")]
            {
                crate::android::open(url, start).map(|body| (body, start))
            }
            #[cfg(target_arch = "wasm32")]
            {
                Err("Use the browser download service for web links.".into())
            }
            #[cfg(not(any(target_arch = "wasm32", target_os = "android")))]
            {
                open_http(url, start)
            }
        } else {
            FileTransport.open(url, start).map(|body| (body, start))
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::HashMap;
    use std::sync::Mutex;

    #[cfg(not(any(target_arch = "wasm32", target_os = "android")))]
    #[test]
    fn native_download_resumes_from_loopback_without_curl() {
        use std::io::{BufRead, BufReader};
        use std::net::TcpListener;

        if !crate::test_without_path(
            "downloads::tests::native_download_resumes_from_loopback_without_curl",
        ) {
            return;
        }
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let url = format!("http://{}/component", listener.local_addr().unwrap());
        let server = std::thread::spawn(move || {
            let mut socket = listener.accept().unwrap().0;
            let lines: Vec<_> = BufReader::new(&socket)
                .lines()
                .map(Result::unwrap)
                .take_while(|line| !line.is_empty())
                .collect();
            assert_eq!(lines[0], "GET /component HTTP/1.1");
            assert!(lines
                .iter()
                .any(|line| line.eq_ignore_ascii_case("range: bytes=2-")));
            socket.write_all(b"HTTP/1.1 206 Partial Content\r\nContent-Length: 2\r\nContent-Range: bytes 2-3/4\r\nConnection: close\r\n\r\nst").unwrap();
        });
        let dir = tempfile::tempdir().unwrap();
        let dest = dir.path().join("component");
        crate::fixture_file(part_path(&dest), b"te").unwrap();
        let item = Item {
            url,
            dest: dest.clone(),
            size: Some(4),
            sha256: Some("9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08".into()),
            name: "component".into(),
            mirrors: Vec::new(),
        };
        let got = AtomicU64::new(0);
        match run(&AnyTransport, &item, None, &got, &AtomicBool::new(false)) {
            Outcome::Done => (),
            Outcome::Failed(e) => panic!("loopback download failed: {e}"),
            Outcome::Stopped => panic!("loopback download stopped"),
        }
        server.join().unwrap();
        assert_eq!(got.load(Ordering::Relaxed), 4);
        assert_eq!(std::fs::read(dest).unwrap(), b"test");
    }

    #[cfg(not(any(target_arch = "wasm32", target_os = "android")))]
    #[test]
    fn http_proxy_and_no_proxy_route_loopback_requests() {
        use relift_http::{agent, Options, Route};
        use std::io::{BufRead, BufReader};
        use std::net::TcpListener;

        let name = "downloads::tests::http_proxy_and_no_proxy_route_loopback_requests";
        if let Ok(url) = std::env::var("RELIFT_TEST_PROXY_URL") {
            let options = Options {
                route: Route::Environment,
                redirects: 0,
                deadline: Some(Duration::from_secs(5)),
            };
            let https_url = url.replacen("http://", "https://", 1);
            let https = agent(&https_url, "relift-test", options).unwrap();
            let expected_https_port = std::env::var("RELIFT_TEST_HTTPS_PROXY_PORT")
                .unwrap()
                .parse::<u16>()
                .unwrap();
            assert_eq!(https.config().proxy().unwrap().port(), expected_https_port);
            let client = agent(&url, "relift-test", options).unwrap();
            let response = client.get(&url).call().unwrap();
            let expected = std::env::var("RELIFT_TEST_PROXY_EXPECTED").unwrap();
            assert_eq!(
                relift_http::limited(response.into_body(), 20).unwrap(),
                expected.as_bytes()
            );
            return;
        }
        for bypass in [false, true] {
            let proxy = TcpListener::bind("127.0.0.1:0").unwrap();
            let https_proxy = TcpListener::bind("127.0.0.1:0").unwrap();
            let origin = TcpListener::bind("127.0.0.1:0").unwrap();
            let proxy_addr = proxy.local_addr().unwrap();
            let https_addr = https_proxy.local_addr().unwrap();
            let origin_addr = origin.local_addr().unwrap();
            let expected = if bypass { "origin" } else { "proxy" };
            let server = std::thread::spawn(move || {
                let listener = if bypass { &origin } else { &proxy };
                let mut socket = listener.accept().unwrap().0;
                let read_request = |socket: &std::net::TcpStream| -> Vec<String> {
                    BufReader::new(socket)
                        .lines()
                        .map(Result::unwrap)
                        .take_while(|line| !line.is_empty())
                        .collect()
                };
                if !bypass {
                    let headers = read_request(&socket);
                    assert_eq!(headers[0], format!("CONNECT {origin_addr} HTTP/1.1"));
                    socket
                        .write_all(b"HTTP/1.1 200 Connection Established\r\n\r\n")
                        .unwrap();
                }
                let headers = read_request(&socket);
                assert_eq!(headers[0], "GET /route HTTP/1.1");
                assert!(!headers.iter().any(|header| header
                    .to_ascii_lowercase()
                    .starts_with("proxy-authorization:")));
                write!(
                    socket,
                    "HTTP/1.1 200 OK\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{expected}",
                    expected.len()
                )
                .unwrap();
            });
            let child = relift_proc::command(std::env::current_exe().unwrap())
                .args(["--exact", name, "--nocapture"])
                .env_remove("REQUEST_METHOD")
                .env_remove("http_proxy")
                .env_remove("https_proxy")
                .env_remove("no_proxy")
                .env("HTTP_PROXY", format!("http://{proxy_addr}"))
                .env("HTTPS_PROXY", format!("http://{https_addr}"))
                .env("NO_PROXY", if bypass { "127.0.0.1" } else { "" })
                .env(
                    "RELIFT_TEST_HTTPS_PROXY_PORT",
                    https_addr.port().to_string(),
                )
                .env(
                    "RELIFT_TEST_PROXY_URL",
                    format!("http://{origin_addr}/route"),
                )
                .env("RELIFT_TEST_PROXY_EXPECTED", expected)
                .output()
                .unwrap();
            assert!(
                child.status.success(),
                "{}",
                String::from_utf8_lossy(&child.stderr)
            );
            server.join().unwrap();
        }
    }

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
