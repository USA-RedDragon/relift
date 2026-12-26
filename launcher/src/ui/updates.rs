//! Scan receipts off the paint thread. A missing receipt is an unmanaged build.
mod bulk;

use super::*;
use std::{
    collections::{BTreeMap, BTreeSet},
    path::{Path, PathBuf},
    time::Duration,
};
use web_time::Instant;

type Changes = BTreeMap<String, Scanned>;

pub(super) struct Scanned {
    project: PathBuf,
    pub(super) reasons: Vec<String>,
    pub(super) originals: crate::rebuild::OriginalScan,
    runtime: Option<RuntimeChange>,
}

#[derive(Clone, PartialEq, Eq)]
pub(super) struct RuntimeChange {
    pub(super) guest: String,
    pub(super) from: Option<String>,
    pub(super) to: String,
}

impl RuntimeChange {
    fn current(&self, manager: &crate::Manager, title: &str) -> bool {
        let host = manager.host();
        let id = format!("runtime-{}-{host}", self.guest);
        manager.pins().get(title, &id).is_none()
            && manager.incompatible(&self.guest, host, title).is_none()
            && manager
                .runtime_for(&self.guest, host, title)
                .is_some_and(|r| r.version == self.to)
    }
}

#[derive(Default)]
pub(super) struct Updates {
    projects: BTreeMap<String, PathBuf>,
    changes: Changes,
    browser_changes: BTreeMap<String, [String; 1]>,
    pending: BTreeSet<String>,
    scan: Option<crate::platform::tasks::Task<Changes>>,
    next: Option<Instant>,
    back_to: Option<String>,
    pub(super) deferred_settings: Option<PathBuf>,
    titles: BTreeMap<String, String>,
    order: Vec<String>,
    pub(super) bulk: Option<bulk::Review>,
    restore_bulk_focus: bool,
    pub(super) runtime: Option<RuntimeEditor>,
    pub(super) graphics: Option<Graphics>,
}

pub(super) struct Graphics {
    title: String,
    project: Option<PathBuf>,
    choices: Vec<(&'static str, &'static str)>,
    selected: usize,
    error: Option<String>,
}

impl Graphics {
    fn open(title: String, project: Option<&PathBuf>, root: Option<PathBuf>) -> Self {
        let mut choices = vec![("off", "Off")];
        let mut selected = 0;
        let mut error = None;
        if let (Some(project), Some(root)) = (project, root) {
            choices.extend(crate::options::upscalers(&root));
            match crate::options::Values::open(project) {
                Ok(v) => {
                    selected = choices
                        .iter()
                        .position(|(k, _)| Some(*k) == v.upscaler())
                        .unwrap_or(0)
                }
                Err(e) => error = Some(format!("Could not read program settings: {e}")),
            }
        }
        Self {
            title,
            project: project.cloned(),
            choices,
            selected,
            error,
        }
    }
    fn show(&mut self, ui: &mut egui::Ui) -> bool {
        let phone = ui.available_width() < 700.;
        ui.spacing_mut().interact_size.y = 44.;
        ui.label(
            RichText::new("Program settings")
                .font(bold(if phone { 18. } else { 26. }))
                .strong(),
        );
        let host = crate::components::own_host();
        let label = crate::releases::host_label(&host)
            .unwrap_or(&host)
            .replace(" · ", " ");
        ui.label(RichText::new(format!("{} · {label}", self.title)).color(tone_mut()));
        ui.add_space(14.);
        ui.label(RichText::new("Graphics").font(bold(18.)));
        ui.add_space(16.);
        if let Some(message) = &self.error {
            ui.label(message);
        }
        if self.choices.len() == 1 {
            ui.horizontal(|ui| {
                ui.vertical(|ui| {
                    ui.set_max_width(ui.available_width() - 46.);
                    ui.label("Upscaler");
                    ui.label(
                        RichText::new("No compatible upscaling was found at launch.")
                            .size(13.)
                            .color(tone_mut()),
                    );
                });
                ui.with_layout(egui::Layout::right_to_left(Align::Center), |ui| {
                    ui.label(RichText::new("Off").font(bold(15.)))
                });
            });
            ui.separator();
            ui.add_space(7.);
            return ui.button("Done").nav().clicked();
        }
        preferences::field(
            ui,
            phone,
            320.,
            "Upscaler",
            "Available at launch on this device.",
            self.choices[self.selected].1,
            |ui| {
                for (index, (_, label)) in self.choices.iter().enumerate() {
                    ui.selectable_value(&mut self.selected, index, *label)
                        .option(ui);
                }
            },
        );
        ui.horizontal(|ui| {
            let cancel = ui.button("Cancel").nav().clicked();
            let save = ui
                .with_layout(egui::Layout::right_to_left(Align::Center), |ui| {
                    addons_view::primary(ui, "Save settings")
                })
                .inner;
            if let Some(project) = self.project.as_ref().filter(|_| save) {
                match crate::options::Values::open(project)
                    .and_then(|mut v| v.set_upscaler(self.choices[self.selected].0))
                {
                    Ok(()) => return true,
                    Err(e) => self.error = Some(format!("Could not save program settings: {e}")),
                }
            }
            cancel
        })
        .inner
    }
}

enum RuntimeBuild {
    Native(Result<Box<crate::rebuild::Inputs>, String>),
    Browser(Result<Option<String>, String>),
}

pub(super) struct RuntimeEditor {
    title: String,
    build: RuntimeBuild,
    chosen: Option<String>,
}

impl RuntimeEditor {
    fn open(title: String, project: &Path, manager: &crate::Manager) -> Self {
        let receipt = crate::rebuild::load(project)
            .map_err(|e| format!("Could not read the build record: {e}"))
            .and_then(|r| {
                r.map(|r| Box::new(r.inputs))
                    .ok_or_else(|| "No build record found for this program.".to_string())
            });
        let chosen = receipt.as_ref().ok().and_then(|inputs| {
            let id = format!("runtime-{}-{}", inputs.guest, manager.host());
            manager.pins().get(&title, &id).map(str::to_owned)
        });
        Self {
            title,
            build: RuntimeBuild::Native(receipt),
            chosen,
        }
    }

    fn browser(title: String, id: &str, files: &dyn crate::platform::Files) -> Self {
        Self {
            title,
            build: RuntimeBuild::Browser(
                crate::web_library::runtime_guest(files, id)
                    .map_err(|error| format!("Could not read the build record: {error}")),
            ),
            chosen: None,
        }
    }

    fn show(&mut self, ui: &mut egui::Ui, manager: &mut crate::Manager) -> bool {
        ui.spacing_mut().interact_size.y = 44.;
        let title_size = if ui.available_width() < 700. {
            24.
        } else {
            28.
        };
        ui.label(RichText::new(&self.title).font(bold(title_size)).strong());
        let inputs = match &self.build {
            RuntimeBuild::Native(Ok(inputs)) => inputs,
            RuntimeBuild::Native(Err(message)) | RuntimeBuild::Browser(Err(message)) => {
                ui.label(message);
                return ui.button("Done").nav().clicked();
            }
            RuntimeBuild::Browser(Ok(guest)) => {
                let runtime = guest.as_ref().map_or_else(
                    || "Browser runtime".to_owned(),
                    |guest| format!("{} runtime", crate::releases::guest_label(guest)),
                );
                ui.label(RichText::new(runtime).color(tone_mut()));
                ui.add_space(12.);
                ui.label("Runtime target");
                ui.label("wasm32-wasip1");
                ui.label("The runtime is included in this build.");
                ui.add_space(8.);
                return ui.button("Done").nav().clicked();
            }
        };
        let guest = crate::releases::guest_label(&inputs.guest);
        let built = inputs.runtime.as_deref().unwrap_or("built-in");
        ui.label(RichText::new(format!("{guest} runtime · Built with {built}")).color(tone_mut()));
        ui.add_space(12.);
        let id = format!("runtime-{}-{}", inputs.guest, manager.host());
        let versions = manager.installed().versions(&id);
        let newest = versions.first().map(|p| p.version.as_str());
        let follow = format!("Follow stable ({})", newest.unwrap_or("built-in"));
        let selected = self
            .chosen
            .as_ref()
            .map_or_else(|| follow.clone(), |v| format!("Pin {v}"));
        preferences::field(
            ui,
            ui.available_width() < 700.,
            240.,
            "Runtime version",
            "Pin a version to exclude this project from bulk runtime updates.",
            &selected,
            |ui| {
                ui.selectable_value(&mut self.chosen, None, follow)
                    .option(ui);
                for p in &versions {
                    ui.selectable_value(
                        &mut self.chosen,
                        Some(p.version.clone()),
                        format!("Pin {}", p.version),
                    )
                    .option(ui);
                }
            },
        );
        ui.label(
            if self.chosen.as_deref().or(newest) == inputs.runtime.as_deref() {
                "No rebuild needed."
            } else {
                "Rebuild to use this version. You can still launch your current build."
            },
        );
        ui.add_space(8.);
        ui.horizontal(|ui| {
            let cancel = ui.button("Cancel").nav().clicked();
            let save = ui
                .with_layout(egui::Layout::right_to_left(Align::Center), |ui| {
                    addons_view::primary(ui, "Save")
                })
                .inner;
            if save {
                manager.pin(&self.title, &id, self.chosen.as_deref());
            }
            cancel || save
        })
        .inner
    }
}
impl Launcher {
    pub(super) fn runtime_settings(&mut self, ui: &mut egui::Ui) {
        let width = if self.updates.graphics.is_some() {
            760.
        } else {
            1150.
        };
        let inset = ((ui.available_width() - width) / 2.).max(0.);
        let close = ui
            .horizontal_top(|ui| {
                ui.add_space(inset);
                ui.vertical(|ui| {
                    ui.set_width(ui.available_width().min(width));
                    if let Some(editor) = &mut self.updates.graphics {
                        editor.show(ui)
                    } else {
                        self.updates
                            .runtime
                            .as_mut()
                            .is_some_and(|editor| editor.show(ui, &mut self.components))
                    }
                })
                .inner
            })
            .inner;
        if close {
            self.updates.runtime = None;
            self.updates.graphics = None;
            self.updates.next = None;
            self.preferences_open = false;
        }
    }
}

impl Updates {
    pub fn tick(
        &mut self,
        ctx: &Context,
        lib: &dyn LibrarySource,
        entries: &[Entry],
        cli: Option<&Path>,
        components: &crate::Manager,
        queue: &dyn QueueSink,
    ) {
        if self.scan.as_ref().is_some_and(|s| s.is_finished()) {
            self.changes = self.scan.take().unwrap().join().unwrap_or_default();
        }
        let scanning = self.scan.is_some();
        if scanning {
            ctx.request_repaint_after(Duration::from_millis(100));
        }
        let now = Instant::now();
        if (scanning || self.next.is_some_and(|t| t > now))
            && entries.len() == self.titles.len()
            && entries.iter().all(|e| {
                self.titles.get(&e.id) == Some(&e.title)
                    && self.projects.get(&e.id) == lib.project(&e.id).as_ref()
            })
        {
            return;
        }
        // Actions need the new paths now. If the previous scan is still busy,
        // scan the replacement library as soon as that worker finishes.
        self.next = (!scanning).then(|| now + Duration::from_secs(4));
        self.order = entries.iter().map(|e| e.id.clone()).collect();
        self.titles = entries
            .iter()
            .map(|e| (e.id.clone(), e.title.clone()))
            .collect();
        self.projects = entries
            .iter()
            .filter_map(|e| Some((e.id.clone(), lib.project(&e.id)?)))
            .collect();
        // Browser entries have neither a native project directory nor a CLI.
        self.browser_changes = entries
            .iter()
            .filter(|e| !self.projects.contains_key(&e.id) && queue.browser_update(&e.id))
            .map(|e| (e.id.clone(), ["relift updated".into()]))
            .collect();
        if self.projects.is_empty() {
            self.pending.clear();
            return;
        }
        let jobs = queue.jobs();
        self.pending = self
            .projects
            .iter()
            .filter(|(_, dir)| {
                jobs.iter().any(|j| {
                    matches!(
                        j.state(),
                        crate::JobState::Waiting
                            | crate::JobState::Active
                            | crate::JobState::Cancelling
                    ) && j.request.as_ref().is_some_and(|r| r.project == **dir)
                })
            })
            .map(|(id, _)| id.clone())
            .collect();
        if scanning {
            return;
        }
        let Some(cli) = cli else {
            return;
        };
        let mut work = Vec::new();
        for e in entries {
            let Some(project) = self.projects.get(&e.id) else {
                continue;
            };
            if self.pending.contains(&e.id) {
                continue;
            }
            let Ok(Some(built)) = crate::rebuild::load(project) else {
                continue;
            };
            let runtime = components
                .runtime_for(&built.inputs.guest, components.host(), &e.title)
                .map(|r| r.version);
            let originals = self
                .changes
                .get(&e.id)
                .filter(|previous| &previous.project == project)
                .map(|previous| previous.originals.clone())
                .unwrap_or_default();
            work.push((e.id.clone(), project.clone(), built, runtime, originals));
        }
        let cli = cli.to_owned();
        self.scan = Some(crate::platform::tasks::spawn(move || {
            work.into_iter()
                .map(|(id, dir, built, runtime, mut originals)| {
                    let reasons = built
                        .scan_reasons(&cli, &dir, runtime.as_deref(), &mut originals)
                        .unwrap_or_else(|e| vec![e.to_string()]);
                    let runtime = runtime
                        .filter(|version| {
                            reasons == [format!("Runtime updated to {version}")]
                                && built.inputs.runtime.as_ref().is_none_or(|before| {
                                    match (
                                        crate::components::version_key(before),
                                        crate::components::version_key(version),
                                    ) {
                                        (Some(before), Some(after)) => after > before,
                                        _ => before != version,
                                    }
                                })
                        })
                        .map(|to| RuntimeChange {
                            guest: built.inputs.guest,
                            from: built.inputs.runtime,
                            to,
                        });
                    (
                        id,
                        Scanned {
                            project: dir,
                            reasons,
                            originals,
                            runtime,
                        },
                    )
                })
                .collect()
        }));
        ctx.request_repaint_after(Duration::from_millis(100));
    }

    fn runtime_changes<'a>(
        &'a self,
        manager: &'a crate::Manager,
        jobs: &'a [crate::Job],
    ) -> impl Iterator<Item = (&'a str, &'a str, &'a Path, &'a RuntimeChange)> {
        let mut seen = BTreeSet::new();
        self.order.iter().filter_map(move |id| {
            let title = self.title(id)?;
            let scan = self.scanned(id)?;
            let change = scan.runtime.as_ref()?;
            (!self.pending.contains(id)
                && change.current(manager, title)
                && !jobs.iter().any(|j| {
                    matches!(
                        j.state(),
                        crate::JobState::Waiting
                            | crate::JobState::Active
                            | crate::JobState::Cancelling
                    ) && j
                        .request
                        .as_ref()
                        .is_some_and(|r| r.project == scan.project)
                })
                && seen.insert(&scan.project))
            .then_some((id.as_str(), title, scan.project.as_path(), change))
        })
    }

    pub fn title(&self, id: &str) -> Option<&str> {
        self.titles.get(id).map(String::as_str)
    }
    pub fn take_return(&mut self) -> Option<String> {
        self.back_to.take()
    }
    fn scanned(&self, id: &str) -> Option<&Scanned> {
        self.changes
            .get(id)
            .filter(|scan| self.projects.get(id) == Some(&scan.project))
    }
    pub fn reasons(&self, id: &str) -> &[String] {
        if let Some(reasons) = self.browser_changes.get(id) {
            return reasons;
        }
        self.scanned(id).map_or(&[], |scan| scan.reasons.as_slice())
    }
    pub fn badge(&self, id: &str) -> Option<&'static str> {
        if self.pending.contains(id) {
            Some("Build queued")
        } else if self.reasons(id).is_empty() {
            None
        } else {
            Some("Update")
        }
    }
    pub fn menu(&self, id: &str) -> Vec<Action> {
        let mut actions = ACTIONS.to_vec();
        if !self.reasons(id).is_empty() && !self.pending.contains(id) {
            actions.insert(2, ("Review rebuild", QueueEvent::Rebuild));
        }
        actions
    }
}

impl Launcher {
    /// Without a CLI, offer the normal component picker and wait for the user
    /// to choose what to install. Opening the picker never queues a download.
    pub fn open_build_settings(&mut self, project: &Path) {
        if self.check_updates && self.upgrade.needs_consent() {
            self.updates.deferred_settings = Some(project.to_owned());
            return;
        }
        if let Some(cli) = &self.relift {
            self.updates.deferred_settings = None;
            self.source = Some(source_view::SourceView::requested_settings(
                cli,
                project,
                &self.components,
            ));
        } else {
            self.updates.deferred_settings = Some(project.to_owned());
            self.queue_view.open_tab(components_view::Tab::Get);
            self.queue_open = true;
        }
    }

    pub(super) fn resume_build_settings(&mut self) {
        // A newer build takes precedence. Its Source step owns its own retry.
        if let Some(source) = &self.source {
            self.updates.deferred_settings = None;
            if !self.queue_open || !source.awaiting_cli() {
                return;
            }
        } else if self.updates.deferred_settings.is_none() {
            return;
        }
        if self.relift.is_some()
            && !self.preferences_open
            && !self.queue_view.confirming()
            && self.components.can_leave_cli_queue()
        {
            self.queue_open = false;
            if let Some(project) = self.updates.deferred_settings.take() {
                self.open_build_settings(&project);
            }
        }
    }

    pub(super) fn project_action(
        &mut self,
        entry: &Entry,
        event: QueueEvent,
        lib: &dyn LibrarySource,
        queue: &mut dyn QueueSink,
    ) {
        queue.send(event.clone());
        let id = &entry.id;
        let project = lib.project(id);
        if matches!(event, QueueEvent::GameSettings(_)) {
            self.updates.graphics = Some(Graphics::open(
                entry.title.clone(),
                project.as_ref(),
                super::game_profile(id),
            ));
            self.preferences_open = true;
            return;
        }
        if matches!(event, QueueEvent::BuildSettings(_) | QueueEvent::Rebuild(_))
            && project.is_none()
            && self.services.builder.is_some()
        {
            let mut source = self.new_source();
            source.replacement = Some(id.clone());
            self.updates.back_to = Some(id.clone());
            self.source = Some(source);
            return;
        }
        if matches!(event, QueueEvent::Mods(_)) {
            let title = entry.title.clone();
            let ds = lib
                .build_info(id)
                .filter(|info| info.identity.platform == "nds");
            let mods = match (project.as_deref(), ds) {
                (None, None) if self.services.builder.is_some() => {
                    match mods_view::ModsView::from_browser(
                        self.services.files.clone(),
                        id,
                        title.clone(),
                    ) {
                        Ok(Some(view)) => Ok(view),
                        Ok(None) => return,
                        Err(error) => Err(error.to_string()),
                    }
                }
                (None, None) => return,
                (None, Some(_)) => Err("No project folder found for this program.".into()),
                (Some(dir), Some(info)) => mods_view::ModsView::from_ds_build(
                    self.services.files.clone(),
                    dir,
                    title.clone(),
                    &info.mods.bundled,
                    &info.settings.game,
                ),
                (_, None) if self.relift.is_none() => Err("Select a relift executable.".into()),
                _ => return self.open_project(entry, project.as_deref(), event),
            };
            self.updates.back_to = Some(id.clone());
            self.source = Some(source_view::SourceView::project_editor_for(title, mods));
            return;
        }
        self.open_project(entry, project.as_deref(), event);
    }

    fn open_project(&mut self, entry: &Entry, project: Option<&Path>, event: QueueEvent) {
        let id = &entry.id;
        if matches!(event, QueueEvent::Runtime(_)) {
            let title = entry.title.clone();
            let editor = if let Some(project) = project {
                RuntimeEditor::open(title, project, &self.components)
            } else if self.services.builder.is_some() {
                RuntimeEditor::browser(title, id, self.services.files.as_ref())
            } else {
                return;
            };
            self.updates.runtime = Some(editor);
            self.preferences_open = true;
            return;
        }
        let (Some(cli), Some(project)) = (&self.relift, project) else {
            return;
        };
        self.updates.back_to = Some(id.clone());
        self.source = Some(source_view::SourceView::existing(
            cli,
            project,
            &event,
            &self.components,
            self.updates
                .changes
                .get(id)
                .filter(|scan| scan.project == project),
        ));
        if let Some(view) = &mut self.source {
            view.game = entry.title.clone();
            view.retitle();
        }
        self.updates.next = None;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn fixture_entry(id: &str, title: &str) -> Entry {
        Entry {
            id: id.into(),
            title: title.into(),
            detail: String::new(),
        }
    }

    struct Library(Vec<(&'static str, Option<PathBuf>)>);

    impl LibrarySource for Library {
        fn entries(&self) -> Vec<Entry> {
            self.0
                .iter()
                .map(|(id, _)| Entry {
                    id: (*id).into(),
                    title: (*id).into(),
                    detail: String::new(),
                })
                .collect()
        }

        fn project(&self, id: &str) -> Option<PathBuf> {
            self.0.iter().find(|(key, _)| *key == id)?.1.clone()
        }
    }

    #[test]
    fn browser_scan_only_offers_rebuild_for_known_compiler_changes() {
        use crate::platform::{BuildCall, BuildInput, BuildKind, Builder, MemFiles, PendingBuild};
        use crate::web_library::{hash, Pending};
        use std::sync::Arc;

        struct Compiler(Option<String>);
        impl Builder for Compiler {
            fn compiler_identity(&self) -> Option<String> {
                self.0.clone()
            }
            fn start(&self, _: BuildCall) -> Box<dyn PendingBuild> {
                panic!("scanning must not rebuild")
            }
        }
        let files = Arc::new(MemFiles::default());
        let call = BuildCall {
            kind: BuildKind::Game,
            guest: Some("gb".into()),
            input: BuildInput::Project(vec![(
                "relift.toml".into(),
                b"[game]\nguest='gb'\n".to_vec(),
            )]),
            originals: BTreeMap::new(),
            jobs: 1,
        };
        let old = hash(b"old");
        let new = hash(b"new");
        for (id, digest) in [("a", Some(&old)), ("b", Some(&new)), ("legacy", None)] {
            let root = Path::new("library").join(id);
            let mut pending = Pending::capture(files.as_ref(), &root, id, &call);
            if let Some(digest) = digest {
                pending.set_compiler(digest.clone()).unwrap();
            }
            pending
                .publish(files.as_ref(), Path::new("game.wasm"), b"program", None)
                .unwrap()
                .try_recv()
                .unwrap()
                .unwrap();
        }
        let mut backend = crate::Backend::new(vec![], None);
        let mut updates = Updates::default();
        let ctx = Context::default();
        let components = crate::Manager::default();
        for digest in [
            None,
            Some(new.clone()),
            Some(String::new()),
            Some("bad".into()),
            None,
        ] {
            backend.use_builder(Arc::new(Compiler(digest.clone())), files.clone());
            let lib = backend.entries_snapshot();
            assert_eq!(lib.entries().len(), 3);
            updates.next = None;
            updates.tick(&ctx, &lib, &lib.entries(), None, &components, &backend);
            let stale = digest.as_ref() == Some(&new);
            assert_eq!(updates.badge("a"), stale.then_some("Update"));
            assert_eq!(updates.badge("b"), None);
            assert_eq!(updates.badge("legacy"), None);
            assert_eq!(
                (updates.menu("a")[2].1)("a".into()) == QueueEvent::Rebuild("a".into()),
                stale
            );
        }
    }

    #[test]
    fn library_offers_review_for_an_installed_runtime_update() {
        let scratch = tempfile::tempdir().unwrap();
        let root = scratch.path();
        let project = root.join("game");
        std::fs::create_dir(&project).unwrap();
        let cli = root.join("relift");
        crate::fixture_file(&cli, b"compiler").unwrap();
        crate::fixture_file(project.join("relift.toml"), b"[game]\nguest='gb'\n").unwrap();
        let inputs =
            crate::Inputs::new(&project, "gb", None, Some("1.0.0".into()), vec![]).unwrap();
        crate::rebuild::Receipt::capture(&cli, &project, inputs)
            .unwrap()
            .publish(&project)
            .unwrap();
        let installed = root.join("runtime-gb-linux-x64/1.1.0");
        std::fs::create_dir_all(installed.join("runtime/core")).unwrap();
        crate::fixture_file(installed.join("runtime/core/core.h"), b"header").unwrap();
        crate::fixture_file(
            installed.join("component.json"),
            br#"{"kind":"runtime","title":"Game Boy","size":6}"#,
        )
        .unwrap();
        let mut components =
            crate::Manager::new(Some(root.into()), None, Arc::new(crate::FileTransport));
        components.set_host("linux-x64");
        let mut launcher = Launcher {
            relift: Some(cli),
            components,
            ..Default::default()
        };
        let lib = Library(vec![("plain", None), ("game", Some(project))]);
        let ctx = Context::default();
        let mut queue = crate::Recorder::default();
        let _ = crate::test_frame(&ctx, Default::default(), |ui| {
            launcher.show(ui, &lib, &mut queue)
        });
        if let Some(scan) = launcher.updates.scan.take() {
            launcher.updates.changes = scan.join().unwrap();
        }
        assert_eq!(
            launcher.updates.reasons("game"),
            ["Runtime updated to 1.1.0"]
        );
        let out = crate::test_frame(&ctx, Default::default(), |ui| {
            launcher.show(ui, &lib, &mut queue)
        });
        let labels: Vec<_> = out
            .shapes
            .iter()
            .filter_map(|s| match &s.shape {
                egui::Shape::Text(t) => Some(t.galley.text()),
                _ => None,
            })
            .collect();
        assert!(
            labels.contains(&"1 game has a runtime update"),
            "{labels:?}"
        );
        assert!(labels.contains(&"Review updates"), "{labels:?}");
        let outlines: Vec<_> = out
            .shapes
            .iter()
            .filter_map(|shape| match &shape.shape {
                egui::Shape::Rect(rect)
                    if rect.stroke.color == super::tone_accent()
                        && rect.stroke.width == 2.
                        && rect.rect.height() > 100. =>
                {
                    Some(rect.rect)
                }
                _ => None,
            })
            .collect();
        assert_eq!(
            outlines.len(),
            1,
            "only the update cover should be outlined"
        );
        let title = out
            .shapes
            .iter()
            .find_map(|shape| match &shape.shape {
                egui::Shape::Text(text) if text.galley.text() == "game" => {
                    Some(text.visual_bounding_rect())
                }
                _ => None,
            })
            .unwrap();
        assert!((outlines[0].center().x - title.center().x).abs() < 1.);
        assert!(queue.0.is_empty());
    }

    #[cfg(unix)]
    #[test]
    fn bulk_runtime_review_queues_only_checked_games_and_keeps_pins() {
        use std::os::unix::fs::PermissionsExt;

        #[derive(Default)]
        struct Queue(Vec<crate::BuildRequest>, Vec<QueueEvent>);
        impl QueueSink for Queue {
            fn send(&mut self, event: QueueEvent) {
                self.1.push(event);
            }
            fn submit(&mut self, request: &crate::BuildRequest) -> Result<crate::JobId, String> {
                self.0.push(request.clone());
                Ok(crate::JobId(self.0.len() as u64))
            }
        }

        let scratch = tempfile::tempdir().unwrap();
        let root = scratch.path();
        let cli = root.join("relift");
        crate::fixture_file(
            &cli,
            br#"#!/bin/sh
case "$2" in
  --json) printf '%s\n' '{"properties":{}}' ;;
  --resources) printf '%s\n' '{"cpus":2,"jobs":1,"appimage_supported":false,"available_bytes":4294967296,"job_bytes":1024,"logs":["build/host/.ninja_log"],"tools":{}}' ;;
  *) exit 1 ;;
esac
"#,
        )
        .unwrap();
        std::fs::set_permissions(&cli, std::fs::Permissions::from_mode(0o700)).unwrap();
        let titles = ["Alpha", "Bravo", "Pinned", "Edited"];
        let lib = Library(
            titles
                .iter()
                .map(|&title| {
                    let project = root.join(title);
                    std::fs::create_dir(&project).unwrap();
                    crate::fixture_file(project.join("relift.toml"), b"[game]\nguest='linux'\n")
                        .unwrap();
                    let inputs =
                        crate::Inputs::new(&project, "linux", None, Some("1.0.0".into()), vec![])
                            .unwrap();
                    crate::rebuild::Receipt::capture(&cli, &project, inputs)
                        .unwrap()
                        .publish(&project)
                        .unwrap();
                    if title == "Edited" {
                        crate::fixture_file(
                            project.join("relift.toml"),
                            b"[game]\nguest='linux'\ntitle='Changed'\n",
                        )
                        .unwrap();
                    }
                    (title, Some(project))
                })
                .collect(),
        );
        let component = "runtime-linux-linux-x64";
        for version in ["1.0.0", "1.1.0"] {
            let installed = root.join(component).join(version);
            std::fs::create_dir_all(installed.join("runtime/core")).unwrap();
            crate::fixture_file(installed.join("runtime/core/core.h"), b"header").unwrap();
            crate::fixture_file(
                installed.join("component.json"),
                br#"{"kind":"runtime","title":"Linux","size":6}"#,
            )
            .unwrap();
        }
        let mut components =
            crate::Manager::new(Some(root.into()), None, Arc::new(crate::FileTransport));
        components.set_host("linux-x64");
        components.pin("Pinned", component, Some("1.0.0"));
        let mut launcher = Launcher {
            relift: Some(cli),
            components,
            search: "Alpha".into(),
            ..Default::default()
        };
        let ctx = Context::default();
        let mut queue = Queue::default();
        let frame = |launcher: &mut Launcher, queue: &mut Queue, events| {
            crate::test_frame(
                &ctx,
                egui::RawInput {
                    events,
                    ..Default::default()
                },
                |ui| launcher.show(ui, &lib, queue),
            )
        };
        let find = |out: &egui::FullOutput, label| {
            out.shapes.iter().find_map(|s| match &s.shape {
                egui::Shape::Text(t) if t.galley.text() == label => {
                    Some(t.visual_bounding_rect().center())
                }
                _ => None,
            })
        };
        let click = |pos| {
            let button = |pressed| egui::Event::PointerButton {
                pos,
                button: egui::PointerButton::Primary,
                pressed,
                modifiers: Default::default(),
            };
            vec![egui::Event::PointerMoved(pos), button(true), button(false)]
        };
        let _ = frame(&mut launcher, &mut queue, vec![]);
        if let Some(scan) = launcher.updates.scan.take() {
            launcher.updates.changes = scan.join().unwrap();
        }
        let out = frame(&mut launcher, &mut queue, vec![]);
        assert!(find(&out, "2 games have a runtime update").is_some());
        let _ = frame(
            &mut launcher,
            &mut queue,
            click(find(&out, "Review updates").unwrap()),
        );
        let out = frame(&mut launcher, &mut queue, vec![]);
        assert!(find(&out, "Review runtime updates").is_some());
        assert!(find(&out, "Pinned · 1.0.0 to 1.1.0").is_none());
        assert!(find(&out, "Edited · 1.0.0 to 1.1.0").is_none());
        assert!(queue.0.is_empty());
        let pad = |code| {
            let family = super::super::gamepad::Family::Xbox;
            let key =
                super::super::gamepad::android_key(winit::keyboard::PhysicalKey::Unidentified(
                    winit::keyboard::NativeKeyCode::Android(code),
                ))
                .unwrap();
            navigation::gamepad(&ctx, family);
            [true, false]
                .map(|pressed| egui::Event::Key {
                    key,
                    physical_key: None,
                    pressed,
                    repeat: false,
                    modifiers: Default::default(),
                })
                .into_iter()
                .collect::<Vec<_>>()
        };
        let focused = || {
            let id = ctx.memory(|mem| mem.focused()).unwrap();
            ctx.read_response(id).unwrap().rect
        };
        let _ = frame(&mut launcher, &mut queue, pad(20));
        let out = frame(&mut launcher, &mut queue, vec![]);
        assert!(focused().contains(find(&out, "Bravo · 1.0.0 to 1.1.0").unwrap()));
        let _ = frame(&mut launcher, &mut queue, pad(96));
        let _ = frame(&mut launcher, &mut queue, pad(97));
        let out = frame(&mut launcher, &mut queue, vec![]);
        assert!(find(&out, "Review runtime updates").is_none());
        assert!(focused().contains(find(&out, "Review updates").unwrap()));
        let _ = frame(&mut launcher, &mut queue, pad(96));
        let out = frame(&mut launcher, &mut queue, vec![]);
        assert!(find(&out, "Review runtime updates").is_some());
        assert!(focused().contains(find(&out, "Alpha · 1.0.0 to 1.1.0").unwrap()));
        let _ = frame(
            &mut launcher,
            &mut queue,
            click(find(&out, "Bravo · 1.0.0 to 1.1.0").unwrap()),
        );
        let out = frame(&mut launcher, &mut queue, vec![]);
        let _ = frame(
            &mut launcher,
            &mut queue,
            click(find(&out, "Alpha · 1.0.0 to 1.1.0").unwrap()),
        );
        let out = frame(&mut launcher, &mut queue, vec![]);
        let _ = frame(
            &mut launcher,
            &mut queue,
            click(find(&out, "Queue selected").unwrap()),
        );
        assert!(queue.0.is_empty());
        let _ = frame(
            &mut launcher,
            &mut queue,
            click(find(&out, "Bravo · 1.0.0 to 1.1.0").unwrap()),
        );
        let out = frame(&mut launcher, &mut queue, vec![]);
        let _ = frame(
            &mut launcher,
            &mut queue,
            click(find(&out, "Queue selected").unwrap()),
        );
        let result = frame(&mut launcher, &mut queue, vec![]);
        let result_text: Vec<_> = result
            .shapes
            .iter()
            .filter_map(|shape| match &shape.shape {
                egui::Shape::Text(text) => Some(text.galley.text()),
                _ => None,
            })
            .collect();
        assert_eq!(queue.0.len(), 1, "{result_text:?}");
        let request = &queue.0[0];
        assert_eq!(request.title, "Bravo");
        assert_eq!(request.project, root.join("Bravo"));
        assert_eq!(
            request.inputs.as_ref().unwrap().runtime.as_deref(),
            Some("1.1.0")
        );
        assert_eq!(request.commands.len(), 1);
        assert!(request.commands[0]
            .windows(2)
            .any(|args| args[0] == "--runtime-dir"
                && Path::new(&args[1]) == root.join(component).join("1.1.0/runtime")));
        assert!(launcher.queue_open);
        assert_eq!(queue.1, [QueueEvent::OpenQueue]);
        assert_eq!(
            launcher.components.pins().get("Pinned", component),
            Some("1.0.0")
        );
    }

    #[test]
    fn scan_throttle_covers_mixed_libraries_until_expiry() {
        let dir = tempfile::tempdir().unwrap();
        let project = dir.path();
        let cli = project.join("relift");
        crate::fixture_file(&cli, b"compiler").unwrap();
        crate::fixture_file(project.join("relift.toml"), b"[game]\nguest='gb'\n").unwrap();
        let rom = project.join("original.gb");
        crate::fixture_file(&rom, b"original").unwrap();
        let inputs = crate::Inputs::new(project, "gb", None, None, vec![]).unwrap();
        let originals = BTreeMap::from([("game.rom".into(), rom)]);
        crate::rebuild::Receipt::capture_with_originals(&cli, project, inputs, &originals)
            .unwrap()
            .publish(project)
            .unwrap();
        let mut lib = Library(vec![("built", Some(project.into()))]);
        for mixed in [false, true] {
            if mixed {
                lib.0.push(("standalone", None));
            }
            let mut launcher = Launcher {
                relift: Some(cli.clone()),
                ..Default::default()
            };
            let mut queue = crate::Recorder::default();
            let ctx = Context::default();
            ctx.options_mut(|o| o.max_passes = std::num::NonZeroUsize::MIN);
            let mut frame = |launcher: &mut Launcher| {
                let _ = crate::test_frame(&ctx, Default::default(), |ui| {
                    launcher.show(ui, &lib, &mut queue)
                });
                let Some(scan) = launcher.updates.scan.take() else {
                    return false;
                };
                launcher.updates.changes = scan.join().unwrap();
                assert!(launcher.updates.changes.contains_key("built"));
                true
            };
            let start = Instant::now();
            assert!(frame(&mut launcher));
            let deadline = launcher.updates.next.unwrap();
            assert!(deadline >= start + Duration::from_secs(4));
            assert!(deadline <= Instant::now() + Duration::from_secs(4));
            let repeats = (0..20).filter(|_| frame(&mut launcher)).count();
            assert_eq!(repeats, 0, "mixed={mixed}");
            launcher.updates.next = Some(Instant::now());
            assert!(frame(&mut launcher));
        }
    }

    #[test]
    fn scan_throttle_refreshes_when_project_associations_change() {
        let mut updates = Updates::default();
        let ctx = Context::default();
        let components = crate::Manager::default();
        let queue = crate::Recorder::default();
        let mut check = |lib: &Library| {
            updates.tick(&ctx, lib, &lib.entries(), None, &components, &queue);
            assert_eq!(updates.titles.len(), lib.0.len());
            assert_eq!(
                updates.projects.len(),
                lib.0.iter().filter(|(_, p)| p.is_some()).count()
            );
            for (id, path) in &lib.0 {
                assert_eq!(updates.title(id), Some(*id));
                assert_eq!(updates.projects.get(*id), path.as_ref());
            }
        };
        let mut lib = Library(vec![("a", None)]);
        check(&lib);
        lib.0.push(("b", Some("second".into())));
        check(&lib);
        lib.0[0].1 = Some("first".into());
        check(&lib);
        lib.0[0].1 = Some("replacement".into());
        check(&lib);
        lib.0.pop();
        check(&lib);
        lib.0[0].1 = None;
        check(&lib);
    }

    #[cfg(not(target_arch = "wasm32"))]
    #[test]
    fn open_project_follows_reused_id_during_scan_and_ignores_late_badge() {
        let dir = tempfile::tempdir().unwrap();
        let project = dir.path();
        let cli = project.join("relift");
        crate::fixture_file(&cli, b"compiler").unwrap();
        crate::fixture_file(project.join("relift.toml"), b"[game]\nguest='gb'\n").unwrap();
        let inputs = crate::Inputs::new(project, "gb", None, None, vec![]).unwrap();
        crate::rebuild::Receipt::capture(&cli, project, inputs)
            .unwrap()
            .publish(project)
            .unwrap();
        let mut launcher = Launcher {
            relift: Some(cli.clone()),
            ..Default::default()
        };
        let ctx = Context::default();
        let queue = crate::Recorder::default();
        let tick = |launcher: &mut Launcher, path: &Path| {
            let lib = Library(vec![("same", Some(path.into()))]);
            launcher.updates.tick(
                &ctx,
                &lib,
                &lib.entries(),
                Some(&cli),
                &launcher.components,
                &queue,
            );
        };
        let old = project.join("old");
        tick(&mut launcher, &old);
        launcher.updates.scan.take().unwrap().join().unwrap();
        let (release, blocked) = std::sync::mpsc::channel();
        let stale = Scanned {
            project: old,
            reasons: vec!["Old project changed".into()],
            originals: Default::default(),
            runtime: None,
        };
        launcher.updates.scan = Some(crate::platform::tasks::spawn(move || {
            let _ = blocked.recv();
            BTreeMap::from([("same".into(), stale)])
        }));
        let lib = Library(vec![("same", Some(project.into()))]);
        launcher.project_action(
            &lib.entries()[0],
            QueueEvent::Runtime("same".into()),
            &lib,
            &mut crate::queue::Recorder::default(),
        );
        let editor = launcher.updates.runtime.as_ref().unwrap();
        assert!(matches!(&editor.build, RuntimeBuild::Native(Ok(inputs)) if inputs.guest == "gb"));
        tick(&mut launcher, project);
        assert_eq!(launcher.updates.projects["same"], project);
        release.send(()).unwrap();
        launcher.updates.changes = launcher.updates.scan.take().unwrap().join().unwrap();
        tick(&mut launcher, project);
        assert_eq!(launcher.updates.badge("same"), None);
        let fresh = launcher.updates.scan.take().unwrap().join().unwrap();
        assert_eq!(fresh["same"].project, project);
        tick(&mut launcher, project);
        assert!(launcher.updates.scan.is_none());
    }

    #[test]
    fn reused_id_without_cli_does_not_inherit_queued_badge() {
        let mut updates = Updates::default();
        let ctx = Context::default();
        let components = crate::Manager::default();
        let queue = crate::Recorder::default();
        let tick = |updates: &mut Updates, path: &str| {
            let lib = Library(vec![("same", Some(path.into()))]);
            updates.tick(&ctx, &lib, &lib.entries(), None, &components, &queue);
        };
        tick(&mut updates, "old");
        updates.pending.insert("same".into());
        assert_eq!(updates.badge("same"), Some("Build queued"));
        tick(&mut updates, "new");
        assert_eq!(updates.projects["same"], Path::new("new"));
        assert_eq!(updates.badge("same"), None);
        assert!(updates.scan.is_none());
    }

    #[cfg(unix)]
    #[test]
    fn library_mods_opens_after_the_game_boy_original_is_verified() {
        use std::os::unix::fs::PermissionsExt;
        use std::time::{Duration, Instant};

        let dir = tempfile::tempdir().unwrap();
        let root = dir.path();
        let cli = root.join("relift");
        crate::fixture_file(
            &cli,
            br#"#!/bin/sh
case "$2" in
    --json) printf '{"properties":{}}\n' ;;
    *) exit 1 ;;
esac
"#,
        )
        .unwrap();
        std::fs::set_permissions(&cli, std::fs::Permissions::from_mode(0o700)).unwrap();
        let mut rom = vec![0; 0x150];
        rom[0x101] = 0xc3;
        rom[0x14d] = 0xe7;
        crate::fixture_file(root.join("test.gb"), &rom).unwrap();
        let hash = crate::web_library::hash(&rom);
        crate::fixture_file(
            root.join("relift.toml"),
            format!("[game]\nguest='gb'\nrom='test.gb'\nrom_sha256='{hash}'\n"),
        )
        .unwrap();
        let inputs = crate::rebuild::Inputs::new(root, "gb", None, None, vec![]).unwrap();
        crate::rebuild::Receipt::capture(&cli, root, inputs)
            .unwrap()
            .publish(root)
            .unwrap();

        let mut launcher = Launcher {
            relift: Some(cli),
            ..Default::default()
        };
        let mut queue = crate::queue::Recorder::default();
        launcher.project_action(
            &fixture_entry("gb", "Library title"),
            QueueEvent::Mods("gb".into()),
            &Library(vec![("gb", Some(root.into()))]),
            &mut queue,
        );
        let ctx = Context::default();
        let deadline = Instant::now() + Duration::from_secs(3);
        loop {
            let out = crate::test_frame(&ctx, Default::default(), |ui| {
                launcher.show(ui, &(), &mut queue)
            });
            let labels: Vec<_> = out
                .shapes
                .iter()
                .filter_map(|s| match &s.shape {
                    egui::Shape::Text(t) => Some(t.galley.text()),
                    _ => None,
                })
                .collect();
            if labels.contains(&"Load order") {
                assert!(labels.contains(&"Library title"), "{labels:?}");
                assert!(!labels
                    .iter()
                    .any(|s| s.contains("Choose a source") || *s == "Start over"));
                assert!(launcher.source.as_ref().unwrap().project_mods());
                break;
            }
            assert!(
                Instant::now() < deadline,
                "Library Mods stayed in {labels:?}"
            );
            std::thread::yield_now();
        }
    }

    #[test]
    fn manage_ds_mods_with_cli() {
        manage_ds_mods(true);
    }

    #[test]
    fn manage_ds_mods_without_cli() {
        manage_ds_mods(false);
    }

    fn manage_ds_mods(with_cli: bool) {
        let dir = tempfile::tempdir().unwrap();
        let project = dir.path();
        // Recipe labels/defaults can change after a build. Use only visibility from it.
        crate::fixture_file(
            project.join("relift.toml"),
            r#"[game]
guest='nds'
rom='missing.nds'
[[mods.bundled]]
name='base'
default=false
[[mods.bundled]]
name='overlay'
[[mods.bundled]]
name='secret'
hidden=true
"#,
        )
        .unwrap();
        std::fs::create_dir(project.join(".relift-mods")).unwrap();
        crate::fixture_file(
            project.join(".relift-mods/options.json"),
            br#"{"mod.overlay":true}"#,
        )
        .unwrap();
        let mut launcher = Launcher {
            relift: with_cli.then(|| project.join("relift")),
            ..Default::default()
        };
        struct Selected(PathBuf, relift_info::Info);
        impl LibrarySource for Selected {
            fn entries(&self) -> Vec<Entry> {
                vec![Entry {
                    id: "a".into(),
                    title: "Library title".into(),
                    detail: String::new(),
                }]
            }
            fn project(&self, id: &str) -> Option<PathBuf> {
                (id == "a").then(|| self.0.clone())
            }
            fn build_info(&self, id: &str) -> Option<&relift_info::Info> {
                (id == "a").then_some(&self.1)
            }
        }
        let mut info = relift_info::Info::new("0.1.0");
        info.identity.platform = "nds".into();
        let old = Selected(project.into(), info.clone());
        info.mods.bundled = vec!["mod.base".into(), "mod.overlay".into(), "mod.secret".into()];
        info.settings.game = serde_json::from_str(
            r#"[
            {"key":"mod.base","label":"Clock","type":"bool","default":true},
            {"key":"mod.overlay","label":"Splits","type":"bool","default":false},
            {"key":"display","mod":"base","type":"bool","default":false}
        ]"#,
        )
        .unwrap();
        let current = Selected(project.into(), info);
        let mut queue = crate::queue::Recorder::default();
        let ctx = Context::default();
        launcher.updates.tick(
            &ctx,
            &old,
            &old.entries(),
            None,
            &launcher.components,
            &queue,
        );
        launcher.updates.next = Some(Instant::now() + Duration::from_secs(60));
        launcher.expanded = Some("a".into());
        launcher.action = 1;
        let _ = crate::test_frame(
            &ctx,
            egui::RawInput {
                events: vec![egui::Event::Key {
                    key: Key::Enter,
                    physical_key: Some(Key::Enter),
                    pressed: true,
                    repeat: false,
                    modifiers: Default::default(),
                }],
                ..Default::default()
            },
            |ui| launcher.show(ui, &current, &mut queue),
        );
        assert_eq!(queue.0, [QueueEvent::Mods("a".into())]);
        assert!(launcher.source.as_ref().is_some_and(|s| s.project_mods()));
        let ctx = Context::default();
        let out = crate::test_frame(&ctx, Default::default(), |ui| {
            launcher.show(ui, &(), &mut queue)
        });
        let labels: Vec<_> = out
            .shapes
            .iter()
            .filter_map(|s| match &s.shape {
                egui::Shape::Text(t) => Some(t.galley.text()),
                _ => None,
            })
            .collect();
        for label in [
            "Library title · Nintendo DS",
            "Clock",
            "Splits",
            "Options ›",
            "2 enabled",
            "Done",
        ] {
            assert!(labels.contains(&label), "{label}: {labels:?}");
        }
        assert!(!labels.contains(&"secret"));
    }

    #[test]
    fn desktop_upscaler_selector_is_320_points_wide() {
        let ctx = Context::default();
        install_fonts(&ctx);
        let mut graphics = Graphics::open("Test".into(), None, None);
        graphics.choices.push(("dlss", "NVIDIA DLSS"));
        let out = crate::test_frame(&ctx, Default::default(), |ui| {
            ui.set_width(760.);
            graphics.show(ui);
        });
        let widths: Vec<_> = out
            .shapes
            .iter()
            .filter_map(|s| match &s.shape {
                egui::Shape::Rect(r) if r.rect.height() >= 40. && r.rect.width() < 760. => {
                    Some(r.rect.width())
                }
                _ => None,
            })
            .collect();
        assert!(widths.contains(&320.), "{widths:?}");
    }

    #[test]
    fn graphics_column_is_centered_and_narrower_than_the_runtime_table() {
        let mut launcher = Launcher::default();
        launcher.project_action(
            &fixture_entry("Hello", "Hello"),
            QueueEvent::GameSettings("Hello".into()),
            &(),
            &mut crate::queue::Recorder::default(),
        );
        let ctx = Context::default();
        let raw = egui::RawInput {
            screen_rect: Some(egui::Rect::from_min_size(
                egui::Pos2::ZERO,
                egui::vec2(1280., 800.),
            )),
            ..Default::default()
        };
        let out = crate::test_frame(&ctx, raw, |ui| {
            launcher.show(ui, &(), &mut crate::queue::Recorder::default())
        });
        let heading = out
            .shapes
            .iter()
            .find_map(|s| match &s.shape {
                egui::Shape::Text(t) if t.galley.text() == "Program settings" => Some(t.pos.x),
                _ => None,
            })
            .unwrap();
        assert!((heading - 260.).abs() < 10., "{heading}");
    }

    #[test]
    fn browser_library_runtime_shows_the_web_target_without_a_native_cli() {
        use crate::platform::{BuildCall, BuildInput, BuildKind, Builder, MemFiles, PendingBuild};

        struct BrowserBuilder;
        impl Builder for BrowserBuilder {
            fn start(&self, _: BuildCall) -> Box<dyn PendingBuild> {
                panic!("opening runtime settings must not start a build")
            }
        }

        let files = Arc::new(MemFiles::default());
        let call = BuildCall {
            kind: BuildKind::Game,
            guest: Some("gb".into()),
            input: BuildInput::Project(Vec::new()),
            originals: BTreeMap::new(),
            jobs: 1,
        };
        crate::web_library::Pending::capture(
            files.as_ref(),
            Path::new("library/pad"),
            "Pad",
            &call,
        )
        .publish(files.as_ref(), Path::new("pad.wasm"), b"program", None)
        .unwrap()
        .try_recv()
        .unwrap()
        .unwrap();
        let builder = Arc::new(BrowserBuilder);
        let mut backend = crate::Backend::new(vec![], None);
        backend.use_builder(builder.clone(), files.clone());
        let mut launcher = Launcher::default();
        launcher.set_services(crate::platform::Services {
            builder: Some(builder),
            files,
            ..Default::default()
        });
        let ctx = Context::default();
        let mut queue = crate::queue::Recorder::default();
        let entries = backend.entries();
        assert_eq!(entries.len(), 1);
        launcher
            .updates
            .tick(&ctx, &backend, &entries, None, &launcher.components, &queue);
        let id = entries[0].id.clone();
        launcher.project_action(&entries[0], QueueEvent::Runtime(id), &backend, &mut queue);
        assert!(launcher.preferences_open, "Runtime did not open");
        assert!(!launcher.queue_open);
        let out = crate::test_frame(&ctx, Default::default(), |ui| {
            launcher.show(ui, &backend, &mut queue)
        });
        let text: Vec<_> = out
            .shapes
            .iter()
            .filter_map(|shape| match &shape.shape {
                egui::Shape::Text(text) => Some(text.galley.text()),
                _ => None,
            })
            .collect();
        for label in ["Pad", "Game Boy runtime", "wasm32-wasip1", "Done"] {
            assert!(text.contains(&label), "missing {label}: {text:?}");
        }
        assert!(!text
            .iter()
            .any(|label| label.contains("Follow stable") || label.contains("Pin a version")));
    }

    #[test]
    fn runtime_action_explains_missing_receipt_instead_of_opening_all_components() {
        let project = tempfile::tempdir().unwrap();
        let mut launcher = Launcher {
            relift: Some(project.path().join("relift")),
            ..Default::default()
        };
        let lib = Library(vec![("a", Some(project.path().into()))]);
        let mut queue = crate::queue::Recorder::default();
        launcher.project_action(
            &fixture_entry("a", "Hello"),
            QueueEvent::Runtime("a".into()),
            &lib,
            &mut queue,
        );
        assert!(!launcher.queue_open);
        let ctx = Context::default();
        let out = crate::test_frame(&ctx, Default::default(), |ui| {
            launcher.show(ui, &(), &mut queue)
        });
        for label in ["Hello", "No build record found for this program."] {
            assert!(
                out.shapes
                    .iter()
                    .any(|s| matches!(&s.shape, egui::Shape::Text(t) if t.galley.text() == label)),
                "{label}"
            );
        }
    }

    #[test]
    fn runtime_editor_shows_the_built_version_and_current_pin() {
        let dir = tempfile::tempdir().unwrap();
        let project = dir.path();
        let cli = project.join("relift");
        crate::fixture_file(&cli, b"compiler").unwrap();
        crate::fixture_file(project.join("relift.toml"), b"[game]\nguest='gb'\n").unwrap();
        let inputs =
            crate::rebuild::Inputs::new(project, "gb", None, Some("1.0.0".into()), vec![]).unwrap();
        crate::rebuild::Receipt::capture(&cli, project, inputs)
            .unwrap()
            .publish(project)
            .unwrap();
        let id = "runtime-gb-linux-x64";
        for version in ["1.0.0", "1.1.0"] {
            let installed = project.join(id).join(version);
            std::fs::create_dir_all(installed.join("runtime/core")).unwrap();
            crate::fixture_file(installed.join("runtime/core/core.h"), b"header").unwrap();
            crate::fixture_file(
                installed.join("component.json"),
                br#"{"kind":"runtime","title":"Game Boy","size":6}"#,
            )
            .unwrap();
        }
        let mut components =
            crate::Manager::new(Some(project.into()), None, Arc::new(crate::FileTransport));
        components.set_host("linux-x64");
        components.pin("Hello", id, Some("1.1.0"));
        let mut launcher = Launcher {
            relift: Some(cli),
            components,
            ..Default::default()
        };
        let lib = Library(vec![("a", Some(project.into()))]);
        let mut queue = crate::queue::Recorder::default();
        launcher.project_action(
            &fixture_entry("a", "Hello"),
            QueueEvent::Runtime("a".into()),
            &lib,
            &mut queue,
        );
        let ctx = Context::default();
        let out = crate::test_frame(&ctx, Default::default(), |ui| {
            launcher.show(ui, &(), &mut queue)
        });
        for label in [
            "Pin a version to exclude this project from bulk runtime updates.",
            "Game Boy runtime · Built with 1.0.0",
            "Pin 1.1.0",
            "Rebuild to use this version. You can still launch your current build.",
            "Cancel",
            "Save",
        ] {
            assert!(
                out.shapes
                    .iter()
                    .any(|s| matches!(&s.shape, egui::Shape::Text(t) if t.galley.text() == label)),
                "{label}"
            );
        }
    }

    #[test]
    fn a_changed_game_gets_a_badge_and_a_rebuild_action_unless_queued() {
        let mut u = Updates::default();
        assert_eq!(u.badge("a"), None);
        assert!(u.menu("a").iter().all(|(n, _)| *n != "Review rebuild"));
        u.changes.insert(
            "a".into(),
            Scanned {
                project: "game".into(),
                reasons: vec!["Game file changed".into()],
                originals: Default::default(),
                runtime: None,
            },
        );
        u.projects.insert("a".into(), "other".into());
        assert!(u.reasons("a").is_empty());
        u.projects.insert("a".into(), "game".into());
        assert_eq!(u.reasons("a"), ["Game file changed"]);
        assert_eq!(u.badge("a"), Some("Update"));
        assert_eq!(u.menu("a")[2].0, "Review rebuild");
        u.pending.insert("a".into());
        assert_eq!(u.badge("a"), Some("Build queued"));
        assert!(u.menu("a").iter().all(|(n, _)| *n != "Review rebuild"));
    }
}
