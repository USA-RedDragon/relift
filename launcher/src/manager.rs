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

/// A successful check found no usable releases.
pub const NO_INDEX: &str =
    "No component releases are published yet, so there is nothing to download.";

pub struct Manager {
    root: Option<PathBuf>,
    host: String,
    catalog: Result<Catalog, String>,
    discovery: Option<std::thread::JoinHandle<Result<Catalog, String>>>,
    github: Option<bool>,
    refresh_source: Option<(String, bool)>,
    pub selection: Selection,
    queue: DownloadQueue,
    wanted: HashMap<DownloadId, Component>,
    installed: Installed,
    cli: Option<PathBuf>,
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
    /// An offline manager, optionally populated from a local test fixture.
    pub fn new(root: Option<PathBuf>, index: Option<&str>, transport: Arc<dyn Transport>) -> Self {
        Self::configured(root, index, transport, false)
    }

    /// The desktop app checks GitHub on first opening Get components, never on startup.
    pub fn desktop(root: Option<PathBuf>, fixture: Option<&str>, preview: bool) -> Self {
        let mut manager = Self::configured(root, fixture, Arc::new(AnyTransport), preview);
        if fixture.is_none() {
            manager.github = Some(preview);
            manager.refresh_source = Some((crate::releases::API.into(), preview));
        }
        manager
    }

    fn configured(
        root: Option<PathBuf>,
        fixture: Option<&str>,
        transport: Arc<dyn Transport>,
        preview: bool,
    ) -> Self {
        let catalog = match fixture {
            Some(location) => crate::releases::fixture(location, preview, root.as_deref()),
            None => Err(NO_INDEX.into()),
        };
        let mut m = Self {
            installed: Installed::default(),
            cli: None,
            pins: Pins::default(),
            active_time: Duration::ZERO,
            last_tick: None,
            batch_base: 0,
            root,
            host: components::own_host(),
            catalog,
            discovery: None,
            github: None,
            refresh_source: fixture.map(|f| (f.into(), preview)),
            selection: Selection::default(),
            queue: DownloadQueue::new(transport, DEFAULT_SIMULTANEOUS),
            wanted: HashMap::new(),
        };
        m.rescan();
        m
    }

    pub(crate) fn discover(&mut self) {
        if let Some(preview) = self.github.take() {
            let root = self.root.clone();
            self.catalog = Err("Checking GitHub Releases...".into());
            self.discovery = Some(std::thread::spawn(move || {
                crate::releases::fetch(crate::releases::API, preview, root.as_deref())
            }));
        }
    }

    pub(crate) fn refresh(&mut self) {
        if self.checking() {
            return;
        }
        if let Some((source, preview)) = self.refresh_source.clone() {
            self.github = None;
            let root = self.root.clone();
            self.discovery = Some(std::thread::spawn(move || {
                if source == crate::releases::API {
                    crate::releases::fetch(&source, preview, root.as_deref())
                } else {
                    crate::releases::fixture(&source, preview, root.as_deref())
                }
            }));
        }
    }
    pub(crate) fn checking(&self) -> bool {
        self.discovery.is_some()
    }

    pub fn host(&self) -> &str {
        &self.host
    }

    pub fn set_host(&mut self, host: &str) {
        self.host = host.into();
        self.rescan();
    }

    fn rescan(&mut self) {
        if let Some(root) = &self.root {
            self.installed = Installed::scan(root);
            let id = format!("relift-cli-{}", self.host);
            self.cli = self.installed.versions(&id).first().map(|p| {
                let binary = root
                    .join(&id)
                    .join(&p.version)
                    .join(components::cli_name(&self.host));
                std::path::absolute(&binary).unwrap_or(binary)
            });
            self.pins = Pins::load(root);
        }
    }

    pub fn catalog(&self) -> Result<&Catalog, &str> {
        self.catalog.as_ref().map_err(String::as_str)
    }

    pub(crate) fn installed_cli(&self) -> Option<&std::path::Path> {
        self.cli.as_deref()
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

    /// Why a build of `guest` for `target` cannot use the installed CLI and runtime together,
    /// in plain words, or `None`.
    pub fn incompatible(&self, guest: &str, target: &str, game: &str) -> Option<String> {
        components::incompatible(
            &self.installed,
            &self.pins,
            guest,
            (target, &self.host),
            game,
        )
    }

    pub fn pins(&self) -> &Pins {
        &self.pins
    }

    pub fn plan(&self) -> Plan {
        use crate::downloads::State;
        let Ok(catalog) = &self.catalog else {
            return Plan::default();
        };
        let mut plan = components::plan(catalog, &self.selection, &self.host, &self.installed);
        let views = self.views();
        let before = plan.fetch.len();
        plan.fetch.retain(|component| {
            !views.iter().any(|v| {
                matches!(v.state, State::Queued | State::Active | State::Paused)
                    && self.wanted.get(&v.id) == Some(component)
            })
        });
        plan.queued = before - plan.fetch.len();
        plan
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
        if plan.refusal.is_some() {
            return 0;
        }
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

    /// Each installed component has its own release stream. Never offer a
    /// new host, a downgrade or a change to a game's pinned version here.
    pub(crate) fn upgrades(&self) -> Vec<(String, Component)> {
        let mut matches = Vec::new();
        if let Ok(catalog) = self.catalog() {
            for c in &catalog.components {
                let Some(v) = components::version_key(&c.version) else {
                    continue;
                };
                let Some(old) = self.installed.versions(&c.id()).first().copied() else {
                    continue;
                };
                if v.pre.is_empty()
                    && components::version_key(&old.version)
                        .is_some_and(|o| v.cmp_precedence(&o).is_gt())
                {
                    matches.push((old.version.clone(), c.clone()));
                }
            }
        }
        matches.sort_by_key(|(_, c)| (c.kind, c.id()));
        matches
    }

    pub(crate) fn queue_all(&mut self, files: Vec<Component>) -> usize {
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
            let id = self.queue.add_component(&root, &c);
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
        if self
            .discovery
            .as_ref()
            .is_some_and(std::thread::JoinHandle::is_finished)
        {
            if let Some(task) = self.discovery.take() {
                self.catalog = task
                    .join()
                    .unwrap_or_else(|_| Err("Could not check releases.".into()))
                    .and_then(|catalog| {
                        if catalog.components.is_empty() {
                            Err(NO_INDEX.into())
                        } else {
                            Ok(catalog)
                        }
                    });
            }
        }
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
        let mut changed = false;
        for view in self.queue.views() {
            if view.state == crate::downloads::State::Done && self.wanted.remove(&view.id).is_some()
            {
                changed = true;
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
pub(crate) mod tests {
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

    fn archive(guest: &str, fault: &str) -> Vec<u8> {
        let mut tar = tar::Builder::new(Vec::new());
        let mut paths = vec![
            "runtime/core/core.h".to_string(),
            format!("runtime/guests/{guest}/entry.c"),
            "guests/gb/devices/Cargo.toml".into(),
            "gpus/xlate/Cargo.toml".into(),
            "cpus/rtcode/Cargo.toml".into(),
        ];
        if fault == "layout" {
            paths.remove(0);
        }
        if fault == "duplicate" {
            paths.push(paths[0].clone());
        }
        if fault == "directory" {
            let mut header = tar::Header::new_gnu();
            header.set_entry_type(tar::EntryType::Directory);
            header.set_size(0);
            header.set_cksum();
            tar.append_data(&mut header, "runtime/core/", std::io::empty())
                .unwrap();
        }
        for path in paths {
            let mut header = tar::Header::new_gnu();
            header.set_mode(0o644);
            header.set_size(4);
            header.set_cksum();
            tar.append_data(&mut header, path, &b"data"[..]).unwrap();
        }
        if matches!(fault, "link" | "escape") {
            let mut header = tar::Header::new_gnu();
            header.set_size(0);
            if fault == "link" {
                header.set_entry_type(tar::EntryType::Symlink);
                header.set_link_name("../../outside").unwrap();
                header.set_path("runtime/link").unwrap();
            } else {
                header.as_mut_bytes()[..10].copy_from_slice(b"../outside");
            }
            header.set_cksum();
            tar.append(&header, std::io::empty()).unwrap();
        }
        let mut bytes = zstd::encode_all(&tar.into_inner().unwrap()[..], 1).unwrap();
        if fault == "broken" {
            bytes.truncate(bytes.len() / 2);
        }
        bytes
    }

    /// A release folder: an index plus the files it lists, one release per component with its
    /// manifest.
    pub(crate) fn release(name: &str) -> (PathBuf, String) {
        use crate::releases::testing::{entry, manifest};
        let rel = dir(&format!("{name}-rel"));
        let mut releases = Vec::new();
        for (tag, file, targets) in [
            ("cli-v1.0.0", "relift-linux-x64", vec![]),
            ("runtime-gb-v1.0.0", "runtime-gb.tar.zst", vec!["linux-x64"]),
            (
                "runtime-switch-v1.0.0",
                "runtime-switch.tar.zst",
                vec!["linux-x64"],
            ),
        ] {
            let body = match file {
                "relift-linux-x64" => b"cli".to_vec(),
                "runtime-gb.tar.zst" => archive("gb", name),
                _ => archive("switch", name),
            };
            std::fs::create_dir_all(rel.join(tag)).unwrap();
            crate::fixture_file(rel.join(tag).join(file), &body).unwrap();
            let sha: String = Sha256::digest(&body)
                .iter()
                .map(|b| format!("{b:02x}"))
                .collect();
            let files = [(file, body.len() as u64, sha.as_str())];
            let text = manifest(tag, (20, 20, 20), &targets, &files);
            crate::fixture_file(rel.join(tag).join("manifest.json"), &text).unwrap();
            releases.push(entry(tag, &format!("{tag}/"), &files, &text));
        }
        let index = rel.join("releases.json");
        crate::fixture_file(&index, serde_json::to_vec(&releases).unwrap()).unwrap();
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
    fn updates_only_offer_installed_components_and_keep_the_old_pin() {
        let (source, index) = release("component-update");
        let root = tempfile::tempdir().unwrap();
        let mut m = Manager::new(
            Some(root.path().into()),
            Some(&index),
            Arc::new(crate::FileTransport),
        );
        m.set_host("linux-x64");
        assert!(m.upgrades().is_empty());
        assert_eq!(m.download_cli_only(), 1);
        settle(&mut m);
        let id = "relift-cli-linux-x64";
        m.pin("first", id, Some("1.0.0"));
        assert!(m.upgrades().is_empty());
        for c in &mut m.catalog.as_mut().unwrap().components {
            c.version = "1.0.1".into();
        }
        let choices = m.upgrades();
        assert_eq!(choices.len(), 1);
        let (prior, c) = &choices[0];
        assert_eq!(prior, "1.0.0");
        assert_eq!(c.id(), id);
        assert_eq!(m.queue_all(vec![c.clone()]), 1);
        settle(&mut m);
        assert!(m.upgrades().is_empty());
        assert_eq!(m.installed().versions(id).len(), 2);
        assert_eq!(m.pins().resolve("first", id, m.installed()), Some("1.0.0"));
        std::fs::remove_dir_all(source).unwrap();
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
        assert!(m.plan().fetch.is_empty(), "already queued");
        settle(&mut m);
        assert_eq!(m.views()[0].state, State::Done);
        let ids: Vec<_> = m.installed().0.iter().map(|p| p.id.clone()).collect();
        assert_eq!(ids, ["runtime-gb-linux-x64"]);
        let runtime = m
            .runtime_for("gb", "linux-x64", "test")
            .expect("unpacked for builds");
        let version = root.join("runtime-gb-linux-x64/1.0.0");
        assert_eq!(runtime.dir, version.join("runtime"));
        assert_eq!(
            std::fs::read(version.join("guests/gb/devices/Cargo.toml")).unwrap(),
            b"data"
        );
        assert!(version.join("runtime/core/core.h").is_file());
        assert!(!version.join("runtime-gb-linux-x64.tar.zst").exists());
        assert_eq!(m.installed().0[0].size, 20);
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
        let root = m.root.clone().unwrap();
        let exe = root.join("relift-cli-linux-x64/1.0.0/relift-linux-x64");
        assert_eq!(std::fs::read(&exe).unwrap(), b"cli");
        assert!(Installed::scan(&root).has("relift-cli-linux-x64", "1.0.0"));
        let mut backend = crate::Backend::new(vec![], None);
        backend.select_cli(&m);
        assert_eq!(backend.cli(), Some(exe.as_path()));
        let mut explicit = crate::Backend::new(vec![], Some("custom".into()));
        explicit.select_cli(&m);
        assert_eq!(explicit.cli(), Some(std::path::Path::new("custom")));
        m.remove("relift-cli-linux-x64", "1.0.0");
        backend.select_cli(&m);
        assert_eq!(backend.cli(), None);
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
        m.pin("Clockwork Harbor", "runtime-gb-linux-x64", Some("1.0.0"));
        let again = Manager::new(Some(root), Some(&index), Arc::new(FileTransport));
        assert_eq!(
            again.pins().get("Clockwork Harbor", "runtime-gb-linux-x64"),
            Some("1.0.0")
        );
        assert_eq!(
            again.installed().0.len(),
            1,
            "installed files are found again after a restart"
        );
        m.remove("runtime-gb-linux-x64", "1.0.0");
        assert!(m.installed().0.is_empty());
        assert_eq!(
            m.pins().get("Clockwork Harbor", "runtime-gb-linux-x64"),
            None
        );
    }

    fn server(
        responses: Vec<(&'static str, String)>,
    ) -> (String, std::thread::JoinHandle<Vec<String>>) {
        use std::io::{BufRead, Write};
        let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
        let base = format!("http://{}", listener.local_addr().unwrap());
        let url = format!("{base}/repos/USA-RedDragon/relift/releases");
        let handle = std::thread::spawn(move || {
            responses.into_iter().map(|(status,body)| {
            let (mut socket, _) = listener.accept().unwrap();
            let request = std::io::BufReader::new(&socket).lines().map(Result::unwrap).take_while(|l| !l.is_empty()).collect::<Vec<_>>().join("\n");
            let body = body.replace("BASE", &base);
            write!(socket,"HTTP/1.1 {status}\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{body}",body.len()).unwrap();
            request
        }).collect()
        });
        (url, handle)
    }

    const API: &str = include_str!("../tests/fixtures/releases.json");
    const ZERO: &str = "0000000000000000000000000000000000000000000000000000000000000000";

    /// The manifests the fixture's releases point to, in the order the launcher reads them.
    fn manifests() -> Vec<String> {
        use crate::releases::testing::manifest;
        vec![
            manifest(
                "cli-v1.0.0",
                (20, 20, 20),
                &[],
                &[("relift-linux-x64", 4, ZERO)],
            ),
            manifest(
                "runtime-gb-v1.0.0",
                (20, 20, 20),
                &["linux-x64"],
                &[("runtime-gb.tar.zst", 123, ZERO)],
            ),
        ]
    }

    fn responses(page: &str) -> Vec<(&'static str, String)> {
        let mut r = vec![("200 OK", page.to_string())];
        r.extend(manifests().into_iter().map(|m| ("200 OK", m)));
        r
    }

    #[test]
    fn releases_map_assets_and_verify_the_selected_file() {
        let mut served = responses(API);
        served.push(("200 OK", "oops".into()));
        let (url, requests) = server(served);
        let root = dir("web");
        let mut m = Manager::new(Some(root.clone()), Some(&url), Arc::new(AnyTransport));
        let files = &m.catalog().unwrap().components;
        assert_eq!(
            files.iter().map(Component::id).collect::<Vec<_>>(),
            ["relift-cli-linux-x64", "runtime-gb-linux-x64"]
        );
        assert_eq!(files[0].version, "1.0.0");
        assert_eq!(files[1].size, 123);
        m.set_host("linux-x64");
        assert_eq!(m.download_cli_only(), 1);
        settle(&mut m);
        assert!(matches!(&m.views()[0].state,State::Failed(s) if s.contains("checksum")));
        assert!(m.installed().0.is_empty());
        let req = requests.join().unwrap();
        assert!(req[0].starts_with("GET /repos/USA-RedDragon/relift/releases?per_page=100&page=1 "));
        assert!(req[1].starts_with("GET /cli-v1/manifest.json "));
        for request in req {
            assert!(!request.to_lowercase().contains("authorization:"));
        }
    }

    #[test]
    fn every_page_of_releases_is_read() {
        let one = |tag: &str, n: usize| {
            serde_json::json!({"tag_name":tag,"draft":false,"prerelease":true,"assets":[
                {"name":"relift-linux-x64","size":4,"browser_download_url":format!("BASE/{n}/relift-linux-x64")},
                {"name":"manifest.json","size":300,"browser_download_url":format!("BASE/{n}/manifest.json")}]})
        };
        let filler: Vec<_> = (0..100)
            .map(|i| one(&format!("cli-v0.0.{i}-rc.1"), i))
            .collect();
        let second =
            serde_json::json!([serde_json::from_str::<serde_json::Value>(API_RUNTIME).unwrap()]);
        let (url, requests) = server(vec![
            ("200 OK", serde_json::to_string(&filler).unwrap()),
            ("200 OK", second.to_string()),
            ("200 OK", manifests()[1].clone()),
        ]);
        let m = Manager::new(Some(dir("pages")), Some(&url), Arc::new(AnyTransport));
        let ids: Vec<_> = m
            .catalog()
            .unwrap()
            .components
            .iter()
            .map(Component::id)
            .collect();
        assert_eq!(ids, ["runtime-gb-linux-x64"], "found beyond page one");
        let req = requests.join().unwrap();
        assert!(req[0].contains("page=1 "));
        assert!(req[1].contains("page=2 "));
        assert_eq!(req.len(), 3);
    }

    const API_RUNTIME: &str = r#"{"tag_name":"runtime-gb-v1.0.0","draft":false,"prerelease":false,"assets":[
        {"name":"runtime-gb.tar.zst","size":123,"browser_download_url":"BASE/rt-gb/runtime-gb.tar.zst"},
        {"name":"manifest.json","size":300,"browser_download_url":"BASE/rt-gb/manifest.json"}]}"#;

    #[test]
    fn releases_revalidate_the_catalog_without_refetching_manifests() {
        let mut served = responses(API);
        served[0].0 = "200 OK\r\nETag: W/\"abc\"";
        served.push(("304 Not Modified", String::new()));
        let (url, requests) = server(served);
        let root = dir("etag");
        let load = || Manager::new(Some(root.clone()), Some(&url), Arc::new(AnyTransport));
        let mut first = load();
        let rows = first.catalog().unwrap().clone();
        first.refresh();
        assert!(first.checking());
        assert_eq!(&rows, first.catalog().unwrap());
        let deadline = std::time::Instant::now() + Duration::from_secs(4);
        while first.checking() {
            first.tick();
            assert!(std::time::Instant::now() < deadline);
            std::thread::yield_now();
        }
        assert_eq!(&rows, first.catalog().unwrap());
        assert!(first.views().is_empty());
        let requests = requests.join().unwrap();
        assert!(requests[3].contains("If-None-Match: W/\"abc\""));
    }

    #[test]
    fn releases_respect_rate_limits_across_restarts() {
        for code in [
            "403 Forbidden\r\nX-RateLimit-Remaining: 0",
            "429 Too Many Requests\r\nRetry-After: 120",
        ] {
            let (url, requests) = server(vec![(code, String::new())]);
            let root = dir("limit");
            for _ in 0..2 {
                let m = Manager::new(Some(root.clone()), Some(&url), Arc::new(AnyTransport));
                assert!(m.catalog().unwrap_err().contains("GitHub's request limit"));
            }
            assert_eq!(requests.join().unwrap().len(), 1);
        }
    }

    #[test]
    fn releases_reject_a_missing_or_corrupt_manifest() {
        for text in [
            String::new(),
            "{}".to_string(),
            manifests()[0].replace(ZERO, "x"),
        ] {
            let (url, _) = server(vec![("200 OK", API.into()), ("200 OK", text)]);
            let m = Manager::new(
                Some(dir("bad-manifest")),
                Some(&url),
                Arc::new(AnyTransport),
            );
            assert!(m.catalog().is_err());
        }
    }

    #[test]
    fn releases_opt_in_shows_previews_but_prefers_a_final_of_the_same_version() {
        for (name, tag, expected) in [
            ("preview", "cli-v2.0.0-beta.1", "2.0.0-beta.1"),
            ("stable", "cli-v1.0.0-beta.1", "1.0.0"),
        ] {
            let first = crate::releases::testing::manifest(
                if name == "preview" { tag } else { "cli-v1.0.0" },
                (20, 20, 20),
                &[],
                &[("relift-linux-x64", 4, ZERO)],
            );
            let (url, _) = server(vec![
                ("200 OK", API.replace("cli-v2.0.0-beta.1", tag)),
                ("200 OK", first),
                ("200 OK", manifests()[1].clone()),
            ]);
            let catalog = crate::releases::fixture(&url, true, Some(&dir(name))).unwrap();
            assert_eq!(catalog.components[0].version, expected);
        }
    }
    #[test]
    fn invalid_archives_never_publish_a_record_or_leave_a_partial_tree() {
        for fault in ["layout", "link", "escape", "duplicate", "broken"] {
            let (_, index) = release(fault);
            let root = dir(&format!("invalid-{fault}"));
            let mut m = Manager::new(Some(root.clone()), Some(&index), Arc::new(FileTransport));
            m.selection.guests.insert("gb".into());
            m.selection.hosts.insert("linux-x64".into());
            assert_eq!(m.download_selected(), 1);
            settle(&mut m);
            assert!(matches!(&m.views()[0].state, State::Failed(_)), "{fault}");
            assert!(Installed::scan(&root).0.is_empty());
            assert!(!root.join("runtime-gb-linux-x64/1.0.0").exists());
            assert!(!root.join("runtime-gb-linux-x64/outside").exists());
        }
    }
    #[test]
    fn runtime_archives_accept_explicit_directory_entries() {
        let (_, index) = release("directory");
        let mut m = Manager::new(Some(dir("dirs")), Some(&index), Arc::new(FileTransport));
        m.selection.guests.insert("gb".into());
        m.selection.hosts.insert("linux-x64".into());
        m.download_selected();
        settle(&mut m);
        assert_eq!(m.views()[0].state, State::Done);
    }
    #[test]
    fn releases_offer_runtime_archives_for_cross_builds() {
        for host in ["android-x64", "ios-sim-arm64"] {
            let page = format!("[{API_RUNTIME}]");
            let text = crate::releases::testing::manifest(
                "runtime-gb-v1.0.0",
                (20, 20, 20),
                &["linux-x64", host],
                &[("runtime-gb.tar.zst", 123, ZERO)],
            );
            let (url, _) = server(vec![("200 OK", page), ("200 OK", text)]);
            let mut m = Manager::new(Some(dir(host)), Some(&url), Arc::new(AnyTransport));
            m.selection.guests.insert("gb".into());
            m.selection.hosts.insert(host.into());
            assert_eq!(
                m.plan().fetch.iter().map(Component::id).collect::<Vec<_>>(),
                [format!("runtime-gb-{host}")]
            );
        }
    }
}
