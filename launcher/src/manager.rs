//! The component manager the Activity screen drives: it joins the index, the user's picks, the
//! download queue and the installed list, and keeps them in step.
use crate::components::{self, Catalog, Component, Installed, Pins, Plan, Selection, Tool};
use crate::downloads::{
    AnyTransport, DownloadId, DownloadQueue, Transport, View, DEFAULT_SIMULTANEOUS,
};
use std::collections::HashMap;
use std::path::PathBuf;
use std::sync::Arc;
use std::time::Duration;
use web_time::Instant;

/// A successful check found no usable releases.
pub const NO_INDEX: &str =
    "No component releases are published yet, so there is nothing to download.";

pub struct Manager {
    root: Option<PathBuf>,
    host: String,
    catalog: Result<Catalog, String>,
    discovery: Option<crate::platform::tasks::Task<Result<Catalog, String>>>,
    discover_pending: bool,
    refresh_source: Option<(String, bool)>,
    pub selection: Selection,
    queue: DownloadQueue,
    wanted: HashMap<DownloadId, Component>,
    /// Rows added together by the most recent request that included the CLI.
    cli_request: Vec<DownloadId>,
    rustlib_consent: std::collections::BTreeSet<(String, String)>,
    installed: Installed,
    cli: Option<PathBuf>,
    /// Count completed installs by binary. Keep the count across removal: the
    /// picker can hide both removal and reinstall from a waiting caller.
    cli_generations: HashMap<PathBuf, u64>,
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
        let remote = fixture.is_some_and(|source| {
            crate::releases::loopback(source.strip_prefix("file://").unwrap_or(source))
        });
        let initial = fixture.filter(|_| !remote);
        let mut manager = Self::configured(root, initial, Arc::new(AnyTransport), preview);
        if fixture.is_none() || remote {
            manager.discover_pending = true;
            manager.refresh_source =
                Some((fixture.unwrap_or(crate::releases::API).into(), preview));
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
            cli_generations: HashMap::new(),
            pins: Pins::default(),
            active_time: Duration::ZERO,
            last_tick: None,
            batch_base: 0,
            root,
            host: components::own_host(),
            catalog,
            discovery: None,
            discover_pending: false,
            refresh_source: fixture.map(|f| (f.into(), preview)),
            selection: Selection::default(),
            queue: DownloadQueue::new(transport, DEFAULT_SIMULTANEOUS),
            wanted: HashMap::new(),
            cli_request: Vec::new(),
            rustlib_consent: Default::default(),
        };
        m.rescan();
        m
    }

    pub(crate) fn discover(&mut self) {
        if self.discover_pending {
            self.catalog = Err("Checking GitHub Releases...".into());
            self.refresh();
        }
    }

    pub(crate) fn refresh(&mut self) {
        if self.checking() {
            return;
        }
        if let Some((source, preview)) = self.refresh_source.clone() {
            self.discover_pending = false;
            let root = self.root.clone();
            self.discovery = Some(crate::platform::tasks::spawn(move || {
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
            self.cli = self
                .installed
                .versions(&id)
                .first()
                .map(|p| Self::cli_path(root, &id, &p.version, &self.host));
            self.pins = Pins::load(root);
        }
    }

    pub fn catalog(&self) -> Result<&Catalog, &str> {
        self.catalog.as_ref().map_err(String::as_str)
    }

    pub(crate) fn installed_cli(&self) -> Option<&std::path::Path> {
        self.cli.as_deref()
    }

    fn cli_version(&self) -> Option<&str> {
        self.installed_cli()?.parent()?.file_name()?.to_str()
    }

    fn cli_path(root: &std::path::Path, id: &str, version: &str, host: &str) -> PathBuf {
        let binary = root.join(id).join(version).join(components::cli_name(host));
        std::path::absolute(&binary).unwrap_or(binary)
    }

    pub(crate) fn cli_generation(&self, selected: Option<&std::path::Path>) -> u64 {
        selected
            .and_then(|path| self.cli_generations.get(path))
            .copied()
            .unwrap_or_default()
    }

    #[cfg(not(target_arch = "wasm32"))]
    pub(crate) fn component_root(&self) -> Option<&std::path::Path> {
        self.root.as_deref()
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

    pub(crate) fn verified_tool(&self, tool: Tool) -> Option<PathBuf> {
        let root = self.root.as_deref()?;
        if tool.rust_archive().is_some() {
            return match self.tool_offer(tool) {
                Some(offer) => offer.verified_archive(root),
                None => tool
                    .archive_receipt(root, &self.host, self.cli_version()?)
                    .map(|(path, _)| path),
            };
        }
        tool.installed(root, &self.host)
    }

    pub(crate) fn tool_offer(&self, tool: Tool) -> Option<&Component> {
        tool.supports_host(&self.host).then_some(())?;
        self.root.as_ref()?;
        self.catalog().ok()?.components.iter().find(|c| {
            c.native_tool() == Some(tool)
                && c.host == self.host
                && tool.accepts_version(&c.version)
                && (tool.rust_archive().is_none()
                    || tool == Tool::ScreenFx
                    || self.cli_version() == Some(c.version.as_str()))
        })
    }

    pub(crate) fn tool_state(&self, tool: Tool) -> Option<(DownloadId, crate::downloads::State)> {
        let offer = self.tool_offer(tool)?;
        self.archived_state(offer)
    }

    pub(crate) fn archived_state(
        &self,
        offer: &Component,
    ) -> Option<(DownloadId, crate::downloads::State)> {
        self.views().into_iter().find_map(|view| {
            (self.wanted.get(&view.id) == Some(offer)).then_some((view.id, view.state))
        })
    }

    pub(crate) fn archive_offer(&self, tool: Tool, version: &str) -> Option<&Component> {
        self.catalog().ok()?.components.iter().find(|offer| {
            offer.native_tool() == Some(tool)
                && offer.version == version
                && offer.host == "linux-x64"
                && offer.rustlib.is_some()
                && tool != Tool::ScreenFx
        })
    }

    pub(crate) fn archive_consent(&self, offer: &Component) -> bool {
        if offer.native_tool() == Some(Tool::ScreenFx) {
            return false;
        }
        self.rustlib_consent
            .contains(&(offer.host.clone(), offer.version.clone()))
            || self.root.as_ref().is_some_and(|root| {
                Tool::RUST_LIBS.into_iter().any(|tool| {
                    self.archive_offer(tool, &offer.version)
                        .is_some_and(|candidate| candidate.verified_archive(root).is_some())
                })
            })
    }

    pub(crate) fn download_late_archive(&mut self, offer: &Component) -> Result<(), String> {
        let tool = offer.native_tool().ok_or("Not a Rust library.")?;
        if self.archive_offer(tool, &offer.version) != Some(offer) {
            return Err("The Rust library offer changed. Check again.".into());
        }
        self.download_offer(offer, tool)
    }

    pub(crate) fn download_tool(
        &mut self,
        missing: &[String],
        consent: &Component,
    ) -> Result<(), String> {
        let tool = consent.native_tool().ok_or("Not a native tool.")?;
        if !missing.iter().any(|row| Tool::for_row(row) == Some(tool))
            || self.tool_offer(tool) != Some(consent)
        {
            return Err("The current build does not have this tool offer. Check again.".into());
        }
        self.download_offer(consent, tool)
    }

    fn download_offer(&mut self, consent: &Component, tool: Tool) -> Result<(), String> {
        use crate::downloads::State;
        let root = self.root.as_ref().ok_or("Choose a component directory.")?;
        let rustlib = consent.rustlib.is_some();
        let present = if rustlib {
            consent.verified_archive(root)
        } else {
            self.verified_tool(tool)
        };
        if present.is_some() {
            return Ok(());
        }
        let component = root.join(consent.id());
        match component.symlink_metadata() {
            Ok(meta) if !meta.is_dir() => {
                return Err(format!(
                    "Not a component directory: {}",
                    component.display()
                ))
            }
            Ok(_) => (),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => (),
            Err(e) => return Err(e.to_string()),
        }
        let version = component.join(&consent.version);
        match version.symlink_metadata() {
            Ok(_) => {
                return Err(format!(
                    "The installed {} failed verification. Remove {} and download it again.",
                    tool.label(),
                    version.display()
                ))
            }
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => (),
            Err(e) => return Err(e.to_string()),
        }
        match self.archived_state(consent) {
            Some((id, State::Failed(_) | State::Cancelled)) => self.queue.retry(id),
            Some((id, State::Paused)) => self.queue.resume(id),
            Some(_) => (),
            None => {
                self.queue_all(vec![consent.clone()]);
            }
        }
        if rustlib && tool != Tool::ScreenFx {
            self.rustlib_consent
                .insert((consent.host.clone(), consent.version.clone()));
        }
        Ok(())
    }

    /// Each installed component has its own release stream. Never offer a
    /// new host, a downgrade or a change to a game's pinned version here.
    pub(crate) fn upgrades(&self) -> Vec<(String, Component)> {
        let mut matches = Vec::new();
        if let Ok(catalog) = self.catalog() {
            for c in catalog
                .components
                .iter()
                .filter(|c| c.native_tool().is_none())
            {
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
            self.cli_request.clear();
            self.active_time = Duration::ZERO;
        }
        let mut added = Vec::new();
        let mut includes_cli = false;
        for c in files {
            let id = self.queue.add_component(&root, &c);
            let cli = c.kind == components::Kind::Cli;
            if self.wanted.insert(id, c).is_none() {
                added.push(id);
                includes_cli |= cli;
            }
        }
        let count = added.len();
        if includes_cli {
            self.cli_request = added;
        }
        if fresh {
            self.batch_base = self.queue.views().iter().map(|v| v.got).sum();
        }
        count
    }

    /// Don't interrupt live transfers. Only rows requested with the CLI should
    /// hold the picker open for Resume or Try again, which reuse the row ID.
    pub(crate) fn can_leave_cli_queue(&self) -> bool {
        use crate::downloads::State;
        self.views().iter().all(|v| match v.state {
            State::Done => true,
            State::Queued | State::Active | State::Cancelling => false,
            State::Failed(_) | State::Cancelled | State::Paused => {
                !self.cli_request.contains(&v.id)
            }
        })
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
            .is_some_and(crate::platform::tasks::Task::is_finished)
        {
            self.finish_discovery();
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
            if view.state != crate::downloads::State::Done {
                continue;
            }
            let Some(component) = self.wanted.remove(&view.id) else {
                continue;
            };
            changed = true;
            if component.kind == components::Kind::Cli {
                if let Some(root) = &self.root {
                    let path =
                        Self::cli_path(root, &component.id(), &component.version, &component.host);
                    *self.cli_generations.entry(path).or_default() += 1;
                }
            }
        }
        if changed {
            self.rescan();
        }
    }

    fn finish_discovery(&mut self) {
        if let Some(task) = self.discovery.take() {
            self.catalog = task
                .join()
                .unwrap_or_else(|| Err("Could not check releases.".into()))
                .and_then(|catalog| {
                    if catalog.components.is_empty() {
                        Err(NO_INDEX.into())
                    } else {
                        Ok(catalog)
                    }
                });
        }
    }

    #[cfg(not(target_arch = "wasm32"))]
    fn install_screenfx(mut self) -> Result<PathBuf, String> {
        use crate::downloads::State;
        let tool = Tool::ScreenFx;
        if !tool.supports_host(&self.host) {
            return Err(format!("ScreenFX is not available on {}.", self.host));
        }
        let root = self.root.clone().ok_or("No component directory.")?;
        self.discover();
        self.finish_discovery();
        self.catalog()?;
        let offer = self
            .tool_offer(tool)
            .ok_or("No pinned ScreenFX release.")?
            .clone();
        self.download_tool(&[tool.label().into()], &offer)?;
        if let Some((id, _)) = self.archived_state(&offer) {
            match self.queue.wait_for(id) {
                Some(State::Done) => (),
                Some(State::Failed(why)) => return Err(why),
                _ => return Err("ScreenFX download did not complete.".into()),
            }
        }
        offer
            .verified_archive(&root)
            .ok_or_else(|| "Installed ScreenFX failed verification.".into())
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

#[cfg(not(target_arch = "wasm32"))]
/// Dispatches the exact headless consent command before opening the launcher window.
pub fn screenfx_install_command(
    args: impl IntoIterator<Item = std::ffi::OsString>,
    manager: impl FnOnce() -> Manager,
) -> Option<Result<PathBuf, String>> {
    let mut args = args.into_iter();
    if args.next()?.as_os_str() != "--install-screenfx" {
        return None;
    }
    let target = match args.next() {
        None => None,
        Some(flag) if flag == "--target" => match args.next().and_then(|v| v.into_string().ok()) {
            Some(host) if Tool::ScreenFx.supports_host(&host) && args.next().is_none() => {
                Some(host)
            }
            _ => {
                return Some(Err(
                    "Use --install-screenfx --target with one supported host.".into(),
                ))
            }
        },
        Some(_) => {
            return Some(Err(
                "Use --install-screenfx or --install-screenfx --target <host>.".into(),
            ))
        }
    };
    let mut manager = manager();
    if let Some(host) = target {
        manager.set_host(&host);
    }
    Some(manager.install_screenfx())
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
        let paths = vec![
            "runtime/core/core.h".to_string(),
            format!("runtime/guests/{guest}/entry.c"),
            "guests/gb/devices/Cargo.toml".into(),
            "gpus/xlate/Cargo.toml".into(),
            "cpus/rtcode/Cargo.toml".into(),
        ];
        source_archive(paths, fault)
    }

    fn source_archive(mut paths: Vec<String>, fault: &str) -> Vec<u8> {
        let mut tar = tar::Builder::new(Vec::new());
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

    pub(crate) fn stage(
        rel: &std::path::Path,
        tag: &str,
        file: &str,
        targets: &[&str],
        body: &[u8],
    ) -> serde_json::Value {
        use crate::releases::testing::{entry, manifest};
        std::fs::create_dir_all(rel.join(tag)).unwrap();
        crate::fixture_file(rel.join(tag).join(file), body).unwrap();
        let sha: String = Sha256::digest(body)
            .iter()
            .map(|b| format!("{b:02x}"))
            .collect();
        let files = [(file, body.len() as u64, sha.as_str())];
        let text = manifest(tag, (20, 20, 20), targets, &files);
        crate::fixture_file(rel.join(tag).join("manifest.json"), &text).unwrap();
        entry(tag, &format!("{tag}/"), &files, &text)
    }

    pub(crate) fn native_tool_fixture(dir: &std::path::Path) -> Manager {
        use serde_json::json;
        struct Mirror(PathBuf);
        impl Transport for Mirror {
            fn open(&self, url: &str, start: u64) -> Result<Box<dyn std::io::Read + Send>, String> {
                let file = url
                    .strip_prefix("https://tools.invalid/")
                    .map_or_else(|| PathBuf::from(url), |p| self.0.join(p));
                FileTransport.open(file.to_str().unwrap(), start)
            }
        }
        let mut index = Vec::new();
        let mirror = dir.join("mirror");
        let primary = dir.join("primary");
        let desktop = [
            "linux-x64",
            "linux-arm64",
            "macos-x64",
            "macos-arm64",
            "windows-x64",
            "windows-arm64",
        ];
        for (tool, hosts, version) in [
            ("zig", desktop.as_slice(), "7.8.9"),
            ("ninja", desktop.as_slice(), "7.8.9"),
            ("appimagetool", &["linux-x64", "linux-arm64"][..], "1.9.1"),
        ] {
            let tag = format!("toolchain-{tool}-v{version}");
            let license = format!("{tool}-LICENSE.txt");
            for root in [&primary, &mirror] {
                std::fs::create_dir_all(root.join(&tag)).unwrap();
            }
            let mut files = Vec::new();
            let mut stage = |file: &str, data: &[u8]| {
                let path = format!("{tag}/{file}");
                crate::fixture_file(primary.join(&path), b"wrong").unwrap();
                crate::fixture_file(mirror.join(&path), data).unwrap();
                let hash = crate::toolchain::hex(data);
                let row = json!({"name":file, "size":data.len(), "sha256":hash,
                    "urls":[path,format!("https://tools.invalid/{path}")]});
                files.push((file.to_owned(), data.len() as u64, hash));
                row
            };
            let mut rows = Vec::new();
            for host in hosts {
                let windows = host.starts_with("windows-");
                let (suffix, bytes) = match tool {
                    "zig" => {
                        let exe = if windows { "zig.exe" } else { "zig" };
                        (
                            ".tar.zst",
                            source_archive(vec![exe.into(), "lib/std/std.zig".into()], ""),
                        )
                    }
                    "ninja" => (if windows { ".exe" } else { "" }, b"fixture ninja".to_vec()),
                    _ => (".AppImage", b"fixture appimagetool".to_vec()),
                };
                let name = format!("{tool}-{host}{suffix}");
                let bytes = if *host == "linux-x64" && tool != "appimagetool" {
                    std::env::var_os("RELIFT_TEST_NATIVE_TOOL_PACKS")
                        .map(|path| std::fs::read(PathBuf::from(path).join(&name)).unwrap())
                        .unwrap_or(bytes)
                } else {
                    bytes
                };
                let mut row = stage(&name, &bytes);
                row["host"] = (*host).into();
                rows.push(row);
            }
            let notice = stage(&license, format!("fixture license for {tool}").as_bytes());
            let manifest = json!({"schema":1,"component":"toolchain","tag":tag,"version":version,
                "assets":rows,"sidecars":[notice]})
            .to_string();
            crate::fixture_file(primary.join(&tag).join("manifest.json"), &manifest).unwrap();
            let files: Vec<_> = files
                .iter()
                .map(|(name, size, hash)| (name.as_str(), *size, hash.as_str()))
                .collect();
            index.push(crate::releases::testing::entry(
                &tag,
                &format!("{tag}/"),
                &files,
                &manifest,
            ));
        }
        let list = primary.join("releases.json");
        crate::fixture_file(&list, serde_json::to_vec(&index).unwrap()).unwrap();
        let mut manager = Manager::new(
            Some(dir.join("installed")),
            list.to_str(),
            Arc::new(Mirror(mirror)),
        );
        manager.set_host("linux-x64");
        manager
    }

    #[test]
    fn managed_tool_install_requires_exact_consent_and_verifies_all_payloads() {
        let tmp = tempfile::tempdir().unwrap();
        let mut manager = native_tool_fixture(tmp.path());
        for (tool, row) in [
            (Tool::Ninja, "Ninja"),
            (Tool::Zig, "C compiler"),
            (Tool::AppImage, "AppImage tool"),
        ] {
            let offer = manager.tool_offer(tool).unwrap().clone();
            let missing = [row.to_owned()];
            let mut stale = offer.clone();
            stale.version = "6.7.8".into();
            assert!(manager.download_tool(&missing, &stale).is_err());
            assert!(manager.download_tool(&["NASM".into()], &offer).is_err());
            manager.set_host("linux-arm64");
            assert!(manager.download_tool(&missing, &offer).is_err());
            manager.set_host("linux-x64");
            assert!(manager.tool_state(tool).is_none());
            manager.download_tool(&missing, &offer).unwrap();
            let deadline = Instant::now() + Duration::from_secs(90);
            while manager.queue.unfinished() > 0 {
                assert!(Instant::now() < deadline);
                manager.tick();
                std::thread::yield_now();
            }
            manager.tick();
            assert_eq!(manager.views().last().unwrap().state, State::Done);
            let binary = manager
                .verified_tool(tool)
                .expect("verified managed binary");
            assert!(binary.is_absolute());
            assert_eq!(
                std::fs::read_to_string(binary.parent().unwrap().join("LICENSE")).unwrap(),
                format!("fixture license for {}", tool.slug())
            );
            assert!(manager.installed().has(&offer.id(), &offer.version));
        }
        let zig = manager.verified_tool(Tool::Zig).unwrap();
        let ninja = manager.verified_tool(Tool::Ninja).unwrap();
        assert_eq!(zig.file_name().unwrap(), "zig");
        let packager = manager.verified_tool(Tool::AppImage).unwrap();
        assert_eq!(manager.installed().0.len(), 3);
        #[cfg(all(target_os = "linux", target_arch = "x86_64"))]
        if let Some(cli) = std::env::var_os("RELIFT_TEST_MANAGED_BUILD_CLI") {
            use crate::jobs::JobState;
            let mut backend = crate::Backend::new(Vec::new(), Some(cli.into()));
            backend.select_cli(&manager);
            let args = [
                "relift",
                "--cache-dir",
                "cache",
                "-j",
                "2",
                "build",
                "--dev",
            ]
            .map(str::to_owned);
            let job = backend.enqueue("managed test", "", &args);
            backend.start_worker().unwrap().join().unwrap();
            assert_eq!(
                backend.queue().lock().unwrap().job(job).unwrap().state(),
                &JobState::Done
            );
        }
        crate::fixture_file(zig.parent().unwrap().join("lib/std/std.zig"), b"bad!").unwrap();
        assert!(manager.verified_tool(Tool::Zig).is_none());
        crate::fixture_file(&ninja, b"broken binary").unwrap();
        assert!(manager.verified_tool(Tool::Ninja).is_none());
        crate::fixture_file(packager, b"bad appimagetool").unwrap();
        assert!(manager.verified_tool(Tool::AppImage).is_none());
    }

    #[test]
    fn windows_zig_keeps_the_exe_and_sibling_library() {
        let tmp = tempfile::tempdir().unwrap();
        let manager = native_tool_fixture(tmp.path());
        let mut offer = manager.tool_offer(Tool::Zig).unwrap().clone();
        offer.host = "windows-arm64".into();
        let base = tmp.path().join(offer.id());
        std::fs::create_dir(&base).unwrap();
        let dest = base.join(&offer.version);
        let part = tmp.path().join("part");
        let mut archive = tar::Builder::new(Vec::new());
        let executable = b"#!/bin/sh\nset -eu\n[ \"${0##*/}\" = zig.exe ]\nIFS= read -r data < \"${0%/*}/lib/std/std.zig\"\nprintf '%s' \"$data\"\n";
        for (name, bytes) in [
            ("zig.exe", executable.as_slice()),
            ("lib/std/std.zig", b"sibling library\n"),
        ] {
            let mut header = tar::Header::new_gnu();
            header.set_mode(0o644);
            header.set_size(bytes.len() as u64);
            header.set_cksum();
            archive.append_data(&mut header, name, bytes).unwrap();
        }
        let data = zstd::encode_all(archive.into_inner().unwrap().as_slice(), 1).unwrap();
        crate::fixture_file(&part, data).unwrap();
        components::install::publish(
            &offer,
            &part,
            &dest,
            Some(b"notice"),
            &std::sync::atomic::AtomicBool::new(false),
        )
        .unwrap();
        let binary = Tool::Zig.installed(tmp.path(), "windows-arm64").unwrap();
        assert_eq!(binary, dest.join("zig.exe"));
        assert!(dest.join("lib/std/std.zig").is_file());
        #[cfg(unix)]
        {
            use crate::platform::{ChildRunner, Invocation, Outcome, Runner};
            let runner = ChildRunner::new("/bin/sh")
                .with_tools(vec![(Tool::Zig.variable(), binary.into_os_string())]);
            let report = runner.run(
                &Invocation {
                    args: &["-c".into(), "exec \"$RELIFT_ZIG\"".into()],
                    project: Some(tmp.path()),
                    observe: None,
                },
                &|| false,
            );
            assert_eq!(report.outcome, Outcome::Success, "{report:?}");
            assert_eq!(report.stdout, b"sibling library");
        }
    }

    #[test]
    fn windows_zig_rejects_ambiguous_archive_paths() {
        let tmp = tempfile::tempdir().unwrap();
        let manager = native_tool_fixture(tmp.path());
        let mut offer = manager.tool_offer(Tool::Zig).unwrap().clone();
        offer.host = "windows-arm64".into();
        let dest = tmp.path().join("install");
        let part = tmp.path().join("part");
        for name in ["lib/.. /bad", "lib/CON.txt", "lib/com¹.c", "lib/bad?name"] {
            let data = source_archive(
                vec!["zig.exe".into(), "lib/std/std.zig".into(), name.into()],
                "",
            );
            crate::fixture_file(&part, data).unwrap();
            let error = components::install::publish(
                &offer,
                &part,
                &dest,
                Some(b"notice"),
                &std::sync::atomic::AtomicBool::new(false),
            )
            .unwrap_err();
            assert_eq!(error.to_string(), "Unsupported Zig archive entry", "{name}");
            assert!(!dest.exists());
        }
    }

    #[test]
    fn invalid_zig_packs_leave_no_install() {
        let tmp = tempfile::tempdir().unwrap();
        let manager = native_tool_fixture(tmp.path());
        let offer = manager.tool_offer(Tool::Zig).unwrap();
        let dest = tmp.path().join("target");
        let part = tmp.path().join("part");
        for fault in [
            "layout",
            "duplicate",
            "link",
            "escape",
            "broken",
            "directory",
        ] {
            let data = source_archive(vec!["zig".into(), "lib/std/std.zig".into()], fault);
            crate::fixture_file(&part, data).unwrap();
            let result = components::install::publish(
                offer,
                &part,
                &dest,
                Some(b"notice"),
                &std::sync::atomic::AtomicBool::new(false),
            );
            assert!(result.is_err(), "{fault}");
            assert!(!dest.exists());
        }
    }

    #[test]
    fn managed_build_tools_are_host_specific_and_not_bulk_downloads() {
        let tmp = tempfile::tempdir().unwrap();
        let mut manager = native_tool_fixture(tmp.path());
        for host in [
            "linux-x64",
            "linux-arm64",
            "macos-x64",
            "macos-arm64",
            "windows-x64",
            "windows-arm64",
        ] {
            manager.set_host(host);
            for tool in [Tool::Zig, Tool::Ninja] {
                let offer = manager.tool_offer(tool).unwrap();
                assert_eq!(offer.id(), format!("toolchain-{}-{host}", tool.slug()));
            }
            assert_eq!(
                manager
                    .tool_offer(Tool::AppImage)
                    .map(|offer| offer.host.as_str()),
                host.starts_with("linux-").then_some(host)
            );
        }
        manager.set_host("android-arm64");
        for tool in [Tool::Zig, Tool::Ninja, Tool::AppImage] {
            assert!(manager.tool_offer(tool).is_none());
        }
        manager.selection.toolchain = true;
        assert_eq!(manager.download_selected(), 0);
        assert!(manager.views().is_empty());
    }

    #[test]
    fn nasm_uses_the_pinned_local_mirror_only_after_build_tool_consent() {
        use crate::releases::testing::entry;
        use serde_json::json;
        struct LocalMirror(PathBuf, std::sync::Mutex<Vec<String>>);
        impl Transport for LocalMirror {
            fn open(&self, url: &str, start: u64) -> Result<Box<dyn std::io::Read + Send>, String> {
                self.1.lock().unwrap().push(url.to_owned());
                let path = url
                    .strip_prefix("https://nasm-test.invalid/")
                    .map_or_else(|| PathBuf::from(url), |p| self.0.join(p));
                FileTransport.open(path.to_str().unwrap(), start)
            }
        }
        let temp = tempfile::tempdir().unwrap();
        let releases = temp.path().join("releases");
        let mirror = temp.path().join("mirror");
        let tag = "toolchain-nasm-v1.0.0";
        for directory in [&releases, &mirror] {
            std::fs::create_dir_all(directory.join(tag)).unwrap();
        }
        let bodies = [
            std::env::var_os("RELIFT_TEST_NASM_BINARY")
                .map(|p| std::fs::read(p).unwrap())
                .unwrap_or_else(|| b"fixture linux executable".to_vec()),
            b"fixture mac executable".to_vec(),
            b"fixture windows executable".to_vec(),
            std::env::var_os("RELIFT_TEST_NASM_LICENSE")
                .map(|p| std::fs::read(p).unwrap())
                .unwrap_or_else(|| b"fixture BSD license".to_vec()),
        ];
        let names = [
            "nasm-linux-x64",
            "nasm-macos-x64",
            "nasm-windows-x64.exe",
            "nasm-LICENSE.txt",
        ];
        let hashes: Vec<_> = bodies.iter().map(|b| crate::toolchain::hex(b)).collect();
        let files: Vec<_> = names
            .iter()
            .zip(&bodies)
            .zip(&hashes)
            .map(|((&name, body), hash)| (name, body.len() as u64, hash.as_str()))
            .collect();
        let mut entries = vec![];
        for ((name, size, hash), body) in files.iter().zip(&bodies) {
            let primary = releases.join(tag).join(name);
            let second = mirror.join(tag).join(name);
            let bad = vec![0u8; body.len()];
            crate::fixture_file(primary, &bad).unwrap();
            crate::fixture_file(second, body).unwrap();
            entries.push(json!({"name":name,"size":size,"sha256":hash,
                "urls":[format!("{tag}/{name}"), format!("https://nasm-test.invalid/{tag}/{name}")]}));
        }
        for (entry, host) in entries.iter_mut().zip(components::NASM_HOSTS) {
            entry["host"] = host.into();
        }
        let sidecar = entries.pop().unwrap();
        let manifest = json!({"schema":1,"component":"toolchain","tag":tag,"version":"1.0.0",
            "assets":entries,"sidecars":[sidecar]})
        .to_string();
        crate::fixture_file(releases.join(tag).join("manifest.json"), &manifest).unwrap();
        let list = releases.join("releases.json");
        crate::fixture_file(
            &list,
            json!([entry(tag, &format!("{tag}/"), &files, &manifest)]).to_string(),
        )
        .unwrap();
        let transport = Arc::new(LocalMirror(mirror, Default::default()));
        let root = temp.path().join("installed");
        let mut manager = Manager::new(Some(root.clone()), list.to_str(), transport.clone());
        manager.set_host("linux-x64");
        assert_eq!(manager.catalog().unwrap().components.len(), 3);
        manager.selection.toolchain = true;
        assert_eq!(
            manager.download_selected(),
            0,
            "generic tool selection must not imply NASM consent"
        );
        assert!(transport.1.lock().unwrap().is_empty());
        let offer = manager.tool_offer(Tool::Nasm).unwrap().clone();
        assert!(manager.download_tool(&[], &offer).is_err());
        let mut stale = offer.clone();
        stale.sha256 = Some("0".repeat(64));
        assert!(manager.download_tool(&["NASM".into()], &stale).is_err());
        assert!(transport.1.lock().unwrap().is_empty());
        manager.download_tool(&["NASM".into()], &offer).unwrap();
        settle(&mut manager);
        assert_eq!(manager.views()[0].state, State::Done);
        let installed = Tool::Nasm.installed(&root, "linux-x64").unwrap();
        assert_eq!(std::fs::read(&installed).unwrap(), bodies[0]);
        assert_eq!(
            std::fs::read(installed.parent().unwrap().join("LICENSE")).unwrap(),
            bodies[3]
        );
        assert_eq!(
            transport
                .1
                .lock()
                .unwrap()
                .iter()
                .filter(|url| url.starts_with("https://nasm-test.invalid/"))
                .count(),
            2
        );
        if std::env::var_os("RELIFT_TEST_NASM_BINARY").is_some() {
            let out = relift_proc::command(&installed).arg("-v").output().unwrap();
            assert!(out.status.success());
            assert!(String::from_utf8_lossy(&out.stdout).starts_with("NASM version 3.01"));
        }
        crate::fixture_file(&installed, b"corrupt replacement").unwrap();
        assert!(Tool::Nasm.installed(&root, "linux-x64").is_none());
    }

    /// A release folder: an index plus the files it lists, one release per component with its
    /// manifest.
    pub(crate) fn release(name: &str) -> (PathBuf, String) {
        let rel = dir(&format!("{name}-rel"));
        let releases = [
            stage(&rel, "cli-v1.0.0", "relift-linux-x64", &[], b"cli"),
            stage(
                &rel,
                "runtime-gb-v1.0.0",
                "runtime-gb.tar.zst",
                &["linux-x64"],
                &archive("gb", name),
            ),
            stage(
                &rel,
                "runtime-switch-v1.0.0",
                "runtime-switch.tar.zst",
                &["linux-x64"],
                &archive("switch", name),
            ),
        ];
        let index = rel.join("releases.json");
        crate::fixture_file(&index, serde_json::to_vec(&releases).unwrap()).unwrap();
        (rel, index.display().to_string())
    }

    pub(crate) fn settle(m: &mut Manager) {
        for _ in 0..1000 {
            m.tick();
            if m.queue.unfinished() == 0 {
                return;
            }
            std::thread::sleep(Duration::from_millis(5));
        }
        panic!("downloads did not finish");
    }

    #[cfg(not(target_arch = "wasm32"))]
    #[test]
    fn cli_installs_only_the_notice_described_by_its_release_manifest() {
        let (source, index) = release("cli-notice");
        let tag = "cli-v1.0.0";
        let file = "relift-cli-LICENSE.txt";
        let text = "The exact CLI release notice.\n";
        let mut releases: serde_json::Value =
            serde_json::from_slice(&std::fs::read(&index).unwrap()).unwrap();
        releases[0]["assets"]
            .as_array_mut()
            .unwrap()
            .push(serde_json::json!({
                "name": file, "size": text.len(), "browser_download_url": format!("{tag}/{file}")
            }));
        crate::fixture_file(&index, releases.to_string()).unwrap();
        let manifest_path = source.join(tag).join("manifest.json");
        let mut manifest: serde_json::Value =
            serde_json::from_slice(&std::fs::read(&manifest_path).unwrap()).unwrap();
        let hash: String = Sha256::digest(text.as_bytes())
            .iter()
            .map(|b| format!("{b:02x}"))
            .collect();
        manifest["sidecars"] =
            serde_json::json!([{ "name": file, "size": text.len(), "sha256": hash }]);
        crate::fixture_file(&manifest_path, manifest.to_string()).unwrap();
        let content = source.join(tag).join(file);
        let install = |notice: &str| {
            crate::fixture_file(&content, notice).unwrap();
            let root = tempfile::tempdir().unwrap();
            let mut manager = Manager::new(
                Some(root.path().into()),
                Some(&index),
                Arc::new(FileTransport),
            );
            manager.set_host("linux-x64");
            assert_eq!(manager.download_cli_only(), 1);
            settle(&mut manager);
            (root, manager)
        };
        let (_root, installed) = install(text);
        let report = crate::notices::installed_report("cli", &installed);
        assert_eq!(
            report.notices.len(),
            1,
            "the CLI notice needs its own verified release bytes"
        );
        assert_eq!(report.notices[0].text, text);
        let (_root, rejected) = install(&text.to_uppercase());
        assert!(
            rejected.installed().0.is_empty(),
            "no install on a sidecar hash mismatch"
        );
        assert!(rejected.views().iter().any(|v| matches!(&v.state, crate::downloads::State::Failed(text) if text.contains("license notice"))));
        std::fs::remove_dir_all(source).unwrap();
    }

    #[test]
    fn gear_marks_only_actionable_installed_component_updates() {
        let (source, index) = release("gear-update");
        let root = tempfile::tempdir().unwrap();
        let mut m = Manager::new(
            Some(root.path().into()),
            Some(&index),
            Arc::new(FileTransport),
        );
        m.set_host("linux-x64");
        assert_eq!(m.download_cli_only(), 1);
        settle(&mut m);
        let ctx = egui::Context::default();
        let badge = |app: &mut crate::Launcher| {
            crate::test_frame(&ctx, egui::RawInput { screen_rect: Some(egui::Rect::from_min_size(egui::Pos2::ZERO,
                egui::vec2(1280., 800.))), ..Default::default() },
                |ui| app.show(ui, &(), &mut crate::Recorder::default())
            ).shapes.iter().any(|shape| matches!(&shape.shape,
                egui::Shape::Circle(dot) if dot.radius == 4.5 && dot.center.y < 45. && dot.center.x > 1000.))
        };
        let mut app = crate::Launcher::default();
        app.components = m;
        assert!(!badge(&mut app), "nothing newer");
        for c in &mut app.components.catalog.as_mut().unwrap().components {
            c.version = "1.0.1".into();
        }
        assert!(
            badge(&mut app),
            "an installed component update needs review even without a Launcher update"
        );
        let deferred = egui::Id::unique(("deferred", "relift-cli-linux-x64", "1.0.1"));
        ctx.data_mut(|data| data.insert_temp(deferred, true));
        assert!(
            !badge(&mut app),
            "the deferred offer should not light the gear"
        );
        std::fs::remove_dir_all(source).unwrap();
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
    fn existing_nds_project_uses_the_installed_desktop_source_kit_offline() {
        let source = tempfile::tempdir().unwrap();
        let body = source_archive(
            vec![
                "runtime/core/core.h".into(),
                "runtime/cpus/arm32/arm32.c".into(),
                "runtime/guests/nds/run/ndsmain.c".into(),
            ],
            "",
        );
        let release = stage(
            source.path(),
            "runtime-nds-v1.0.0",
            "runtime-nds.tar.zst",
            &["linux-x64", "windows-x64"],
            &body,
        );
        let index = source.path().join("releases.json");
        crate::fixture_file(&index, serde_json::to_vec(&[release]).unwrap()).unwrap();

        let project = tempfile::tempdir().unwrap();
        crate::fixture_file(
            project.path().join("relift.toml"),
            "[game]\nguest='nds'\ntitle='DS test'\n[nds]\nmax_ticks=0\n",
        )
        .unwrap();
        let info = crate::inspect_source(project.path()).unwrap();
        assert!(info.is_project);
        let guest = info.selected(Some("gb")).unwrap();
        let title = info.title().unwrap();
        let root = tempfile::tempdir().unwrap();
        let host = "linux-x64";
        let mut m = Manager::desktop(Some(root.path().into()), index.to_str(), false);
        m.set_host(host);
        assert_eq!(
            m.catalog().unwrap().guests(),
            [("nds".into(), "Nintendo DS".into())]
        );
        assert!(m.runtime_for(guest, host, &title).is_none());
        m.selection.guests.insert(guest.into());
        m.selection.hosts.insert(host.into());
        assert_eq!(m.download_selected(), 1);
        settle(&mut m);
        assert_eq!(m.views()[0].state, State::Done);
        assert_eq!(m.download_selected(), 0);
        drop(m);
        drop(source);

        let offline = Manager::desktop(Some(root.path().into()), None, false);
        assert!(offline.runtime_for(guest, "windows-x64", &title).is_none());
        let runtime = offline
            .runtime_for(guest, host, &title)
            .expect("installed DS kit should still resolve without the release index");
        let dir = root.path().join("runtime-nds-linux-x64/1.0.0/runtime");
        assert_eq!(runtime.args(), ["--runtime-dir", dir.to_str().unwrap()]);
        assert!(dir.join("guests/nds/run/ndsmain.c").is_file());
        assert!(dir.join("cpus/arm32/arm32.c").is_file());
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
        let custom = std::env::current_exe().unwrap();
        let mut explicit = crate::Backend::new(vec![], Some(custom.clone()));
        explicit.select_cli(&m);
        assert_eq!(explicit.cli(), Some(custom.as_path()));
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
        let deadline = web_time::Instant::now() + Duration::from_secs(4);
        while first.checking() {
            first.tick();
            assert!(web_time::Instant::now() < deadline);
            std::thread::yield_now();
        }
        assert_eq!(&rows, first.catalog().unwrap());
        assert!(first.views().is_empty());
        let requests = requests.join().unwrap();
        assert!(requests[3].lines().any(|line| {
            line.split_once(':').is_some_and(|(name, value)| {
                name.eq_ignore_ascii_case("If-None-Match") && value.trim() == "W/\"abc\""
            })
        }));
    }

    #[test]
    fn rejected_catalog_keeps_the_previous_validator_and_manifests() {
        let mut served = responses(API);
        served[0].0 = "200 OK\r\nETag: \"good\"";
        served.extend([
            ("200 OK\r\nETag: \"bad\"", API.into()),
            ("200 OK", "{}".into()),
            ("304 Not Modified", String::new()),
        ]);
        let (url, requests) = server(served);
        let root = dir("invalid-catalog-etag");
        let fetch = || crate::releases::fetch(&url, false, Some(&root));
        let good = fetch().unwrap();
        assert!(fetch().unwrap_err().contains("manifest"));
        let recovered = fetch();
        let requests = requests.join().unwrap();
        assert_eq!(requests.len(), 6);
        assert!(
            requests[5].lines().any(|line| {
                line.split_once(':').is_some_and(|(name, value)| {
                    name.eq_ignore_ascii_case("If-None-Match") && value.trim() == "\"good\""
                })
            }),
            "sent {}",
            requests[5]
        );
        assert_eq!(recovered.unwrap(), good);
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
