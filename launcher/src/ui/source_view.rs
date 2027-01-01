//! Source step of the new-build wizard. Project ZIPs get a working copy;
//! selection never changes the source or launches a build.
use super::*;
use crate::{inspect_source, SourceInspection, SOURCE_GUESTS};
use egui::{pos2, vec2, Align2, Rect, Stroke, Ui};
use std::path::PathBuf;

pub(super) fn tone_bg() -> Color32 {
    if crate::ui::DARK.get() {
        Color32::from_rgb(14, 15, 18)
    } else {
        Color32::from_rgb(238, 240, 244)
    }
}
pub(in crate::ui) fn tone_error() -> Color32 {
    if crate::ui::DARK.get() {
        Color32::from_rgb(255, 135, 135)
    } else {
        Color32::from_rgb(198, 40, 40)
    }
}
pub(in crate::ui) fn tone_good() -> Color32 {
    if crate::ui::DARK.get() {
        Color32::from_rgb(94, 234, 212)
    } else {
        Color32::from_rgb(0, 119, 108)
    }
}
const STEPS: [&str; 6] = [
    "Source",
    "Settings",
    "Resources",
    "Review",
    "Build",
    "Result",
];

struct WizardFooter {
    step: usize,
    displayed: usize,
    library_step: Option<LibraryStep>,
    library: bool,
    editing: bool,
    initial_review: bool,
    missing: bool,
    mods: bool,
    memory_limit: bool,
    phone: bool,
    margin: f32,
    footer_picker: Option<&'static str>,
}

#[derive(Default)]
pub(super) struct SourceView {
    services: crate::platform::Services,
    /// Browser Build settings only; never infer the destination from a picker path.
    pub(super) replacement: Option<String>,
    /// A CLI question the Continue button is waiting on.
    wait: Option<Waiting>,
    /// Keep the prepared folder (including fresh-project defaults) until a different CLI is available.
    deferred_settings: Option<SettingsRequest>,
    /// Browser storage, shown over the steps until Done.
    storage: Option<super::storage_view::StorageView>,
    /// The program running in the page, shown instead of the steps.
    run: Option<super::run_view::RunView>,
    pub(super) closed: bool,
    pub(super) components_requested: bool,
    standalone: bool,
    rebuilding: bool,
    /// The library title of the game a project screen belongs to, for the header's back control.
    pub(super) game: String,
    reasons: Vec<String>,
    selection: Option<(PathBuf, SourceInspection)>,
    original: Option<original::Original>,
    pending_review: bool,
    pending_mods: bool,
    pending_library: Option<crate::addons::Project>,
    library_step: Option<LibraryStep>,
    bundled: bool,
    manual: Option<&'static str>,
    as_library: bool,
    artwork: std::cell::OnceCell<Option<egui::TextureHandle>>,
    picker: Option<Kind>,
    // Keep the URL separate from local paths, including the original-file prompt.
    git_url: Option<String>,
    git_pick: Option<crate::platform::GitPick>,
    input: String,
    interface: String,
    focus_input: bool,
    focused_once: bool,
    checked: bool,
    error: Option<String>,
    /// Step 2, once Continue checked the source: the view, or why relift's
    /// settings could not be read.
    settings: Option<Result<super::settings_view::SettingsView, String>>,
    mods: Option<Result<mods_view::ModsView, String>>,
    resources: Option<Result<resources_view::Resources, String>>,
    review: Option<review::Review>,
    download: bool,
    tool_choice: Option<crate::Component>,
    tool_error: Option<(crate::components::Tool, String)>,
    #[cfg(target_os = "linux")]
    loader: Option<Result<crate::AppImageCheck, String>>,
    build: Option<build::Build>,
    /// The relift binary that describes the settings (`--cli`).
    pub(super) relift: Option<PathBuf>,
    cli_generation: u64,
    /// Where Continue creates the project folder (`--library`, or the
    /// platform default).
    pub(super) library: Option<PathBuf>,
    pub(super) defaults: super::preferences::BuildDefaults,
}

/// Continue, between asking relift for its settings and getting the answer.
struct Waiting {
    pending: Box<dyn crate::platform::Pending>,
    then: Then,
}

struct SettingsRequest {
    folder: super::settings_view::Folder,
    guest: Option<&'static str>,
    /// Capture at dispatch: the selected CLI can change while the call is pending.
    attempted: Option<PathBuf>,
    generation: u64,
}

/// What the answer is for.
enum Then {
    Settings(SettingsRequest),
    Bundled {
        project: PathBuf,
        title: String,
    },
    Resources {
        _probe_dir: Option<tempfile::TempDir>,
    },
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum LibraryStep {
    Settings,
    Mods,
    Resources,
}

#[derive(Clone, Copy)]
enum Kind {
    File,
    Folder,
}

#[cfg(not(target_arch = "wasm32"))]
pub(crate) mod archive;
pub(in crate::ui) mod build;
mod git_entry;
mod original;
pub(super) mod review;
mod url_keyboard;

/// Whether the Mods step is part of this build: the guests that have mods, on a platform that offers them.
fn mods_step(profile: &crate::platform::profile::Profile, guest: Option<&str>) -> bool {
    profile.mods && guest.is_some_and(|g| matches!(g, "switch" | "gb" | "gba"))
}

/// A title that fits the header's back control.
fn short(title: &str) -> String {
    let mut t: String = title.chars().take(16).collect();
    if title.chars().count() > 16 {
        t.push('…');
    }
    t
}

impl SourceView {
    pub(super) fn with_services(services: crate::platform::Services) -> Self {
        Self {
            services,
            ..Self::default()
        }
    }

    #[cfg(test)]
    pub(super) fn prepare_web_review(&mut self, project: &std::path::Path) {
        let (path, info) = self.selection.as_ref().unwrap();
        assert_eq!(path, project);
        let mut settings = settings_view::SettingsView::new_in(
            self.services.files.as_ref(),
            vec![],
            Some(project),
        )
        .unwrap();
        settings.set_web_target_for_test();
        let resources = resources_view::Resources::for_test(1);
        self.review = Some(review::Review::web(path, info, None, &settings, &resources));
        self.resources = Some(Ok(resources));
        self.settings = Some(Ok(settings));
        self.relift = Some("relift".into());
    }

    #[cfg(test)]
    pub(super) fn uses_files_of(&self, other: &crate::platform::Services) -> bool {
        std::sync::Arc::ptr_eq(&self.services.files, &other.files)
    }

    pub(super) fn library_project(
        project: crate::addons::Project,
        relift: Option<PathBuf>,
    ) -> Self {
        let mut view = Self {
            relift,
            ..Default::default()
        };
        view.select(project.path.clone());
        // Keep the exact namespace chosen in Add-ons, even in a library array.
        if view.original.is_none() {
            view.original = original::Original::check(&view.services, &project.path);
        }
        view.pending_library = Some(project);
        view.finish_library();
        view
    }
    fn open_library(&mut self, path: &std::path::Path) {
        // Staged browser projects use the worker's local settings preflight.
        // Native library review reads the manifest and receipts from disk.
        if self.services.builder.is_some()
            && self
                .selection
                .as_ref()
                .is_some_and(|(_, info)| info.is_project)
        {
            self.begin_settings();
            return;
        }
        let project = if path.is_file() && crate::scan::is_library(path) {
            self.import_library(path)
        } else {
            let dir = crate::inspect::project_dir(self.services.files.as_ref(), path);
            crate::addons::Project::open(dir)
        };
        match project {
            Ok(project) => {
                self.pending_library = Some(project);
                self.library_step = Some(LibraryStep::Settings);
                self.finish_library();
            }
            Err(e) => self.error = Some(e.to_string()),
        }
    }
    fn finish_library(&mut self) {
        if self.original.as_ref().is_some_and(|o| !o.ready()) {
            return;
        }
        let Some(project) = self.pending_library.take() else {
            return;
        };
        let Some(original) = self.original.as_ref() else {
            self.error = Some("Could not verify the library inputs.".into());
            return;
        };
        match review::Review::selected_library(project, Some(original)) {
            Ok(review) => self.review = Some(review),
            Err(e) => {
                self.library_step = None;
                self.error = Some(e.to_string());
            }
        }
    }

    fn begin_library_resources(&mut self) {
        self.library_step = Some(LibraryStep::Resources);
        if self.resources.as_ref().is_some_and(Result::is_ok) {
            return;
        }
        let project = self
            .review
            .as_ref()
            .unwrap()
            .request
            .library
            .as_ref()
            .unwrap();
        let settings = settings_view::SettingsView::new_in(
            self.services.files.as_ref(),
            vec![],
            Some(&project.path),
        );
        let result = settings.and_then(|mut settings| {
            settings.resource_defaults = Some((self.defaults.ram, self.defaults.cpu));
            settings
                .values
                .insert("package.appimage".into(), "never".into());
            let mut call = resources_view::Resources::request(&project.root, &settings)?;
            let cli = self
                .relift
                .as_deref()
                .ok_or("Select a relift executable.")?;
            let probe_dir = tempfile::tempdir().map_err(|e| e.to_string())?;
            call.cwd = Some(probe_dir.path().to_owned());
            let manifest = project.path.join("relift.toml");
            call.args
                .extend(["--config".into(), manifest.to_string_lossy().into_owned()]);
            self.settings = Some(Ok(settings));
            self.wait = Some(Waiting {
                pending: (self.services.cli)(cli).start(call),
                then: Then::Resources {
                    _probe_dir: Some(probe_dir),
                },
            });
            Ok(())
        });
        if let Err(error) = result {
            self.resources = Some(Err(error));
        }
    }

    fn advance_library(&mut self, step: LibraryStep) {
        match step {
            LibraryStep::Settings => self.library_step = Some(LibraryStep::Mods),
            LibraryStep::Mods => self.begin_library_resources(),
            LibraryStep::Resources => {
                if let Some(Ok(resources)) = &self.resources {
                    self.review
                        .as_mut()
                        .unwrap()
                        .set_library_resources(resources);
                    self.library_step = None;
                }
            }
        }
    }

    fn back_library(&mut self, step: LibraryStep) {
        self.wait = None;
        self.library_step = match step {
            LibraryStep::Settings => {
                self.review = None;
                self.settings = None;
                self.resources = None;
                None
            }
            LibraryStep::Mods => Some(LibraryStep::Settings),
            LibraryStep::Resources => Some(LibraryStep::Mods),
        };
    }

    fn import_library(
        &mut self,
        path: &std::path::Path,
    ) -> std::io::Result<crate::addons::Project> {
        use std::io::Error;
        if !self.selection.as_ref().is_some_and(|(selected, info)| {
            selected == path && !info.is_project && info.detected == Some("library")
        }) {
            return Err(Error::other("Select the library to import."));
        }
        let cli = self
            .relift
            .as_deref()
            .ok_or_else(|| Error::other("Select a relift executable."))?;
        let root = self
            .library
            .as_deref()
            .ok_or_else(|| Error::other("Choose a project folder in Settings."))?;
        let abi = PathBuf::from(self.interface.trim())
            .canonicalize()
            .map_err(|_| Error::other("Choose the library’s interface file (.toml)."))?;
        if !abi.is_file() {
            return Err(Error::other("Choose the library’s interface file (.toml)."));
        }
        let source = path.canonicalize()?;
        let name = settings_view::project_dir_name(
            &path.file_stem().unwrap_or_default().to_string_lossy(),
        );
        let dir = root.join(format!("{name}-library"));
        std::fs::create_dir_all(root)?;
        std::fs::create_dir(&dir).map_err(|e| {
            if e.kind() == std::io::ErrorKind::AlreadyExists {
                Error::other(format!(
                    "Open the existing project instead: {}",
                    dir.display()
                ))
            } else {
                e
            }
        })?;
        let result = relift_proc::command(cli)
            .current_dir(&dir)
            .args(["import", "--as", "library", "--abi"])
            .arg(&abi)
            .arg(&source)
            .output();
        if !result.as_ref().is_ok_and(|v| v.status.success()) {
            let _ = std::fs::remove_dir(&dir);
            return Err(Error::other(
                String::from_utf8_lossy(&result?.stderr).trim().to_owned(),
            ));
        }
        // Only this fresh import can carry the user's two choices into Review.
        // Check the CLI's output before Review reads the declared interface.
        let project = crate::addons::Project::open(&dir)?;
        if project.root != source || project.abi != abi {
            return Err(Error::other(
                "Imported library does not match the selected files.",
            ));
        }
        self.select(project.path.clone());
        self.original
            .as_mut()
            .ok_or_else(|| Error::other("Could not verify the imported library."))?
            .bind_library(&self.services, source, abi)?;
        Ok(project)
    }
    /// `--build-settings` can continue after the initial check, but never
    /// after a replacement pick or a change of project.
    pub(super) fn requested_settings(
        cli: &std::path::Path,
        project: &std::path::Path,
        components: &crate::Manager,
    ) -> Self {
        let mut view = Self::existing(
            cli,
            project,
            &QueueEvent::BuildSettings(String::new()),
            components,
            None,
        );
        if let Some(original) = view.original.as_mut().filter(|_| !view.as_library) {
            original.request_settings();
        }
        view
    }

    pub(super) fn existing(
        cli: &std::path::Path,
        project: &std::path::Path,
        event: &QueueEvent,
        components: &crate::Manager,
        scan: Option<&updates::Scanned>,
    ) -> Self {
        let mut view = Self {
            reasons: scan.map(|s| s.reasons.clone()).unwrap_or_default(),
            relift: Some(cli.to_owned()),
            ..Default::default()
        };
        if let Err(e) =
            view.open_existing(cli, project, event, components, scan.map(|s| &s.originals))
        {
            view.settings = Some(Err(e));
            view.standalone = false;
            view.mods = None;
        }
        view
    }

    fn existing_settings(
        cli: &std::path::Path,
        project: &std::path::Path,
        info: &SourceInspection,
    ) -> Result<settings_view::SettingsView, String> {
        settings_view::open_step(Some(cli), None, project, info, info.detected, None).map_err(|e| {
            match e {
                settings_view::StepError::Source(s) | settings_view::StepError::Settings(s) => s,
            }
        })
    }

    fn open_existing(
        &mut self,
        cli: &std::path::Path,
        project: &std::path::Path,
        event: &QueueEvent,
        components: &crate::Manager,
        scan: Option<&crate::rebuild::OriginalScan>,
    ) -> Result<(), String> {
        let mut info = inspect_source(project).map_err(|e| e.to_string())?;
        let guest = info
            .detected
            .filter(|_| info.is_project)
            .ok_or("Cannot identify this project.")?;
        let project = crate::inspect::project_dir(self.services.files.as_ref(), project);
        self.rebuilding = matches!(event, QueueEvent::Rebuild(_));
        if guest == "nds"
            || (!self
                .original
                .as_ref()
                .is_some_and(original::Original::ready)
                && original::Original::needs_check(&self.services, project))
        {
            self.select_source(project.to_owned(), self.rebuilding);
            self.pending_mods = self.original.is_some()
                && matches!(event, QueueEvent::Mods(_))
                && matches!(guest, "gb" | "gba" | "switch");
            self.pending_review = self
                .original
                .as_ref()
                .is_some_and(original::Original::restoring);
            return Ok(());
        }
        let settings = Self::existing_settings(cli, project, &info)?;
        let mut path = project.to_owned();
        if let Some(built) = crate::rebuild::load(project).map_err(|e| e.to_string())? {
            let runtime =
                components.runtime_for(guest, components.host(), &info.title().unwrap_or_default());
            // Keep the matching worker's diagnostics. A dump can contain
            // thousands of entries even when its payload is tiny.
            let dump = built.inputs.has_dump();
            if !dump && !built.has_large_original() {
                self.reasons = built
                    .reasons(cli, project, runtime.as_ref().map(|r| r.version.as_str()))
                    .map_err(|e| e.to_string())?;
            }
            // No scan yet means keep the project. Review still stamps any
            // reimport from disk and capture rejects stale inputs either way.
            let update = if dump {
                scan.and_then(|s| built.inputs.scanned_dump(s))
            } else {
                built.inputs.update()
            };
            if let Some(update) = update {
                path = update.to_owned();
                info.is_project = false;
            }
        }
        if info.is_project && self.original.is_none() {
            self.original = original::Original::check(&self.services, &path);
        }
        self.selection = Some((path.clone(), info.clone()));
        self.checked = true;
        self.settings = Some(Ok(settings));
        if matches!(event, QueueEvent::BuildSettings(_)) {
            return Ok(());
        }
        if matches!(guest, "gb" | "gba" | "switch") {
            let mods = mods_view::ModsView::open(cli, project, guest, &path, &info)?;
            self.standalone = matches!(event, QueueEvent::Mods(_)) || mods.model.conflict.is_some();
            self.mods = Some(Ok(mods));
        }
        if !self.standalone {
            if self.original.is_some() {
                self.pending_review = true;
            } else {
                self.review_project(components);
            }
        }
        Ok(())
    }

    /// DS bundled options are a child of Mods, not a separate wizard step.
    fn ds_options(&self) -> bool {
        self.bundled && matches!(&self.mods, Some(Ok(v)) if v.options.is_some())
    }

    /// Back inside a game's Mods: the options screen returns to the list. False when there is nothing
    /// to go up to inside this view.
    pub(super) fn up(&mut self) -> bool {
        match &mut self.mods {
            Some(Ok(v)) if self.standalone || self.bundled => v.saving() || v.back(),
            _ => false,
        }
    }

    /// What the header's back control says: a game's Mods go up one level, not to the Library.
    pub(super) fn library_rebuild_review(&self) -> bool {
        self.rebuilding && self.review.is_some() && self.build.is_none()
    }

    pub(super) fn back_label(&self) -> Option<String> {
        if self.library_rebuild_review() && !self.game.is_empty() {
            return Some(short(&self.game));
        }
        if !self.project_mods() && !self.ds_options() {
            return None;
        }
        match &self.mods {
            Some(Ok(v)) if v.options.is_some() => Some("Mods".into()),
            Some(Ok(_)) => Some(short(&self.game)),
            _ if self.pending_mods && self.project_mods() => Some(short(&self.game)),
            _ => None,
        }
    }

    pub(super) fn selected_guest(&self) -> Option<&'static str> {
        self.selection
            .as_ref()
            .and_then(|(_, info)| info.selected(self.manual))
    }

    pub(super) fn project_mods(&self) -> bool {
        self.standalone
            || (self.pending_mods
                && self
                    .original
                    .as_ref()
                    .is_some_and(original::Original::checking))
    }

    pub(super) fn runtime_update_request(
        cli: &std::path::Path,
        project: &std::path::Path,
        title: &str,
        change: &updates::RuntimeChange,
        originals: &crate::rebuild::OriginalScan,
        components: &crate::Manager,
    ) -> Result<crate::BuildRequest, String> {
        let recheck = || "Review rebuild".to_owned();
        let receipt = crate::rebuild::load(project)
            .map_err(|e| e.to_string())?
            .ok_or_else(recheck)?;
        if receipt.inputs.runtime != change.from || receipt.inputs.guest != change.guest {
            return Err(recheck());
        }
        let reasons = receipt
            .scan_reasons(cli, project, Some(&change.to), &mut originals.clone())
            .map_err(|e| e.to_string())?;
        if reasons != [format!("Runtime updated to {}", change.to)] {
            return Err(recheck());
        }
        let info = inspect_source(project).map_err(|e| e.to_string())?;
        let guest = info
            .detected
            .filter(|guest| info.is_project && *guest == change.guest)
            .ok_or("Cannot identify this project.")?;
        let settings = settings_view::open_step(Some(cli), None, project, &info, Some(guest), None)
            .map_err(|e| match e {
                settings_view::StepError::Source(s) | settings_view::StepError::Settings(s) => s,
            })?;
        if !settings.targets_ready() || !settings.target_ids().eq(["host"]) {
            return Err(recheck());
        }
        let resources = resources_view::Resources::open(cli, project, &settings)?;
        if resources.below_job_budget() || !resources.missing_for(components).is_empty() {
            return Err(recheck());
        }
        let review = review::Review::native(
            project,
            &info,
            None,
            &settings,
            &resources,
            components,
            title.to_owned(),
        );
        if let Some(error) = review.error {
            return Err(error);
        }
        let mut request = review.request;
        if request.host_dir.is_none()
            || request.inputs.as_ref().and_then(|i| i.runtime.as_deref()) != Some(&*change.to)
        {
            return Err(recheck());
        }
        if matches!(guest, "gb" | "gba" | "switch") {
            let mods =
                crate::mods::Mods::open(cli, project, guest, None).map_err(|e| e.to_string())?;
            if let Some(error) = mods.conflict.as_ref() {
                return Err(error.clone());
            }
            for args in &mut request.commands {
                for path in mods.build_paths() {
                    args.push("--mods".into());
                    args.push(
                        path.strip_prefix(&mods.project)
                            .map_err(|e| e.to_string())?
                            .display()
                            .to_string(),
                    );
                }
            }
            if !crate::rebuild::inventory(cli, project)
                .map_err(|e| e.to_string())?
                .is_empty()
            {
                request
                    .commands
                    .insert(0, vec!["mods".into(), "verify".into(), "--no-build".into()]);
            }
        }
        let mut inputs = receipt.inputs;
        inputs.settings = request.inputs.take().and_then(|inputs| inputs.settings);
        request.originals = inputs
            .for_runtime_update(project, &change.to)
            .map_err(|e| e.to_string())?;
        request.inputs = Some(inputs);
        Ok(request)
    }

    fn review_project(&mut self, components: &crate::Manager) {
        let (Some((path, info)), Some(cli), Some(Ok(settings))) =
            (&self.selection, &self.relift, &self.settings)
        else {
            return;
        };
        self.standalone = false;
        if !settings.targets_ready() {
            return;
        }
        let resources = resources_view::Resources::open(cli, path, settings);
        if let Ok(resources) = &resources {
            self.review = Some(
                review::Review::new(path, info, self.manual, settings, resources, components)
                    .with_selection(self.original.as_ref())
                    .with_mods(self.mods.as_ref().and_then(|m| m.as_ref().ok()))
                    .with_rebuild(Some(&self.reasons)),
            );
        }
        self.resources = Some(resources);
    }

    pub(super) fn project_editor_for(
        game: String,
        mods: Result<mods_view::ModsView, String>,
    ) -> Self {
        Self {
            game,
            mods: Some(mods),
            standalone: true,
            ..Default::default()
        }
    }

    fn project_editor(
        &mut self,
        ui: &mut Ui,
        body: Rect,
        dropped: &[PathBuf],
        components: &crate::Manager,
    ) {
        let Some(Ok(view)) = &mut self.mods else {
            if let Some(Err(error)) = &self.mods {
                ui.scope_builder(egui::UiBuilder::new().max_rect(body.shrink(24.)), |ui| {
                    ui.colored_label(tone_error(), error);
                });
            }
            return;
        };
        if view.poll_save(ui.ctx()) {
            if view.rebuild_pending() {
                self.replacement = view.browser_id().map(str::to_owned);
            }
            self.closed = true;
            return;
        }
        let phone = body.width() <= 730.;
        let mut review = false;
        ui.scope_builder(egui::UiBuilder::new().max_rect(body), |ui| {
            if view.saving() {
                ui.disable();
            }
            egui::ScrollArea::vertical().show(ui, |ui| {
                egui::Frame::new()
                    .inner_margin(egui::Margin::symmetric(
                        if phone { 15 } else { 39 },
                        if phone { 18 } else { 27 },
                    ))
                    .show(ui, |ui| {
                        ui.set_min_width(ui.available_width());
                        view.reasons.clone_from(&self.reasons);
                        view.show(ui, phone, dropped);
                        let rebuild = view.rebuild_pending();
                        if view.options.is_some() {
                            return;
                        }
                        ui.horizontal(|ui| {
                            if action(ui, "Back", false, false) && !view.back() {
                                self.closed = true;
                            }
                            ui.with_layout(
                                egui::Layout::right_to_left(egui::Align::Center),
                                |ui| {
                                    if view.model.conflict.is_some() {
                                        ui.disable();
                                    }
                                    let label = view.finish_label();
                                    if action(ui, label, true, false) {
                                        if rebuild && view.browser_id().is_none() {
                                            review = true;
                                        } else {
                                            self.closed = view.finish();
                                            if self.closed && rebuild {
                                                self.replacement =
                                                    view.browser_id().map(str::to_owned);
                                            }
                                            ui.ctx().request_repaint();
                                        }
                                    }
                                },
                            );
                        });
                    });
            });
        });
        if review {
            self.review_project(components);
        }
    }

    /// A game's Mods screen over a fixture project, for the controller walk.
    #[cfg(test)]
    pub(super) fn with_test_mods(dir: &std::path::Path) -> Self {
        Self {
            standalone: true,
            game: "Game".into(),
            mods: Some(Ok(mods_view::test_view(dir))),
            ..Default::default()
        }
    }

    /// Name the game in the Mods screen by its library title, once the caller knows it.
    pub(super) fn retitle(&mut self) {
        if let (Some(Ok(v)), false) = (&mut self.mods, self.game.is_empty()) {
            v.set_title(&self.game);
        }
    }

    pub(super) fn can_go_back(&self) -> bool {
        // The header handles Escape in DS options, just like clicking ‹ Mods.
        self.build.is_none()
            && !self.ds_options()
            && (self.picking_original()
                || self.git_url.is_some()
                || self.picker.is_some()
                || self.settings.is_some()
                || self.review.is_some())
    }
    pub(super) fn submitted(&self) -> bool {
        self.build.is_some()
    }

    pub(super) fn job_id(&self) -> Option<crate::JobId> {
        self.build.as_ref().map(|b| b.id)
    }
    fn file_source(&self) -> bool {
        self.git_url.is_none()
            && self.picker.is_none()
            && self
                .selection
                .as_ref()
                .is_none_or(|(_, info)| !info.is_project && info.detected != Some("library"))
    }

    pub(super) fn browser_card_height(&self, phone: bool) -> Option<f32> {
        if self.project_mods() {
            return None;
        }
        if self.storage.is_some() && phone {
            return Some(619.);
        }
        if self.storage.is_none() && self.run.is_none() && self.build.is_none() {
            if self.library_step == Some(LibraryStep::Resources)
                || (self.resources.is_some() && self.review.is_none())
            {
                return Some(if phone { 730. } else { 656. });
            }
            if phone && self.review.is_some() && self.library_step.is_none() {
                return Some(667.);
            }
            if self.review.is_none()
                && self.resources.is_none()
                && self.settings.is_none()
                && self.library_step.is_none()
                && self.file_source()
            {
                return Some(f32::INFINITY);
            }
        }
        Some(596.)
    }

    pub(super) fn memory_recovery(&self, queue: &dyn QueueSink) -> bool {
        crate::platform::profile::CURRENT.pausable_build
            && self
                .job_id()
                .and_then(|id| queue.job(id))
                .as_ref()
                .is_some_and(build::memory_failure)
    }

    pub(super) fn confirming(&self) -> bool {
        self.build.as_ref().is_some_and(|b| b.confirm)
    }
    pub(super) fn open_addons(&mut self) -> bool {
        self.build
            .as_mut()
            .is_some_and(|b| std::mem::take(&mut b.open_addons))
    }
    pub(super) fn navigate(&mut self) -> Option<bool> {
        self.build.as_mut()?.navigate.take()
    }
    fn manage_storage(&mut self, project: Option<std::path::PathBuf>) {
        if let Some(project) = project {
            self.storage = Some(
                super::storage_view::StorageView::new(
                    project,
                    self.services.files.clone(),
                    self.services.saver.clone(),
                    self.services.site.clone(),
                )
                .with_originals(
                    self.original
                        .as_ref()
                        .map_or_else(Default::default, original::Original::bindings),
                ),
            );
        }
    }

    pub(super) fn run_stored(&mut self, game: crate::web_library::Game) {
        if let Some(player) = &self.services.player {
            let mut run = super::run_view::RunView::ready(game.title, game.program, player.clone())
                .with_audio(self.services.audio.clone())
                .with_mod_options(game.options)
                .with_notices(game.notices);
            run.begin();
            self.run = Some(run);
        }
    }

    pub(super) fn program_started(&self) -> bool {
        self.run
            .as_ref()
            .is_some_and(super::run_view::RunView::started)
    }

    /// A running program with the window filling the screen: nothing but the game is drawn.
    pub(super) fn game_only(&self) -> bool {
        self.run
            .as_ref()
            .is_some_and(super::run_view::RunView::started)
            && self.services.display.window_fullscreen()
    }

    fn close_storage(&mut self) {
        self.storage = None;
    }

    #[cfg(test)]
    fn storage_open(&self) -> bool {
        self.storage.is_some()
    }

    #[cfg(test)]
    fn running(&self) -> bool {
        self.run.is_some()
    }

    /// The browser Result screen's buttons: save the built file, or run it in the page.
    fn web_action(&mut self, action: build::WebAction, output: Option<&std::path::Path>) {
        if action == build::WebAction::Run
            && self
                .review
                .as_ref()
                .is_some_and(|review| review.request.kind == crate::platform::BuildKind::Library)
        {
            return;
        }
        if action == build::WebAction::Manage {
            // A ZIP's request points at transient picker files, not the published build.
            let project = output
                .and_then(crate::web_library::published_root)
                .map(PathBuf::from);
            self.manage_storage(project);
            return;
        }
        if action == build::WebAction::ExportProject {
            if let (Some(review), Some(build)) = (&self.review, &mut self.build) {
                let mut export = super::storage_view::StorageView::new(
                    review.request.project.clone(),
                    self.services.files.clone(),
                    self.services.saver.clone(),
                    self.services.site.clone(),
                );
                export.export_with_source(review.request.source.as_deref());
                build.recovery_error = export.message;
            }
            return;
        }
        let Some(path) = output else {
            self.error = Some("The build file is not available.".into());
            return;
        };
        let bytes = match self.services.files.read(path) {
            Ok(bytes) => bytes,
            Err(e) => {
                self.error = Some(format!("Cannot read the build file: {e}"));
                return;
            }
        };
        match action {
            build::WebAction::Save => {
                let name = path.file_name().unwrap_or_default().to_string_lossy();
                if let Err(e) = self.services.saver.save(&name, &bytes) {
                    self.error = Some(e.to_string());
                }
            }
            build::WebAction::Run => match &self.services.player {
                Some(player) => {
                    let options = match &self.mods {
                        Some(Ok(m)) if m.bundled_only() => {
                            match m.browser_options(self.services.files.as_ref()) {
                                Ok(options) => options,
                                Err(e) => {
                                    self.error = Some(e.to_string());
                                    return;
                                }
                            }
                        }
                        Some(Err(e)) => {
                            self.error = Some(e.clone());
                            return;
                        }
                        _ => None,
                    };
                    let name = path
                        .file_stem()
                        .unwrap_or_default()
                        .to_string_lossy()
                        .into_owned();
                    let notices = self
                        .services
                        .files
                        .read(&path.with_file_name("licenses").join("runtime-NOTICES"))
                        .ok();
                    self.run = Some(
                        super::run_view::RunView::ready(name, bytes, player.clone())
                            .with_audio(self.services.audio.clone())
                            .with_mod_options(options)
                            .with_notices(notices),
                    );
                }
                None => self.error = Some("Running here is not available.".into()),
            },
            build::WebAction::Manage | build::WebAction::ExportProject => {}
        }
    }

    #[cfg(test)]
    pub(super) fn waiting(&self) -> bool {
        self.wait.is_some()
    }

    /// Continue on Source: make the project folder, then ask relift for its
    /// settings without blocking; [`Self::poll_cli`] finishes the step.
    fn begin_settings(&mut self) {
        let Some((path, info)) = self.selection.as_ref() else {
            return;
        };
        let guest = info.selected(self.manual);
        let files = self.services.files.clone();
        let folder = match super::settings_view::prepare_project(
            files.as_ref(),
            self.library.as_deref(),
            path,
            info,
        ) {
            Ok(folder) => folder,
            Err(super::settings_view::StepError::Source(e)) => {
                self.error = Some(e);
                return;
            }
            Err(super::settings_view::StepError::Settings(e)) => {
                self.settings = Some(Err(e));
                return;
            }
        };
        self.request_settings(SettingsRequest {
            folder,
            guest,
            attempted: None,
            generation: 0,
        });
    }

    pub(super) fn awaiting_cli(&self) -> bool {
        self.deferred_settings
            .as_ref()
            .is_some_and(|request| request.attempted.is_none())
    }

    pub(super) fn cancel_cli_offer(&mut self) {
        if self.awaiting_cli() {
            self.deferred_settings = None;
        }
    }

    fn request_settings(&mut self, mut request: SettingsRequest) {
        let Some(relift) = self.relift.as_deref() else {
            if self.services.builder.is_some() || crate::platform::profile::CURRENT.cli.is_some() {
                self.error = Some("The browser build worker is unavailable.".into());
                return;
            }
            self.deferred_settings = Some(request);
            self.components_requested = true;
            return;
        };
        let pending = (self.services.cli)(relift).start(crate::platform::CliCall {
            args: vec!["settings".into(), "--json".into()],
            cwd: cfg!(target_os = "linux").then(|| request.folder.dir().to_owned()),
        });
        request.attempted.clone_from(&self.relift);
        request.generation = self.cli_generation;
        self.wait = Some(Waiting {
            pending,
            then: Then::Settings(request),
        });
    }

    /// Continue on Settings: measure what the build needs, without blocking.
    fn begin_resources(&mut self) {
        let (Some(Ok(settings)), Some((path, _)), Some(relift)) =
            (&self.settings, &self.selection, self.relift.clone())
        else {
            return;
        };
        match resources_view::Resources::request(path, settings) {
            Ok(call) => {
                let pending = (self.services.cli)(&relift).start(call);
                self.wait = Some(Waiting {
                    pending,
                    then: Then::Resources { _probe_dir: None },
                });
            }
            Err(e) => self.resources = Some(Err(e)),
        }
    }

    /// Finishes whatever CLI question Continue asked, on the frame its answer is ready.
    fn poll_cli(&mut self) {
        self.finish_cli();
        if let Some(request) = self.deferred_settings.take_if(|request| {
            self.relift.is_some()
                && (self.relift != request.attempted || self.cli_generation != request.generation)
        }) {
            self.settings = None;
            self.request_settings(request);
        }
    }

    fn finish_cli(&mut self) {
        let Some(wait) = self.wait.as_mut() else {
            return;
        };
        let Some(out) = wait.pending.poll() else {
            return;
        };
        let Some(Waiting { then, .. }) = self.wait.take() else {
            return;
        };
        let files = self.services.files.clone();
        match then {
            Then::Settings(request) => match super::settings_view::finish_step(
                files.as_ref(),
                super::settings_view::schema_of(&out),
                &request.folder,
                request.guest,
                Some(&self.defaults),
            ) {
                Ok(view) => self.settings = Some(Ok(view)),
                Err(super::settings_view::StepError::Source(e)) => self.error = Some(e),
                Err(super::settings_view::StepError::Settings(e)) => {
                    self.deferred_settings = Some(request);
                    self.settings = Some(Err(e));
                }
            },
            Then::Bundled { project, title } => {
                let guest = self
                    .selected_guest()
                    .ok_or_else(|| "Missing project guest".to_owned());
                self.mods = Some(guest.and_then(|guest| {
                    let mut view =
                        mods_view::ModsView::from_ds_inventory(files, project, title, out)?;
                    view.model.guest = guest.to_owned();
                    Ok(view)
                }));
            }
            Then::Resources { .. } => {
                if let Some(Ok(settings)) = &self.settings {
                    self.resources = Some(resources_view::Resources::from_output(&out, settings));
                }
            }
        }
    }

    /// Takes what the platform's own picker chose since the last frame.
    fn poll_picker(&mut self) {
        if let Some(request) = &mut self.git_pick {
            let result = request.poll();
            if matches!(result, Ok(None)) {
                return;
            }
            self.git_pick = None;
            match result {
                Ok(Some(path)) => self.select(path),
                Err(error) => self.error = Some(error),
                Ok(None) => unreachable!(),
            }
            self.focus_input = self.error.is_some();
            return;
        }
        if self.git_url.is_some() && !self.original_prompt() {
            return;
        }
        if self.original_prompt() {
            if let Some(path) = self.services.picker.take() {
                if self.settings.is_none() && self.wait.is_none() && self.review.is_none() {
                    self.pick_original(path);
                }
            }
        } else {
            match self.services.picker.take_source() {
                Ok(Some(path)) => self.select(path),
                Ok(None) => {}
                Err(error) => self.error = Some(error),
            }
        }
    }

    pub(super) fn poll_tools(&mut self, manager: &mut crate::Manager) {
        use crate::components::Tool;
        let missing = self
            .review
            .as_ref()
            .filter(|_| self.download)
            .map_or(&[][..], |review| review.missing.as_slice());
        if !missing
            .iter()
            .filter_map(|row| Tool::for_row(row))
            .any(|tool| tool.supports_host(manager.host()))
        {
            self.tool_choice = None;
            self.tool_error = None;
            return;
        }
        manager.discover();
        if let Some(consent) = self.tool_choice.take() {
            self.tool_error = match consent.native_tool() {
                Some(tool) => match manager.download_tool(missing, &consent) {
                    Ok(()) => None,
                    Err(error) => Some((tool, error)),
                },
                None => None,
            };
        }
    }

    #[cfg(target_os = "linux")]
    pub(super) fn poll_loader(&mut self, ctx: &egui::Context, manager: &mut crate::Manager) {
        if !self.download
            || !self
                .review
                .as_ref()
                .is_some_and(|r| r.missing.iter().any(|n| n == "AppImage runtime"))
        {
            self.loader = None;
            return;
        }
        if self.loader.as_ref().is_some_and(|result| match result {
            Err(_) => true,
            Ok(check) => check.resources().is_some(),
        }) {
            return;
        }
        let mut poll = || -> Result<bool, String> {
            let settings = self
                .settings
                .as_ref()
                .and_then(|v| v.as_ref().ok())
                .ok_or("Check settings again.")?;
            let call = resources_view::Resources::request(
                &self.selection.as_ref().ok_or("Choose a source.")?.0,
                settings,
            )?;
            let project = std::path::absolute(call.cwd.as_ref().ok_or("Choose a project folder.")?)
                .map_err(|e| e.to_string())?;
            // Resolve independently of the selected CLI's answer.
            let doc = match std::fs::read(project.join("relift.toml")) {
                Ok(bytes) => toml::from_slice(&bytes).map_err(|e| e.to_string())?,
                Err(e) if e.kind() == std::io::ErrorKind::NotFound => toml::Table::new(),
                Err(e) => return Err(e.to_string()),
            };
            let cache = crate::nds_input::cache_root(&project, &doc, None, |k| {
                std::env::var_os(k).map(PathBuf::from)
            })
            .ok_or("Choose a cache directory.")?;
            let backend = crate::Backend::new(vec![], self.relift.clone());
            let check = self
                .loader
                .get_or_insert_with(|| crate::AppImageCheck::start(&backend, &call, &cache))
                .as_mut()
                .map_err(|e| e.clone())?;
            check.poll(&backend, &call, &cache, manager)?;
            Ok(check.resources().is_none())
        };
        match poll() {
            Err(e) => self.loader = Some(Err(e)),
            Ok(true) => ctx.request_repaint_after(std::time::Duration::from_millis(80)),
            Ok(false) => (),
        }
    }

    fn reset_source(&mut self) {
        self.services.picker.cancel();
        *self = Self {
            services: self.services.clone(),
            defaults: self.defaults.clone(),
            relift: self.relift.take(),
            cli_generation: self.cli_generation,
            library: self.library.take(),
            ..Self::default()
        };
    }

    /// Web builds fetch tools during Build, so only desktop previews Download before Review.
    fn download_step(&self, profile: &crate::platform::profile::Profile) -> bool {
        self.review.as_ref().map_or_else(
            || {
                !profile.plain_review
                    && self
                        .resources
                        .as_ref()
                        .and_then(|probe| probe.as_ref().ok())
                        .is_none_or(resources_view::Resources::needs_download)
            },
            |review| !review.missing.is_empty(),
        )
    }

    fn original_prompt(&self) -> bool {
        self.original
            .as_ref()
            .is_some_and(original::Original::prompt)
    }

    fn picking_original(&self) -> bool {
        self.original.as_ref().is_some_and(|o| o.picking)
    }

    fn select(&mut self, path: PathBuf) {
        self.select_source(path, false);
    }

    fn select_source(&mut self, path: PathBuf, rebuild: bool) {
        self.services.picker.cancel();
        self.original = None;
        self.pending_library = None;
        self.library_step = None;
        self.pending_review = false;
        self.pending_mods = false;
        self.bundled = false;
        self.checked = false;
        self.artwork.take();
        self.selection = None;
        self.manual = None;
        self.error = None;
        let files = self.services.files.clone();
        if let Some(kind) = self.picker {
            if matches!(kind, Kind::File) && files.is_dir(&path) {
                self.error = Some("This is a folder. Choose a file instead.".into());
                return;
            }
            if matches!(kind, Kind::Folder) && !files.is_dir(&path) && files.len(&path).is_ok() {
                self.error = Some("This is a file. Choose a folder instead.".into());
                return;
            }
        }
        #[cfg(not(target_arch = "wasm32"))]
        let path = if !files.is_dir(&path)
            && path
                .extension()
                .is_some_and(|ext| ext.eq_ignore_ascii_case("zip"))
        {
            let root = self
                .library
                .clone()
                .or_else(settings_view::default_library_root);
            match archive::open(&path, root.as_deref()) {
                Ok(project) => project,
                Err(e) => {
                    self.error = Some(format!("Cannot read source: {e}"));
                    return;
                }
            }
        } else {
            path
        };
        match crate::inspect_in(files.as_ref(), &path) {
            Ok(info) => {
                if self.selection.is_none()
                    && self.interface.is_empty()
                    && !info.is_project
                    && info.detected == Some("library")
                {
                    if let Some(abi) = [
                        path.with_file_name("api.toml"),
                        path.with_file_name("abi.toml"),
                    ]
                    .into_iter()
                    .find(|p| files.safe_input(p) && p.is_file())
                    {
                        self.interface = abi.display().to_string();
                    }
                }
                self.as_library = info.detected == Some("library");
                let path = if info.is_project {
                    crate::inspect::project_dir(files.as_ref(), &path).to_owned()
                } else {
                    path
                };
                if info.is_project {
                    self.bundled = info.detected.is_some_and(|guest| {
                        crate::mods::bundled_only(guest)
                            || self.services.builder.is_some()
                                && crate::platform::StagedCli::supports_bundled(guest)
                    }) && mods_view::has_bundled(files.as_ref(), &path);
                    self.original = match info.detected.filter(|_| rebuild) {
                        Some(guest) => {
                            original::Original::check_rebuild(&self.services, &path, guest)
                        }
                        None => original::Original::check(&self.services, &path),
                    };
                }
                self.selection = Some((path, info));
                self.picker = None;
            }
            Err(e) => self.error = Some(format!("Cannot read source: {e}")),
        }
    }

    fn wizard_steps(&self, library: bool, missing: bool) -> (Vec<&'static str>, bool) {
        let mut names = STEPS.to_vec();
        if missing && ((!self.bundled && !self.original_prompt()) || self.resources.is_some()) {
            names.insert(4, "Download");
        }
        let mods = self.bundled
            || library
            || mods_step(
                &crate::platform::profile::CURRENT,
                self.selection
                    .as_ref()
                    .and_then(|(_, info)| info.selected(self.manual)),
            );
        if mods {
            names.insert(2, "Mods");
        }
        (names, mods)
    }

    pub(super) fn show(
        &mut self,
        ui: &mut Ui,
        body: Rect,
        queue: &mut dyn QueueSink,
        components: &crate::manager::Manager,
    ) {
        self.cli_generation = components.cli_generation(self.relift.as_deref());
        self.poll_picker();
        self.poll_cli();
        let dropped = ui.input(|i| {
            i.raw
                .dropped_files
                .iter()
                .map(|d| d.path().to_owned())
                .collect::<Vec<_>>()
        });
        if self.standalone {
            self.project_editor(ui, body, &dropped, components);
            return;
        }
        if let Some(original) = &mut self.original {
            let prompted = original.prompt();
            original.poll(ui.ctx());
            if self.pending_mods && original.ready() {
                self.pending_mods = false;
                if let (Some((project, _)), Some(cli)) =
                    (self.selection.clone(), self.relift.clone())
                {
                    if let Err(error) = self.open_existing(
                        &cli,
                        &project,
                        &QueueEvent::Mods(String::new()),
                        components,
                        None,
                    ) {
                        self.standalone = true;
                        self.mods = Some(Err(error));
                    }
                    self.retitle();
                    self.project_editor(ui, body, &dropped, components);
                    return;
                }
            } else if self.pending_mods && original.checking() {
                ui.scope_builder(egui::UiBuilder::new().max_rect(body.shrink(24.)), |ui| {
                    ui.label("Checking the original…");
                });
                return;
            } else if self.pending_library.is_some() && original.ready() {
                self.finish_library();
            } else if self.pending_review && original.ready() {
                self.pending_review = false;
                if let (None, Some((path, info)), Some(cli)) =
                    (&self.settings, &self.selection, &self.relift)
                {
                    self.checked = true;
                    self.settings = Some(Self::existing_settings(cli, path, info));
                }
                self.review_project(components);
            } else if (!prompted || self.pending_review) && original.prompt() {
                self.pending_review = false;
                self.settings = None;
            }
        }
        if let Some(original) = self.original.as_mut().filter(|o| o.prompt()) {
            if !dropped.is_empty()
                && self.settings.is_none()
                && self.wait.is_none()
                && self.review.is_none()
            {
                match dropped.as_slice() {
                    [path] => self.pick_original(path.clone()),
                    _ => self.error = Some("Drop one project input.".into()),
                }
            } else if original.take_settings_request() {
                self.checked = true;
                self.begin_settings();
            }
        } else if !dropped.is_empty()
            && self.build.is_none()
            && self.library_step != Some(LibraryStep::Mods)
            && (self.mods.is_none() || self.resources.is_some())
        {
            // The first drop answers Build settings' Source prompt. A later
            // drop over an existing selection starts a new import.
            let target = self.replacement.take().filter(|_| self.selection.is_none());
            self.reset_source();
            self.replacement = target;
            match dropped.as_slice() {
                [path] => self.select(path.clone()),
                _ => self.error = Some("Drop one file or folder from this device.".into()),
            }
        }
        let phone = body.width() <= 730.;
        let web_phone = phone && self.services.builder.is_some();
        let p = ui.painter().clone();
        let job = self.build.as_mut().and_then(|b| b.snapshot(queue));
        let chosen = self.build.as_mut().and_then(|b| b.web_action.take());
        if let Some(action) = chosen {
            let output = job.as_ref().and_then(|j| j.progress.executable.clone());
            self.web_action(action, output.as_deref());
        }
        let library = self
            .review
            .as_ref()
            .is_some_and(|r| r.request.library.is_some());
        let missing = self.download_step(&crate::platform::profile::CURRENT);
        let (names, mods) = self.wizard_steps(library, missing);
        if let Some(storage) = &mut self.storage {
            let margin = ((body.width() - 760.) / 2.).max(if phone { 16. } else { 24. });
            let rail = if web_phone {
                web_phone_rail_height(names.len())
            } else if phone {
                PHONE_STEP_RAIL_HEIGHT
            } else {
                0.
            };
            if phone {
                steps(
                    ui,
                    Rect::from_min_size(body.min, vec2(body.width(), rail)),
                    true,
                    web_phone,
                    None,
                    &names,
                );
            }
            let column = Rect::from_min_max(
                pos2(
                    body.left() + margin,
                    body.top() + rail + if phone { 22. } else { 40. },
                ),
                pos2(body.right() - margin, body.bottom() - 80.),
            );
            ui.scope_builder(egui::UiBuilder::new().max_rect(column), |ui| {
                egui::ScrollArea::vertical()
                    .id_salt("browser-storage")
                    .show(ui, |ui| storage.show(ui, phone));
            });
            let leave = storage.footer(ui, body);
            if leave {
                self.close_storage();
            }
            return;
        }
        let (picker, files, display) = (
            self.services.picker.clone(),
            self.services.files.clone(),
            self.services.display.clone(),
        );
        if let Some(run) = &mut self.run {
            let stopped = run.show_in(
                ui,
                body,
                phone,
                picker.as_ref(),
                files.as_ref(),
                display.as_ref(),
            );
            if stopped {
                display.playing(false);
                self.run = None;
                if self.build.is_none() {
                    self.closed = true;
                }
            }
            return;
        }
        if let (Some(job), Some(review), Some(build)) = (&job, &self.review, &mut self.build) {
            if *job.state() == crate::JobState::Done && review.request.library.is_some() {
                let margin = ((body.width() - 760.) / 2.).max(15.);
                let panel = body.shrink2(vec2(margin, 15.));
                ui.scope_builder(egui::UiBuilder::new().max_rect(panel), |ui| {
                    egui::ScrollArea::vertical()
                        .id_salt("library-result")
                        .show(ui, |ui| {
                            ui.spacing_mut().item_spacing.y = 9.;
                            build::show(ui, phone, job, review, build);
                        });
                });
                if let Some(action) = build.library_action.take() {
                    self.library_step =
                        (action == build::LibraryAction::Mods).then_some(LibraryStep::Mods);
                    let review = self.review.as_mut().unwrap();
                    review.acknowledge_library_build();
                    review.mark_library_rebuild();
                    self.build = None;
                }
                return;
            }
        }

        let initial_review = self
            .review
            .as_ref()
            .is_some_and(review::Review::initial_native_review);
        let library_step = self.library_step.filter(|_| library);
        let step = if job
            .as_ref()
            .is_some_and(|j| *j.state() == crate::JobState::Done)
        {
            names.len() - usize::from(mods) - 1
        } else if job.is_some() {
            names.len() - usize::from(mods) - 2
        } else if self.download {
            4
        } else if let Some(step) = library_step {
            match step {
                LibraryStep::Settings | LibraryStep::Mods => 1,
                LibraryStep::Resources => 2,
            }
        } else if self.review.is_some() {
            3
        } else if self.resources.is_some() {
            2
        } else {
            usize::from(self.settings.is_some())
        };
        let editing = self.mods.is_some()
            && self.resources.is_none()
            && self
                .settings
                .as_ref()
                .is_some_and(|s| s.as_ref().is_ok_and(|s| s.targets_ready()));
        let displayed = if editing || library_step == Some(LibraryStep::Mods) {
            2
        } else {
            step + usize::from(mods && step >= 2)
        };
        let head = body.top() + 55.;
        let memory_limit = crate::platform::profile::CURRENT.pausable_build
            && job.as_ref().is_some_and(build::memory_failure);
        let margin = if phone { 14. } else { 24. };
        let options = self.ds_options();
        let footer_height = if memory_limit { 72. } else { 74. };
        let selected_file = step == 0 && phone && self.selection.is_some() && self.file_source();
        let pinned_footer =
            ((self.services.builder.is_some() || selected_file) && !options).then(|| {
                Rect::from_min_max(pos2(body.left(), body.bottom() - footer_height), body.max)
            });
        let mut mid = Rect::from_min_max(pos2(body.left(), head + 1.), body.max);
        if let Some(footer) = pinned_footer {
            mid.max.y = footer.top().max(mid.top());
        }
        let shortcut = Rect::from_center_size(
            pos2(
                body.left() + if memory_limit { margin + 44. } else { 60. },
                head - 27.,
            ),
            vec2(if memory_limit { 96. } else { 108. }, 44.),
        );
        p.text(
            pos2(
                body.left() + if memory_limit { margin } else { 16. },
                shortcut.center().y,
            ),
            Align2::LEFT_CENTER,
            "Components",
            egui::FontId::proportional(14.),
            tone_accent(),
        );
        self.components_requested |= button(ui, shortcut, "Components", Role::Header);
        let show_close = job.as_ref().is_some_and(|job| {
            matches!(
                job.state(),
                crate::JobState::Active | crate::JobState::Waiting
            )
        });
        if show_close {
            let center = pos2(body.right() - 27., head - 27.);
            let close = Rect::from_center_size(center, vec2(44., 44.));
            for dy in [-6., 6.] {
                let d = vec2(6., dy);
                p.line_segment([center - d, center + d], Stroke::new(1.6, tone_accent()));
            }
            if button(ui, close, "Close builder", Role::Header) {
                self.build.as_mut().expect("the active build").confirm = true;
            }
        }
        p.text(
            pos2(
                body.right() - if show_close { 56. } else { 16. },
                head - 27.,
            ),
            Align2::RIGHT_CENTER,
            if memory_limit {
                "Memory limit".into()
            } else {
                format!("Step {} of {}", displayed + 1, names.len())
            },
            egui::FontId::proportional(13.),
            tone_mut(),
        );
        p.hline(body.x_range(), head, Stroke::new(1., tone_soft()));
        let mut manage = None;
        let footer_picker = if self.services.builder.is_some() && step == 0 && self.wait.is_none() {
            self.original
                .as_ref()
                .filter(|o| o.prompt() && !o.ready())
                .and_then(original::Original::pick_label)
        } else {
            None
        };
        let mut draw_footer = |view: &mut Self, ui: &mut Ui, footer| {
            view.wizard_footer(
                ui,
                footer,
                WizardFooter {
                    step,
                    displayed,
                    library_step,
                    library,
                    editing,
                    initial_review,
                    missing,
                    mods,
                    memory_limit,
                    phone,
                    margin,
                    footer_picker,
                },
                job.as_ref(),
                queue,
                components,
            );
        };
        crate::platform::test_run_target("wizard-card", body);
        let mut scroll = ui.new_child(egui::UiBuilder::new().max_rect(mid));
        egui::ScrollArea::vertical()
            .auto_shrink([false, false])
            .id_salt(("source-step", displayed))
            .show(&mut scroll, |ui| {
                let origin = ui.cursor().min;
                let width = ui.available_width();
                let sidebar_height = 448_f32.max(40. + names.len() as f32 * 54.);
                let content = ui.scope(|ui| {
                    if memory_limit {
                        let inset = if phone {
                            margin
                        } else {
                            ((width - 676.) / 2.).max(margin)
                        };
                        let area = Rect::from_min_size(
                            origin + vec2(inset, if phone { 22. } else { 36. }),
                            vec2((width - 2. * inset).max(1.), 0.),
                        );
                        ui.scope_builder(egui::UiBuilder::new().max_rect(area), |ui| {
                            if let (Some(job), Some(review), Some(build)) =
                                (&job, &self.review, &mut self.build)
                            {
                                ui.spacing_mut().item_spacing.y = 8.;
                                build::show(ui, phone, job, review, build);
                            }
                        });
                        return;
                    }
                    let nav_size = if phone {
                        vec2(
                            width,
                            if web_phone {
                                web_phone_rail_height(names.len())
                            } else {
                                PHONE_STEP_RAIL_HEIGHT
                            },
                        )
                    } else {
                        vec2(217., sidebar_height)
                    };
                    steps(
                        ui,
                        Rect::from_min_size(origin, nav_size),
                        phone,
                        web_phone,
                        Some(displayed),
                        &names,
                    );
                    let inset = match (step == 0, phone) {
                        (true, true) => 15.,
                        (true, false) => 65.,
                        (false, true) => 16.,
                        (false, false) => (width * 0.05).clamp(24., 64.),
                    };
                    let offset = if phone {
                        vec2(inset, nav_size.y + if web_phone { 14. } else { 20. })
                    } else {
                        vec2(nav_size.x + inset, if step == 3 && !library && !initial_review { 22. } else { 40. })
                    };
                    let area = Rect::from_min_size(
                        origin + offset,
                        vec2((width - offset.x - inset).max(1.), 0.),
                    );
                    let pane = ui.clip_rect();
                    let detail = ui.scope_builder(egui::UiBuilder::new().max_rect(area), |ui| {
                        ui.spacing_mut().item_spacing.y = 8.;
                        if self.wait.is_some() {
                            build::preparing(ui);
                            return;
                        }
                        if let Some(review) = &mut self.review {
                            if let Some(step) = library_step {
                                match step {
                                    LibraryStep::Settings => review.show_library_settings(ui, phone),
                                    LibraryStep::Mods => review.show_library_mods(ui, phone, self.relift.as_deref(), &dropped),
                                    LibraryStep::Resources => {
                                        match (&mut self.resources, &mut self.settings) {
                                            (Some(resources), Some(Ok(settings))) => resources_view::show(ui, phone, resources, settings),
                                            (Some(Err(error)), _) => { ui.colored_label(tone_error(), error.as_str()); }
                                            _ => {}
                                        }
                                    }
                                }
                                return;
                            }
                            if let Some(job) = &job {
                                build::show(
                                    ui,
                                    phone,
                                    job,
                                    review,
                                    self.build.as_mut().expect("submitted job"),
                                );
                                return;
                            }
                            if self.download {
                                self.tool_choice = build::download(
                                    ui, phone, review, components, self.tool_error.as_ref(),
                                    #[cfg(target_os="linux")] self.loader.as_mut(),
                                );
                                return;
                            }
                            if let Some(edit) = review.show(ui, phone) {
                                if library {
                                    match edit {
                                        0 => self.back_library(LibraryStep::Settings),
                                        1 => self.library_step = Some(LibraryStep::Settings),
                                        2 => self.library_step = Some(LibraryStep::Mods),
                                        _ => self.begin_library_resources(),
                                    }
                                    return;
                                }
                                self.review = None;
                                if edit == 3 || edit < 2 {
                                    self.resources = None;
                                }
                                if edit < 2 {
                                    self.mods = None;
                                }
                                if edit == 0 {
                                    self.settings = None;
                                }
                            }
                            return;
                        }
                        if let Some(settings) = &mut self.settings {
                            if let (Some(resources), Ok(view)) =
                                (&mut self.resources, &mut *settings)
                            {
                                resources_view::show(ui, phone, resources, view);
                            } else if let Some(view) = self.mods.as_mut().filter(|_| editing) {
                                match view {
                                    Ok(view) => view.show(ui, phone, &dropped),
                                    Err(error) => {
                                        ui.colored_label(tone_error(), &*error);
                                    }
                                }
                            } else {
                                super::settings_view::show(ui, phone, settings);
                                if let Ok(view) = settings {
                                    if std::mem::take(&mut view.manage) {
                                        manage = view.project.clone();
                                    }
                                }
                            }
                            ui.add_space(18.);
                            return;
                        }
                        let git_entry = self.git_url.is_some() && self.selection.is_none();
                        let (title, subtitle) = if self.git_pick.is_some() {
                            ("Opening Git project", "Checking the repository for relift.toml and supporting files…")
                        } else if git_entry {
                            ("Open a Git project", "Choose a repository containing relift.toml and its supporting files.")
                        } else if self.git_url.is_some() {
                            ("Project source", "Check the project and its original before continuing.")
                        } else if self.original_prompt() {
                            ("Choose a source", "Start with a ROM, an executable or an extracted folder.")
                        } else {
                            ("Choose a source", "Start with a ROM, an executable, a library, an extracted folder or a relift project.")
                        };
                        let heading_size = if phone { 23. } else { 28. };
                        let mut heading = egui::text::LayoutJob::default();
                        heading.append(
                            title,
                            0.,
                            egui::TextFormat {
                                font_id: egui::FontId::new(
                                    heading_size,
                                    egui::FontFamily::Name("builder-title".into()),
                                ),
                                extra_letter_spacing: -heading_size * 0.036,
                                line_height: Some(heading_size * 1.2),
                                color: tone_ink(),
                                ..Default::default()
                            },
                        );
                        ui.label(heading);
                        ui.label(RichText::new(subtitle).color(tone_mut()));
                        ui.add_space(if !phone && !git_entry && self.selection.is_none() && self.picker.is_none() {28.} else {16.});
                        if git_entry {
                            self.git_entry(ui);
                            return;
                        }
                        if let Some(url) = &self.git_url {
                            ui.label(RichText::new(url).size(13.).color(tone_mut()));
                        }
                        if let Some(error) = &self.error {
                            ui.label(RichText::new(error).color(tone_error()));
                        }
                        if self.original_prompt() {
                            self.original_details(ui, phone, web_phone, footer_picker.is_some());
                        } else if self.selection.is_some() {
                            self.details(ui, phone);
                        } else if let Some(kind) = self.picker {
                            self.path_entry(ui, kind);
                        } else {
                            self.drop_zone(ui, phone);
                        }
                        ui.add_space(if selected_file { 4. } else { 18. });
                    });
                    crate::platform::test_run_target("wizard-pane", pane);
                    crate::platform::test_run_target("wizard-content", detail.response.rect);
                });
                if options {
                    return;
                }
                let mut footer_top = content.response.rect.bottom() + 8.;
                if !phone && !memory_limit {
                    let sidebar_bottom = origin.y + sidebar_height;
                    footer_top = footer_top.max(sidebar_bottom);
                    let rail_bottom = pinned_footer.map_or(footer_top, |footer| footer_top.max(footer.top()));
                    if rail_bottom > sidebar_bottom {
                        step_background(
                            ui.painter(),
                            Rect::from_min_max(
                                pos2(origin.x, sidebar_bottom),
                                pos2(origin.x + 217., rail_bottom),
                            ),
                            false,
                        );
                    }
                }
                if pinned_footer.is_none() {
                    let footer =
                        Rect::from_min_size(pos2(origin.x, footer_top), vec2(width, footer_height));
                    ui.advance_cursor_after_rect(footer);
                    draw_footer(self, ui, footer);
                }
            });
        if let Some(footer) = pinned_footer {
            let mut footer_ui = ui.new_child(egui::UiBuilder::new().max_rect(footer));
            draw_footer(self, &mut footer_ui, footer);
        }
        if manage.is_some() && !options {
            self.manage_storage(manage);
        }
    }

    fn wizard_footer(
        &mut self,
        ui: &mut Ui,
        body: Rect,
        state: WizardFooter,
        job: Option<&crate::Job>,
        queue: &mut dyn QueueSink,
        components: &crate::manager::Manager,
    ) {
        let WizardFooter {
            step,
            displayed,
            library_step,
            library,
            editing,
            initial_review,
            missing,
            mods,
            memory_limit,
            phone,
            margin,
            footer_picker,
        } = state;
        let p = ui.painter().clone();
        crate::platform::test_run_target("wizard-footer", body);
        crate::platform::test_run_target("wizard-footer-clip", ui.clip_rect());
        p.hline(body.x_range(), body.top(), Stroke::new(1., tone_line()));
        let y = body.center().y;
        let footer_picker = footer_picker.filter(|_| self.original_prompt());
        if let (Some(build), Some(job)) = (&mut self.build, job) {
            let recovery_back = memory_limit
                && ui.is_enabled()
                && !egui::Popup::is_any_open(ui.ctx())
                && ui.input(|i| i.key_pressed(Key::Escape));
            if build.footer(ui, body, y, job, queue) || recovery_back {
                if *job.state() == crate::JobState::Done {
                    self.closed = true;
                } else {
                    self.build = None;
                    if memory_limit && self.resources.is_some() {
                        self.review = None;
                    }
                }
            }
            return;
        }
        let w = if phone { 60. } else { 100. };
        let x = body.left() + if phone { 15. } else { 25. };
        let back = Rect::from_center_size(pos2(x + w / 2., y), vec2(w, 44.));
        let reset = Rect::from_center_size(pos2(back.right() + 54., y), vec2(96., 44.));
        crate::platform::test_run_target("wizard-back", back);
        let source_back = self.git_url.is_some()
            || self.picking_original()
            || self.picker.is_some()
            || footer_picker.is_some();
        let back_enabled = source_back || self.settings.is_some() || self.review.is_some();
        let opacity = if back_enabled { 1. } else { 0.46 };
        p.rect_stroke(
            back,
            8,
            Stroke::new(1., tone_line().gamma_multiply(opacity)),
            egui::StrokeKind::Inside,
        );
        p.text(
            back.center(),
            Align2::CENTER_CENTER,
            "Back",
            super::control(15.),
            tone_ink().gamma_multiply(opacity),
        );
        let escape = !url_keyboard::active(ui.ctx())
            && ui.is_enabled()
            && !egui::Popup::is_any_open(ui.ctx())
            && ui.input(|i| i.key_pressed(Key::Escape));
        if (self.settings.is_some() || self.review.is_some())
            && (button(ui, back, "Back", Role::Footer(displayed)) || escape)
        {
            if let Some(step) = library_step {
                self.back_library(step);
                return;
            }
            if library {
                self.begin_library_resources();
                return;
            }
            if editing
                && self
                    .mods
                    .as_mut()
                    .is_some_and(|m| m.as_mut().is_ok_and(|v| v.back()))
            {
                return;
            }
            if !std::mem::take(&mut self.download)
                && self.review.take().is_none()
                && self.resources.take().is_none()
                && self.mods.take().is_none()
            {
                self.deferred_settings = None;
                self.settings = None;
            }
        } else if source_back && (button(ui, back, "Back", Role::Footer(displayed)) || escape) {
            if let Some(original) = &mut self.original {
                if original.picking {
                    self.services.picker.cancel();
                    original.picking = false;
                } else {
                    self.back_source();
                }
            } else {
                self.back_source();
            }
            return;
        }
        if let Some(label) = footer_picker {
            let width = if label == "Choose file…" {
                116.
            } else {
                156.
            };
            let next = Rect::from_center_size(
                pos2(body.right() - width / 2. - margin, y),
                vec2(width, 44.),
            );
            crate::platform::test_run_target("wizard-primary", next);
            let role = Role::Footer(displayed);
            if self
                .original
                .as_mut()
                .is_some_and(original::Original::take_picker_focus)
            {
                let id = ui.make_persistent_id((role, label));
                ui.memory_mut(|m| m.request_focus(id));
            }
            p.rect_filled(next, 8, tone_accent());
            p.text(
                next.center(),
                Align2::CENTER_CENTER,
                label,
                super::control(15.),
                tone_paper(),
            );
            crate::platform::test_run_target(label, next);
            if button(ui, next, label, role) {
                self.start_original_picker(ui.ctx());
            }
            return;
        }
        let show_reset = !(phone
            && (crate::platform::profile::CURRENT.pausable_build
                || (step == 0 && self.file_source())));
        if show_reset {
            crate::platform::test_run_target("wizard-reset", reset);
            p.text(
                reset.center(),
                Align2::CENTER_CENTER,
                "Start over",
                super::control(15.),
                tone_accent(),
            );
        }
        if show_reset && button(ui, reset, "Start over", Role::Footer(displayed)) {
            self.reset_source();
        }
        let ready_review = step == 3 && !missing;
        let label = if self.download {
            "Check again"
        } else if ready_review {
            if initial_review && queue.pending() == 0 {
                "Start build"
            } else {
                crate::platform::profile::CURRENT.build_label
            }
        } else {
            "Continue"
        };
        let width = if step >= 3 {
            132.
        } else if phone {
            92.
        } else {
            100.
        };
        let next = Rect::from_center_size(
            pos2(body.right() - width / 2. - if phone { 14. } else { 24. }, y),
            vec2(width, 44.),
        );
        crate::platform::test_run_target("wizard-primary", next);
        let ready = if let Some(step) = library_step {
            self.wait.is_none()
                && match step {
                    LibraryStep::Settings => true,
                    LibraryStep::Mods => self.review.as_ref().is_some_and(|r| r.error.is_none()),
                    LibraryStep::Resources => self
                        .resources
                        .as_ref()
                        .is_some_and(|r| r.is_ok() || self.relift.is_some()),
                }
        } else {
            self.wait.is_none()
                && self.original.as_ref().is_none_or(original::Original::ready)
                && self
                    .mods
                    .as_ref()
                    .is_none_or(|v| v.as_ref().is_ok_and(|v| v.model.conflict.is_none()))
                && (self.download || self.review.as_ref().is_none_or(|r| r.error.is_none()))
                && self.resources.as_ref().is_none_or(Result::is_ok)
                && match &self.settings {
                    Some(s) => s.as_ref().is_ok_and(|s| s.targets_ready()),
                    None => self.selection.as_ref().is_some_and(|(_, info)| {
                        info.selected(self.manual).is_some()
                            && self.as_library == (info.detected == Some("library"))
                    }),
                }
        };
        if ready && (step != 3 || ready_review) {
            crate::platform::test_run_target(STEPS[step], next);
        }
        if ready
            && step == 0
            && self
                .original
                .as_mut()
                .is_some_and(original::Original::focus_continue)
        {
            let id = ui.make_persistent_id((Role::Footer(displayed), label));
            ui.memory_mut(|m| m.request_focus(id));
        }
        if ready && button(ui, next, label, Role::Footer(displayed)) {
            if let Some(step) = library_step {
                if step == LibraryStep::Resources
                    && self.resources.as_ref().is_some_and(Result::is_err)
                {
                    self.begin_library_resources();
                } else {
                    self.advance_library(step);
                }
                return;
            }
            if let Some(review) = self.review.as_mut().filter(|r| r.request.library.is_some()) {
                match build::Build::submit(queue, &review.request, self.replacement.as_deref()) {
                    Ok(build) => self.build = Some(build),
                    Err(error) => review.error = Some(error),
                }
            } else if let (Some(Ok(settings)), Some((path, _)), Some(cli)) =
                (&self.settings, &self.selection, &self.relift)
            {
                if self.download {
                    #[cfg(target_os = "linux")]
                    {
                        if self
                            .loader
                            .as_ref()
                            .and_then(|v| v.as_ref().ok())
                            .is_some_and(|c| c.resources().is_none())
                        {
                            return;
                        }
                        self.loader = None;
                    }
                    if let Some(Ok(resources)) = &mut self.resources {
                        match resources.refresh(cli, path, settings) {
                            Ok(()) => {
                                let (_, info) = self.selection.as_ref().expect("selected");
                                self.review = Some(
                                    review::Review::new(
                                        path,
                                        info,
                                        self.manual,
                                        settings,
                                        resources,
                                        components,
                                    )
                                    .with_selection(self.original.as_ref())
                                    .with_mods(self.mods.as_ref().and_then(|m| m.as_ref().ok()))
                                    .with_initial_details(
                                        settings,
                                        resources,
                                        self.services.files.as_ref(),
                                    )
                                    .with_rebuild(self.rebuilding.then_some(&self.reasons)),
                                );
                                self.download = !self.review.as_ref().unwrap().missing.is_empty();
                            }
                            Err(e) => self.review.as_mut().unwrap().error = Some(e),
                        }
                    }
                } else if let Some(review) = &mut self.review {
                    if missing {
                        self.download = true;
                    } else {
                        match build::Build::submit(
                            queue,
                            &review.request,
                            self.replacement.as_deref(),
                        ) {
                            Ok(build) => self.build = Some(build),
                            Err(error) => review.error = Some(error),
                        }
                    }
                } else if let Some(Ok(resources)) = &self.resources {
                    let (_, info) = self.selection.as_ref().expect("selected");
                    self.review = Some(
                        review::Review::new(
                            path,
                            info,
                            self.manual,
                            settings,
                            resources,
                            components,
                        )
                        .with_selection(self.original.as_ref())
                        .with_mods(self.mods.as_ref().and_then(|m| m.as_ref().ok()))
                        .with_initial_details(settings, resources, self.services.files.as_ref())
                        .with_rebuild(self.rebuilding.then_some(&self.reasons)),
                    );
                } else if mods && self.mods.is_none() {
                    let (_, info) = self.selection.as_ref().unwrap();
                    if self.bundled {
                        let project = settings.project.clone().expect("existing bundled project");
                        let title = info.title().unwrap_or_else(|| review::short_path(path));
                        let pending = (self.services.cli)(cli).start(crate::platform::CliCall {
                            args: vec!["mods".into(), "list".into(), "--json".into()],
                            cwd: Some(project.clone()),
                        });
                        self.wait = Some(Waiting {
                            pending,
                            then: Then::Bundled { project, title },
                        });
                    } else {
                        self.mods = Some(mods_view::ModsView::open(
                            cli,
                            settings.project.as_deref().unwrap(),
                            info.selected(self.manual).unwrap(),
                            path,
                            info,
                        ));
                    }
                } else {
                    self.begin_resources();
                }
            } else if self.original.is_some() {
                // The project, not its replacement image, is the settings/build root.
                self.checked = true;
                if let Some((path, info)) = &self.selection {
                    if info.detected == Some("library") {
                        let path = path.clone();
                        self.open_library(&path);
                        return;
                    }
                }
                self.begin_settings();
            } else if let Some((path, previous)) = self.selection.take() {
                let manual = self.manual;
                self.select(path);
                if self.original.is_some() {
                    return;
                }
                if let Some((_, current)) = &self.selection {
                    if previous.detected == current.detected
                        && previous.evidence == current.evidence
                        && previous.is_project == current.is_project
                    {
                        self.manual = manual;
                        self.checked = true;
                        let (path, info) = self.selection.as_ref().expect("selected");
                        if info.detected == Some("library") {
                            let p = path.clone();
                            self.open_library(&p);
                            return;
                        }
                        self.begin_settings();
                    } else {
                        self.error = Some("Source changed. Review the new detection.".into());
                    }
                }
            }
        }
        p.rect_filled(
            next,
            8,
            if ready {
                tone_accent()
            } else {
                if DARK.get() {
                    Color32::from_rgb(67, 87, 121)
                } else {
                    Color32::from_rgb(159, 183, 233)
                }
            },
        );
        p.text(
            next.center(),
            Align2::CENTER_CENTER,
            label,
            super::control(15.),
            tone_paper(),
        );
    }

    fn back_source(&mut self) {
        let restore = self.git_pick.is_some() || self.selection.is_some() || self.error.is_some();
        let url = self.git_url.take().filter(|_| restore);
        self.reset_source();
        self.focus_input = url.is_some();
        self.git_url = url;
    }

    fn git_entry(&mut self, ui: &mut Ui) {
        if self.git_pick.is_some() {
            ui.spinner();
            ui.ctx()
                .request_repaint_after(std::time::Duration::from_millis(100));
            if action(ui, "Cancel", false, std::mem::take(&mut self.focus_input)) {
                self.back_source();
            }
            return;
        }
        let url = self.git_url.as_mut().expect("Git entry");
        ui.label(RichText::new("Git URL").font(bold(15.)));
        let id = ui.make_persistent_id("git-url");
        let pad_open = url_keyboard::begin(ui.ctx(), id);
        let mut edit = ui.add(
            egui::TextEdit::singleline(url)
                .id(id)
                // egui 0.35 ignores min_size.y; pad the 18-point line to a 44-point target.
                .margin(egui::Margin::same(13))
                .align(egui::Align2::LEFT_CENTER)
                .desired_width(f32::INFINITY)
                .font(egui::FontId::proportional(16.))
                .hint_text("https://example.org/project.git"),
        );
        crate::platform::test_run_target("Git URL", edit.interact_rect);
        let accepted = url_keyboard::field(&mut edit, url, pad_open);
        if std::mem::take(&mut self.focus_input) {
            edit.request_focus();
        }
        if edit.changed() {
            self.error = None;
        }
        if let Some(error) = &self.error {
            ui.colored_label(tone_error(), error);
        }
        ui.label(
            RichText::new("If the original isn’t included, you’ll be asked to select it.")
                .size(13.)
                .color(tone_mut()),
        );
        ui.add_space(12.);
        let (open, cancel) = ui
            .horizontal_wrapped(|ui| {
                let open = action_response(ui, "Open project", true, false);
                let cancel = action(ui, "Cancel", false, false);
                (open, cancel)
            })
            .inner;
        if accepted {
            navigation::restore(ui.ctx(), open.id);
        } else if cancel {
            self.back_source();
        } else if !pad_open
            && !url_keyboard::active(ui.ctx())
            && (open.clicked() || (edit.lost_focus() && ui.input(|i| i.key_pressed(Key::Enter))))
        {
            let Some(repo) = git_entry::url(url) else {
                self.error =
                    Some("Enter a repository URL, such as https://example.org/project.git.".into());
                edit.request_focus();
                return;
            };
            let repo = repo.to_owned();
            url.clone_from(&repo);
            self.error = None;
            self.focus_input = true;
            let library = self
                .library
                .clone()
                .or_else(settings_view::default_library_root);
            self.git_pick = Some(self.services.picker.pick_git(repo, library));
            ui.ctx().request_repaint();
        }
    }

    fn drop_zone(&mut self, ui: &mut Ui, phone: bool) {
        let frame = egui::Frame::new()
            .inner_margin(if phone { 14 } else { 25 })
            .show(ui, |ui| {
                ui.set_min_width(ui.available_width());
                ui.spacing_mut().item_spacing.y = 4.;
                ui.label(RichText::new("Select a file, folder or Git repository").font(bold(15.)));
                ui.label(
                    RichText::new("Use Choose file for a project ZIP. Your files stay in place.")
                        .size(13.)
                        .color(tone_mut()),
                );
                ui.add_space(if phone { 8. } else { 13. });
                let mut choices = |ui: &mut Ui| {
                    ui.spacing_mut().item_spacing = Vec2::splat(if phone { 8. } else { 12. });
                    for (kind, label) in [
                        (Some(Kind::File), "Choose file…"),
                        (Some(Kind::Folder), "Choose folder…"),
                        (None, "Git URL…"),
                    ] {
                        let focus = !self.focused_once && matches!(kind, Some(Kind::File));
                        self.focused_once = true;
                        if source_choice(ui, kind, label, phone, focus) {
                            self.error = None;
                            self.focus_input = true;
                            if let Some(kind) = kind {
                                self.services.picker.start(match kind {
                                    Kind::File => crate::platform::PickKind::File,
                                    Kind::Folder => crate::platform::PickKind::Folder,
                                });
                                self.picker = Some(kind);
                            } else {
                                self.git_url = Some(String::new());
                            }
                        }
                    }
                };
                if phone {
                    choices(ui);
                } else {
                    ui.horizontal_wrapped(choices);
                }
            });
        dashed(ui, frame.response.rect);
        ui.add_space(12.);
        ui.label(RichText::new("A project ZIP or Git repository must include relift.toml and its supporting files. Include the matching original or select it when prompted.").size(13.).color(tone_mut()));
    }

    fn path_entry(&mut self, ui: &mut Ui, kind: Kind) {
        let label = match kind {
            Kind::File => "File path",
            Kind::Folder => "Folder path",
        };
        ui.label(RichText::new(label).font(bold(15.)));
        let edit = ui.add(
            egui::TextEdit::singleline(&mut self.input)
                .id_salt("source-path")
                .min_size(vec2(0., 44.))
                .align(egui::Align2::LEFT_CENTER)
                .desired_width(f32::INFINITY)
                .hint_text("Type a path or drop a file or folder"),
        );
        let edit = edit.nav_field(label, &mut self.input);
        if std::mem::take(&mut self.focus_input) {
            edit.request_focus();
        }
        if edit.changed() {
            self.error = None;
        }
        if action(ui, "Select", true, false)
            || (edit.lost_focus() && ui.input(|i| i.key_pressed(Key::Enter)))
        {
            let path = PathBuf::from(&self.input);
            if self.picking_original() {
                self.pick_original(path);
            } else {
                self.select(path);
            }
        }
    }

    fn details(&mut self, ui: &mut Ui, phone: bool) {
        let Some((path, info)) = &self.selection else {
            return;
        };
        if phone && self.file_source() {
            ui.spacing_mut().item_spacing.y = 4.;
            ui.spacing_mut().interact_size.y = 44.;
        }
        let mut change = false;
        egui::Frame::new()
            .fill(tone_bg())
            .corner_radius(9)
            .inner_margin(16)
            .show(ui, |ui| {
                ui.set_min_width(ui.available_width());
                ui.horizontal(|ui| {
                    if let Some(cover) = self.artwork.get_or_init(|| {
                        info.artwork(self.services.files.as_ref(), path).map(|art| {
                            ui.ctx()
                                .load_texture("source-cover", art, egui::TextureOptions::LINEAR)
                        })
                    }) {
                        ui.add(
                            egui::Image::new(cover)
                                .fit_to_exact_size(if info.detected == Some("nds") {
                                    vec2(58., 58.)
                                } else {
                                    vec2(58., 76.)
                                })
                                .corner_radius(6),
                        );
                    }
                    ui.vertical(|ui| {
                        ui.set_width(
                            (ui.available_width() - if phone { 75. } else { 96. }).max(40.),
                        );
                        let file = path
                            .file_name()
                            .unwrap_or(path.as_os_str())
                            .to_string_lossy();
                        if let Some(title) = info.title() {
                            ui.label(RichText::new(title).font(bold(15.)));
                            ui.label(RichText::new(file).small().color(tone_mut()));
                        } else {
                            ui.label(RichText::new(file).font(bold(15.)));
                        }
                        ui.label(RichText::new(&info.evidence).small().color(tone_mut()));
                    });
                    ui.visuals_mut().hyperlink_color = tone_accent();
                    change = ui.link("Change…").nav().clicked();
                });
            });
        {
            ui.add_space(if phone { 8. } else { 12. });
            let library = info.detected == Some("library");
            source_row(
                ui,
                phone,
                "Build as",
                if library {
                    "Detected: Library"
                } else {
                    "Detected: Program"
                },
                |ui| {
                    let label = if self.as_library {
                        "Library"
                    } else {
                        "Executable"
                    };
                    egui::ComboBox::from_id_salt("source-kind")
                        .width(ui.available_width())
                        .selected_text(label)
                        .show_ui(ui, |ui| {
                            ui.selectable_value(&mut self.as_library, false, "Executable")
                                .option(ui);
                            ui.selectable_value(&mut self.as_library, true, "Library")
                                .option(ui);
                        })
                        .response
                        .nav();
                },
            );
        }
        if self.as_library != (info.detected == Some("library")) {
            ui.colored_label(
                tone_error(),
                if self.as_library {
                    "No library exports found. Choose Executable or change the source."
                } else {
                    "No program entry point. Choose Library or change the source."
                },
            );
            return;
        }
        if !info.is_project && info.detected == Some("library") {
            ui.label(RichText::new("Interface file").font(bold(15.)));
            ui.label(RichText::new("Choose the TOML file that describes the functions this library offers and needs.").color(tone_mut()));
            ui.add(
                egui::TextEdit::singleline(&mut self.interface)
                    .min_size(vec2(0., 44.))
                    .desired_width(f32::INFINITY)
                    .hint_text("Interface file (.toml)"),
            )
            .nav_field("Interface file", &mut self.interface);
        } else if !info.is_project {
            let system = |id| source_system(info, id);
            let detected = info.detected.map_or_else(
                || "Could not identify this source.".to_owned(),
                |id| format!("Detected: {}", system(id)),
            );
            source_row(ui, phone, "Source system", &detected, |ui| {
                let salt = "source-system";
                let id = ui.make_persistent_id(egui::IdSalt::new(salt));
                let opening = !egui::ComboBox::is_open(ui.ctx(), id);
                let entering = navigation::active(ui.ctx()) && ui.memory(|m| m.has_focus(id));
                egui::ComboBox::from_id_salt(salt)
                    .width(ui.available_width())
                    .selected_text(info.selected(self.manual).map_or("Choose a system", system))
                    .show_ui(ui, |ui| {
                        ui.spacing_mut().item_spacing.y = 0.;
                        ui.spacing_mut().interact_size.y = if phone { 44. } else { 40. };
                        ui.selectable_value(&mut self.manual, None, "Automatic")
                            .option(ui);
                        for &guest in SOURCE_GUESTS {
                            let option =
                                ui.selectable_value(&mut self.manual, Some(guest), system(guest));
                            if (opening || entering)
                                && guest == self.manual.unwrap_or("supervision")
                            {
                                option.scroll_to_me_animation(
                                    Some(egui::Align::Center),
                                    egui::style::ScrollAnimation::none(),
                                );
                                if entering {
                                    navigation::restore(ui.ctx(), option.id);
                                }
                            }
                            option.option(ui);
                        }
                    })
                    .response
                    .nav();
            });
        }
        if !info.is_project
            && info.detected.is_some()
            && info.detected == info.selected(self.manual)
        {
            let color = tone_good();
            let row_height = ui.spacing().interact_size.y;
            if phone && self.file_source() {
                ui.spacing_mut().interact_size.y = ui.text_style_height(&egui::TextStyle::Body);
            }
            ui.horizontal(|ui| {
                ui.spacing_mut().item_spacing.x = 4.;
                let (rect, _) = ui.allocate_exact_size(vec2(11., 14.), egui::Sense::hover());
                let c = rect.center();
                ui.painter().add(egui::Shape::line(
                    vec![c + vec2(-4., 0.), c + vec2(-1., 3.), c + vec2(5., -4.)],
                    Stroke::new(1.5, color),
                ));
                ui.colored_label(color, "Compatible input");
            });
            ui.spacing_mut().interact_size.y = row_height;
        }
        egui::CollapsingHeader::new(RichText::new("Source details").color(tone_accent()))
            .icon(|ui, openness, response| {
                let widgets = &mut ui.visuals_mut().widgets;
                for style in [
                    &mut widgets.inactive,
                    &mut widgets.hovered,
                    &mut widgets.active,
                ] {
                    style.fg_stroke.color = tone_accent();
                }
                egui::collapsing_header::paint_default_icon(ui, openness, response);
            })
            .show(ui, |ui| {
                ui.monospace(path.display().to_string());
            })
            .header_response
            .nav();
        if change {
            self.reset_source();
        }
    }
}

fn source_choice(ui: &mut Ui, kind: Option<Kind>, label: &str, phone: bool, focus: bool) -> bool {
    let primary = matches!(kind, Some(Kind::File));
    let color = if primary { tone_paper() } else { tone_ink() };
    let text = ui
        .painter()
        .layout_no_wrap(label.into(), super::control(15.), color);
    let width = if phone {
        ui.available_width()
    } else {
        text.size().x + 55.
    };
    let (r, response) = ui.allocate_exact_size(vec2(width, 44.), egui::Sense::click());
    let response = response.nav();
    response
        .widget_info(|| egui::WidgetInfo::labeled(egui::Role::Button, response.enabled(), label));
    crate::platform::test_run_target(label, response.interact_rect);
    if focus {
        response.request_focus();
    }
    let p = ui.painter();
    if primary {
        p.rect_filled(r, 8, tone_accent());
    } else {
        p.rect_stroke(
            r,
            8,
            Stroke::new(
                1.,
                if response.hovered() {
                    tone_accent()
                } else {
                    tone_line()
                },
            ),
            egui::StrokeKind::Inside,
        );
    }
    if response.has_focus() {
        p.rect_stroke(
            r.expand(2.),
            8,
            Stroke::new(2., tone_accent()),
            egui::StrokeKind::Outside,
        );
    }
    let at = |x, y| r.left_center() + vec2(14. + x * 0.79, (y - 12.) * 0.79);
    let stroke = Stroke::new(1.4, color);
    let line = |points: &[(f32, f32)]| {
        p.add(egui::Shape::line(
            points.iter().map(|&(x, y)| at(x, y)).collect(),
            stroke,
        ));
    };
    match kind {
        Some(Kind::File) => {
            line(&[
                (5., 3.),
                (14., 3.),
                (19., 8.),
                (19., 21.),
                (5., 21.),
                (5., 3.),
            ]);
            line(&[(14., 3.), (14., 9.), (19., 9.)]);
            for y in [13., 17.] {
                line(&[(9., y), (15., y)]);
            }
        }
        Some(Kind::Folder) => {
            line(&[
                (3., 4.),
                (10., 4.),
                (12., 7.),
                (21., 7.),
                (21., 20.),
                (3., 20.),
                (3., 4.),
            ]);
            line(&[(3., 10.), (21., 10.)]);
        }
        None => {
            line(&[(6., 8.), (6., 16.)]);
            line(&[(18., 8.), (17., 11.), (9., 13.), (6., 16.)]);
            for (x, y) in [(6., 5.), (18., 5.), (6., 19.)] {
                p.circle_stroke(at(x, y), 2.4, stroke);
            }
        }
    }
    p.galley(
        r.left_center() + vec2(41., -text.size().y / 2.),
        text,
        color,
    );
    response.clicked()
}

fn dashed(ui: &Ui, r: Rect) {
    let color = if ui.input(|i| !i.raw.hovered_files.is_empty()) {
        tone_accent()
    } else {
        tone_line()
    };
    let mut outline = Vec::new();
    egui::epaint::tessellator::path::rounded_rectangle(
        &mut outline,
        egui::epaint::RoundedRect::new(r, 10.0),
    );
    outline.push(outline[0]);
    ui.painter().extend(egui::Shape::dashed_line(
        &outline,
        Stroke::new(1., color),
        2.,
        3.,
    ));
}

fn source_row(ui: &mut Ui, phone: bool, label: &str, hint: &str, control: impl FnOnce(&mut Ui)) {
    let description = |ui: &mut Ui| {
        ui.label(RichText::new(label).font(bold(15.)));
        ui.label(RichText::new(hint).small().color(tone_mut()));
    };
    ui.add_space(6.);
    if phone {
        description(ui);
        control(ui);
    } else {
        ui.horizontal(|ui| {
            ui.vertical(|ui| {
                ui.set_width((ui.available_width() - 250.).max(90.));
                description(ui);
            });
            control(ui);
        });
    }
    ui.add_space(6.);
    ui.separator();
}

// Both generations use one importer, but share the package-specific label
// between Source and Review instead of showing the importer family there.
fn source_system(info: &SourceInspection, id: &'static str) -> &'static str {
    if id == "switch" && info.evidence.ends_with("Nintendo Switch 2") {
        "Nintendo Switch 2"
    } else {
        guest_name(id)
    }
}

pub(super) use crate::inspect::guest_name;

fn action(ui: &mut Ui, label: &str, primary: bool, focus: bool) -> bool {
    action_response(ui, label, primary, focus).clicked()
}

fn action_response(ui: &mut Ui, label: &str, primary: bool, focus: bool) -> egui::Response {
    let text = RichText::new(label)
        .font(super::control(15.))
        .color(if primary { tone_paper() } else { tone_ink() });
    let mut b = egui::Button::new(text).min_size(vec2(ui.spacing().interact_size.x, 44.));
    if primary {
        b = b.fill(tone_accent()).stroke(Stroke::NONE);
    }
    let response = ui.add(b).nav();
    if matches!(label, "Choose file…" | "Open project" | "Cancel") {
        crate::platform::test_run_target(label, response.interact_rect);
    }
    if focus {
        response.request_focus();
    }
    if response.has_focus() {
        ui.painter().rect_stroke(
            response.rect.expand(2.),
            8,
            Stroke::new(2., tone_accent()),
            egui::StrokeKind::Outside,
        );
    }
    response
}

const PHONE_STEP_RAIL_HEIGHT: f32 = 122.;
const WEB_PHONE_STEP_COLS: usize = 3;
const WEB_PHONE_STEP_INSET: f32 = 6.;
const WEB_PHONE_STEP_GAP: f32 = 2.;
const WEB_PHONE_STEP_HEIGHT: f32 = 44.;

fn web_phone_rail_height(count: usize) -> f32 {
    let rows = count.div_ceil(WEB_PHONE_STEP_COLS) as f32;
    2. * WEB_PHONE_STEP_INSET + rows * WEB_PHONE_STEP_HEIGHT + (rows - 1.) * WEB_PHONE_STEP_GAP
}

fn step_background(p: &egui::Painter, rect: Rect, phone: bool) {
    p.rect_filled(
        rect,
        0,
        if DARK.get() {
            Color32::from_rgb(20, 22, 26)
        } else {
            Color32::from_rgb(247, 248, 250)
        },
    );
    if !phone {
        p.vline(rect.right(), rect.y_range(), Stroke::new(1., tone_soft()));
    }
}

fn steps(ui: &Ui, rect: Rect, phone: bool, web_phone: bool, active: Option<usize>, names: &[&str]) {
    let p = ui.painter();
    step_background(p, rect, phone);
    for (i, name) in names.iter().enumerate() {
        let r = if web_phone {
            let cols = WEB_PHONE_STEP_COLS;
            let inset = WEB_PHONE_STEP_INSET;
            let gap = WEB_PHONE_STEP_GAP;
            let w = (rect.width() - 2. * inset - (cols - 1) as f32 * gap) / cols as f32;
            Rect::from_min_size(
                rect.min
                    + vec2(
                        inset + (i % cols) as f32 * (w + gap),
                        inset + (i / cols) as f32 * (WEB_PHONE_STEP_HEIGHT + gap),
                    ),
                vec2(w, WEB_PHONE_STEP_HEIGHT),
            )
        } else if phone {
            let cols = names.len().div_ceil(2);
            let n = if i < cols { cols } else { names.len() - cols };
            let w = (rect.width() - 12.) / n as f32;
            Rect::from_min_size(
                rect.min + vec2(6. + (i % cols) as f32 * w, 6. + (i / cols) as f32 * 56.),
                vec2(w - 2., 54.),
            )
        } else {
            Rect::from_min_size(rect.min + vec2(15., 30. + i as f32 * 54.), vec2(186., 46.))
        };
        let label_font = super::control(if web_phone {
            12.
        } else if phone {
            11.
        } else {
            14.
        });
        let muted = tone_ink().gamma_multiply(0.46);
        let label_color = if active == Some(i) {
            tone_accent()
        } else if active.is_some_and(|a| i < a) {
            tone_ink()
        } else {
            muted
        };
        let galley = p.layout_no_wrap((*name).into(), label_font, label_color);
        let c = if web_phone {
            r.center() - vec2((galley.size().x + 4.) / 2., 0.)
        } else if phone {
            r.center_top() + vec2(0., 15.)
        } else {
            r.left_center() + vec2(27., 0.)
        };
        if active == Some(i) {
            p.rect_filled(
                r,
                8,
                if DARK.get() {
                    Color32::from_rgb(33, 39, 51)
                } else {
                    Color32::from_rgb(225, 232, 250)
                },
            );
            p.circle_filled(c, 13., tone_accent());
        } else {
            let alpha = if active.is_none_or(|a| i > a) {
                0.46
            } else {
                1.
            };
            p.circle_stroke(c, 12.5, Stroke::new(1., tone_line().gamma_multiply(alpha)));
        }
        if active.is_some_and(|a| i < a) {
            let stroke = Stroke::new(1.4, tone_mut());
            let bend = c + vec2(-1., 3.);
            p.line_segment([c + vec2(-4., 0.), bend], stroke);
            p.line_segment([bend, c + vec2(4., -3.)], stroke);
        } else {
            p.text(
                c,
                Align2::CENTER_CENTER,
                i + 1,
                egui::FontId::new(
                    if phone && !web_phone { 11. } else { 13. },
                    egui::FontFamily::Name("step-number".into()),
                ),
                if active == Some(i) {
                    if DARK.get() {
                        Color32::from_rgb(16, 19, 26)
                    } else {
                        Color32::WHITE
                    }
                } else {
                    muted
                },
            );
        }
        let (at, align) = if web_phone {
            (c + vec2(17., 0.), Align2::LEFT_CENTER)
        } else if phone {
            (c + vec2(0., 22.), Align2::CENTER_CENTER)
        } else {
            (c + vec2(25., 0.), Align2::LEFT_CENTER)
        };
        p.galley(
            align.anchor_size(at, galley.size()).min,
            galley,
            label_color,
        );
    }
}

#[cfg(test)]
#[test]
fn a_games_mods_name_the_game_by_its_title_never_a_path() {
    let dir = tempfile::tempdir().unwrap();
    let mut view = SourceView::with_test_mods(dir.path());
    view.game = "Café Foundry".into();
    view.retitle();
    let Some(Ok(mods)) = &view.mods else {
        unreachable!()
    };
    assert_eq!(mods.game_title(), "Café Foundry");
    assert!(!mods.game_title().contains('/'));
    assert_eq!(view.back_label().as_deref(), Some("Café Foundry"));
}

#[cfg(test)]
#[test]
fn library_build_mods_back_label_is_library() {
    let dir = tempfile::tempdir().unwrap();
    let mut mods = mods_view::test_view(dir.path());
    mods.model.library = true;
    mods.open_test_picker();
    let mut view = SourceView {
        library_step: Some(LibraryStep::Mods),
        mods: Some(Ok(mods)),
        ..Default::default()
    };
    assert_eq!(view.back_label().as_deref().unwrap_or("Library"), "Library");
    assert!(!view.up());
}

#[cfg(test)]
#[test]
fn library_entry_mods_back_label_is_project_title() {
    let dir = tempfile::tempdir().unwrap();
    let mut mods = mods_view::test_view(dir.path());
    mods.model.library = true;
    mods.open_test_picker();
    let view = SourceView::project_editor_for("Frame scaler 1.0".into(), Ok(mods));
    assert_eq!(view.back_label().as_deref(), Some("Frame scaler 1.0"));
}

#[cfg(test)]
#[test]
fn back_in_a_games_mods_goes_up_one_level_never_to_the_library() {
    let dir = tempfile::tempdir().unwrap();
    let mut view = SourceView {
        standalone: true,
        game: "Game".into(),
        mods: Some(Ok(mods_view::test_view(dir.path()))),
        ..Default::default()
    };
    assert_eq!(view.back_label().as_deref(), Some("Game"));
    assert!(!view.up());
    let Some(Ok(mods)) = &mut view.mods else {
        unreachable!()
    };
    mods.options = Some(0);
    assert_eq!(view.back_label().as_deref(), Some("Mods"));
    assert!(view.up());
    assert_eq!(view.back_label().as_deref(), Some("Game"));
    assert!(!view.up() && !view.closed);
}

#[cfg(all(test, not(target_arch = "wasm32")))]
mod raw_zip;

#[cfg(all(test, target_os = "linux", target_arch = "x86_64"))]
impl SourceView {
    pub(super) fn choose_executable_only(&mut self) {
        let settings = self.settings.as_mut().unwrap().as_mut().unwrap();
        settings.values.insert(
            "package.appimage".into(),
            toml::Value::String("never".into()),
        );
    }
}

#[cfg(all(test, target_os = "linux"))]
mod rebuild_settings_tests;

#[cfg(test)]
mod tests {
    use super::*;
    use crate::queue::Recorder;

    fn visible_text_center(out: &egui::FullOutput, label: &str) -> Option<egui::Pos2> {
        out.shapes
            .iter()
            .rev()
            .find_map(|shape| match &shape.shape {
                egui::Shape::Text(text)
                    if text.galley.text() == label
                        && shape.clip_rect.contains_rect(text.visual_bounding_rect()) =>
                {
                    Some(text.visual_bounding_rect().center())
                }
                _ => None,
            })
    }

    #[cfg(not(target_arch = "wasm32"))]
    fn scroll_wizard_to_end(from: egui::Pos2) -> Vec<egui::Event> {
        vec![
            egui::Event::PointerMoved(from),
            egui::Event::MouseWheel {
                unit: egui::MouseWheelUnit::Point,
                source: egui::MouseWheelSource::Unknown,
                delta: vec2(0., -10_000.),
                phase: egui::TouchPhase::Move,
                modifiers: Default::default(),
            },
        ]
    }

    #[test]
    fn a_running_program_keeps_the_controller_to_itself() {
        struct Idle;
        impl crate::platform::Playing for Idle {
            fn frame(&mut self) -> Option<crate::platform::Frame> {
                None
            }
            fn keys(&mut self, _: u32) {}
            fn stop(&mut self) {}
        }
        struct Starts;
        impl crate::platform::Player for Starts {
            fn start(
                &self,
                _: Vec<u8>,
                _: Vec<(String, Vec<u8>)>,
            ) -> Box<dyn crate::platform::Playing> {
                Box::new(Idle)
            }
        }
        let mut launcher = Launcher::default();
        assert!(!launcher.program_running());
        let mut source = SourceView::default();
        let mut run =
            super::super::run_view::RunView::ready("g".into(), vec![], std::sync::Arc::new(Starts));
        run.begin();
        source.run = Some(run);
        launcher.source = Some(source);
        assert!(launcher.program_running());
    }

    #[test]
    fn escape_while_a_program_runs_is_the_programs_not_the_launchers_back() {
        struct Idle;
        impl crate::platform::Playing for Idle {
            fn frame(&mut self) -> Option<crate::platform::Frame> {
                None
            }
            fn keys(&mut self, _: u32) {}
            fn stop(&mut self) {}
        }
        struct Starts;
        impl crate::platform::Player for Starts {
            fn start(
                &self,
                _: Vec<u8>,
                _: Vec<(String, Vec<u8>)>,
            ) -> Box<dyn crate::platform::Playing> {
                Box::new(Idle)
            }
        }
        let mut launcher = Launcher::default();
        let mut source = SourceView::default();
        let mut run =
            super::super::run_view::RunView::ready("g".into(), vec![], std::sync::Arc::new(Starts));
        run.begin();
        source.run = Some(run);
        launcher.source = Some(source);
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        let esc = |pressed| egui::RawInput {
            screen_rect: Some(egui::Rect::from_min_size(
                egui::Pos2::ZERO,
                egui::vec2(1280., 800.),
            )),
            events: vec![egui::Event::Key {
                key: Key::Escape,
                physical_key: Some(Key::Escape),
                pressed,
                repeat: false,
                modifiers: egui::Modifiers::NONE,
            }],
            ..Default::default()
        };
        for _ in 0..3 {
            let _ = crate::test_frame(
                &ctx,
                egui::RawInput {
                    screen_rect: Some(egui::Rect::from_min_size(
                        egui::Pos2::ZERO,
                        egui::vec2(1280., 800.),
                    )),
                    ..Default::default()
                },
                |ui| {
                    launcher.show(ui, &(), &mut crate::queue::Recorder::default());
                },
            );
        }
        for pressed in [true, false] {
            let _ = crate::test_frame(&ctx, esc(pressed), |ui| {
                launcher.show(ui, &(), &mut crate::queue::Recorder::default());
            });
        }
        assert!(launcher.source.is_some(), "still on the running page");
        assert!(launcher.program_running());
    }

    #[test]
    fn queue_new_build_keeps_the_old_details() {
        let id = crate::JobId(3);
        let mut launcher = Launcher {
            preferences_open: true,
            queue_open: true,
            source: Some(SourceView {
                build: Some(build::Build::new(id)),
                ..Default::default()
            }),
            ..Default::default()
        };
        let ctx = Context::default();
        let mut queue = Recorder::default();
        let pos = pos2(1210., 180.);
        let press = |pressed| egui::Event::PointerButton {
            pos,
            button: egui::PointerButton::Primary,
            pressed,
            modifiers: Default::default(),
        };
        for events in [
            vec![],
            vec![egui::Event::PointerMoved(pos)],
            vec![press(true), press(false)],
        ] {
            let _ = crate::test_frame(
                &ctx,
                egui::RawInput {
                    screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(1280., 800.))),
                    events,
                    ..Default::default()
                },
                |ui| launcher.show(ui, &(), &mut queue),
            );
        }
        assert!(!launcher.queue_open);
        assert!(!launcher.preferences_open);
        assert_eq!(
            launcher.builds.front().and_then(SourceView::job_id),
            Some(id)
        );
    }

    #[test]
    fn source_previews_download_before_tools_have_been_checked() {
        for (width, height) in [(1280., 800.), (390., 844.)] {
            let ctx = Context::default();
            install_fonts(&ctx);
            let mut launcher = Launcher {
                source: Some(Default::default()),
                ..Default::default()
            };
            let frame = crate::test_frame(
                &ctx,
                egui::RawInput {
                    screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(width, height))),
                    ..Default::default()
                },
                |ui| launcher.show(ui, &(), &mut Recorder::default()),
            );
            let position = |label: &str| {
                frame.shapes.iter().find_map(|shape| match &shape.shape {
                    egui::Shape::Text(text) if text.galley.text() == label => Some(text.pos),
                    _ => None,
                })
            };
            assert!(
                position("Step 1 of 7").is_some(),
                "source progress at width {width}"
            );
            assert!(position("Download").unwrap().y > position("Review").unwrap().y);
            assert!(position("Result").unwrap().x >= 0.);
        }
    }

    #[test]
    fn selected_projects_keep_balanced_phone_step_rows_and_full_labels() {
        for (guest, missing_tools, expected) in [
            (
                "nds",
                false,
                vec![
                    vec!["Source", "Settings", "Resources"],
                    vec!["Review", "Build", "Result"],
                ],
            ),
            (
                "gb",
                false,
                vec![
                    vec!["Source", "Settings", "Mods", "Resources"],
                    vec!["Review", "Build", "Result"],
                ],
            ),
            (
                "gb",
                true,
                vec![
                    vec!["Source", "Settings", "Mods", "Resources"],
                    vec!["Review", "Download", "Build", "Result"],
                ],
            ),
        ] {
            let recipe = format!(
                "[game]\nguest='{guest}'\nrom='input.gb'\nrom_sha256='ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad'\n"
            );
            let (mut source, _) = original_fixture(recipe.as_bytes());
            assert!(source.original_prompt());
            if missing_tools {
                let probe = crate::platform::CliOutput {
                    code: Some(0),
                    stdout: br#"{"cpus":4,"jobs":1,"job_bytes":1000,"logs":[],"tools":{"Compiler":false}}"#.to_vec(),
                    stderr: vec![],
                    spawn_error: None,
                };
                source.resources = Some(Ok(resources_view::Resources::from_output(
                    &probe,
                    &Default::default(),
                )
                .unwrap()));
            }
            let ctx = Context::default();
            install_fonts(&ctx);
            let mut launcher = Launcher {
                source: Some(source),
                ..Default::default()
            };
            let frame = crate::test_frame(
                &ctx,
                egui::RawInput {
                    screen_rect: Some(Rect::from_min_size(pos2(0., 0.), vec2(390., 844.))),
                    ..Default::default()
                },
                |ui| launcher.show(ui, &(), &mut Recorder::default()),
            );
            let mut rows = Vec::<Vec<_>>::new();
            let mut row_y = f32::NEG_INFINITY;
            let mut last_x = f32::NEG_INFINITY;
            let mut sizes = Vec::new();
            for shape in &frame.shapes {
                let egui::Shape::Text(text) = &shape.shape else {
                    continue;
                };
                let label = text.galley.text();
                if !expected.iter().flatten().any(|&name| name == label) {
                    continue;
                }
                if (text.pos.y - row_y).abs() > 0.5 {
                    assert!(text.pos.y > row_y);
                    row_y = text.pos.y;
                    last_x = f32::NEG_INFINITY;
                    rows.push(Vec::new());
                }
                assert!(text.pos.x > last_x);
                last_x = text.pos.x;
                assert!(shape
                    .clip_rect
                    .contains_rect(text.galley.rect.translate(text.pos.to_vec2())));
                rows.last_mut().unwrap().push(label);
                sizes.push(text.galley.job.sections[0].format.font_id.size);
                if label == "Result" {
                    break;
                }
            }
            let full_sizes = vec![11.; expected.iter().map(Vec::len).sum()];
            assert_eq!(
                (rows, sizes),
                (expected, full_sizes),
                "{guest}, missing tools: {missing_tools}"
            );
        }
    }

    #[test]
    fn short_source_footer_does_not_follow_the_viewport_bottom() {
        let position = |height| {
            let ctx = Context::default();
            install_fonts(&ctx);
            let mut launcher = Launcher {
                source: Some(Default::default()),
                ..Default::default()
            };
            let frame = crate::test_frame(
                &ctx,
                egui::RawInput {
                    screen_rect: Some(Rect::from_min_size(pos2(0., 0.), vec2(390., height))),
                    ..Default::default()
                },
                |ui| launcher.show(ui, &(), &mut Recorder::default()),
            );
            let label_y = |label| {
                frame
                    .shapes
                    .iter()
                    .find_map(|shape| match &shape.shape {
                        egui::Shape::Text(text) if text.galley.text() == label => Some(text.pos.y),
                        _ => None,
                    })
                    .unwrap()
            };
            let footer = label_y("Continue");
            assert!(footer > label_y("Choose a source"));
            footer
        };
        assert_eq!(position(844.), position(1044.));
    }

    fn long_phone_settings() -> SourceView {
        let (mut source, _) = original_fixture(b"[game]\nguest='gb'\n");
        let properties: serde_json::Map<_, _> = (0..20)
            .map(|i| {
                (
                    format!("option_{i:02}"),
                    serde_json::json!({
                        "type": "boolean",
                        "title": format!("Setting {i:02}"),
                        "default": false,
                        "x-relift-help": "Applies to the next build.",
                        "x-relift-launcher": "settings"
                    }),
                )
            })
            .collect();
        let schema = serde_json::json!({"properties": properties});
        let cli = std::sync::Arc::new(Scripted {
            answers: std::sync::Mutex::new(
                [crate::platform::CliOutput {
                    code: Some(0),
                    stdout: schema.to_string().into_bytes(),
                    ..Default::default()
                }]
                .into(),
            ),
            calls: Default::default(),
        });
        source.services.cli = std::sync::Arc::new(move |_| cli.clone());
        source.relift = Some("relift".into());
        source.library = Some("library".into());
        source.begin_settings();
        source.poll_cli();
        source.poll_cli();
        assert!(matches!(source.settings, Some(Ok(_))));
        source
    }

    #[test]
    fn long_phone_settings_scrolls_to_the_footer_when_tabbed() {
        let source = long_phone_settings();
        let ctx = Context::default();
        install_fonts(&ctx);
        let mut launcher = Launcher {
            source: Some(source),
            ..Default::default()
        };
        let mut draw = |events| {
            crate::test_frame(
                &ctx,
                egui::RawInput {
                    screen_rect: Some(Rect::from_min_size(pos2(0., 0.), vec2(390., 844.))),
                    events,
                    ..Default::default()
                },
                |ui| launcher.show(ui, &(), &mut Recorder::default()),
            )
        };
        let visible = |frame: &egui::FullOutput, label: &str| {
            frame.shapes.iter().any(|shape| matches!(&shape.shape, egui::Shape::Text(text)
                if text.galley.text() == label && shape.clip_rect.contains_rect(text.visual_bounding_rect())))
        };
        let frame = draw(vec![]);
        assert!(visible(&frame, "Build settings"));
        assert!(!visible(&frame, "Continue"));
        let mut reached = Vec::new();
        for _ in 0..50 {
            draw(
                [true, false]
                    .map(|pressed| egui::Event::Key {
                        key: Key::Tab,
                        physical_key: Some(Key::Tab),
                        pressed,
                        repeat: false,
                        modifiers: Default::default(),
                    })
                    .to_vec(),
            );
            let frame = draw(vec![]);
            if let Some(focus) = ctx
                .memory(|m| m.focused())
                .and_then(|id| ctx.read_response(id))
            {
                for label in ["Back", "Start over", "Continue"] {
                    if frame.shapes.iter().any(|shape| matches!(&shape.shape, egui::Shape::Text(text)
                        if text.galley.text() == label && focus.rect.contains(text.visual_bounding_rect().center())))
                    {
                        assert!(visible(&frame, "Setting 19"));
                        assert!(visible(&frame, label), "{label} is focused but clipped");
                        reached.push(label);
                    }
                }
            }
            if reached.last() == Some(&"Continue") {
                break;
            }
        }
        assert_eq!(reached, ["Back", "Start over", "Continue"]);
    }

    #[test]
    fn a_controller_traverses_phone_settings_before_the_scrolling_footer() {
        let ctx = Context::default();
        install_fonts(&ctx);
        let mut launcher = Launcher {
            source: Some(long_phone_settings()),
            ..Default::default()
        };
        let mut draw = |key| {
            let mut raw = egui::RawInput {
                screen_rect: Some(Rect::from_min_size(pos2(0., 0.), vec2(390., 844.))),
                ..Default::default()
            };
            if let Some(key) = key {
                crate::ui::navigation::gamepad(&ctx, crate::ui::gamepad::Family::Xbox);
                raw.events
                    .extend([true, false].map(|pressed| egui::Event::Key {
                        key,
                        physical_key: None,
                        pressed,
                        repeat: false,
                        modifiers: Default::default(),
                    }));
            }
            crate::test_frame(&ctx, raw, |ui| {
                launcher.show(ui, &(), &mut Recorder::default())
            })
        };
        let mut press = |key| {
            draw(Some(key));
            for _ in 0..2 {
                draw(None);
            }
            draw(None)
        };
        let focus = || {
            let id = ctx.memory(|m| m.focused()).expect("focused control");
            ctx.read_response(id).expect("response for focused control")
        };
        let assert_footer = |frame: &egui::FullOutput, label| {
            let focus = focus();
            assert!(
                frame
                    .shapes
                    .iter()
                    .any(|shape| matches!(&shape.shape, egui::Shape::Text(text)
                    if text.galley.text() == label
                        && focus.rect.contains(text.visual_bounding_rect().center())
                        && shape.clip_rect.contains_rect(text.visual_bounding_rect()))),
                "{label} is not visible at the focused rect {:?}",
                focus.rect,
            );
            assert!(focus.interact_rect.contains_rect(focus.rect));
        };
        let mut seen = std::collections::HashSet::new();
        for _ in 0..40 {
            let frame = press(Key::ArrowDown);
            match crate::ui::navigation::focused_role(&ctx).unwrap() {
                Role::Toggle => {
                    seen.insert(focus().id);
                }
                Role::Footer(_) => {
                    assert_eq!(seen.len(), 20);
                    assert!(visible_text_center(&frame, "Setting 19").is_some());
                    assert_footer(&frame, "Back");
                    assert_footer(&press(Key::ArrowRight), "Start over");
                    assert_footer(&press(Key::ArrowRight), "Continue");
                    return;
                }
                _ => {}
            }
        }
        panic!("controller never reached the Settings footer");
    }

    #[test]
    fn step_numbers_and_unavailable_labels_use_the_mock_text_style() {
        for (width, number_size) in [(1006., 13.), (351., 11.)] {
            let ctx = Context::default();
            install_fonts(&ctx);
            let mut launcher = Launcher {
                source: Some(Default::default()),
                ..Default::default()
            };
            let frame = crate::test_frame(
                &ctx,
                egui::RawInput {
                    screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(width, 686.))),
                    ..Default::default()
                },
                |ui| launcher.show(ui, &(), &mut Recorder::default()),
            );
            let style = |label| {
                frame
                    .shapes
                    .iter()
                    .find_map(|shape| match &shape.shape {
                        egui::Shape::Text(text) if text.galley.text() == label => {
                            Some(&text.galley.job.sections[0].format)
                        }
                        _ => None,
                    })
                    .unwrap()
            };
            let number = style("2");
            assert_eq!(
                number.font_id,
                egui::FontId::new(number_size, egui::FontFamily::Name("step-number".into()))
            );
            let disabled = tone_ink().gamma_multiply(0.46);
            assert_eq!(number.color, disabled);
            assert_eq!(style("Settings").color, disabled);
        }
    }

    #[test]
    fn source_inactive_steps_have_the_mock_outline() {
        for width in [1006., 351.] {
            let ctx = Context::default();
            install_fonts(&ctx);
            let mut launcher = Launcher {
                source: Some(Default::default()),
                ..Default::default()
            };
            let frame = crate::test_frame(
                &ctx,
                egui::RawInput {
                    screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(width, 686.))),
                    ..Default::default()
                },
                |ui| launcher.show(ui, &(), &mut Recorder::default()),
            );
            let outlines = frame.shapes.iter().filter(|shape| matches!(&shape.shape,
                egui::Shape::Circle(circle) if circle.radius == 12.5 && circle.stroke == Stroke::new(1., tone_line().gamma_multiply(0.46))
            )).count();
            assert_eq!(
                outlines, 6,
                "each unavailable step has a 26-point outline at width {width}"
            );
        }
    }

    #[test]
    fn source_progress_has_no_close_glyph() {
        for (width, height) in [(1280., 800.), (390., 844.)] {
            let ctx = Context::default();
            install_fonts(&ctx);
            let mut launcher = Launcher {
                source: Some(Default::default()),
                ..Default::default()
            };
            let frame = crate::test_frame(
                &ctx,
                egui::RawInput {
                    screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(width, height))),
                    ..Default::default()
                },
                |ui| launcher.show(ui, &(), &mut Recorder::default()),
            );
            let count = frame
                .shapes
                .iter()
                .find_map(|shape| match &shape.shape {
                    egui::Shape::Text(text) if text.galley.text() == "Step 1 of 7" => {
                        Some(text.visual_bounding_rect())
                    }
                    _ => None,
                })
                .expect("source progress");
            let close_lines = frame
                .shapes
                .iter()
                .filter(|shape| match &shape.shape {
                    egui::Shape::LineSegment { points: [a, b], .. } => {
                        let center = a.lerp(*b, 0.5);
                        center.x > count.right()
                            && (center.y - count.center().y).abs() < 12.
                            && (a.x - b.x).abs() >= 10.
                            && (a.y - b.y).abs() >= 10.
                    }
                    _ => false,
                })
                .count();
            assert_eq!(
                close_lines, 0,
                "unexpected glyph beside source progress at {width}"
            );
        }
    }

    #[test]
    fn source_drop_box_fills_the_content_between_approved_insets() {
        for (screen, left, right) in [(1006., 282., 65.), (1280., 282., 65.), (351., 15., 15.)] {
            let ctx = Context::default();
            install_fonts(&ctx);
            let mut launcher = Launcher {
                source: Some(Default::default()),
                ..Default::default()
            };
            let frame = crate::test_frame(
                &ctx,
                egui::RawInput {
                    screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(screen, 686.))),
                    ..Default::default()
                },
                |ui| launcher.show(ui, &(), &mut Recorder::default()),
            );
            let dotted_box = frame
                .shapes
                .iter()
                .filter_map(|shape| match &shape.shape {
                    egui::Shape::LineSegment {
                        points: [a, b],
                        stroke,
                    } if stroke.width == 1.
                        && stroke.color == tone_line()
                        && a.distance(*b) <= 2.05 =>
                    {
                        Some([a, b])
                    }
                    _ => None,
                })
                .flatten()
                .fold(Rect::NOTHING, |mut bounds, point| {
                    bounds.extend_with(*point);
                    bounds
                });
            assert!(
                (dotted_box.left() - left).abs() < 1.
                    && (screen - dotted_box.right() - right).abs() < 1.,
                "Source drop-box bounds {:?} in {screen}: expected x={left} and right inset {right}",
                dotted_box
            );
        }
    }

    #[test]
    fn source_drop_box_uses_fine_one_point_dashes() {
        let ctx = Context::default();
        install_fonts(&ctx);
        let frame = crate::test_frame(
            &ctx,
            egui::RawInput {
                screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(659., 500.))),
                ..Default::default()
            },
            |ui| SourceView::default().drop_zone(ui, false),
        );
        let dashes: Vec<_> = frame
            .shapes
            .iter()
            .filter_map(|shape| match &shape.shape {
                egui::Shape::LineSegment {
                    points: [a, b],
                    stroke,
                } if stroke.color == tone_line() => Some((stroke.width, a.distance(*b))),
                _ => None,
            })
            .collect();
        assert!(
            dashes.len() > 30,
            "the Source box needs an actual dashed outline"
        );
        assert!(
            dashes
                .iter()
                .all(|(width, length)| *width == 1. && *length <= 2.05),
            "Source dashes: {:?}",
            &dashes[..4]
        );
    }

    #[test]
    fn source_back_uses_the_approved_disabled_state() {
        for (width, expected_width) in [(1006., 100.), (351., 60.)] {
            let ctx = Context::default();
            install_fonts(&ctx);
            let mut launcher = Launcher {
                source: Some(Default::default()),
                ..Default::default()
            };
            let frame = crate::test_frame(
                &ctx,
                egui::RawInput {
                    screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(width, 686.))),
                    ..Default::default()
                },
                |ui| launcher.show(ui, &(), &mut Recorder::default()),
            );
            let (text, color) = frame
                .shapes
                .iter()
                .find_map(|shape| match &shape.shape {
                    egui::Shape::Text(text) if text.galley.text() == "Back" => Some((
                        text.visual_bounding_rect().center(),
                        text.galley.job.sections[0].format.color,
                    )),
                    _ => None,
                })
                .expect("Source Back label");
            assert_eq!(color, tone_ink().gamma_multiply(0.46));
            assert!(
                frame.shapes.iter().any(|shape| matches!(&shape.shape,
                    egui::Shape::Rect(rect) if rect.rect.contains(text)
                        && rect.rect.width() == expected_width && rect.rect.height() == 44.
                        && rect.stroke.color == tone_line().gamma_multiply(0.46)
                )),
                "disabled Back outline and width at {width}"
            );
        }
    }

    #[test]
    fn git_url_has_a_padded_touch_target_in_both_layouts() {
        let url = "https://example.org/acid.git";
        for (width, height) in [(1006., 645.), (390., 844.)] {
            let ctx = Context::default();
            install_fonts(&ctx);
            let mut launcher = Launcher {
                source: Some(SourceView {
                    git_url: Some(url.into()),
                    ..Default::default()
                }),
                ..Default::default()
            };
            let frame = crate::test_frame(
                &ctx,
                egui::RawInput {
                    screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(width, height))),
                    ..Default::default()
                },
                |ui| launcher.show(ui, &(), &mut Recorder::default()),
            );
            let text = frame
                .shapes
                .iter()
                .find_map(|s| match &s.shape {
                    egui::Shape::Text(t) if t.galley.text() == url => {
                        Some(t.visual_bounding_rect())
                    }
                    _ => None,
                })
                .expect("Git URL text");
            let field = frame
                .shapes
                .iter()
                .filter_map(|s| match &s.shape {
                    egui::Shape::Rect(r) if r.rect.contains(text.center()) => Some(r.rect),
                    _ => None,
                })
                .min_by(|a, b| a.height().total_cmp(&b.height()))
                .expect("Git URL frame");
            assert!(
                (44.0..45.0).contains(&field.height()),
                "Git URL at {width}: {field:?}"
            );
            assert!(text.left() - field.left() >= 13., "{text:?} in {field:?}");
            assert!((text.center().y - field.center().y).abs() <= 2.);
        }
    }

    #[test]
    fn source_offers_file_folder_and_git_in_both_layouts() {
        for (width, height) in [(1280., 800.), (390., 844.)] {
            let ctx = Context::default();
            install_fonts(&ctx);
            let mut launcher = Launcher {
                source: Some(Default::default()),
                ..Default::default()
            };
            let out = crate::test_frame(
                &ctx,
                egui::RawInput {
                    screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(width, height))),
                    ..Default::default()
                },
                |ui| launcher.show(ui, &(), &mut Recorder::default()),
            );
            let position = |label: &str| {
                out.shapes
                    .iter()
                    .find_map(|shape| match &shape.shape {
                        egui::Shape::Text(text) if text.galley.text() == label => Some(text.pos),
                        _ => None,
                    })
                    .unwrap_or_else(|| panic!("missing {label} at {width}"))
            };
            position(
                "Start with a ROM, an executable, a library, an extracted folder or a relift project.",
            );
            let file = position("Choose file…");
            let folder = position("Choose folder…");
            let git = position("Git URL…");
            if width < 600. {
                assert!(file.y < folder.y && folder.y < git.y);
                assert_eq!(file.x, git.x);
            } else {
                assert!(file.x < folder.x && folder.x < git.x);
                assert_eq!(file.y, git.y);
            }
            let title = out
                .shapes
                .iter()
                .find_map(|shape| match &shape.shape {
                    egui::Shape::Text(text) if text.galley.text() == "Choose a source" => {
                        Some(&text.galley.job.sections[0].format)
                    }
                    _ => None,
                })
                .expect("Source heading");
            let size = if width < 600. { 23. } else { 28. };
            assert_eq!(title.font_id.size, size);
            assert!((title.extra_letter_spacing + size * 0.036).abs() < 0.01);
        }
    }

    #[test]
    fn ds_banner_source_art_is_loaded_from_the_selected_files() {
        let mut view = SourceView::default();
        view.services.files = std::sync::Arc::new(crate::platform::MemFiles::default());
        let path = PathBuf::from("input/cart.bin");
        let mut rom = crate::inspect::ds_fixture();
        let ctx = Context::default();
        install_fonts(&ctx);
        for valid in [true, false] {
            view.services.files.write(&path, &rom).unwrap();
            view.select(path.clone());
            let mut out = ctx.run_ui(Default::default(), |ui| view.details(ui, false));
            let mut deltas = std::mem::take(&mut out.textures_delta);
            let art = deltas
                .set
                .values()
                .flatten()
                .find(|d| d.image.resolution() == [32, 32])
                .map(|d| d.image.clone());
            deltas.clear();
            assert_eq!(art.is_some(), valid);
            if let Some(egui::ImageData::Color(image)) = art {
                assert_eq!(image.pixels()[0], egui::Color32::RED);
                assert_eq!(image.pixels()[1], egui::Color32::TRANSPARENT);
            }
            let title = if valid { "Long Title" } else { "SHORT" };
            assert!(out
                .shapes
                .iter()
                .any(|s| matches!(&s.shape, egui::Shape::Text(t) if t.galley.text() == title)));
            rom.pop();
        }
    }

    #[test]
    fn installed_dsi_banner_art_refreshes_when_title_is_reselected() {
        use crate::platform::Files;

        let mut view = SourceView::default();
        let files = std::sync::Arc::new(crate::platform::MemFiles::default());
        view.services.files = files.clone();
        let root = std::path::Path::new("nand/main/title/00030004/4153594e");
        let path = root.join("content/00000042.app");
        let save = root.join("data/banner.sav");
        let mut rom = crate::inspect::ds_fixture();
        rom[0x12] = 3;
        rom[0x0c..0x10].copy_from_slice(b"ASYN");
        rom[0x1bf] = 4;
        rom[0x230..0x238].copy_from_slice(&0x0003_0004_4153_594e_u64.to_le_bytes());
        let crc = relift_nds_formats::checksum::crc16(&rom[..0x15e]);
        rom[0x15e..0x160].copy_from_slice(&crc.to_le_bytes());
        files.write(&path, &rom).unwrap();
        let mut data = vec![0; 0x4000];
        data[..2].copy_from_slice(&0x0103_u16.to_le_bytes());
        data[0x20] = 1;
        data[0x1120] = 2;
        let ctx = Context::default();
        install_fonts(&ctx);
        for (palette, expected) in [
            (0x03e0_u16, egui::Color32::GREEN),
            (0x7c00, egui::Color32::BLUE),
        ] {
            data[0x1022..0x1024].copy_from_slice(&palette.to_le_bytes());
            let crc = relift_nds_formats::checksum::crc16(&data[0x20..0x11a0]);
            data[8..10].copy_from_slice(&crc.to_le_bytes());
            files.write(&save, &data).unwrap();
            view.select(path.clone());
            let mut out = ctx.run_ui(Default::default(), |ui| view.details(ui, false));
            let pixel = out
                .textures_delta
                .set
                .values()
                .flatten()
                .find(|delta| delta.image.resolution() == [32, 32])
                .map(|delta| match &delta.image {
                    egui::ImageData::Color(image) => image.pixels()[0],
                });
            out.textures_delta.clear();
            assert_eq!(pixel, Some(expected));
        }
    }

    #[test]
    fn selected_package_shows_its_title_art_build_kind_and_system() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("game.nup");
        let mut data = vec![0; 512];
        data[..4].copy_from_slice(b"NUP\x01");
        data[4] = 128;
        data[0xb7] = 4;
        let mut art = Vec::new();
        image_webp::WebPEncoder::new(&mut art)
            .encode(&[145; 8 * 8 * 3], 8, 8, image_webp::ColorType::Rgb8)
            .unwrap();
        let mut meta = Vec::new();
        for (tag, value) in [(5u32, b"Homebrew".as_slice()), (3, &art)] {
            meta.extend(tag.to_le_bytes());
            meta.extend((value.len() as u32).to_le_bytes());
            meta.extend(value);
        }
        data[0xd0..0xd8].copy_from_slice(&512u64.to_le_bytes());
        data[0xd8..0xdc].copy_from_slice(&(meta.len() as u32).to_le_bytes());
        data.extend(meta);
        crate::fixture_file(&path, &data).unwrap();
        let ctx = Context::default();
        install_fonts(&ctx);
        for phone in [false, true] {
            let mut view = SourceView::default();
            view.select(path.clone());
            let mut out = ctx.run_ui(Default::default(), |ui| view.details(ui, phone));
            for label in [
                "Homebrew",
                "Build as",
                "Executable",
                "Detected: Nintendo Switch 2",
                "Compatible input",
            ] {
                assert!(
                    out.shapes
                        .iter()
                        .any(|s| matches!(&s.shape,egui::Shape::Text(t) if t.galley.text()==label)),
                    "{label}"
                );
            }
            let uploaded = out
                .textures_delta
                .set
                .values()
                .flatten()
                .any(|d| d.image.resolution() == [8, 8]);
            out.textures_delta.clear();
            assert!(uploaded);
        }
    }
    #[test]
    fn build_kind_picker_offers_both_choices_and_blocks_a_mismatch() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("counter.so");
        crate::fixture_file(&path, b"\x7fELF").unwrap();
        let ctx = Context::default();
        install_fonts(&ctx);
        let mut view = SourceView::default();
        view.select(path);
        let mut render = |events| {
            crate::test_frame(
                &ctx,
                egui::RawInput {
                    events,
                    ..Default::default()
                },
                |ui| view.details(ui, false),
            )
        };
        let label = |frame: &egui::FullOutput, word: &str| {
            frame.shapes.iter().find_map(|s| match &s.shape {
                egui::Shape::Text(t) if t.galley.text() == word => Some(t.pos + vec2(3., 5.)),
                _ => None,
            })
        };
        let click = |pos| {
            let mut events = vec![egui::Event::PointerMoved(pos)];
            for pressed in [true, false] {
                events.push(egui::Event::PointerButton {
                    pos,
                    button: egui::PointerButton::Primary,
                    pressed,
                    modifiers: Default::default(),
                });
            }
            events
        };
        let start = render(vec![]);
        let at = label(&start, "Library").unwrap();
        render(vec![egui::Event::PointerMoved(at)]);
        render(click(at));
        let menu = render(vec![]);
        let program = label(&menu, "Executable").expect("Program option");
        render(vec![egui::Event::PointerMoved(program)]);
        render(click(program));
        let mismatch = render(vec![]);
        assert!(label(
            &mismatch,
            "No program entry point. Choose Library or change the source."
        )
        .is_some());
    }
    #[test]
    fn project_selection_uses_the_folder_for_files_and_directories() {
        let dir = tempfile::Builder::new()
            .prefix("game project ")
            .tempdir()
            .unwrap();
        let manifest = dir.path().join("relift.toml");
        let recipe = b"[game]\nguest='linux'\n";
        crate::fixture_file(&manifest, recipe).unwrap();
        for (path, kind) in [(dir.path(), Kind::Folder), (manifest.as_path(), Kind::File)] {
            let mut view = SourceView {
                picker: Some(kind),
                ..Default::default()
            };
            view.select(path.to_owned());
            let (selected, info) = view.selection.unwrap();
            assert!(info.is_project);
            assert_eq!(selected, dir.path());
        }
        assert_eq!(std::fs::read(manifest).unwrap(), recipe);
    }

    #[test]
    fn project_selection_does_not_open_a_neighboring_manifest_for_other_toml() {
        let dir = tempfile::tempdir().unwrap();
        let other = dir.path().join("another.toml");
        let recipe =
            b"[library]\nnamespace='adder'\nguest='linux'\nroot='libadder.so'\nabi='abi.toml'\n";
        crate::fixture_file(dir.path().join("relift.toml"), recipe).unwrap();
        crate::fixture_file(&other, recipe).unwrap();
        let mut view = SourceView::default();
        view.select(other.clone());
        let (selected, info) = view.selection.take().unwrap();
        assert_eq!(selected, other);
        assert!(!info.is_project);
        view.open_library(&other);
        assert!(view.review.is_none());
    }

    #[test]
    fn project_selection_library_review_uses_the_same_build_root() {
        let dir = tempfile::Builder::new()
            .prefix("library project ")
            .tempdir()
            .unwrap();
        let manifest = dir.path().join("relift.toml");
        crate::fixture_file(
            &manifest,
            b"[library]\nnamespace='adder'\nguest='linux'\nroot='libadder.so'\nabi='abi.toml'\n",
        )
        .unwrap();
        crate::fixture_file(dir.path().join("libadder.so"), b"\x7fELF").unwrap();
        crate::fixture_file(
            dir.path().join("abi.toml"),
            b"namespace='adder'\n[exports]\nadd='u64(u64)'\n",
        )
        .unwrap();
        for path in [dir.path(), manifest.as_path()] {
            let mut view = SourceView::default();
            view.select(path.to_owned());
            view.original.as_mut().unwrap().finish_check();
            let selected = view.selection.as_ref().unwrap().0.clone();
            assert_eq!(selected, dir.path());
            view.open_library(&selected);
            let request = view.review.unwrap().request;
            assert_eq!(request.project, dir.path().canonicalize().unwrap());
            assert_eq!(request.commands, vec![vec!["build"]]);
        }
    }

    #[cfg(unix)]
    fn build_settings_cli_install(exit: &[egui::Event]) {
        let dir = tempfile::tempdir().unwrap();
        let project = dir.path().join("requested project");
        std::fs::create_dir(&project).unwrap();
        crate::fixture_file(project.join("relift.toml"), b"[game]\nguest='linux'\n").unwrap();
        let release = crate::manager::tests::stage(
            dir.path(),
            "cli-v1.0.0",
            "relift-linux-x64",
            &[],
            b"#!/bin/sh\ntest \"$2\" = --json || exit 1\necho '{\"properties\":{}}'\n",
        );
        let index = dir.path().join("releases.json");
        crate::fixture_file(&index, serde_json::to_vec(&[release]).unwrap()).unwrap();
        let mut launcher = Launcher {
            components: crate::Manager::new(
                Some(dir.path().join("install")),
                index.to_str(),
                std::sync::Arc::new(crate::FileTransport),
            ),
            ..Default::default()
        };
        launcher.components.set_host("linux-x64");
        let ctx = egui::Context::default();
        let frame = |launcher: &mut Launcher, events| {
            let raw = egui::RawInput {
                events,
                ..Default::default()
            };
            let _ = crate::test_frame(&ctx, raw, |ui| {
                launcher.show(ui, &(), &mut Recorder::default());
            });
        };
        launcher.open_build_settings(&project);
        frame(&mut launcher, vec![]);
        assert!(launcher.source.is_none());
        assert!(launcher.components.views().is_empty(), "wait for consent");
        assert!(launcher.queue_open, "offer the existing component picker");
        for event in exit {
            frame(&mut launcher, vec![event.clone()]);
        }
        if !exit.is_empty() {
            assert!(!launcher.queue_open, "left the picker");
            assert!(launcher.source.is_none());
        }

        assert_eq!(launcher.components.download_cli_only(), 1);
        crate::manager::tests::settle(&mut launcher.components);
        let mut backend = crate::Backend::new(vec![], None);
        backend.select_cli(&launcher.components);
        launcher.relift = Some(backend.cli().expect("installed CLI").into());
        frame(&mut launcher, vec![]);
        assert!(!launcher.queue_open);
        if !exit.is_empty() {
            assert!(
                launcher.source.is_none(),
                "resumed after leaving the picker"
            );
            return;
        }
        let view = launcher.source.take().expect("resume build settings");
        assert_eq!(view.selection.unwrap().0, project);
        assert!(matches!(view.settings, Some(Ok(_))));
        assert!(view.review.is_none());
        frame(&mut launcher, vec![]);
        assert!(launcher.source.is_none(), "do not reopen after closing");
    }

    #[cfg(unix)]
    #[test]
    fn build_settings_resumes_once_after_cli_install() {
        build_settings_cli_install(&[]);
    }

    #[cfg(unix)]
    #[test]
    fn build_settings_waits_for_a_failed_runtime_only_when_requested_with_the_cli() {
        use crate::manager::tests::{release, settle, stage};
        for together in [false, true] {
            let (root, index) = release("settings-runtime");
            let mut releases: serde_json::Value =
                serde_json::from_slice(&std::fs::read(&index).unwrap()).unwrap();
            releases[0] = stage(
                &root,
                "cli-v1.0.0",
                "relift-linux-x64",
                &[],
                b"#!/bin/sh\necho '{\"properties\":{}}'\n",
            );
            crate::fixture_file(&index, serde_json::to_vec(&releases).unwrap()).unwrap();
            let runtime = root.join("runtime-gb-v1.0.0/runtime-gb.tar.zst");
            let bytes = std::fs::read(&runtime).unwrap();
            crate::fixture_file(&runtime, vec![0; bytes.len()]).unwrap();
            let project = root.join("project");
            std::fs::create_dir(&project).unwrap();
            crate::fixture_file(project.join("relift.toml"), b"[game]\nguest='linux'\n").unwrap();
            let mut launcher = Launcher {
                components: crate::Manager::new(
                    Some(root.join("install")),
                    Some(&index),
                    std::sync::Arc::new(crate::FileTransport),
                ),
                ..Default::default()
            };
            launcher.components.set_host("linux-x64");
            launcher.open_build_settings(&project);
            let mgr = &mut launcher.components;
            mgr.selection.guests.insert("gb".into());
            mgr.selection.hosts.insert("linux-x64".into());
            mgr.selection.cli = together;
            assert_eq!(mgr.download_selected(), 1 + usize::from(together));
            if !together {
                // No intervening tick: the first row remains in the same queue.
                assert_eq!(mgr.download_cli_only(), 1);
            }
            settle(mgr);
            let failed = mgr
                .views()
                .into_iter()
                .find(|v| matches!(v.state, crate::DownloadState::Failed(_)))
                .unwrap();
            launcher.relift = Some(mgr.installed_cli().unwrap().into());
            launcher.resume_build_settings();
            if together {
                assert!(launcher.queue_open && launcher.source.is_none());
                crate::fixture_file(runtime, bytes).unwrap();
                launcher.components.queue().retry(failed.id);
                settle(&mut launcher.components);
                launcher.resume_build_settings();
            }
            assert!(!launcher.queue_open, "joint request: {together}");
            let view = launcher.source.take().unwrap();
            assert_eq!(view.selection.unwrap().0, project);
            assert!(matches!(view.settings, Some(Ok(_))));
            std::fs::remove_dir_all(root).unwrap();
        }
    }

    #[cfg(unix)]
    #[test]
    fn build_settings_escape_cancels_deferred_request() {
        build_settings_cli_install(&[egui::Event::Key {
            key: Key::Escape,
            physical_key: Some(Key::Escape),
            pressed: true,
            repeat: false,
            modifiers: Default::default(),
        }]);
    }

    #[cfg(unix)]
    #[test]
    fn build_settings_back_cancels_deferred_request() {
        let pos = egui::pos2(130., 30.);
        let button = |pressed| egui::Event::PointerButton {
            pos,
            button: egui::PointerButton::Primary,
            pressed,
            modifiers: Default::default(),
        };
        build_settings_cli_install(&[egui::Event::PointerMoved(pos), button(true), button(false)]);
    }

    #[cfg(unix)]
    #[test]
    fn project_selection_existing_rebuild_uses_the_folder_without_import() {
        use std::os::unix::fs::PermissionsExt;
        let dir = tempfile::Builder::new()
            .prefix("existing project ")
            .tempdir()
            .unwrap();
        let manifest = dir.path().join("relift.toml");
        crate::fixture_file(&manifest, b"[game]\nguest='linux'\n").unwrap();
        let cli = dir.path().join("fixture cli");
        crate::fixture_file(
            &cli,
            br#"#!/bin/sh
case "$2" in
    --json) echo '{"properties":{}}' ;;
    --resources) test -f relift.toml && test "$5" -ef . || exit 1
        echo '{"cpus":2,"jobs":1,"job_bytes":1024,"logs":[],"tools":{}}' ;;
    *) exit 1 ;;
esac
"#,
        )
        .unwrap();
        std::fs::set_permissions(&cli, std::fs::Permissions::from_mode(0o700)).unwrap();
        for path in [dir.path(), manifest.as_path()] {
            let mut view = SourceView {
                relift: Some(cli.clone()),
                ..Default::default()
            };
            view.open_existing(
                &cli,
                path,
                &QueueEvent::Rebuild(String::new()),
                &crate::Manager::default(),
                None,
            )
            .unwrap();
            let request = view.review.unwrap().request;
            assert_eq!(request.project, dir.path());
            assert_eq!(request.commands.len(), 1);
            assert_eq!(request.commands[0][0], "build");
        }
    }

    #[cfg(unix)]
    enum BoundRom {
        Unchanged,
        Missing,
        Changed,
    }

    #[cfg(unix)]
    fn rebuild_with_bound_rom(state: BoundRom, scanned: bool) {
        use std::os::unix::fs::PermissionsExt;
        let dir = tempfile::tempdir().unwrap();
        let root = dir.path().canonicalize().unwrap();
        let project = root.join("project");
        let rom = root.join("selected.nds");
        let cli = root.join("fixture-cli");
        let manifest = project.join("relift.toml");
        let recipe = "[game]\nguest='nds'\nrom='cart.nds'\nrom_sha256='ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad'\n[[mods.bundled]]\nname='probe'\nsource='probe.c'\n";
        let bundled_source = project.join("probe.c");
        std::fs::create_dir(&project).unwrap();
        crate::fixture_file(&manifest, recipe).unwrap();
        crate::fixture_file(&bundled_source, b"int probe(void) { return 1; }\n").unwrap();
        crate::fixture_file(&rom, b"abc").unwrap();
        crate::fixture_file(
            &cli,
            br#"#!/bin/sh
case "$2" in
    --json) echo '{"properties":{}}' ;;
    --resources) echo '{"cpus":2,"jobs":1,"job_bytes":1024,"logs":[],"tools":{}}' ;;
    list) set -- $(cksum probe.c); printf '{"bundled":[{"name":"probe","hash":"%s"}]}\n' "$1" ;;
    *) exit 1 ;;
esac
"#,
        )
        .unwrap();
        std::fs::set_permissions(&cli, std::fs::Permissions::from_mode(0o700)).unwrap();

        let mut source = SourceView::default();
        source.select(project.clone());
        source.pick_original(rom.clone());
        let original = source.original.as_mut().unwrap();
        original.finish_check();
        let bindings = original.bindings();
        assert_eq!(bindings["game.rom"], rom);
        let mut inputs = crate::rebuild::Inputs::new(&project, "nds", None, None, vec![]).unwrap();
        inputs
            .set_reviewed_originals(&project, &bindings, &original.digests.hashes)
            .unwrap();
        crate::rebuild::Receipt::capture_with_originals(&cli, &project, inputs, &bindings)
            .unwrap()
            .publish(&project)
            .unwrap();
        drop(source);

        crate::fixture_file(&bundled_source, b"int probe(void) { return 2; }\n").unwrap();
        let receipt = crate::rebuild::load(&project).unwrap().unwrap();
        let reasons = receipt.reasons(&cli, &project, None).unwrap();
        assert_eq!(reasons, ["Bundled mods changed"]);
        match state {
            BoundRom::Unchanged => (),
            BoundRom::Missing => std::fs::remove_file(&rom).unwrap(),
            BoundRom::Changed => {
                crate::fixture_file(&rom, b"abd").unwrap();
            }
        }
        let components = crate::Manager::default();
        let mut view = SourceView::existing(
            &cli,
            &project,
            &QueueEvent::Rebuild(String::new()),
            &components,
            None,
        );
        view.game = "Fixture Board".into();
        if scanned {
            view.reasons = reasons;
        }
        let original = view
            .original
            .as_mut()
            .expect("check the previously bound ROM");
        original.finish_check();
        let available = matches!(state, BoundRom::Unchanged);
        assert_eq!(
            original.ready(),
            available,
            "validate the saved original path"
        );
        assert_eq!(view.original_prompt(), !available);

        let mut launcher = Launcher {
            source: Some(view),
            relift: Some(cli),
            components,
            ..Default::default()
        };
        let ctx = Context::default();
        let _ = crate::test_frame(&ctx, Default::default(), |ui| {
            launcher.show(ui, &(), &mut Recorder::default());
        });
        let frame = crate::test_frame(&ctx, Default::default(), |ui| {
            launcher.show(ui, &(), &mut Recorder::default());
        });
        let view = launcher.source.as_ref().unwrap();
        if available {
            let review = view.review.as_ref().expect("go directly to Review");
            assert_eq!(review.request.originals, bindings);
            assert_eq!(review.request.project, project);
            assert_eq!(review.request.commands[0][0], "build");
            let text = frame
                .shapes
                .iter()
                .filter_map(|s| match &s.shape {
                    egui::Shape::Text(t) => Some(t.galley.text()),
                    _ => None,
                })
                .collect::<Vec<_>>();
            assert!(text.contains(&"Review rebuild"), "{text:?}");
            let detail = if scanned {
                "Bundled mods changed. Keep the working build until the replacement succeeds."
            } else {
                "Keep the working build until the replacement succeeds."
            };
            assert!(text.contains(&detail), "{text:?}");
            assert!(text.contains(&"‹ Fixture Board"), "{text:?}");
        } else {
            assert!(view.review.is_none());
        }
        assert_eq!(std::fs::read_to_string(manifest).unwrap(), recipe);
    }

    #[cfg(unix)]
    #[test]
    fn rebuild_reuses_bound_rom_after_project_edit() {
        rebuild_with_bound_rom(BoundRom::Unchanged, true);
    }

    #[cfg(unix)]
    #[test]
    fn rebuild_with_bound_rom_and_no_scan_does_not_invent_a_reason() {
        rebuild_with_bound_rom(BoundRom::Unchanged, false);
    }

    #[cfg(unix)]
    #[test]
    fn rebuild_prompts_for_a_missing_bound_rom() {
        rebuild_with_bound_rom(BoundRom::Missing, true);
    }

    #[cfg(unix)]
    #[test]
    fn rebuild_prompts_for_a_changed_bound_rom() {
        rebuild_with_bound_rom(BoundRom::Changed, true);
    }

    #[test]
    fn raw_library_selection_never_starts_a_game_project() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("counter.so");
        crate::fixture_file(&path, b"\x7fELF").unwrap();
        let mut view = SourceView::default();
        view.select(path);
        assert_eq!(view.selected_guest(), Some("library"));
        let (_, info) = view.selection.unwrap();
        assert_eq!(info.selected(Some("linux")), Some("library"));
        assert!(!info.is_project);
        assert!(!dir.path().join("relift.toml").exists());
    }

    #[cfg(unix)]
    #[test]
    fn direct_library_does_not_suggest_a_linked_interface() {
        let dir = tempfile::tempdir().unwrap();
        let source = dir.path().join("demo.so");
        let other = dir.path().join("other.toml");
        crate::fixture_file(&source, b"\x7fELF").unwrap();
        crate::fixture_file(&other, b"namespace='demo'\n[exports]\nadd='u64(u64)'\n").unwrap();
        std::os::unix::fs::symlink(other, dir.path().join("api.toml")).unwrap();
        let mut view = SourceView::default();
        view.select(source);
        assert!(view.interface.is_empty());
    }

    #[cfg(unix)]
    #[test]
    fn direct_library_bindings_are_local_to_the_verified_import() {
        use std::os::unix::fs::PermissionsExt;
        let dir = tempfile::tempdir().unwrap();
        let source = dir.path().join("demo.so");
        let abi = dir.path().join("api.toml");
        let cli = dir.path().join("fixture cli");
        crate::fixture_file(&source, b"\x7fELF").unwrap();
        crate::fixture_file(&abi, b"namespace='demo'\n[exports]\nadd='u64(u64)'\n").unwrap();
        crate::fixture_file(
            &cli,
            br#"#!/bin/sh
if [ "$1" = settings ] && [ "$2" = --resources ] && [ "$3" = host ]; then
    while [ "$#" -gt 2 ]; do shift; done
    if [ -f relift.toml ] || [ "$1" != --config ] || [ ! -f "$2" ]; then
        printf '%s\n' 'library preflight must use the project configuration outside its working directory' >&2
        exit 1
    fi
    printf '%s\n' '{"available_bytes":8589934592,"cpus":1,"jobs":1,"job_bytes":1073741824,"logs":[],"tools":{}}'
    exit
fi
root=$6 abi=$5 namespace=demo
case "$PWD" in
    */wrong-root/*) root=$6.other ;;
    */wrong-abi/*) abi=$5.other ;;
    */wrong-namespace/*) namespace=other ;;
esac
printf '[library]\nnamespace="%s"\nguest="linux"\nroot="%s"\nabi="%s"\n' "$namespace" "$root" "$abi" > relift.toml
"#,
        )
        .unwrap();
        std::fs::set_permissions(&cli, std::fs::Permissions::from_mode(0o700)).unwrap();
        // Even valid lookalikes must not inherit the user's choices.
        for (original, name) in [(&source, "demo.so.other"), (&abi, "api.toml.other")] {
            crate::fixture_file(dir.path().join(name), std::fs::read(original).unwrap()).unwrap();
        }
        for case in ["wrong-root", "wrong-abi", "wrong-namespace"] {
            let mut view = SourceView {
                library: Some(dir.path().join(case)),
                relift: Some(cli.clone()),
                ..Default::default()
            };
            view.select(source.clone());
            view.open_library(&source);
            assert!(view.review.is_none(), "{case}");
            assert!(view.error.is_some(), "{case}");
        }
        let mut view = SourceView {
            library: Some(dir.path().to_owned()),
            relift: Some(cli),
            ..Default::default()
        };
        view.select(source.clone());
        view.open_library(&source);
        view.original.as_mut().unwrap().finish_check();
        view.finish_library();
        let ctx = egui::Context::default();
        install_fonts(&ctx);
        let manager = crate::Manager::default();
        let mut queue = Recorder::default();
        let draw = |view: &mut SourceView, queue: &mut Recorder, events| {
            crate::test_frame(
                &ctx,
                egui::RawInput {
                    screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(960., 640.))),
                    events,
                    ..Default::default()
                },
                |ui| view.show(ui, ui.max_rect(), queue, &manager),
            )
        };
        let text_center = |out: &egui::FullOutput, label: &str| {
            out.shapes.iter().rev().find_map(|s| match &s.shape {
                egui::Shape::Text(t) if t.galley.text() == label => {
                    Some(t.pos + t.galley.size() / 2.)
                }
                _ => None,
            })
        };
        let click = |view: &mut SourceView, queue: &mut Recorder, out: &egui::FullOutput, label| {
            let pos = visible_text_center(out, label).unwrap_or_else(|| {
                draw(view, queue, scroll_wizard_to_end(pos2(760., 460.)));
                visible_text_center(&draw(view, queue, vec![]), label).unwrap()
            });
            for pressed in [true, false] {
                draw(
                    view,
                    queue,
                    vec![
                        egui::Event::PointerMoved(pos),
                        egui::Event::PointerButton {
                            pos,
                            button: egui::PointerButton::Primary,
                            pressed,
                            modifiers: egui::Modifiers::NONE,
                        },
                    ],
                );
            }
        };
        let out = draw(&mut view, &mut queue, vec![]);
        assert!(
            text_center(&out, "Library settings").is_some(),
            "verified native import skipped Library settings"
        );
        assert!(text_center(&out, "Review your build").is_none());
        click(&mut view, &mut queue, &out, "Continue");
        let out = draw(&mut view, &mut queue, vec![]);
        assert!(text_center(&out, "First build").is_some());
        assert!(text_center(
            &out,
            "Enabled mods are applied when you first build the game."
        )
        .is_some());
        click(&mut view, &mut queue, &out, "Continue");
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(5);
        let out = loop {
            let out = draw(&mut view, &mut queue, vec![]);
            if text_center(&out, "Concurrent jobs").is_some() {
                break out;
            }
            if let Some(Err(error)) = &view.resources {
                panic!("{error}");
            }
            assert!(
                std::time::Instant::now() < deadline,
                "library resources did not load"
            );
            std::thread::yield_now();
        };
        click(&mut view, &mut queue, &out, "Continue");
        let out = draw(&mut view, &mut queue, vec![]);
        assert!(text_center(&out, "Review your build").is_some());
        assert!(queue.0.is_empty());
        let request = view.review.take().expect("review direct import").request;
        assert_eq!(request.commands, [vec!["build", "--jobs", "1"]]);
        assert!(request.inputs.as_ref().unwrap().reviewed_files);
        assert_eq!(request.originals.len(), 2);
        assert_eq!(
            request.originals["library.root"],
            source.canonicalize().unwrap()
        );
        assert_eq!(
            request.originals["library.abi"],
            abi.canonicalize().unwrap()
        );
        view.select(request.project);
        let original = view.original.as_mut().expect("reopen must require picks");
        original.finish_check();
        assert!(!original.ready());
        assert!(original.bindings().is_empty());
    }

    #[test]
    #[ignore = "requires RELIFT_LIBRARY_CLI and the counter fixture in RELIFT_LIBRARY_PROJECT"]
    fn import_library_from_binary_and_adjacent_interface() {
        let src = PathBuf::from(std::env::var_os("RELIFT_LIBRARY_PROJECT").unwrap());
        let lib = tempfile::tempdir().unwrap();
        let mut view = SourceView {
            library: Some(lib.path().to_owned()),
            relift: std::env::var_os("RELIFT_LIBRARY_CLI").map(Into::into),
            ..Default::default()
        };
        let file = src.join("counter.so");
        view.select(file.clone());
        view.open_library(&file);
        view.original.as_mut().unwrap().finish_check();
        view.finish_library();
        let request = &view.review.as_ref().expect("import failed").request;
        assert_eq!(request.title, "demo");
        assert!(request.project.starts_with(lib.path()));
        assert_eq!(request.library.as_ref().unwrap().root, file);
        assert!(request.project.join("relift.toml").exists());
        view.review = None;
        view.open_library(&file);
        assert!(view.review.is_none(), "never overwrite an existing project");
    }

    #[cfg(target_os = "linux")]
    #[test]
    #[ignore = "set RELIFT_TEST_CLI to a trusted current relift executable"]
    fn switching_sources_rechecks_the_cli_packaging_capability() {
        let cli = PathBuf::from(std::env::var_os("RELIFT_TEST_CLI").unwrap())
            .canonicalize()
            .unwrap();
        let mut view = SourceView {
            relift: Some(cli.clone()),
            ..Default::default()
        };
        let manager = crate::Manager::default();
        let root = tempfile::tempdir().unwrap();
        for (guest, preference, expected) in [
            ("n64", "always", "never"),
            ("gb", "always", "always"),
            ("linux", "always", "never"),
            ("nds", "always", "always"),
            ("gb", "never", "never"),
        ] {
            let project = root.path().join(format!("{guest}-{preference}"));
            std::fs::create_dir(&project).unwrap();
            let manifest = format!(
                "cache-dir='cache'\n[game]\nguest='{guest}'\n[package]\nappimage='{preference}'\n"
            );
            crate::fixture_file(project.join("relift.toml"), manifest.as_bytes()).unwrap();
            view.select(project.clone());
            let (path, info) = view.selection.as_ref().unwrap();
            assert_eq!(info.detected, Some(guest));
            let settings =
                settings_view::open_step(Some(&cli), None, path, info, info.detected, None)
                    .unwrap();
            assert_eq!(settings.appimage(), preference == "always");
            view.settings = Some(Ok(settings));
            view.review_project(&manager);
            let resources = view.resources.as_ref().unwrap().as_ref().unwrap();
            let review = view.review.as_ref().unwrap();
            assert_eq!(review.request.project, project);
            let build = review.request.commands.last().unwrap();
            assert!(
                build
                    .windows(2)
                    .any(|pair| pair == ["--package.appimage", expected]),
                "{guest}: {build:?}"
            );
            assert_eq!(
                resources.missing().iter().any(|s| s == "AppImage runtime"),
                expected == "always",
                "{guest}"
            );
        }
    }

    #[test]
    fn rebuild_stops_in_settings_without_a_ready_target() {
        let path = std::env::current_exe().unwrap();
        let info = inspect_source(&path).unwrap();
        let mut view = SourceView {
            selection: Some((path, info)),
            relift: Some("unneeded".into()),
            settings: Some(Ok(Default::default())),
            ..Default::default()
        };
        view.review_project(&crate::Manager::default());
        assert!(view.resources.is_none() && view.review.is_none());
    }

    #[test]
    fn folder_rebuild_opens_a_library_review_not_game_settings() {
        let dir = tempfile::tempdir().unwrap();
        crate::fixture_file(
            dir.path().join("relift.toml"),
            b"[library]\nnamespace='adder'\nguest='linux'\nroot='libadder.so'\nabi='abi.toml'\n",
        )
        .unwrap();
        crate::fixture_file(dir.path().join("libadder.so"), b"\x7fELF").unwrap();
        crate::fixture_file(
            dir.path().join("abi.toml"),
            b"namespace='adder'\n[exports]\nadd='u64(u64)'\n",
        )
        .unwrap();
        let mut view =
            SourceView::library_project(crate::addons::Project::open(dir.path()).unwrap(), None);
        view.original.as_mut().unwrap().finish_check();
        view.finish_library();
        let request = &view.review.expect("library review").request;
        assert!(request.inputs.as_ref().unwrap().reviewed_files);
        assert!(request.library.is_some());
        assert_eq!(request.commands, vec![vec!["build"]]);
    }

    #[test]
    #[cfg(all(target_os = "linux", target_arch = "x86_64"))]
    fn identified_source_enables_continue() {
        let ctx = Context::default();
        let mut launcher = Launcher {
            source: Some(Default::default()),
            ..Default::default()
        };
        let mut draw = |files| {
            let raw = egui::RawInput {
                dropped_files: files,
                screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(960., 900.))),
                ..Default::default()
            };
            let frame = crate::test_frame(&ctx, raw, |ui| {
                launcher.show(ui, &(), &mut Recorder::default())
            });
            let at = visible_text_center(&frame, "Continue").unwrap();
            frame.shapes.into_iter().any(|s| {
                matches!(s.shape, egui::Shape::Rect(r) if r.rect.contains(at) && r.fill == tone_accent())
            })
        };
        assert!(!draw(vec![]));
        draw(vec![crate::fixture_drop(std::env::current_exe().unwrap())]);
        assert!(draw(vec![]));
    }

    #[test]
    #[cfg(target_os = "linux")]
    fn first_review_paints_mock_copy_and_leaves_the_busy_queue_label() {
        let dir = tempfile::tempdir().unwrap();
        let manifest = dir.path().join("relift.toml");
        crate::fixture_file(
            &manifest,
            b"[game]\nguest='nds'\ntitle='Lake Circuit'\ngame=false\n",
        )
        .unwrap();
        let info = inspect_source(dir.path()).unwrap();
        let settings = settings_view::SettingsView::new(vec![], Some(dir.path())).unwrap();
        let resources = resources_view::Resources::from_output(
            &crate::platform::CliOutput {
                code: Some(0),
                stdout: br#"{"appimage_supported":false,"cpus":2,"jobs":1,"job_bytes":104857600,"logs":[],"tools":{}}"#.into(),
                ..Default::default()
            },
            &settings,
        ).unwrap();
        let ctx = Context::default();
        install_fonts(&ctx);
        let mut launcher = Launcher {
            relift: Some(std::env::current_exe().unwrap()),
            source: Some(SourceView {
                selection: Some((dir.path().to_owned(), info)),
                settings: Some(Ok(settings)),
                resources: Some(Ok(resources)),
                ..Default::default()
            }),
            ..Default::default()
        };
        let mut backend = crate::Backend::new(vec![], None);
        let draw = |launcher: &mut Launcher, backend: &mut crate::Backend, events| {
            crate::test_frame(
                &ctx,
                egui::RawInput {
                    screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(1280., 800.))),
                    events,
                    ..Default::default()
                },
                |ui| launcher.show(ui, &(), backend),
            )
            .shapes
            .into_iter()
            .filter_map(|s| match s.shape {
                egui::Shape::Text(t) if s.clip_rect.contains_rect(t.visual_bounding_rect()) => {
                    Some((
                        t.galley.text().to_owned(),
                        t.visual_bounding_rect().center(),
                    ))
                }
                _ => None,
            })
            .collect::<Vec<_>>()
        };
        let frame = draw(&mut launcher, &mut backend, vec![]);
        let at = frame.iter().find(|(s, _)| s == "Continue").unwrap().1;
        let click = |pressed| egui::Event::PointerButton {
            pos: at,
            button: egui::PointerButton::Primary,
            pressed,
            modifiers: Default::default(),
        };
        draw(
            &mut launcher,
            &mut backend,
            vec![egui::Event::PointerMoved(at), click(true), click(false)],
        );
        let drawn = draw(&mut launcher, &mut backend, vec![]);
        let locate = |text: &str| {
            drawn
                .iter()
                .find_map(|(s, p)| (s == text && (text != "Source" || p.x > 230.)).then_some(*p))
                .unwrap_or_else(|| panic!("missing {text:?}: {drawn:?}"))
        };
        locate("No changes have been made.");
        locate("Game features");
        locate("Off");
        locate(&format!(
            "{} · Use existing relift.toml",
            review::short_path(dir.path())
        ));
        assert!(
            drawn
                .iter()
                .any(|(s, _)| s.starts_with("Linux ") && s.ends_with(" executable")),
            "{drawn:?}"
        );
        assert!(!drawn
            .iter()
            .any(|(s, _)| matches!(s.as_str(), "Output" | "Build type" | "Program features")));
        let stride = locate("Project").y - locate("Source").y;
        assert!((66.0..=74.0).contains(&stride), "row stride: {stride}");
        draw(
            &mut launcher,
            &mut backend,
            scroll_wizard_to_end(pos2(840., 600.)),
        );
        let at_footer = draw(&mut launcher, &mut backend, vec![]);
        assert!(at_footer.iter().any(|(s, _)| s == "Start build"));
        backend
            .queue()
            .lock()
            .unwrap()
            .enqueue("Other build", "", &[], &[]);
        let busy = draw(&mut launcher, &mut backend, vec![]);
        assert!(busy.iter().any(|(s, _)| s == "Add to queue"));
        assert!(!busy.iter().any(|(s, _)| s == "Start build"));
    }

    #[test]
    #[cfg(all(target_os = "linux", target_arch = "x86_64"))]
    #[ignore = "set RELIFT_GBC to a real .gbc dump and RELIFT_BINARY to relift"]
    fn continue_opens_settings_and_back_keeps_the_source() {
        walk_gb_builder(None);
    }

    #[test]
    #[cfg(all(target_os = "linux", target_arch = "x86_64"))]
    #[ignore = "set RELIFT_GBC, RELIFT_BINARY and RELIFT_TEST_APPIMAGE_RUNTIME (pinned x86_64 loader)"]
    fn check_again_accepts_the_pinned_appimage_runtime() {
        walk_gb_builder(Some(
            std::env::var_os("RELIFT_TEST_APPIMAGE_RUNTIME")
                .expect("RELIFT_TEST_APPIMAGE_RUNTIME")
                .into(),
        ));
    }

    #[cfg(all(target_os = "linux", target_arch = "x86_64"))]
    fn walk_gb_builder(loader: Option<PathBuf>) {
        struct Loader(PathBuf);
        impl crate::Transport for Loader {
            fn open(&self, url: &str, start: u64) -> Result<Box<dyn std::io::Read + Send>, String> {
                assert!(url.ends_with("/runtime-x86_64"));
                assert_eq!(start, 0);
                Ok(Box::new(std::fs::File::open(&self.0).unwrap()))
            }
        }
        let consent = std::cell::Cell::new(None);
        let footer_positions = std::cell::Cell::new((None, None));
        let downloads = std::cell::Cell::new(0);
        let ctx = Context::default();
        let root = tempfile::tempdir().unwrap();
        let lib = root.path().join("library");
        let mut launcher = Launcher {
            source: Some(Default::default()),
            library_root: Some(lib.clone()),
            relift: Some(
                std::env::var_os("RELIFT_BINARY")
                    .expect("RELIFT_BINARY")
                    .into(),
            ),
            ..Default::default()
        };
        if let Some(file) = &loader {
            launcher.components =
                crate::Manager::new(None, None, std::sync::Arc::new(Loader(file.clone())));
        }
        let exe = std::path::PathBuf::from(std::env::var_os("RELIFT_GBC").expect("RELIFT_GBC"));
        let name = exe.file_name().unwrap().to_string_lossy().into_owned();
        let mut backend = crate::Backend::new(vec![lib.clone()], Some("/usr/bin/false".into()));
        let queue = backend.queue();
        let executable_only = std::cell::Cell::new(false);
        let mut frame = |files: Vec<egui::DroppedFileHandle>, events: Vec<egui::Event>| {
            if executable_only.take() {
                launcher.source.as_mut().unwrap().choose_executable_only();
            }
            let screen_rect = Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(960., 1180.)));
            let raw = egui::RawInput {
                dropped_files: files,
                events,
                screen_rect,
                ..Default::default()
            };
            let mut output =
                crate::test_frame(&ctx, raw, |ui| launcher.show(ui, &(), &mut backend));
            let deadline = web_time::Instant::now() + std::time::Duration::from_secs(5);
            while launcher.source.as_ref().is_some_and(SourceView::waiting) {
                assert!(web_time::Instant::now() < deadline, "preflight timed out");
                let idle = egui::RawInput {
                    screen_rect,
                    ..Default::default()
                };
                output = crate::test_frame(&ctx, idle, |ui| launcher.show(ui, &(), &mut backend));
            }
            downloads.set(launcher.components.views().len());
            consent.set(None);
            footer_positions.set((
                visible_text_center(&output, "Back"),
                ["Continue", "Check again", "Start build", "Add to queue"]
                    .into_iter()
                    .find_map(|label| visible_text_center(&output, label)),
            ));
            output
                .shapes
                .into_iter()
                .filter_map(|s| match s.shape {
                    egui::Shape::Text(t) => {
                        if t.galley.text() == "Download" && t.pos.x > 240. {
                            consent.set(Some(t.visual_bounding_rect().center()));
                        }
                        Some(t.galley.text().to_owned())
                    }
                    _ => None,
                })
                .collect::<Vec<_>>()
                .join("\n")
        };
        let click = |at: egui::Pos2| {
            let press = |pressed| egui::Event::PointerButton {
                pos: at,
                button: egui::PointerButton::Primary,
                pressed,
                modifiers: Default::default(),
            };
            vec![egui::Event::PointerMoved(at), press(true), press(false)]
        };
        let footer = |left| {
            let (back, next) = footer_positions.get();
            click(if left { back } else { next }.expect("visible wizard footer control"))
        };
        frame(vec![], vec![]);
        frame(vec![crate::fixture_drop(exe.clone())], vec![]);
        frame(vec![], footer(false));
        let settings = frame(vec![], vec![]);
        assert!(settings.contains("Build settings"), "{settings}");
        assert!(
            settings.contains("Step 2 of 8")
                && settings.contains("Mods")
                && settings.contains("Download"),
            "{settings}"
        );
        assert!(
            settings.contains("Project folder") && settings.contains("Build type"),
            "{settings}"
        );
        assert!(
            !settings.contains("cache-dir") && !settings.contains("jobs"),
            "{settings}"
        );
        frame(vec![], footer(false));
        let mods = frame(vec![], vec![]);
        for label in [
            "Step 3 of 8",
            "Download",
            "+ Import file",
            "Load order",
            "No pending changes",
        ] {
            assert!(mods.contains(label), "{mods}");
        }
        let project = std::fs::read_dir(&lib)
            .unwrap()
            .next()
            .unwrap()
            .unwrap()
            .path();
        let manifest = project.join("relift.toml");
        crate::fixture_file(&manifest, b"cache-dir = '.nav-cache'\n").unwrap();
        frame(vec![], footer(false));
        let cold = frame(vec![], vec![]);
        assert!(
            cold.contains("Step 4 of 8") && cold.contains("AppImage runtime"),
            "{cold}"
        );
        frame(vec![], footer(false));
        let missing = frame(vec![], vec![]);
        for label in ["Step 5 of 8", "Packaging tool", "Missing: AppImage runtime"] {
            assert!(missing.contains(label), "{missing}");
        }
        assert!(!missing.contains("Start build") && !missing.contains("Add to queue"));
        frame(vec![], footer(false));
        let download = frame(vec![], vec![]);
        for label in [
            "Step 6 of 8",
            "Download build tools",
            "AppImage runtime",
            "Check again",
        ] {
            assert!(download.contains(label), "{download}");
        }
        frame(vec![], footer(false));
        assert!(frame(vec![], vec![]).contains("Download build tools"));
        assert!(queue.lock().unwrap().jobs().is_empty());
        if let Some(loader) = &loader {
            // Check again must not trust a corrupt file or consent to its replacement.
            // Only the component Download click authorizes the pinned bytes.
            let pin: serde_json::Value = serde_json::from_str(include_str!(
                "../../../relift/licenses/appimage-runtime/manifest.json"
            ))
            .unwrap();
            let destination = project
                .join(".nav-cache/sdk/appimage-runtime")
                .join(pin["release_tag"].as_str().unwrap())
                .join(std::env::consts::ARCH);
            std::fs::create_dir_all(destination.parent().unwrap()).unwrap();
            crate::fixture_file(&destination, b"not a loader").unwrap();
            frame(vec![], footer(false));
            assert!(frame(vec![], vec![]).contains("Download build tools"));
            let deadline = web_time::Instant::now() + std::time::Duration::from_secs(5);
            loop {
                let preview = frame(vec![], vec![]);
                assert_eq!(downloads.get(), 0);
                assert_eq!(std::fs::read(&destination).unwrap(), b"not a loader");
                if let Some(at) = consent.get() {
                    assert!(preview.contains("/runtime-x86_64"), "{preview}");
                    frame(vec![], click(at));
                    break;
                }
                assert!(
                    web_time::Instant::now() < deadline,
                    "no explicit Download offer: {preview}"
                );
            }
            loop {
                let status = frame(vec![], vec![]);
                if status.contains("Installed. Choose Check again.") {
                    assert_eq!(
                        std::fs::read(&destination).unwrap(),
                        std::fs::read(loader).unwrap()
                    );
                    break;
                }
                assert!(web_time::Instant::now() < deadline, "{status}");
            }
            assert_eq!(downloads.get(), 1);
            frame(vec![], footer(false));
            let ready = frame(vec![], vec![]);
            assert!(
                ready.contains("Ready offline") && !ready.contains("Download"),
                "{ready}"
            );
            assert!(queue.lock().unwrap().jobs().is_empty());
            frame(vec![], footer(true));
        } else {
            for label in [
                "Review your build",
                "Build resources",
                "Load order",
                "Build settings",
            ] {
                frame(vec![], footer(true));
                let back = frame(vec![], vec![]);
                assert!(back.contains(label), "{back}");
            }
            executable_only.set(true);
            frame(vec![], footer(false));
            frame(vec![], vec![]);
            frame(vec![], footer(false));
        }
        let resources = frame(vec![], vec![]);
        for label in [
            "Step 4 of 7",
            "Build resources",
            "RAM budget",
            "Concurrent jobs",
            "Runtime and toolchain",
        ] {
            assert!(resources.contains(label), "{resources}");
        }
        frame(vec![], footer(false));
        let review = frame(vec![], vec![]);
        assert_eq!(
            review.contains("Packaging tool"),
            loader.is_some(),
            "{review}"
        );
        assert!(!review.lines().any(|line| line == "Output"), "{review}");
        let format = if loader.is_some() {
            "AppImage"
        } else {
            "executable"
        };
        assert!(
            review.contains(&format!("Linux x86-64 {format}")),
            "{review}"
        );
        for label in [
            "Step 5 of 7",
            "Start build",
            "No changes have been made.",
            "Game features",
            "Build tools",
            "Ready offline",
            "Show CLI commands",
            &name,
        ] {
            assert!(review.contains(label), "{review}");
        }
        frame(vec![], footer(false));
        let build = frame(vec![], vec![]);
        assert!(build.contains("Step 6 of 7"), "{build}");
        {
            let jobs = queue.lock().unwrap();
            assert_eq!(jobs.jobs().len(), 1);
            let job = &jobs.jobs()[0];
            assert!(job
                .invocation()
                .windows(2)
                .any(|w| w == ["--target", "host"]));
            assert!(job.invocation().iter().any(|s| s == "--jobs"));
        }
        let deadline = web_time::Instant::now() + std::time::Duration::from_secs(5);
        while !matches!(
            queue.lock().unwrap().jobs()[0].state(),
            crate::JobState::Failed(_)
        ) {
            assert!(web_time::Instant::now() < deadline);
            std::thread::yield_now();
        }
        assert!(frame(vec![], vec![]).contains("Build failed"));
        frame(vec![], footer(true));
        assert!(frame(vec![], vec![]).contains("Review your build"));
        frame(vec![], footer(true));
        assert!(frame(vec![], vec![]).contains("Build resources"));
        frame(vec![], footer(true));
        assert!(frame(vec![], vec![]).contains("Load order"));
        frame(vec![], footer(true));
        assert!(frame(vec![], vec![]).contains("Build settings"));
        let original = std::fs::read(&manifest).unwrap();
        relift_cache::write_if_changed(
            &manifest,
            b"cache-dir = '.nav-cache'\n[toolchain]\nninja = \"missing-ninja-fixture\"\n",
        )
        .unwrap();
        frame(vec![], footer(false));
        frame(vec![], vec![]);
        frame(vec![], footer(false));
        frame(vec![], vec![]);
        frame(vec![], footer(false));
        let missing = frame(vec![], vec![]);
        assert!(
            missing.contains("Missing: Ninja") && !missing.contains("Start build"),
            "{missing}"
        );
        frame(vec![], footer(false));
        let download = frame(vec![], vec![]);
        assert!(
            download.contains("Download build tools") && download.contains("Check again"),
            "{download}"
        );
        relift_cache::write_if_changed(&manifest, &original).unwrap();
        frame(vec![], footer(false));
        let ready = frame(vec![], vec![]);
        assert!(
            ready.contains("Start build") && !ready.contains("Download"),
            "{ready}"
        );
        assert_eq!(queue.lock().unwrap().jobs().len(), 1);
        for _ in 0..4 {
            frame(vec![], footer(true));
            frame(vec![], vec![]);
        }
        let source = frame(vec![], vec![]);
        assert!(
            source.contains("Choose a source") && source.contains(&name),
            "{source}"
        );
        let made: Vec<_> = std::fs::read_dir(&lib).unwrap().flatten().collect();
        assert_eq!(made.len(), 1, "one project folder");
        assert!(made[0].path().join("relift.toml").is_file());
        std::fs::remove_dir_all(&lib).unwrap();
    }

    #[test]
    #[cfg(all(target_os = "linux", target_arch = "x86_64"))]
    fn continue_uses_the_detected_program_filename_when_it_has_no_title() {
        let ctx = Context::default();
        let fixture = tempfile::tempdir().unwrap();
        let lib = fixture.path().join("library");
        let source = fixture.path().join("demo-elf");
        relift_cache::write_if_changed(
            &source,
            &std::fs::read(std::env::current_exe().unwrap()).unwrap(),
        )
        .unwrap();
        let mut launcher = Launcher {
            source: Some(Default::default()),
            library_root: Some(lib.clone()),
            ..Default::default()
        };
        let mut frame = |files: Vec<egui::DroppedFileHandle>, events: Vec<egui::Event>| {
            let raw = egui::RawInput {
                dropped_files: files,
                events,
                screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(960., 900.))),
                ..Default::default()
            };
            crate::test_frame(&ctx, raw, |ui| {
                launcher.show(ui, &(), &mut Recorder::default())
            })
        };
        frame(vec![], vec![]);
        frame(vec![crate::fixture_drop(source)], vec![]);
        let at = visible_text_center(&frame(vec![], vec![]), "Continue").unwrap();
        let press = |pressed| egui::Event::PointerButton {
            pos: at,
            button: egui::PointerButton::Primary,
            pressed,
            modifiers: Default::default(),
        };
        frame(vec![], vec![egui::Event::PointerMoved(at)]);
        frame(
            vec![],
            vec![egui::Event::PointerMoved(at), press(true), press(false)],
        );
        let shown = frame(vec![], vec![])
            .shapes
            .iter()
            .filter_map(|shape| match &shape.shape {
                egui::Shape::Text(text) => Some(text.galley.text()),
                _ => None,
            })
            .collect::<Vec<_>>()
            .join("\n");
        assert!(lib.join("demo-elf/relift.toml").is_file(), "{shown}");
        assert!(!shown.contains("No title found"), "{shown}");
    }

    #[test]
    fn source_drop_shows_real_evidence_and_replaces_stale_selection() {
        let ctx = Context::default();
        let mut launcher = Launcher {
            source: Some(Default::default()),
            ..Default::default()
        };
        let mut render = |paths: &[std::path::PathBuf]| {
            let raw = egui::RawInput {
                screen_rect: Some(egui::Rect::from_min_size(
                    egui::Pos2::ZERO,
                    Vec2::new(960., 640.),
                )),
                dropped_files: paths
                    .iter()
                    .map(|path| crate::fixture_drop(path.clone()))
                    .collect(),
                ..Default::default()
            };
            crate::test_frame(&ctx, raw, |ui| {
                launcher.show(ui, &(), &mut Recorder::default())
            })
            .shapes
            .into_iter()
            .filter_map(|s| match s.shape {
                egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
                _ => None,
            })
            .collect::<Vec<_>>()
            .join("\n")
        };
        let path = std::path::PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("Cargo.toml");
        let info = crate::inspect_source(&path).unwrap();
        let empty = render(&[]);
        assert!(empty.contains("Select a file, folder or Git repository"));
        render(std::slice::from_ref(&path));
        let shown = render(&[]);
        assert!(
            shown.contains("Cargo.toml") && shown.contains(&info.evidence),
            "{shown}"
        );
        render(&[path.clone(), path.clone()]);
        let error = render(&[]);
        assert!(error.contains("Drop one file or folder") && !error.contains(&info.evidence));
        render(&[path.join("missing")]);
        assert!(render(&[]).contains("Cannot read source"));
    }

    #[test]
    fn ds_options_replace_wizard_navigation_until_escape_returns_to_mods() {
        for size in [vec2(1006., 645.), vec2(390., 844.)] {
            let dir = tempfile::tempdir().unwrap();
            crate::fixture_file(
                dir.path().join("relift.toml"),
                "[game]\nguest='nds'\ntitle='Game'\n[[mods.bundled]]\nname='s'\n",
            )
            .unwrap();
            let mut view = SourceView::default();
            view.select(dir.path().to_owned());
            view.settings = Some(settings_view::SettingsView::new(vec![], None));
            let mut mods = mods_view::test_view(dir.path());
            mods.model.guest = "nds".into();
            mods.catalog[0].options.truncate(1);
            mods.options = Some(0);
            view.mods = Some(Ok(mods));
            let mut launcher = Launcher {
                source: Some(view),
                ..Default::default()
            };
            let ctx = Context::default();
            install_fonts(&ctx);
            let mut draw = |events| {
                let raw = egui::RawInput {
                    screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, size)),
                    events,
                    ..Default::default()
                };
                crate::test_frame(&ctx, raw, |ui| {
                    launcher.show(ui, &(), &mut Recorder::default())
                })
                .shapes
                .into_iter()
                .filter_map(|s| match s.shape {
                    egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
                    _ => None,
                })
                .collect::<Vec<_>>()
            };
            let options = draw(vec![]);
            for label in ["Shadows options", "Step 3 of 7", "‹ Mods", "Done"] {
                assert!(options.iter().any(|s| s == label), "{options:?}");
            }
            for label in ["‹ Library", "Back", "Start over", "Continue"] {
                assert!(!options.iter().any(|s| s == label), "{options:?}");
            }
            draw(vec![egui::Event::Key {
                key: Key::Escape,
                physical_key: Some(Key::Escape),
                pressed: true,
                repeat: false,
                modifiers: Default::default(),
            }]);
            let list = draw(vec![]);
            for label in [
                "Bundled mods",
                "Step 3 of 7",
                "‹ Library",
                "Back",
                "Start over",
                "Continue",
            ] {
                assert!(list.iter().any(|s| s == label), "{list:?}");
            }
        }
    }

    fn original_fixture(recipe: &[u8]) -> (SourceView, crate::platform::MemFiles) {
        use crate::platform::{Files, MemFiles};
        let files = MemFiles::default();
        let manifest = std::path::Path::new("shared/relift.toml");
        files.write(manifest, recipe).unwrap();
        let mut view = SourceView::with_services(crate::platform::Services {
            files: std::sync::Arc::new(files.clone()),
            ..Default::default()
        });
        view.select(manifest.into());
        (view, files)
    }

    #[test]
    fn original_path_select_is_fully_painted_above_the_footer() {
        let sizes = [vec2(1006., 645.), vec2(1280., 800.), vec2(390., 844.)];
        for size in sizes {
            let (mut source, _) = original_fixture(
                b"[game]\nguest='nds'\nrom='pixels.nds'\nrom_sha256='ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad'\n",
            );
            let original = source.original.as_mut().unwrap();
            original.finish_check();
            original.picking = true;
            let ctx = Context::default();
            install_fonts(&ctx);
            let mut launcher = Launcher {
                source: Some(source),
                ..Default::default()
            };
            let frame = crate::test_frame(
                &ctx,
                egui::RawInput {
                    screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, size)),
                    ..Default::default()
                },
                |ui| launcher.show(ui, &(), &mut Recorder::default()),
            );
            assert!(
                frame.shapes.iter().any(|s| {
                    matches!(&s.shape, egui::Shape::Text(t) if t.galley.text() == "Select"
                    && s.clip_rect.contains_rect(t.galley.rect.translate(t.pos.to_vec2())))
                }),
                "Select is outside the content clip at {size:?}"
            );
        }
    }

    #[test]
    fn project_without_input_declarations_does_not_prompt() {
        let (view, _) = original_fixture(b"[game]\nguest='linux'\n");
        assert!(view.selection.as_ref().unwrap().1.is_project);
        assert!(view.original.is_none());
    }

    #[test]
    fn configured_program_does_not_prompt_for_a_replacement() {
        use crate::platform::Files;
        let (mut view, files) = original_fixture(b"[game]\nguest='linux'\nprogram='app.elf'\n");
        files
            .write(std::path::Path::new("shared/app.elf"), b"\x7fELF")
            .unwrap();
        view.select("shared".into());
        assert!(view.selection.as_ref().unwrap().1.is_project);
        assert!(view.original.is_none());
    }

    #[test]
    fn replacing_a_missing_program_keeps_the_project_and_ignores_stale_checks() {
        use crate::platform::Files;
        use std::path::Path;
        let recipe = b"[game]\nguest='linux'\nprogram='missing.elf'\n";
        let (mut view, files) = original_fixture(recipe);
        let chosen = Path::new("uploads/program.elf");
        files.write(chosen, b"\x7fELF").unwrap();
        let original = view.original.as_mut().expect("missing program");
        original.finish_check();
        assert!(!original.ready());
        view.pick_original("missing.elf".into());
        view.pick_original(chosen.into());
        let original = view.original.as_mut().unwrap();
        original.finish_check();
        assert!(original.ready());
        assert_eq!(original.bindings()["game.program"], chosen);
        assert_eq!(view.selection.as_ref().unwrap().0, Path::new("shared"));
        assert_eq!(files.read(Path::new("shared/relift.toml")).unwrap(), recipe);
        view.select("shared".into());
        let original = view.original.as_mut().unwrap();
        original.finish_check();
        assert!(!original.ready());
        assert!(original.bindings().is_empty());
    }

    #[test]
    fn library_waits_for_both_root_and_interface() {
        use crate::platform::Files;
        use std::path::Path;
        let (mut view, files) = original_fixture(
            b"[library]\nnamespace='adder'\nguest='linux'\nroot='adder.so'\nabi='api.toml'\n",
        );
        let original = view.original.as_mut().unwrap();
        original.finish_check();
        for last in [false, true] {
            assert!(!view.original.as_ref().unwrap().ready());
            let key = view.original.as_ref().unwrap().key().unwrap();
            let path = match key {
                "library.root" => Path::new("uploads/adder.so"),
                "library.abi" => Path::new("uploads/api.toml"),
                _ => panic!("unexpected input {key}"),
            };
            files
                .write(
                    path,
                    if key == "library.root" {
                        b"\x7fELF"
                    } else {
                        b"namespace='adder'\n[exports]\nadd='u64(u64)'\n"
                    },
                )
                .unwrap();
            view.pick_original(path.into());
            let original = view.original.as_mut().unwrap();
            original.finish_check();
            assert_eq!(original.ready(), last);
        }
        let picks = view.original.as_ref().unwrap().bindings();
        assert_eq!(picks["library.root"], Path::new("uploads/adder.so"));
        assert_eq!(picks["library.abi"], Path::new("uploads/api.toml"));

        // Browser Continue uses local settings preflight, not a native library review.
        use crate::platform::{BuildCall, Builder, CliOutput, PendingBuild};
        use std::sync::Arc;
        struct Offline;
        impl Builder for Offline {
            fn start(&self, _: BuildCall) -> Box<dyn PendingBuild> {
                panic!("Continue must not start a build")
            }
        }
        let cli = Arc::new(Scripted {
            answers: std::sync::Mutex::new(
                [CliOutput {
                    code: Some(0),
                    stdout: br#"{"properties":{}}"#.to_vec(),
                    ..Default::default()
                }]
                .into(),
            ),
            calls: Default::default(),
        });
        let served = cli.clone();
        view.services.cli = Arc::new(move |_| served.clone());
        let profile = crate::platform::profile::Profile::WEB;
        let mut backend =
            crate::Backend::startup(vec![], profile.cli.map(Into::into), profile.library, None);
        let builder = Arc::new(Offline);
        backend.use_builder(builder.clone(), view.services.files.clone());
        view.services.builder = Some(builder);
        view.relift = backend.cli().map(Into::into);
        let manifest = Path::new("shared/relift.toml");
        let before = files.read(manifest).unwrap();
        view.open_library(Path::new("shared"));
        assert!(!view.components_requested && !view.awaiting_cli());
        assert!(view.waiting(), "{:?}", view.error);
        view.poll_cli();
        view.poll_cli();
        assert_eq!(cli.calls.lock().unwrap()[0].args, ["settings", "--json"]);
        let settings = view.settings.take().unwrap().unwrap();
        assert_eq!(settings.project.as_deref(), Some(Path::new("shared")));
        view.relift = None;
        view.begin_settings();
        assert!(!view.components_requested && !view.awaiting_cli());
        assert!(view.error.is_some());
        assert_eq!(view.original.unwrap().bindings(), picks);
        assert_eq!(files.read(manifest).unwrap(), before);
    }

    #[test]
    fn build_settings_continues_only_for_the_matching_pinned_original() {
        use std::sync::Arc;
        let dir = tempfile::tempdir().unwrap();
        let project = dir.path();
        let recipe = b"[game]\nguest='gb'\nrom='cart.gb'\nrom_sha256='ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad'\n";
        crate::fixture_file(project.join("relift.toml"), recipe).unwrap();
        let ctx = Context::default();
        for bytes in [None, Some(&b"wrong"[..]), Some(&b"abc"[..])] {
            if let Some(bytes) = bytes {
                crate::fixture_file(project.join("cart.gb"), bytes).unwrap();
            }
            let mut launcher = Launcher {
                relift: Some("relift".into()),
                ..Default::default()
            };
            launcher.open_build_settings(project);
            let view = launcher.source.as_mut().unwrap();
            assert!(!view.waiting() && view.settings.is_none());
            let cli = Arc::new(Scripted {
                answers: std::sync::Mutex::new(
                    [crate::platform::CliOutput {
                        code: Some(0),
                        stdout: br#"{"properties":{}}"#.to_vec(),
                        ..Default::default()
                    }]
                    .into(),
                ),
                calls: Default::default(),
            });
            let served = cli.clone();
            view.services.cli = Arc::new(move |_| served.clone());
            let original = view.original.as_mut().expect("async verification");
            original.finish_check();
            let matches = bytes == Some(&b"abc"[..]);
            assert_eq!(original.ready(), matches);
            for _ in 0..5 {
                let _ = crate::test_frame(&ctx, Default::default(), |ui| {
                    launcher.show(ui, &(), &mut Recorder::default());
                });
            }
            let view = launcher.source.as_ref().unwrap();
            let calls = cli.calls.lock().unwrap();
            if matches {
                assert_eq!(calls.len(), 1, "continue without a click");
                assert_eq!(calls[0].args, ["settings", "--json"]);
                let settings = view.settings.as_ref().unwrap().as_ref().unwrap();
                assert_eq!(settings.project.as_deref(), Some(project));
                assert!(view.checked && view.review.is_none());
            } else {
                assert!(calls.is_empty() && view.settings.is_none() && !view.checked);
                assert!(view.original.is_some(), "keep the replacement prompt");
            }
        }
    }

    #[test]
    fn ds_original_picker_preserves_project_and_blocks_wrong_game() {
        use crate::platform::{Files, MemFiles};
        use std::{
            path::Path,
            sync::{Arc, Mutex},
        };
        let files = MemFiles::default();
        let recipe = b"[game]\nguest='nds'\ntitle='Lake Circuit'\nrom_sha256='ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad'\n";
        let manifest = Path::new("shared/relift.toml");
        files.write(manifest, recipe).unwrap();
        files.write(Path::new("wrong.nds"), b"other").unwrap();
        files.write(Path::new("right.nds"), b"abc").unwrap();
        let picker = Arc::new(OnePick(Mutex::new(None)));
        let mut view = SourceView::with_services(crate::platform::Services {
            files: Arc::new(files.clone()),
            picker: picker.clone(),
            ..Default::default()
        });
        view.select(manifest.to_owned());
        let ctx = Context::default();
        install_fonts(&ctx);
        let mut launcher = Launcher {
            source: Some(view),
            ..Default::default()
        };
        for (file, expected) in [
            (None, "The original game is missing"),
            (Some("wrong.nds"), "checksum doesn’t match"),
            (Some("right.nds"), "SHA-256 matches the project"),
        ] {
            *picker.0.lock().unwrap() = file.map(PathBuf::from);
            let mut shown = String::new();
            let deadline = std::time::Instant::now() + std::time::Duration::from_secs(3);
            while std::time::Instant::now() < deadline && !shown.contains(expected) {
                let frame = crate::test_frame(
                    &ctx,
                    egui::RawInput {
                        screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(390., 844.))),
                        ..Default::default()
                    },
                    |ui| launcher.show(ui, &(), &mut Recorder::default()),
                );
                shown = frame
                    .shapes
                    .iter()
                    .filter_map(|s| match &s.shape {
                        egui::Shape::Text(t) => Some(t.galley.text()),
                        _ => None,
                    })
                    .collect::<Vec<_>>()
                    .join(" ");
            }
            let source = launcher.source.as_ref().unwrap();
            assert_eq!(source.selection.as_ref().unwrap().0, Path::new("shared"));
            assert!(shown.contains(expected), "{shown}");
            let original = source.original.as_ref().unwrap();
            assert_eq!(original.ready(), file == Some("right.nds"));
            assert_eq!(
                original.bindings().get("game.rom").map(PathBuf::as_path),
                file.filter(|p| *p == "right.nds").map(Path::new)
            );
            assert!(!shown.contains("Build as") && !shown.contains("Mods"));
            assert_eq!(files.read(manifest).unwrap(), recipe);
        }
    }

    #[test]
    fn git_cancel_failure_retry_and_inspection_are_scoped_to_the_request() {
        use crate::platform::{GitPick, MemFiles};
        let mut view = SourceView::default();
        view.services.files = std::sync::Arc::new(MemFiles::default());
        let path = PathBuf::from("checkout/relift.toml");
        view.services
            .files
            .write(&path, b"[game]\nguest='gb'\ntitle='Example'\n")
            .unwrap();
        let url = "https://example.org/project.git";
        view.git_url = Some(url.into());
        view.git_pick = Some(GitPick::ready(Ok(path.clone())));
        view.back_source();
        view.poll_picker();
        assert!(view.selection.is_none() && view.git_pick.is_none());
        assert_eq!(view.git_url.as_deref(), Some(url));
        view.git_pick = Some(GitPick::ready(Err("offline".into())));
        view.poll_picker();
        assert_eq!(view.error.as_deref(), Some("offline"));
        assert_eq!(view.git_url.as_deref(), Some(url));
        view.git_pick = Some(GitPick::ready(Ok(path)));
        view.poll_picker();
        let (root, info) = view.selection.as_ref().unwrap();
        assert_eq!(root, std::path::Path::new("checkout"));
        assert!(info.is_project && view.error.is_none() && view.git_pick.is_none());
        view.back_source();
        assert_eq!(view.git_url.as_deref(), Some(url));
        view.back_source();
        assert!(view.git_url.is_none() && view.selection.is_none());
    }

    struct OnePick(std::sync::Mutex<Option<PathBuf>>);

    impl crate::platform::Picker for OnePick {
        fn start(&self, _: crate::platform::PickKind) {}
        fn take(&self) -> Option<PathBuf> {
            self.0.lock().unwrap().take()
        }
    }

    #[cfg(not(target_arch = "wasm32"))]
    #[test]
    fn source_links_fit_above_keyboard_hints_and_share_the_accent() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("Example.sv");
        crate::fixture_file(&path, vec![0; 65536]).unwrap();
        for dark in [false, true] {
            let ctx = Context::default();
            install_fonts(&ctx);
            let mut source = SourceView::default();
            source.select(path.clone());
            let mut launcher = Launcher {
                dark,
                source: Some(source),
                ..Default::default()
            };
            let mut render = |events| {
                crate::test_frame(
                    &ctx,
                    egui::RawInput {
                        events,
                        screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(390., 844.))),
                        ..Default::default()
                    },
                    |ui| launcher.show(ui, &(), &mut Recorder::default()),
                )
            };
            render(vec![]);
            render(vec![egui::Event::Key {
                key: Key::Tab,
                physical_key: Some(Key::Tab),
                pressed: true,
                repeat: false,
                modifiers: Default::default(),
            }]);
            let frame = render(vec![]);
            for label in ["Source details", "Continue", "PgDn"] {
                assert!(visible_text_center(&frame, label).is_some(), "{label}");
            }
            let center = visible_text_center(&frame, "Source details").unwrap();
            let footer = visible_text_center(&frame, "Continue").unwrap();
            assert!(
                center.y + (44. + 74.) / 2. <= footer.y,
                "{center:?} {footer:?}"
            );
            let link = frame.shapes.iter().find_map(|s| match &s.shape {
                egui::Shape::Text(t) if t.galley.text() == "Change…" => Some(t.fallback_color),
                _ => None,
            });
            let arrow = frame.shapes.iter().find_map(|s| match &s.shape {
                egui::Shape::Path(p)
                    if p.points.len() == 3
                        && (p.points[0].y - center.y).abs() < 10.
                        && p.points[0].x < center.x =>
                {
                    Some(p.fill)
                }
                _ => None,
            });
            assert_eq!((link, arrow), (Some(tone_accent()), Some(tone_accent())));
        }
    }

    #[test]
    fn supervision_is_visible_in_the_system_menu_and_after_selection() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("Example.bin");
        crate::fixture_file(&path, vec![0; 65536]).unwrap();
        for size in [vec2(1280., 800.), vec2(390., 844.)] {
            let ctx = Context::default();
            install_fonts(&ctx);
            let mut source = SourceView::default();
            source.select(path.clone());
            let mut launcher = Launcher {
                source: Some(source),
                ..Default::default()
            };
            let mut render = |events| {
                crate::test_frame(
                    &ctx,
                    egui::RawInput {
                        screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, size)),
                        events,
                        ..Default::default()
                    },
                    |ui| launcher.show(ui, &(), &mut Recorder::default()),
                )
            };
            let start = render(vec![]);
            let mut select = |frame: &egui::FullOutput, label: &str| {
                let pos = visible_text_center(frame, label)
                    .unwrap_or_else(|| panic!("{label} at {size:?}"));
                render(vec![egui::Event::PointerMoved(pos)]);
                for pressed in [true, false] {
                    render(vec![egui::Event::PointerButton {
                        pos,
                        button: egui::PointerButton::Primary,
                        pressed,
                        modifiers: Default::default(),
                    }]);
                }
                render(vec![]);
                render(vec![])
            };
            let menu = select(&start, "Choose a system");
            let chosen = select(&menu, "Supervision");
            for label in ["Supervision", "Source details", "Continue"] {
                assert!(
                    visible_text_center(&chosen, label).is_some(),
                    "{label} at {size:?}"
                );
            }
            assert_eq!(
                launcher.source.unwrap().selected_guest(),
                Some("supervision")
            );
        }
    }

    #[test]
    fn supervision_menu_focus_survives_large_text_on_short_screens() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("Example.bin");
        crate::fixture_file(&path, vec![0; 65536]).unwrap();
        for size in [vec2(1280., 720.), vec2(390., 667.)] {
            for pad in [false, true] {
                let ctx = Context::default();
                let mut source = SourceView::default();
                source.select(path.clone());
                let mut launcher = Launcher {
                    source: Some(source),
                    ..Default::default()
                };
                let mut draw = |key: Option<Key>| {
                    let mut input = egui::RawInput {
                        screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, size)),
                        ..Default::default()
                    };
                    if let Some(key) = key {
                        if pad {
                            navigation::gamepad(&ctx, crate::ui::gamepad::Family::Xbox);
                        }
                        input
                            .events
                            .extend([true, false].map(|pressed| egui::Event::Key {
                                key,
                                physical_key: (!pad).then_some(key),
                                pressed,
                                repeat: false,
                                modifiers: Default::default(),
                            }));
                    }
                    crate::test_frame(&ctx, input, |ui| {
                        launcher.show(ui, &(), &mut Recorder::default())
                    })
                };
                draw(None);
                ctx.global_style_mut(|style| {
                    for font in style.text_styles.values_mut() {
                        font.size *= 1.25;
                    }
                });
                draw(None);
                let mut press = |key| {
                    draw(Some(key));
                    draw(None);
                    draw(None);
                    draw(None)
                };
                let focused = |frame: &egui::FullOutput, label| {
                    let Some(id) = ctx.memory(|m| m.focused()) else {
                        return false;
                    };
                    ctx.read_response(id).is_some_and(|focus| {
                        visible_text_center(frame, label)
                            .is_some_and(|pos| focus.interact_rect.contains(pos))
                    })
                };
                assert!(
                    (0..8).any(|_| focused(&press(Key::ArrowDown), "Choose a system")),
                    "combo {size:?} pad={pad}"
                );
                let menu = press(Key::Enter);
                assert!(focused(&menu, "Supervision"), "menu {size:?} pad={pad}");
                assert!(focused(&press(Key::ArrowUp), "Master System"));
                assert!(focused(&press(Key::ArrowDown), "Supervision"));
                let chosen = press(Key::Enter);
                assert!(focused(&chosen, "Supervision"));
                assert!(visible_text_center(&chosen, "Continue").is_some());
                assert_eq!(
                    launcher.source.unwrap().selected_guest(),
                    Some("supervision")
                );
            }
        }
    }

    #[test]
    fn supervision_source_selection_on_disk_and_in_browser() {
        use crate::platform::{Disk, Files, MemFiles};
        let dir = tempfile::tempdir().unwrap();
        for files in [
            std::sync::Arc::new(Disk::ambient()) as std::sync::Arc<dyn Files>,
            std::sync::Arc::new(MemFiles::default()),
        ] {
            let mut view = SourceView::default();
            view.services.files = files;
            let mut pick = |name: &str, bytes: &[u8], expected| {
                let path = dir.path().join(name);
                view.services.files.write(&path, bytes).unwrap();
                view.select(path);
                assert_eq!(view.selected_guest(), expected, "{name} {}", bytes.len());
                let info = &view.selection.as_ref().unwrap().1;
                assert_eq!(info.detected, expected);
                if expected == Some("supervision") && bytes.len() == 65536 {
                    assert_eq!(info.evidence, ".sv extension · 64 KiB cartridge size");
                }
                view.manual = Some("gb");
                assert_eq!(view.selected_guest(), Some("gb"));
                view.manual = None;
                assert_eq!(view.selected_guest(), expected);
                view.manual = Some("supervision");
                assert_eq!(view.selected_guest(), Some("supervision"));
                view.reset_source();
                assert_eq!(view.selected_guest(), None);
                assert!(view.manual.is_none());
            };
            for len in (1..14).map(|n| 1 << n).chain((1..=32).map(|n| n * 16384)) {
                let image = vec![0; len];
                pick("Example.sv", &image, Some("supervision"));
                pick("Example.bin", &image, None);
            }
            for len in [0, 1, 3, 8193, 16383, 16385, 65535, 65537, 524289, 540672] {
                pick("Example.sv", &vec![0; len], None);
            }
            let mut image = vec![0; 65536];
            pick("Example.SV", &image, Some("supervision"));
            image[..8].copy_from_slice(b"\0asm\x01\0\0\0");
            pick("Example.sv", &image, Some("wasm"));
        }
    }

    #[test]
    fn a_picked_cartridge_is_selected_through_files_with_no_disk() {
        use crate::platform::{Files, MemFiles};
        let files = MemFiles::default();
        let mut rom = vec![0u8; 0x150];
        rom[0x101] = 0xc3;
        rom[0x134..0x13f].copy_from_slice(b"HARRYPOTTER");
        rom[0x14d] = rom[0x134..0x14d]
            .iter()
            .fold(0u8, |c, b| c.wrapping_sub(*b).wrapping_sub(1));
        files
            .write(std::path::Path::new("input/pad.gb"), &rom)
            .unwrap();
        let mut view = SourceView {
            services: crate::platform::Services {
                files: std::sync::Arc::new(files),
                picker: std::sync::Arc::new(OnePick(std::sync::Mutex::new(Some(
                    "input/pad.gb".into(),
                )))),
                ..Default::default()
            },
            ..SourceView::default()
        };
        view.poll_picker();
        let (path, info) = view.selection.as_ref().expect("selected");
        assert_eq!(path, std::path::Path::new("input/pad.gb"));
        assert_eq!(info.detected, Some("gb"));
        assert!(view.error.is_none(), "{:?}", view.error);
        assert_eq!(view.selected_guest(), Some("gb"));
        view.manual = Some("nds");
        assert_eq!(view.selected_guest(), Some("nds"));
        view.select("input/missing.gb".into());
        assert_eq!(view.selected_guest(), None);
        view.select("input/pad.gb".into());
        assert_eq!(view.selected_guest(), Some("gb"));
    }

    struct Scripted {
        answers: std::sync::Mutex<std::collections::VecDeque<crate::platform::CliOutput>>,
        calls: std::sync::Mutex<Vec<crate::platform::CliCall>>,
    }

    /// Answers on its second poll.
    struct Soon(Option<crate::platform::CliOutput>, u8);

    impl crate::platform::Pending for Soon {
        fn poll(&mut self) -> Option<crate::platform::CliOutput> {
            self.1 += 1;
            if self.1 < 2 {
                return None;
            }
            self.0.take()
        }
    }

    impl crate::platform::Cli for Scripted {
        fn start(&self, call: crate::platform::CliCall) -> Box<dyn crate::platform::Pending> {
            self.calls.lock().unwrap().push(call);
            let answer = self.answers.lock().unwrap().pop_front();
            Box::new(Soon(answer, 0))
        }
    }

    #[test]
    fn backing_out_of_missing_cli_settings_cancels_the_retry() {
        let (mut view, _) = original_fixture(b"[game]\nguest='linux'\n");
        view.services.cli = std::sync::Arc::new(|_| panic!("retried after Back"));
        view.selection = None;
        view.git_url = Some("https://example.org/project.git".into());
        view.git_pick = Some(crate::platform::GitPick::ready(Ok(
            "shared/relift.toml".into()
        )));
        view.poll_picker();
        let mut launcher = Launcher {
            source: Some(view),
            ..Default::default()
        };
        let ctx = Context::default();
        let mut frame = |events| {
            let raw = egui::RawInput {
                screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(1006., 645.))),
                events,
                ..Default::default()
            };
            let _ = crate::test_frame(&ctx, raw, |ui| {
                launcher.show(ui, &(), &mut Recorder::default())
            });
        };
        frame(vec![]);
        let pos = pos2(932., 608.);
        frame(vec![egui::Event::PointerMoved(pos)]);
        for pressed in [true, false] {
            frame(vec![egui::Event::PointerButton {
                pos,
                button: egui::PointerButton::Primary,
                pressed,
                modifiers: Default::default(),
            }]);
        }
        assert!(launcher
            .source
            .as_ref()
            .unwrap()
            .deferred_settings
            .is_some());
        assert!(launcher.queue_open, "Git Continue should open Components");
        let raw = egui::RawInput {
            events: vec![egui::Event::Key {
                key: Key::Escape,
                physical_key: Some(Key::Escape),
                pressed: true,
                repeat: false,
                modifiers: Default::default(),
            }],
            ..Default::default()
        };
        let _ = crate::test_frame(&ctx, raw, |ui| {
            launcher.show(ui, &(), &mut Recorder::default())
        });
        assert!(launcher.source.as_ref().unwrap().settings.is_none());
        launcher.relift = Some("installed/relift".into());
        let _ = crate::test_frame(&ctx, Default::default(), |ui| {
            launcher.show(ui, &(), &mut Recorder::default());
        });
    }

    #[test]
    fn failed_settings_retry_once_per_replacement_and_keep_the_verified_original() {
        use crate::platform::{CliOutput, Files};
        use std::{path::Path, sync::Arc};
        let (mut view, files) = original_fixture(b"[game]\nguest='linux'\nprogram='missing.elf'\n");
        let chosen = Path::new("uploads/program.elf");
        files.write(chosen, b"\x7fELF").unwrap();
        view.original.as_mut().unwrap().finish_check();
        view.pick_original(chosen.into());
        view.original.as_mut().unwrap().finish_check();
        assert!(view.original.as_ref().unwrap().ready());
        let cli = Arc::new(Scripted {
            answers: std::sync::Mutex::new(
                [
                    CliOutput {
                        code: Some(2),
                        ..Default::default()
                    },
                    CliOutput {
                        code: Some(0),
                        stdout: b"invalid".to_vec(),
                        ..Default::default()
                    },
                    CliOutput {
                        code: Some(0),
                        stdout: br#"{"properties":{}}"#.to_vec(),
                        ..Default::default()
                    },
                ]
                .into(),
            ),
            calls: Default::default(),
        });
        let served = cli.clone();
        view.services.cli = Arc::new(move |_| served.clone());
        view.relift = Some("stale/relift".into());
        view.begin_settings();
        for _ in 0..8 {
            view.poll_cli();
        }
        assert!(matches!(view.settings, Some(Err(_))));
        assert_eq!(cli.calls.lock().unwrap().len(), 1);
        view.relift = Some("broken/relift".into());
        view.poll_cli();
        assert_eq!(cli.calls.lock().unwrap().len(), 2, "retry on replacement");
        // Replace again while the previous settings call is still pending.
        view.relift = Some("installed/relift".into());
        for _ in 0..8 {
            view.poll_cli();
        }
        let settings = view.settings.as_ref().unwrap().as_ref().unwrap();
        assert_eq!(settings.project.as_deref(), Some(Path::new("shared")));
        let original = view.original.as_ref().unwrap();
        assert!(original.ready());
        assert_eq!(original.bindings()["game.program"], chosen);
        view.relift = Some("another/relift".into());
        for _ in 0..8 {
            view.poll_cli();
        }
        let calls = cli.calls.lock().unwrap();
        assert_eq!(calls.len(), 3);
        assert!(calls.iter().all(|call| call.args == ["settings", "--json"]));
    }

    #[cfg(not(target_arch = "wasm32"))]
    #[test]
    fn failed_settings_retry_same_cli_install_but_not_runtime_downloads() {
        use crate::platform::CliOutput;
        use std::sync::Arc;
        let dir = tempfile::tempdir().unwrap();
        let (_, index) = crate::manager::tests::release("retry-same-cli");
        let mut components = crate::Manager::new(
            Some(dir.path().join("install")),
            Some(&index),
            Arc::new(crate::FileTransport),
        );
        components.set_host("linux-x64");
        assert_eq!(components.download_cli_only(), 1);
        crate::manager::tests::settle(&mut components);
        let selected = components.installed_cli().unwrap().to_owned();
        let (mut view, _) = original_fixture(b"[game]\nguest='linux'\nprogram='missing.elf'\n");
        let cli = Arc::new(Scripted {
            answers: std::sync::Mutex::new(
                [
                    CliOutput {
                        code: Some(2),
                        ..Default::default()
                    },
                    CliOutput {
                        code: Some(0),
                        stdout: br#"{"properties":{}}"#.to_vec(),
                        ..Default::default()
                    },
                ]
                .into(),
            ),
            calls: Default::default(),
        });
        let served = cli.clone();
        view.services.cli = Arc::new(move |_| served.clone());
        view.checked = true;
        let mut launcher = Launcher {
            source: Some(view),
            relift: Some(selected.clone()),
            components,
            ..Default::default()
        };
        let ctx = Context::default();
        let frames = |launcher: &mut Launcher| {
            for _ in 0..5 {
                let _ = crate::test_frame(&ctx, Default::default(), |ui| {
                    launcher.show(ui, &(), &mut Recorder::default());
                });
            }
        };
        frames(&mut launcher);
        launcher.source.as_mut().unwrap().begin_settings();
        frames(&mut launcher);
        assert!(matches!(
            launcher.source.as_ref().unwrap().settings,
            Some(Err(_))
        ));
        launcher.components.selection.guests.insert("gb".into());
        launcher
            .components
            .selection
            .hosts
            .insert("linux-x64".into());
        assert_eq!(launcher.components.download_selected(), 1);
        crate::manager::tests::settle(&mut launcher.components);
        assert_eq!(
            launcher.components.views()[0].state,
            crate::DownloadState::Done
        );
        frames(&mut launcher);
        assert_eq!(cli.calls.lock().unwrap().len(), 1, "runtime-only install");
        // Both events occur behind the component picker: no intermediate frame sees None.
        launcher.components.remove("relift-cli-linux-x64", "1.0.0");
        assert!(launcher.components.installed_cli().is_none());
        assert_eq!(launcher.components.download_cli_only(), 1);
        crate::manager::tests::settle(&mut launcher.components);
        assert_eq!(
            launcher.components.installed_cli(),
            Some(selected.as_path())
        );
        frames(&mut launcher);
        assert_eq!(cli.calls.lock().unwrap().len(), 2, "same-path reinstall");
        assert!(matches!(
            launcher.source.as_ref().unwrap().settings,
            Some(Ok(_))
        ));
    }

    #[test]
    fn missing_cli_settings_resume_once_with_the_selected_original_after_install() {
        use crate::platform::Files;
        use std::{path::Path, sync::Arc};
        let (mut view, files) = original_fixture(b"[game]\nguest='linux'\nprogram='missing.elf'\n");
        let chosen = Path::new("uploads/program.elf");
        files.write(chosen, b"\x7fELF").unwrap();
        view.original.as_mut().unwrap().finish_check();
        view.pick_original(chosen.into());
        view.original.as_mut().unwrap().finish_check();
        assert!(view.original.as_ref().unwrap().ready());
        let cli = Arc::new(Scripted {
            answers: std::sync::Mutex::new(
                [crate::platform::CliOutput {
                    code: Some(0),
                    stdout: br#"{"properties":{}}"#.to_vec(),
                    ..Default::default()
                }]
                .into(),
            ),
            calls: Default::default(),
        });
        let served = cli.clone();
        view.services.cli = Arc::new(move |_| served.clone());
        view.checked = true;
        view.begin_settings();
        let mut launcher = Launcher {
            source: Some(view),
            ..Default::default()
        };
        let ctx = Context::default();
        let frame = |launcher: &mut Launcher| {
            let _ = crate::test_frame(&ctx, Default::default(), |ui| {
                launcher.show(ui, &(), &mut Recorder::default());
            });
        };
        frame(&mut launcher);
        assert!(launcher.queue_open, "offer the existing component picker");
        assert!(launcher.components.views().is_empty(), "wait for consent");
        assert!(cli.calls.lock().unwrap().is_empty());
        launcher.relift = Some("installed/relift".into());
        for _ in 0..5 {
            frame(&mut launcher);
        }
        let calls = cli.calls.lock().unwrap();
        assert_eq!(calls.len(), 1, "retry the blocked settings query once");
        assert_eq!(calls[0].args, ["settings", "--json"]);
        let view = launcher.source.unwrap();
        let settings = view.settings.unwrap().unwrap();
        assert_eq!(settings.project.as_deref(), Some(Path::new("shared")));
        assert_eq!(view.original.unwrap().bindings()["game.program"], chosen);
    }

    #[test]
    fn continue_fetches_settings_through_a_polled_cli_and_makes_the_project_in_files() {
        use crate::platform::{Files, MemFiles};
        let files = MemFiles::default();
        let mut rom = vec![0u8; 0x150];
        rom[0x101] = 0xc3;
        rom[0x134..0x13f].copy_from_slice(b"HARRYPOTTER");
        rom[0x14d] = rom[0x134..0x14d]
            .iter()
            .fold(0u8, |c, b| c.wrapping_sub(*b).wrapping_sub(1));
        files
            .write(std::path::Path::new("input/pad.gb"), &rom)
            .unwrap();
        let answer = |json: &str| crate::platform::CliOutput {
            code: Some(0),
            stdout: json.as_bytes().to_vec(),
            ..Default::default()
        };
        let cli = std::sync::Arc::new(Scripted {
            answers: std::sync::Mutex::new(
                [
                    answer(r#"{"properties":{}}"#),
                    answer(
                        r#"{"available_bytes":null,"cpus":4,"jobs":1,"job_bytes":1000,"logs":[],"tools":{},"work":null}"#,
                    ),
                ]
                .into(),
            ),
            calls: Default::default(),
        });
        let served = cli.clone();
        let mut view = SourceView {
            services: crate::platform::Services {
                files: std::sync::Arc::new(files.clone()),
                cli: std::sync::Arc::new(move |_| served.clone()),
                ..Default::default()
            },
            relift: Some("relift".into()),
            library: Some("library".into()),
            ..SourceView::default()
        };
        view.select("input/pad.gb".into());
        view.begin_settings();
        assert!(
            view.settings.is_none() && view.waiting(),
            "pending, not blocked"
        );
        assert_eq!(cli.calls.lock().unwrap()[0].args, ["settings", "--json"]);
        view.poll_cli();
        assert!(view.waiting() && view.settings.is_none(), "still pending");
        view.poll_cli();
        assert!(!view.waiting());
        let settings = view
            .settings
            .as_ref()
            .expect("settings")
            .as_ref()
            .expect("ok");
        assert!(settings
            .project
            .as_deref()
            .is_some_and(|p| files.exists(&p.join("relift.toml"))));
        view.begin_resources();
        assert!(
            view.waiting() && view.resources.is_none(),
            "pending, not blocked"
        );
        let call = cli.calls.lock().unwrap()[1].clone();
        let target = crate::platform::profile::CURRENT
            .only_target
            .map_or("host", |t| t.id);
        assert_eq!(call.args[..3], ["settings", "--resources", target]);
        assert!(call.cwd.is_some());
        view.poll_cli();
        view.poll_cli();
        assert!(!view.waiting());
        assert!(matches!(view.resources, Some(Ok(_))), "resources opened");
    }

    #[test]
    fn bundled_inventory_uses_the_project_in_platform_files() {
        for guest in ["nds", "gb", "gba", "n64"] {
            check_bundled_inventory(guest);
        }
    }

    fn check_bundled_inventory(guest: &str) {
        use crate::platform::{BuildCall, Builder, Files, MemFiles, PendingBuild};
        struct Offline;
        impl Builder for Offline {
            fn start(&self, _: BuildCall) -> Box<dyn PendingBuild> {
                panic!("inventory must not start a build")
            }
        }
        let files = MemFiles::default();
        let root = std::path::Path::new("picked/cart");
        files
            .write(
                &root.join("relift.toml"),
                format!("[game]\nguest='{guest}'\ntitle='Game'\n[[mods.bundled]]\nname='s'\n")
                    .as_bytes(),
            )
            .unwrap();
        files
            .write(
                &root.join(".relift-mods/options.json"),
                br#"{"mod.s":true}"#,
            )
            .unwrap();
        let cli = std::sync::Arc::new(Scripted {
            answers: std::sync::Mutex::new(
                [crate::platform::CliOutput {
                    code: Some(0),
                    stdout: br#"{"bundled":[{"name":"s","key":"mod.s"}]}"#.to_vec(),
                    ..Default::default()
                }]
                .into(),
            ),
            calls: Default::default(),
        });
        let served = cli.clone();
        let mut view = SourceView {
            services: crate::platform::Services {
                files: std::sync::Arc::new(files.clone()),
                cli: std::sync::Arc::new(move |_| served.clone()),
                ..Default::default()
            },
            relift: Some("relift".into()),
            ..Default::default()
        };
        view.services.builder = Some(std::sync::Arc::new(Offline));
        view.select(root.into());
        assert!(view.bundled, "{guest}");
        view.settings = Some(settings_view::SettingsView::new_in(
            &files,
            vec![],
            Some(root),
        ));
        let mut launcher = Launcher {
            source: Some(view),
            relift: Some("relift".into()),
            ..Default::default()
        };
        let ctx = Context::default();
        let mut draw = |events| {
            crate::test_frame(
                &ctx,
                egui::RawInput {
                    events,
                    screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(960., 1180.))),
                    ..Default::default()
                },
                |ui| launcher.show(ui, &(), &mut Recorder::default()),
            )
        };
        for _ in 0..5 {
            draw(vec![]);
        }
        let pos = visible_text_center(&draw(vec![]), "Continue").unwrap();
        let press = |pressed| egui::Event::PointerButton {
            pos,
            button: egui::PointerButton::Primary,
            pressed,
            modifiers: Default::default(),
        };
        draw(vec![
            egui::Event::PointerMoved(pos),
            press(true),
            press(false),
        ]);
        draw(vec![]);
        draw(vec![]);
        let mods = launcher
            .source
            .as_ref()
            .unwrap()
            .mods
            .as_ref()
            .expect("Mods step")
            .as_ref()
            .unwrap();
        assert_eq!(mods.enabled_bundled(), 1);
        assert_eq!(mods.model.guest, guest);
        assert!(mods.model.rows.is_empty());
        let calls = cli.calls.lock().unwrap();
        assert_eq!(calls[0].cwd.as_deref(), Some(root));
        assert_eq!(calls[0].args, ["mods", "list", "--json"]);
        drop(calls);
        let view = launcher.source.as_mut().unwrap();
        view.services.player = Some(std::sync::Arc::new(Starts(Default::default())));
        let output = root.join("build/cart.wasm");
        files.write(&output, b"\0asm").unwrap();
        view.web_action(build::WebAction::Run, Some(&output));
        assert_eq!(
            view.run.as_ref().unwrap().working_names(),
            [".relift-mods/options.json"]
        );
    }

    #[test]
    #[cfg(not(target_arch = "wasm32"))]
    fn resources_continue_with_a_visible_low_memory_warning() {
        let manager = crate::Manager::new(None, None, std::sync::Arc::new(crate::FileTransport));
        let root = tempfile::tempdir().unwrap();
        let path = root.path().join("cart.gb");
        crate::fixture_file(root.path().join("relift.toml"), b"").unwrap();
        crate::fixture_file(&path, b"authored test input").unwrap();
        let info = inspect_source(&path).unwrap();
        for (width, height) in [(1280., 720.), (390., 600.)] {
            let job_bytes = 576 * 1024 * 1024_i64;
            for (available, jobs, warning) in [
                (553 * 1024 * 1024, 1, true),
                (job_bytes, 1, false),
                (8 * 1024 * 1024 * 1024_i64, 2, false),
            ] {
                let mut settings =
                    settings_view::SettingsView::new(vec![], Some(root.path())).unwrap();
                let probe = crate::platform::CliOutput {
                    code: Some(0),
                    stdout: serde_json::to_vec(&serde_json::json!({
                        "appimage_supported": false, "available_bytes": available, "cpus": 2,
                        "jobs": 0, "job_bytes": job_bytes,
                        "logs": [root.path().join("build/host/.ninja_log")], "tools": {}
                    }))
                    .unwrap(),
                    ..Default::default()
                };
                let resources = resources_view::Resources::from_output(&probe, &settings).unwrap();
                settings
                    .values
                    .insert("package.appimage".into(), "never".into());
                let mut view = SourceView {
                    selection: Some((path.clone(), info.clone())),
                    manual: Some("gb"),
                    relift: Some("relift".into()),
                    settings: Some(Ok(settings)),
                    resources: Some(Ok(resources)),
                    ..Default::default()
                };
                let ctx = Context::default();
                crate::ui::install_fonts(&ctx);
                let screen = Rect::from_min_size(pos2(0., 0.), vec2(width, height));
                let mut draw = |events| {
                    crate::test_frame(
                        &ctx,
                        egui::RawInput {
                            screen_rect: Some(screen),
                            events,
                            ..Default::default()
                        },
                        |ui| view.show(ui, screen, &mut Recorder::default(), &manager),
                    )
                };
                let out = draw(vec![]);
                let painted = |label| {
                    out.shapes.iter().find_map(|s| match &s.shape {
                        egui::Shape::Text(text)
                            if text.galley.text() == label
                                && s.clip_rect.intersect(screen).contains_rect(
                                    text.galley.rect.translate(text.pos.to_vec2()),
                                ) =>
                        {
                            Some(text.pos + text.galley.size() / 2.)
                        }
                        _ => None,
                    })
                };
                assert_eq!(
                    painted("There may not be enough memory to finish building.").is_some(),
                    warning,
                    "warning at {width} points with {available} bytes available"
                );
                let pos = painted("Continue").unwrap_or_else(|| {
                    draw(scroll_wizard_to_end(screen.center()));
                    visible_text_center(&draw(vec![]), "Continue").expect("Continue at scroll end")
                });
                for pressed in [true, false] {
                    draw(vec![
                        egui::Event::PointerMoved(pos),
                        egui::Event::PointerButton {
                            pos,
                            button: egui::PointerButton::Primary,
                            pressed,
                            modifiers: egui::Modifiers::NONE,
                        },
                    ]);
                }
                let review = view.review.expect("Continue did not reach Review");
                assert!(review.error.is_none(), "{:?}", review.error);
                assert!(review.request.commands[1]
                    .windows(2)
                    .any(|args| args[0] == "--jobs" && args[1] == jobs.to_string()));
                assert_eq!(
                    view.settings.unwrap().unwrap().values["jobs"].as_integer(),
                    Some(jobs)
                );
            }
        }
    }

    #[test]
    fn only_desktop_previews_a_download_for_missing_build_tools() {
        use crate::platform::profile::Profile;
        let mut view = SourceView::default();
        let probe = crate::platform::CliOutput {
            code: Some(0),
            stdout: br#"{"cpus":4,"jobs":1,"job_bytes":1000,"logs":[],"tools":{"Compiler":false}}"#
                .to_vec(),
            stderr: vec![],
            spawn_error: None,
        };
        view.resources = Some(Ok(resources_view::Resources::from_output(
            &probe,
            &Default::default(),
        )
        .unwrap()));
        assert!(view.download_step(&Profile::DESKTOP));
        assert!(!view.download_step(&Profile::WEB));
        view.resources = None;
        assert!(view.download_step(&Profile::DESKTOP));
        assert!(!view.download_step(&Profile::WEB));
        view.resources = Some(Ok(resources_view::Resources::for_test(1)));
        assert!(!view.download_step(&Profile::DESKTOP));
    }

    #[test]
    fn the_web_profile_has_no_external_mods_step() {
        assert!(!super::mods_step(
            &crate::platform::profile::Profile::WEB,
            Some("gb")
        ));
        assert!(super::mods_step(
            &crate::platform::profile::Profile::DESKTOP,
            Some("gb")
        ));
        assert!(!super::mods_step(
            &crate::platform::profile::Profile::DESKTOP,
            Some("sms")
        ));
    }

    struct Recorded(std::sync::Mutex<Vec<(String, Vec<u8>)>>);

    impl crate::platform::Saver for Recorded {
        fn save(&self, name: &str, bytes: &[u8]) -> std::io::Result<()> {
            self.0.lock().unwrap().push((name.into(), bytes.to_vec()));
            Ok(())
        }
    }

    struct Frames(u32);

    impl crate::platform::Playing for Frames {
        fn frame(&mut self) -> Option<crate::platform::Frame> {
            self.0 += 1;
            Some(crate::platform::Frame {
                width: 2,
                height: 1,
                rgb: vec![self.0 as u8, 0, 0, 0, 0, 0],
            })
        }
        fn keys(&mut self, _: u32) {}
        fn stop(&mut self) {}
    }

    struct Starts(std::sync::Mutex<Vec<Vec<u8>>>);

    impl crate::platform::Player for Starts {
        fn start(
            &self,
            program: Vec<u8>,
            _: Vec<(String, Vec<u8>)>,
        ) -> Box<dyn crate::platform::Playing> {
            self.0.lock().unwrap().push(program);
            Box::new(Frames(0))
        }
    }

    #[test]
    fn browser_launch_checks_untouched_defaults_and_saved_switches() {
        use crate::platform::{Files, MemFiles};
        let files = std::sync::Arc::new(MemFiles::default());
        let root = std::path::Path::new("picked/cart");
        let output = root.join("build/cart.wasm");
        let options = root.join(".relift-mods/options.json");
        files.write(&output, b"\0asm").unwrap();
        let player = std::sync::Arc::new(Starts(Default::default()));
        let inventory = br#"{"bundled":[
            {"name":"base","key":"mod.base","hidden":true},
            {"name":"addon","key":"mod.addon","requires":["base"]},
            {"name":"other","key":"mod.other","exclusive":["addon"]}],
            "settings":[{"key":"mod.addon","default":true}]}"#;
        let mods = mods_view::ModsView::from_ds_inventory(
            files.clone(),
            root.into(),
            "Game".into(),
            crate::platform::CliOutput {
                code: Some(0),
                stdout: inventory.to_vec(),
                ..Default::default()
            },
        );
        let mut view = SourceView {
            services: crate::platform::Services {
                files: files.clone(),
                player: Some(player.clone()),
                ..Default::default()
            },
            mods: Some(mods),
            ..Default::default()
        };
        for (saved, reason) in [
            (None, "requires mod.base"),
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
                files.write(&options, json.as_bytes()).unwrap();
            }
            view.web_action(build::WebAction::Run, Some(&output));
            assert!(!view.running(), "invalid switches reached Run: {saved:?}");
            assert!(view.error.take().unwrap().contains(reason));
            assert_eq!(
                files.read(&options).ok().as_deref(),
                saved.map(str::as_bytes)
            );
        }
        assert!(player.0.lock().unwrap().is_empty());
        files.write(&options, br#"{"mod.base":true}"#).unwrap();
        view.web_action(build::WebAction::Run, Some(&output));
        view.run.as_mut().unwrap().begin();
        assert_eq!(*player.0.lock().unwrap(), [b"\0asm".to_vec()]);
    }

    #[test]
    fn save_a_copy_and_run_in_browser_use_the_built_file_in_files() {
        use crate::platform::{Files, MemFiles};
        let files = MemFiles::default();
        files
            .write(std::path::Path::new("library/pad/build/pad.wasm"), b"\0asm")
            .unwrap();
        let saver = std::sync::Arc::new(Recorded(Default::default()));
        let player = std::sync::Arc::new(Starts(Default::default()));
        let mut view = SourceView {
            services: crate::platform::Services {
                files: std::sync::Arc::new(files),
                saver: saver.clone(),
                player: Some(player.clone()),
                ..Default::default()
            },
            ..SourceView::default()
        };
        let out = std::path::Path::new("library/pad/build/pad.wasm");
        view.web_action(build::WebAction::Save, Some(out));
        assert_eq!(
            *saver.0.lock().unwrap(),
            [("pad.wasm".to_string(), b"\0asm".to_vec())]
        );
        view.web_action(build::WebAction::Run, Some(out));
        assert!(view.running());
        assert!(
            player.0.lock().unwrap().is_empty(),
            "nothing runs before the user chooses Run"
        );
        view.run.as_mut().unwrap().begin();
        assert_eq!(*player.0.lock().unwrap(), [b"\0asm".to_vec()]);
        view.web_action(build::WebAction::Save, None);
        assert!(view.error.is_some(), "no build file is said, not ignored");
    }

    #[test]
    fn web_export_library_saves_the_result_without_starting_a_game() {
        use crate::platform::{Files, MemFiles};
        use std::{path::Path, sync::Arc};
        let files = MemFiles::default();
        let project = Path::new("input/project-1");
        files
            .write(
                &project.join("relift.toml"),
                b"[library]\nnamespace='demo'\nguest='linux'\nroot='demo.so'\nabi='demo.toml'\n",
            )
            .unwrap();
        let info = crate::inspect_in(&files, project).unwrap();
        let settings = settings_view::SettingsView::new_in(&files, vec![], Some(project)).unwrap();
        let review = review::Review::web(
            project,
            &info,
            None,
            &settings,
            &resources_view::Resources::for_test(1),
        );
        assert_eq!(review.request.kind, crate::platform::BuildKind::Library);
        assert!(review.request.library.is_none(), "no native add-on");
        assert!(!review.request.runtime.contains("Game Boy"));
        let output = Path::new("library/id/build/v1/project-1.wasm");
        files.write(output, b"exports").unwrap();
        let saver = Arc::new(Recorded(Default::default()));
        let mut view = SourceView {
            services: crate::platform::Services {
                files: Arc::new(files),
                saver: saver.clone(),
                player: Some(Arc::new(Starts(Default::default()))),
                ..Default::default()
            },
            review: Some(review),
            ..Default::default()
        };
        view.web_action(build::WebAction::Save, Some(output));
        assert_eq!(
            *saver.0.lock().unwrap(),
            [("project-1.wasm".to_owned(), b"exports".to_vec())]
        );
        view.web_action(build::WebAction::Run, Some(output));
        assert!(
            !view.running(),
            "a library export cannot enter the game player"
        );
    }

    #[test]
    fn web_manage_exports_the_published_project_without_the_original() {
        use crate::platform::{BuildCall, BuildInput, Files, MemFiles};
        use std::path::Path;
        use std::sync::Arc;

        let files = MemFiles::default();
        let project = Path::new("input/project-1");
        files
            .write(
                &project.join("relift.toml"),
                b"[game]\nguest='nds'\ntitle='Lake'\nrom='cart.nds'\n",
            )
            .unwrap();
        files.write(&project.join("cart.nds"), b"private").unwrap();
        let info = crate::inspect_in(&files, project).unwrap();
        let settings = settings_view::SettingsView::new_in(&files, vec![], Some(project)).unwrap();
        let review = review::Review::web(
            project,
            &info,
            None,
            &settings,
            &resources_view::Resources::for_test(1),
        );
        let call = BuildCall {
            kind: crate::platform::BuildKind::Game,
            input: BuildInput::project(&files, project).unwrap(),
            guest: Some("nds".into()),
            originals: Default::default(),
            jobs: 1,
        };
        let output =
            crate::web_library::Pending::capture(&files, project, &review.request.title, &call)
                .publish(&files, Path::new("Lake.wasm"), b"program", None)
                .unwrap()
                .recv()
                .unwrap()
                .unwrap();
        let entry = crate::web_library::entries(&files).pop().unwrap();
        let root = Path::new("library").join(&entry.id);
        files
            .write(Path::new("library/other/save"), b"other")
            .unwrap();
        let saver = Arc::new(Recorded(Default::default()));
        let mut view = SourceView {
            services: crate::platform::Services {
                files: Arc::new(files.clone()),
                saver: saver.clone(),
                ..Default::default()
            },
            review: Some(review),
            build: Some(build::Build::new(crate::JobId(1))),
            ..Default::default()
        };
        view.web_action(build::WebAction::Manage, Some(&output));
        view.storage.as_mut().unwrap().export();
        let exported = |index: usize| {
            let saved = saver.0.lock().unwrap();
            tar::Archive::new(saved[index].1.as_slice())
                .entries()
                .unwrap()
                .map(|e| e.unwrap().path().unwrap().into_owned())
                .collect::<std::collections::BTreeSet<_>>()
        };
        assert_eq!(
            exported(0),
            [
                root.join("build/browser.json"),
                root.join("project/relift.toml"),
                output
            ]
            .into()
        );
        assert_eq!(
            files.read(Path::new("library/other/save")).unwrap(),
            b"other"
        );

        // Memory recovery has no output and still needs the staged project to rebuild.
        view.close_storage();
        view.web_action(build::WebAction::ExportProject, None);
        assert_eq!(
            exported(1),
            [project.join("relift.toml"), project.join("cart.nds")].into()
        );
    }

    fn imported_project_backup(zip: bool, result: bool) {
        use crate::platform::{
            BuildCall, BuildEvent, Builder, Chooser, DeliverFiles, Files, GameDataDone, MemFiles,
            PendingBuild, PickKind, Picker, Services, Site, StagedPicker,
        };
        use std::{
            io::{Cursor, Read, Write},
            sync::Arc,
        };

        const PROGRAM: &[u8] = b"\0asm\x01\0\0\0\x07\x0a\x01\x06_start\0\0";
        const SAVE: &str = "relift_save_v1_test/relift/save/cart.sav";
        const SOURCE: &[u8] = b"int palette(void) { return 3; }";
        struct Pick(Vec<(String, Vec<u8>)>);
        impl Chooser for Pick {
            fn open(&self, _: PickKind, done: DeliverFiles) {
                done(self.0.clone());
            }
        }
        struct Build(bool);
        impl Builder for Build {
            fn start(&self, call: BuildCall) -> Box<dyn PendingBuild> {
                assert_eq!(call.originals["game.rom"], "original/cart.nds");
                Box::new(Self(true))
            }
        }
        impl PendingBuild for Build {
            fn poll(&mut self) -> Vec<BuildEvent> {
                if std::mem::take(&mut self.0) {
                    return vec![BuildEvent::Done {
                        compiler_sha256: crate::web_library::hash(b"compiler"),
                        program: PROGRAM.to_vec(),
                        notices: Some(b"runtime notices".to_vec()),
                    }];
                }
                Vec::new()
            }
            fn pause(&mut self, _: bool) {}
            fn cancel(&mut self) {}
        }
        struct Saves;
        impl Site for Saves {
            fn persist(&self) {}
            fn clear_cache(&self) {}
            fn game_data(&self, program: Vec<u8>, done: GameDataDone) {
                assert_eq!(program, PROGRAM);
                done(Ok(vec![(SAVE.into(), b"battery save".to_vec())]));
            }
        }

        let manifest = format!(
            "[game]\nguest='nds'\ntitle='Pixels'\nrom='original/cart.nds'\nrom_sha256='{}'\n",
            crate::web_library::hash(b"private original"),
        );
        let mut entries: Vec<(String, Vec<u8>)> = [
            ("Pixels/relift.toml", manifest.as_bytes()),
            ("Pixels/c/palette.c", SOURCE),
            ("Pixels/original/cart.nds", b"private original"),
        ]
        .into_iter()
        .map(|(path, bytes)| (path.into(), bytes.to_vec()))
        .collect();
        let kind = if zip {
            let mut writer = zip::ZipWriter::new(Cursor::new(Vec::new()));
            for (path, bytes) in entries {
                writer
                    .start_file(path, zip::write::SimpleFileOptions::default())
                    .unwrap();
                writer.write_all(&bytes).unwrap();
            }
            entries = vec![("Pixels.zip".into(), writer.finish().unwrap().into_inner())];
            PickKind::File
        } else {
            PickKind::Folder
        };
        let files = Arc::new(MemFiles::default());
        let picker = StagedPicker::new(Box::new(Pick(entries)), files.clone(), "input");
        picker.start(kind);
        let path = picker.take_source().unwrap().unwrap();
        let project = crate::inspect::project_dir(files.as_ref(), &path);
        let info = crate::inspect_in(files.as_ref(), &path).unwrap();
        let settings =
            settings_view::SettingsView::new_in(files.as_ref(), vec![], Some(project)).unwrap();
        let review = review::Review::web(
            project,
            &info,
            None,
            &settings,
            &resources_view::Resources::for_test(1),
        );
        let mut backend = crate::Backend::new(vec![], None);
        backend.use_builder(Arc::new(Build(false)), files.clone());
        let id = backend.submit(&review.request).unwrap();
        backend.poll_games();
        let job = backend.job(id).unwrap();
        let output = job.progress.executable.expect("published project");
        let saver = Arc::new(Recorded(Default::default()));
        let mut view = SourceView {
            services: Services {
                files: files.clone(),
                saver: saver.clone(),
                site: Arc::new(Saves),
                ..Default::default()
            },
            ..Default::default()
        };
        if result {
            files.remove(project).unwrap();
            view.web_action(build::WebAction::Manage, Some(&output));
        } else {
            view.manage_storage(settings.project);
        }
        let ctx = Context::default();
        install_fonts(&ctx);
        let body = Rect::from_min_size(pos2(0., 0.), vec2(390., 844.));
        let out = crate::test_frame(
            &ctx,
            egui::RawInput {
                screen_rect: Some(body),
                ..Default::default()
            },
            |ui| view.storage.as_mut().unwrap().show(ui, true),
        );
        let labels: Vec<_> = out
            .shapes
            .iter()
            .filter_map(|s| match &s.shape {
                egui::Shape::Text(t) => Some(t.galley.text()),
                _ => None,
            })
            .collect();
        assert!(
            labels
                .windows(2)
                .any(|row| row == ["Project and saves", "Pixels"]),
            "{labels:?}"
        );
        assert!(!labels
            .iter()
            .any(|text| text.contains("Original source not included")));
        view.storage.as_mut().unwrap().export();
        let saved = saver.0.lock().unwrap();
        let entries = tar::Archive::new(saved[0].1.as_slice())
            .entries()
            .unwrap()
            .map(|entry| {
                let mut entry = entry.unwrap();
                let name = entry.path().unwrap().into_owned();
                let mut bytes = Vec::new();
                entry.read_to_end(&mut bytes).unwrap();
                (name, bytes)
            })
            .collect::<std::collections::BTreeMap<_, _>>();
        let get = |suffix: &str| {
            entries
                .iter()
                .find_map(|(path, bytes)| path.ends_with(suffix).then_some(bytes.as_slice()))
        };
        assert_eq!(get("relift.toml"), Some(manifest.as_bytes()), "{entries:?}");
        assert_eq!(get("c/palette.c"), Some(SOURCE));
        assert_eq!(get("original/cart.nds"), None);
        assert_eq!(get("Pixels.wasm"), Some(PROGRAM));
        assert_eq!(get(SAVE), Some(b"battery save".as_slice()));
    }

    #[test]
    fn browser_project_backup_from_zip_result_manage() {
        imported_project_backup(true, true);
    }

    #[test]
    fn browser_project_backup_from_zip_settings_manage() {
        imported_project_backup(true, false);
    }

    #[test]
    fn browser_project_backup_from_folder_result_manage() {
        imported_project_backup(false, true);
    }

    #[test]
    fn browser_project_backup_from_folder_settings_manage() {
        imported_project_backup(false, false);
    }

    #[test]
    fn manage_opens_browser_storage_for_the_project_and_done_closes_it() {
        let files = crate::platform::MemFiles::default();
        let mut view = SourceView {
            services: crate::platform::Services {
                files: std::sync::Arc::new(files),
                ..Default::default()
            },
            ..SourceView::default()
        };
        view.manage_storage(Some(std::path::PathBuf::from("library/pad")));
        assert!(view.storage_open());
        view.close_storage();
        assert!(!view.storage_open());
        view.manage_storage(None);
        assert!(!view.storage_open(), "no project, nothing to manage");
    }

    fn storage_texts(width: f32, bundled: bool) -> Vec<String> {
        let mut view = SourceView {
            bundled,
            services: crate::platform::Services {
                files: std::sync::Arc::new(crate::platform::MemFiles::default()),
                ..Default::default()
            },
            ..SourceView::default()
        };
        view.manage_storage(Some(std::path::PathBuf::from("library/pad")));
        let ctx = Context::default();
        install_fonts(&ctx);
        let body = Rect::from_min_size(pos2(0., 0.), vec2(width, 800.));
        let mut queue = crate::queue::Recorder::default();
        let out = crate::test_frame(
            &ctx,
            egui::RawInput {
                screen_rect: Some(body),
                ..Default::default()
            },
            |ui| view.show(ui, body, &mut queue, &crate::Manager::default()),
        );
        out.shapes
            .iter()
            .filter_map(|s| match &s.shape {
                egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
                _ => None,
            })
            .collect()
    }

    #[test]
    fn a_phone_draws_the_step_rail_above_browser_storage_with_no_step_active() {
        let texts = storage_texts(390., false);
        let rail: Vec<_> = texts
            .iter()
            .map(String::as_str)
            .filter(|text| STEPS.contains(text) || *text == "Mods")
            .collect();
        assert_eq!(rail, STEPS);
        assert!(
            !texts.iter().any(|t| t.starts_with("Step ")),
            "storage is not a step of the wizard"
        );
    }

    #[test]
    fn a_phone_storage_rail_includes_bundled_mods_in_wizard_order() {
        let texts = storage_texts(390., true);
        let rail: Vec<_> = texts
            .iter()
            .map(String::as_str)
            .filter(|text| STEPS.contains(text) || *text == "Mods")
            .collect();
        assert_eq!(
            rail,
            [
                "Source",
                "Settings",
                "Mods",
                "Resources",
                "Review",
                "Build",
                "Result"
            ],
        );
    }

    #[test]
    fn a_wide_window_draws_browser_storage_without_the_rail() {
        let texts = storage_texts(1280., true);
        assert!(!texts.iter().any(|t| t == "Resources"));
    }
}
