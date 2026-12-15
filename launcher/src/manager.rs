//! The component manager the Activity screen drives: it joins the index, the user's picks, the
//! download queue and the installed list, and keeps them in step.
use crate::components::{self, Catalog, Component, Installed, Pins, Plan, Selection};
use crate::downloads::{
    AnyTransport, DownloadId, DownloadQueue, Transport, View, DEFAULT_SIMULTANEOUS,
};
use std::collections::HashMap;
use std::path::PathBuf;
use std::sync::Arc;
use std::time::{Duration, Instant};

/// Shown when no components index is configured. Nothing has been published to fetch yet.
pub const NO_INDEX: &str =
    "No component releases are published yet, so there is nothing to download.";

pub struct Manager {
    root: Option<PathBuf>,
    host: String,
    catalog: Result<Catalog, String>,
    pub selection: Selection,
    queue: DownloadQueue,
    wanted: HashMap<DownloadId, Component>,
    installed: Installed,
    pins: Pins,
    /// Time with at least one file downloading, since the list was last empty.
    active_time: Duration,
    last_tick: Option<Instant>,
    /// Bytes already on disk when this batch was queued (resumed partial files).
    batch_base: u64,
}

impl Default for Manager {
    fn default() -> Self {
        Self::new(None, None, Arc::new(AnyTransport))
    }
}

impl Manager {
    /// `root` is where components are installed; `index` is the components list (a path or a
    /// `file://` address).
    pub fn new(root: Option<PathBuf>, index: Option<&str>, transport: Arc<dyn Transport>) -> Self {
        let catalog = match index {
            Some(location) => Catalog::load(location),
            None => Err(NO_INDEX.to_string()),
        };
        let mut m = Self {
            installed: Installed::default(),
            pins: Pins::default(),
            active_time: Duration::ZERO,
            last_tick: None,
            batch_base: 0,
            root,
            host: components::own_host(),
            catalog,
            selection: Selection::default(),
            queue: DownloadQueue::new(transport, DEFAULT_SIMULTANEOUS),
            wanted: HashMap::new(),
        };
        m.rescan();
        m
    }

    pub fn host(&self) -> &str {
        &self.host
    }

    pub fn set_host(&mut self, host: &str) {
        self.host = host.into();
    }

    fn rescan(&mut self) {
        if let Some(root) = &self.root {
            self.installed = Installed::scan(root);
            self.pins = Pins::load(root);
        }
    }

    pub fn catalog(&self) -> Result<&Catalog, &str> {
        self.catalog.as_ref().map_err(String::as_str)
    }

    pub fn installed(&self) -> &Installed {
        &self.installed
    }

    /// The installed (or pinned) runtime `game` should build with, if one is usable.
    pub fn runtime_for(
        &self,
        guest: &str,
        host: &str,
        game: &str,
    ) -> Option<components::RuntimeUse> {
        components::runtime_for(
            self.root.as_deref()?,
            &self.installed,
            &self.pins,
            guest,
            host,
            game,
        )
    }

    pub fn pins(&self) -> &Pins {
        &self.pins
    }

    pub fn plan(&self) -> Plan {
        match &self.catalog {
            Ok(c) => components::plan(c, &self.selection, &self.host, &self.installed),
            Err(_) => Plan::default(),
        }
    }

    pub fn limit(&self) -> usize {
        self.queue.limit()
    }

    pub fn set_limit(&mut self, n: usize) {
        self.queue.set_limit(n);
    }

    /// Queues exactly the files of the current picks. Returns how many were added.
    pub fn download_selected(&mut self) -> usize {
        let plan = self.plan();
        self.queue_all(plan.fetch)
    }

    /// Queues only the relift CLI for this device, whatever else is ticked.
    pub fn download_cli_only(&mut self) -> usize {
        let only = Selection {
            cli: true,
            ..Selection::default()
        };
        let plan = match &self.catalog {
            Ok(c) => components::plan(c, &only, &self.host, &self.installed),
            Err(_) => Plan::default(),
        };
        self.queue_all(plan.fetch)
    }

    fn queue_all(&mut self, files: Vec<Component>) -> usize {
        let Some(root) = self.root.clone() else {
            return 0;
        };
        let fresh = self.queue.unfinished() == 0 && !files.is_empty();
        if fresh {
            // A new batch on an idle queue starts a clean list and a clean clock.
            self.queue.clear_finished();
            self.wanted.clear();
            self.active_time = Duration::ZERO;
        }
        let mut added = 0;
        for c in files {
            let id = self.queue.add(components::item(&root, &c));
            if self.wanted.insert(id, c).is_none() {
                added += 1;
            }
        }
        if fresh {
            self.batch_base = self.queue.views().iter().map(|v| v.got).sum();
        }
        added
    }

    pub fn queue(&mut self) -> &mut DownloadQueue {
        &mut self.queue
    }

    pub fn views(&self) -> Vec<View> {
        self.queue.views()
    }

    /// Whole-queue numbers. The rate is the bytes that arrived in this batch over the time
    /// something was downloading, quoted after a couple of seconds, so it does not jump as files
    /// start and finish.
    pub fn totals(&self) -> crate::downloads::Totals {
        let views = self.queue.views();
        let mut t = crate::downloads::totals(&views);
        let secs = self.active_time.as_secs_f64();
        t.rate = (secs >= 2.).then(|| (t.got.saturating_sub(self.batch_base) as f64 / secs) as u64);
        t.rate = t.rate.filter(|r| *r > 0);
        t
    }

    /// How long files have been downloading in this batch (time with something running).
    pub fn elapsed(&self) -> Duration {
        self.active_time
    }

    pub fn component_of(&self, id: DownloadId) -> Option<&Component> {
        self.wanted.get(&id)
    }

    /// Advances the queue and records every file that has just finished as installed.
    pub fn tick(&mut self) {
        let now = Instant::now();
        if let Some(before) = self.last_tick.replace(now) {
            if self
                .queue
                .views()
                .iter()
                .any(|v| v.state == crate::downloads::State::Active)
            {
                self.active_time += now
                    .saturating_duration_since(before)
                    .min(Duration::from_secs(1));
            }
        }
        self.queue.tick();
        let Some(root) = self.root.clone() else {
            return;
        };
        let done: Vec<DownloadId> = self
            .queue
            .views()
            .into_iter()
            .filter(|v| v.state == crate::downloads::State::Done)
            .map(|v| v.id)
            .filter(|id| self.wanted.contains_key(id))
            .collect();
        let mut changed = false;
        for id in done {
            if let Some(c) = self.wanted.remove(&id) {
                if components::record_installed(&root, &c).is_ok() {
                    changed = true;
                }
            }
        }
        if changed {
            self.rescan();
        }
    }

    pub fn remove(&mut self, id: &str, version: &str) {
        if let Some(root) = &self.root {
            let _ = components::remove(root, id, version);
        }
        self.rescan();
    }

    pub fn pin(&mut self, game: &str, id: &str, version: Option<&str>) {
        let Some(root) = &self.root else { return };
        match version {
            Some(v) => self.pins.pin(game, id, v),
            None => self.pins.unpin(game, id),
        }
        let _ = self.pins.save(root);
    }

    /// Stops all transfers, keeping partial files for next time.
    pub fn shutdown(&mut self) {
        self.queue.stop_all();
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::downloads::{FileTransport, State};
    use sha2::{Digest, Sha256};
    use std::time::Duration;

    fn dir(name: &str) -> PathBuf {
        let d =
            std::env::temp_dir().join(format!("relift-launcher-mgr-{}-{name}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    /// A release folder: an index plus the files it lists, checksums included.
    fn release(name: &str) -> (PathBuf, String) {
        let rel = dir(&format!("{name}-rel"));
        let mut entries = Vec::new();
        for (kind, guest, host, file) in [
            ("cli", None, "linux-x64", "relift-linux-x64"),
            ("runtime", Some("gb"), "linux-x64", "rt-gb-linux-x64.tar"),
            (
                "runtime",
                Some("switch"),
                "linux-x64",
                "rt-switch-linux-x64.tar",
            ),
        ] {
            let body = format!("contents of {file}").into_bytes();
            crate::fixture_file(rel.join(file), &body).unwrap();
            let sha: String = Sha256::digest(&body)
                .iter()
                .map(|b| format!("{b:02x}"))
                .collect();
            entries.push(format!(
                r#"{{"kind":"{kind}","guest":{},"host":"{host}","version":"1.0.0","url":"{file}","size":{},"sha256":"{sha}"}}"#,
                guest.map_or("null".into(), |g| format!("\"{g}\"")),
                body.len()
            ));
        }
        let index = rel.join("index.json");
        crate::fixture_file(
            &index,
            format!(r#"{{"components":[{}]}}"#, entries.join(",")),
        )
        .unwrap();
        (rel, index.display().to_string())
    }

    fn settle(m: &mut Manager) {
        for _ in 0..1000 {
            m.tick();
            if m.queue.unfinished() == 0 {
                return;
            }
            std::thread::sleep(Duration::from_millis(5));
        }
        panic!("downloads did not finish");
    }

    #[test]
    fn without_an_index_there_is_nothing_to_choose_and_nothing_is_fetched() {
        let mut m = Manager::new(Some(dir("none")), None, Arc::new(FileTransport));
        assert_eq!(m.catalog().unwrap_err(), NO_INDEX);
        m.selection.cli = true;
        assert_eq!(m.download_selected(), 0);
        assert!(m.views().is_empty());
    }

    #[test]
    fn only_the_picked_files_are_downloaded_verified_and_listed_as_installed() {
        let (_rel, index) = release("picked");
        let root = dir("picked-root");
        let mut m = Manager::new(Some(root.clone()), Some(&index), Arc::new(FileTransport));
        m.set_host("linux-x64");
        m.selection.guests.insert("gb".into());
        m.selection.hosts.insert("linux-x64".into());
        assert_eq!(
            m.download_selected(),
            1,
            "the Game Boy runtime, not the CLI or Switch"
        );
        settle(&mut m);
        assert_eq!(m.views()[0].state, State::Done);
        let ids: Vec<_> = m.installed().0.iter().map(|p| p.id.clone()).collect();
        assert_eq!(ids, ["runtime-gb-linux-x64"]);
        assert!(!root.join("relift-cli-linux-x64").exists());
        assert!(!root.join("runtime-switch-linux-x64").exists());
        // Picking it again plans nothing: it is installed.
        assert_eq!(m.download_selected(), 0);
    }

    #[test]
    fn the_cli_alone_can_be_installed_without_the_runtimes_that_are_ticked() {
        let (_rel, index) = release("cli");
        let mut m = Manager::new(Some(dir("cli-root")), Some(&index), Arc::new(FileTransport));
        m.set_host("linux-x64");
        m.selection.guests.insert("switch".into());
        m.selection.hosts.insert("linux-x64".into());
        assert_eq!(m.download_cli_only(), 1);
        settle(&mut m);
        let ids: Vec<_> = m.installed().0.iter().map(|p| p.id.clone()).collect();
        assert_eq!(ids, ["relift-cli-linux-x64"]);
    }

    #[test]
    fn a_new_batch_on_an_idle_queue_starts_a_clean_list() {
        let (_rel, index) = release("fresh");
        let mut m = Manager::new(
            Some(dir("fresh-root")),
            Some(&index),
            Arc::new(FileTransport),
        );
        m.set_host("linux-x64");
        m.selection.guests.insert("gb".into());
        m.selection.hosts.insert("linux-x64".into());
        m.download_selected();
        settle(&mut m);
        m.selection.guests.insert("switch".into());
        assert_eq!(m.download_selected(), 1);
        assert_eq!(m.views().len(), 1, "the finished batch is not listed again");
    }

    #[test]
    fn removing_a_version_deletes_it_and_a_pin_survives_restarts_until_then() {
        let (_rel, index) = release("rm");
        let root = dir("rm-root");
        let mut m = Manager::new(Some(root.clone()), Some(&index), Arc::new(FileTransport));
        m.set_host("linux-x64");
        m.selection.guests.insert("gb".into());
        m.selection.hosts.insert("linux-x64".into());
        m.download_selected();
        settle(&mut m);
        m.pin("Pokemon", "runtime-gb-linux-x64", Some("1.0.0"));
        let again = Manager::new(Some(root), Some(&index), Arc::new(FileTransport));
        assert_eq!(
            again.pins().get("Pokemon", "runtime-gb-linux-x64"),
            Some("1.0.0")
        );
        assert_eq!(
            again.installed().0.len(),
            1,
            "installed files are found again after a restart"
        );
        m.remove("runtime-gb-linux-x64", "1.0.0");
        assert!(m.installed().0.is_empty());
        assert_eq!(m.pins().get("Pokemon", "runtime-gb-linux-x64"), None);
    }
}
