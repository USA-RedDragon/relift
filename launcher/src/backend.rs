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

pub struct Backend {
    paths: Vec<PathBuf>,
    catalog: Arc<Catalog>,
    queue: Arc<Mutex<BuildQueue>>,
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
            paths,
            catalog,
            queue: Arc::default(),
            cli,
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
        let child = command
            .current_dir(
                path.parent()
                    .ok_or_else(|| io::Error::other("no build directory"))?,
            )
            .stdin(std::process::Stdio::null())
            .spawn()?;
        self.running.insert(id.to_owned(), child);
        Ok(())
    }

    pub fn paths(&self) -> &[PathBuf] {
        &self.paths
    }
    /// The relift binary given with `--cli`, if any.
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
    /// Runs queued jobs one at a time on a worker thread until none is ready.
    pub fn start_worker(&self) -> Option<std::thread::JoinHandle<()>> {
        let cli = self.cli.clone()?;
        let (q, cancel) = (self.queue.clone(), self.cancel.clone());
        Some(std::thread::spawn(move || {
            let ad = CliAdapter::new(cli);
            loop {
                // The lock is held only while starting and recording, not while the child runs.
                let id = q.lock().unwrap().start_next();
                let Some(id) = id else { break };
                let args = q
                    .lock()
                    .unwrap()
                    .job(id)
                    .map(|j| j.invocation().to_vec())
                    .unwrap_or_default();
                let mut single = BuildQueue::new();
                single.enqueue("", "", &args, &[]);
                let r = ad.run_next(&mut single, &cancel);
                let mut g = q.lock().unwrap();
                let _ = match r {
                    Ok(Some((_, rep))) => match single.jobs()[0].state() {
                        JobState::Done => g.complete(id),
                        JobState::Cancelled => {
                            g.request_cancel(id).and_then(|_| g.acknowledge_cancel(id))
                        }
                        JobState::Failed(m) => g.fail(
                            id,
                            &format!("{m}: {}", String::from_utf8_lossy(&rep.stderr).trim()),
                        ),
                        _ => g.fail(id, "unexpected state"),
                    },
                    _ => g.fail(id, "could not run"),
                };
            }
        }))
    }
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
    fn send(&mut self, event: QueueEvent) {
        eprintln!("queue event: {event:?}");
        if let QueueEvent::Launch(id) = &event {
            if let Err(error) = self.launch(id) {
                eprintln!("cannot launch {id}: {error}");
            }
        }
        self.events.push(event);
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
                    .find_map(decode_icon)
                    .map(Arc::new)
            })
            .clone()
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

#[cfg(test)]
mod tests {
    use super::*;
    use relift_info::Icon;

    #[cfg(target_os = "linux")]
    fn probe(name: &str) -> (PathBuf, Backend, String) {
        let dir = std::env::temp_dir().join(format!("relift-{name}-{}", std::process::id()));
        std::fs::create_dir(&dir).unwrap();
        let source = dir.join("probe.c");
        let binary = dir.join("probe ; not a command");
        crate::fixture_file(&source, r#"
            #include <stdio.h>
            #define DOC "{\"identity\":{\"platform\":\"gb\",\"title_id\":\"probe\"},\"command\":\"not-a-program\",\"args\":[\"unexpected\"]}"
            __attribute__((section(".relift_info"), used))
            const char info[sizeof(DOC)-1] = DOC;
            int main(int argc, char **argv) {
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
