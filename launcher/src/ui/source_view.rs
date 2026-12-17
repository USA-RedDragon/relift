//! Source step of the new-build wizard. Selection is read-only: no import or launch.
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

#[derive(Default)]
pub(super) struct SourceView {
    pub(super) closed: bool,
    pub(super) components_requested: bool,
    standalone: bool,
    /// The library title of the game a project screen belongs to, for the header's back control.
    pub(super) game: String,
    reasons: Vec<String>,
    selection: Option<(PathBuf, SourceInspection)>,
    manual: Option<&'static str>,
    as_library: bool,
    artwork: std::cell::OnceCell<Option<egui::TextureHandle>>,
    picker: Option<Kind>,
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
    build: Option<build::Build>,
    /// The relift binary that describes the settings (`--cli`).
    pub(super) relift: Option<PathBuf>,
    /// Where Continue creates the project folder (`--library`, or the
    /// platform default).
    pub(super) library: Option<PathBuf>,
    pub(super) defaults: super::preferences::BuildDefaults,
}

#[derive(Clone, Copy)]
enum Kind {
    File,
    Folder,
}

pub(in crate::ui) mod build;
pub(super) mod review;

/// A title that fits the header's back control.
fn short(title: &str) -> String {
    let mut t: String = title.chars().take(16).collect();
    if title.chars().count() > 16 {
        t.push('…');
    }
    t
}

impl SourceView {
    pub(super) fn library_project(
        project: crate::addons::Project,
        relift: Option<PathBuf>,
    ) -> Self {
        let mut view = Self {
            relift,
            ..Default::default()
        };
        view.select(project.path.clone());
        match review::Review::library(project) {
            Ok(review) => view.review = Some(review),
            Err(e) => view.error = Some(e.to_string()),
        }
        view
    }
    fn open_library(&mut self, path: &std::path::Path) {
        let imported = path.is_file() && crate::scan::is_library(path);
        let project = if imported {
            self.import_library(path)
        } else {
            crate::addons::Project::open(if path.is_file() {
                path.parent().unwrap_or(path)
            } else {
                path
            })
        };
        match project.and_then(review::Review::library) {
            Ok(review) => {
                if imported {
                    self.select(review.request.project.clone());
                }
                self.review = Some(review);
            }
            Err(e) => self.error = Some(e.to_string()),
        }
    }
    fn import_library(&self, path: &std::path::Path) -> std::io::Result<crate::addons::Project> {
        use std::io::Error;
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
            .arg(abi)
            .arg(source)
            .output();
        if !result.as_ref().is_ok_and(|v| v.status.success()) {
            let _ = std::fs::remove_dir(&dir);
            return Err(Error::other(
                String::from_utf8_lossy(&result?.stderr).trim().to_owned(),
            ));
        }
        crate::addons::Project::open(&dir)
    }
    pub(super) fn existing(
        cli: &std::path::Path,
        project: &std::path::Path,
        event: &QueueEvent,
        components: &crate::Manager,
    ) -> Self {
        let mut view = Self {
            relift: Some(cli.to_owned()),
            ..Default::default()
        };
        if let Err(e) = view.open_existing(cli, project, event, components) {
            view.settings = Some(Err(e));
            view.standalone = false;
            view.mods = None;
        }
        view
    }

    fn open_existing(
        &mut self,
        cli: &std::path::Path,
        project: &std::path::Path,
        event: &QueueEvent,
        components: &crate::Manager,
    ) -> Result<(), String> {
        let mut info = inspect_source(project).map_err(|e| e.to_string())?;
        let guest = info
            .detected
            .filter(|_| info.is_project)
            .ok_or("Cannot identify this project.")?;
        let settings = settings_view::open_step(Some(cli), None, project, &info, Some(guest), None)
            .map_err(|e| match e {
                settings_view::StepError::Source(s) | settings_view::StepError::Settings(s) => s,
            })?;
        let mut path = project.to_owned();
        if let Some(built) = crate::rebuild::load(project).map_err(|e| e.to_string())? {
            let runtime =
                components.runtime_for(guest, components.host(), &info.title().unwrap_or_default());
            self.reasons = built
                .reasons(cli, project, runtime.as_ref().map(|r| r.version.as_str()))
                .map_err(|e| e.to_string())?;
            if let Some(update) = built.inputs.update() {
                path = update.to_owned();
                info.is_project = false;
            }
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
            self.review_project(components);
        }
        Ok(())
    }

    /// Back inside a game's Mods: the options screen returns to the list. False when there is nothing
    /// to go up to inside this view.
    pub(super) fn up(&mut self) -> bool {
        match &mut self.mods {
            Some(Ok(v)) if self.standalone => v.back(),
            _ => false,
        }
    }

    /// What the header's back control says: a game's Mods go up one level, not to the Library.
    pub(super) fn back_label(&self) -> Option<String> {
        if !self.standalone {
            return None;
        }
        match &self.mods {
            Some(Ok(v)) if v.options.is_some() => Some("Mods".into()),
            Some(Ok(_)) => Some(short(&self.game)),
            _ => None,
        }
    }

    pub(super) fn project_mods(&self) -> bool {
        self.standalone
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
            let mut review =
                review::Review::new(path, info, self.manual, settings, resources, components)
                    .with_mods(self.mods.as_ref().and_then(|m| m.as_ref().ok()));
            review.reason = Some(if self.reasons.is_empty() {
                "Code patches changed. Recompile affected code and relink".into()
            } else {
                self.reasons.join(" · ")
            });
            self.review = Some(review);
        }
        self.resources = Some(resources);
    }

    fn project_editor(
        &mut self,
        ui: &mut Ui,
        body: Rect,
        dropped: &[Option<PathBuf>],
        components: &crate::Manager,
    ) {
        let Some(Ok(view)) = &mut self.mods else {
            return;
        };
        let phone = body.width() <= 730.;
        let mut review = false;
        ui.scope_builder(egui::UiBuilder::new().max_rect(body), |ui| {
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
                                        if rebuild {
                                            review = true;
                                        } else if let Err(e) = view.apply() {
                                            view.model.conflict = Some(e);
                                        } else {
                                            self.closed = true;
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
        self.build.is_none()
            && (self.picker.is_some() || self.settings.is_some() || self.review.is_some())
    }
    pub(super) fn submitted(&self) -> bool {
        self.build.is_some()
    }

    pub(super) fn job_id(&self) -> Option<crate::JobId> {
        self.build.as_ref().map(|b| b.id)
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
    fn select(&mut self, path: PathBuf) {
        self.checked = false;
        self.artwork.take();
        self.selection = None;
        self.manual = None;
        self.error = None;
        if let Some(kind) = self.picker {
            if matches!(kind, Kind::File) && path.is_dir() {
                self.error = Some("This is a folder. Choose a file instead.".into());
                return;
            }
            if matches!(kind, Kind::Folder) && path.is_file() {
                self.error = Some("This is a file. Choose a folder instead.".into());
                return;
            }
        }
        match inspect_source(&path) {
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
                    .find(|p| p.is_file())
                    {
                        self.interface = abi.display().to_string();
                    }
                }
                self.as_library = info.detected == Some("library");
                self.selection = Some((path, info));
                self.picker = None;
            }
            Err(e) => self.error = Some(format!("Cannot read source: {e}")),
        }
    }

    pub(super) fn show(
        &mut self,
        ui: &mut Ui,
        body: Rect,
        queue: &mut dyn QueueSink,
        components: &crate::manager::Manager,
    ) {
        let dropped = ui.input(|i| {
            i.raw
                .dropped_files
                .iter()
                .map(|d| d.path.clone())
                .collect::<Vec<_>>()
        });
        if self.project_mods() {
            self.project_editor(ui, body, &dropped, components);
            return;
        }
        if !dropped.is_empty()
            && self.build.is_none()
            && (self.mods.is_none() || self.resources.is_some())
        {
            *self = Self {
                relift: self.relift.take(),
                library: self.library.take(),
                ..Self::default()
            };
            match dropped.as_slice() {
                [Some(path)] => self.select(path.clone()),
                _ => self.error = Some("Drop one file or folder from this device.".into()),
            }
        }
        let phone = body.width() <= 730.;
        let p = ui.painter().clone();
        let job = self.build.as_mut().and_then(|b| b.snapshot(queue));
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
                if build.rebuild {
                    self.build = None;
                }
                return;
            }
        }
        let missing = self.review.as_ref().is_some_and(|r| !r.missing.is_empty());
        let mut names = STEPS.to_vec();
        if missing {
            names.insert(4, "Download");
        }
        let mods = self
            .selection
            .as_ref()
            .and_then(|(_, info)| info.selected(self.manual))
            .is_some_and(|g| matches!(g, "switch" | "gb" | "gba"));
        let step = if job
            .as_ref()
            .is_some_and(|j| *j.state() == crate::JobState::Done)
        {
            names.len() - 1
        } else if job.is_some() {
            names.len() - 2
        } else if self.download {
            4
        } else if self.review.is_some() {
            3
        } else if self.resources.is_some() {
            2
        } else {
            usize::from(self.settings.is_some())
        };
        if mods {
            names.insert(2, "Mods");
        }
        let editing = self.mods.is_some()
            && self.resources.is_none()
            && self
                .settings
                .as_ref()
                .is_some_and(|s| s.as_ref().is_ok_and(|s| s.targets_ready()));
        let displayed = if editing {
            2
        } else {
            step + usize::from(mods && step >= 2)
        };
        let head = body.top() + 55.;
        let foot = (body.bottom() - 74.).max(head);
        let shortcut = Rect::from_center_size(pos2(body.left() + 60., head - 27.), vec2(108., 44.));
        p.text(
            pos2(body.left() + 16., shortcut.center().y),
            Align2::LEFT_CENTER,
            "Components",
            egui::FontId::proportional(14.),
            tone_accent(),
        );
        self.components_requested = button(ui, shortcut, "Components", Role::Header);
        let center = pos2(body.right() - 27., head - 27.);
        let close = Rect::from_center_size(center, vec2(44., 44.));
        for dy in [-6., 6.] {
            let d = vec2(6., dy);
            p.line_segment([center - d, center + d], Stroke::new(1.6, tone_accent()));
        }
        if button(ui, close, "Close builder", Role::Header) {
            if let Some(build) = self.build.as_mut().filter(|_| {
                job.as_ref().is_some_and(|j| {
                    matches!(
                        j.state(),
                        crate::JobState::Active | crate::JobState::Waiting
                    )
                })
            }) {
                build.confirm = true;
            } else {
                self.closed = true;
            }
        }
        p.text(
            pos2(body.right() - 56., head - 27.),
            Align2::RIGHT_CENTER,
            format!("Step {} of {}", displayed + 1, names.len()),
            egui::FontId::proportional(13.),
            tone_mut(),
        );
        p.hline(body.x_range(), head, Stroke::new(1., tone_soft()));
        p.hline(body.x_range(), foot, Stroke::new(1., tone_line()));
        let mid = Rect::from_min_max(pos2(body.left(), head + 1.), pos2(body.right(), foot));
        ui.scope_builder(egui::UiBuilder::new().max_rect(mid), |ui| {
            egui::ScrollArea::vertical()
                .auto_shrink([false, false])
                .id_salt(("source-step", displayed))
                .show(ui, |ui| {
                    let origin = ui.cursor().min;
                    let width = ui.available_width();
                    let nav_size = if phone {
                        vec2(width, 122.)
                    } else {
                        vec2(217., mid.height().max(40. + names.len() as f32 * 54.))
                    };
                    let nav_origin = if phone || mid.height() < nav_size.y {
                        origin
                    } else {
                        mid.min
                    };
                    steps(
                        ui,
                        Rect::from_min_size(nav_origin, nav_size),
                        phone,
                        displayed,
                        &names,
                    );
                    let inset = if phone {
                        16.
                    } else {
                        (width * 0.05).clamp(24., 64.)
                    };
                    let offset = if phone {
                        vec2(inset, nav_size.y + 20.)
                    } else {
                        vec2(nav_size.x + inset, if step == 3 { 22. } else { 40. })
                    };
                    let area = Rect::from_min_size(
                        origin + offset,
                        vec2((width - offset.x - inset).max(1.), 0.),
                    );
                    ui.scope_builder(egui::UiBuilder::new().max_rect(area), |ui| {
                        ui.spacing_mut().item_spacing.y = 8.;
                        if let Some(review) = &mut self.review {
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
                                build::download(ui, phone, review);
                                return;
                            }
                            if let Some(edit) = review.show(ui, phone) {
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
                            }
                            ui.add_space(18.);
                            return;
                        }
                        ui.label(RichText::new("Choose a source").font(bold(if phone {
                            24.
                        } else {
                            28.
                        })));
                        ui.label(
                            RichText::new("Choose an executable, a library or a relift project.")
                                .color(tone_mut()),
                        );
                        ui.add_space(16.);
                        if let Some(error) = &self.error {
                            ui.label(RichText::new(error).color(tone_error()));
                        }
                        if self.selection.is_some() {
                            self.details(ui, phone);
                        } else if let Some(kind) = self.picker {
                            self.path_entry(ui, kind);
                        } else {
                            self.drop_zone(ui, phone);
                        }
                        ui.add_space(18.);
                    });
                });
        });
        let y = foot + 37.;
        if let (Some(build), Some(job)) = (&mut self.build, &job) {
            if build.footer(ui, body, y, job, queue) {
                if *job.state() == crate::JobState::Done {
                    self.closed = true;
                } else {
                    self.build = None;
                }
            }
            return;
        }
        let w = if phone { 70. } else { 100. };
        let x = body.left() + if phone { 14. } else { 24. };
        let back = Rect::from_center_size(pos2(x + w / 2., y), vec2(w, 44.));
        let reset = Rect::from_center_size(pos2(back.right() + 54., y), vec2(96., 44.));
        p.rect_stroke(
            back,
            8,
            Stroke::new(1., tone_line()),
            egui::StrokeKind::Inside,
        );
        p.text(
            back.center(),
            Align2::CENTER_CENTER,
            "Back",
            bold(14.),
            if self.picker.is_some() || self.settings.is_some() || self.review.is_some() {
                tone_ink()
            } else {
                tone_line()
            },
        );
        let escape = ui.is_enabled()
            && !egui::Popup::is_any_open(ui.ctx())
            && ui.input(|i| i.key_pressed(Key::Escape));
        if (self.settings.is_some() || self.review.is_some())
            && (button(ui, back, "Back", Role::Footer(displayed)) || escape)
        {
            if !std::mem::take(&mut self.download)
                && self.review.take().is_none()
                && self.resources.take().is_none()
                && self.mods.take().is_none()
            {
                self.settings = None;
            }
        } else if self.picker.is_some()
            && (button(ui, back, "Back", Role::Footer(displayed)) || escape)
        {
            *self = Self::default();
        }
        p.text(
            reset.center(),
            Align2::CENTER_CENTER,
            "Start over",
            bold(14.),
            tone_accent(),
        );
        if button(ui, reset, "Start over", Role::Footer(displayed)) {
            *self = Self {
                relift: self.relift.take(),
                library: self.library.take(),
                ..Self::default()
            };
        }
        let label = if self.download {
            "Check again"
        } else if step == 3 && !missing {
            "Add to queue"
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
        let ready = self
            .mods
            .as_ref()
            .is_none_or(|v| v.as_ref().is_ok_and(|v| v.model.conflict.is_none()))
            && (self.download || self.review.as_ref().is_none_or(|r| r.error.is_none()))
            && self
                .resources
                .as_ref()
                .is_none_or(|res| res.as_ref().is_ok_and(|r| r.jobs() > 0))
            && match &self.settings {
                Some(s) => s.as_ref().is_ok_and(|s| s.targets_ready()),
                None => self.selection.as_ref().is_some_and(|(_, info)| {
                    info.selected(self.manual).is_some()
                        && self.as_library == (info.detected == Some("library"))
                }),
            };
        if ready && button(ui, next, label, Role::Footer(displayed)) {
            if let Some(review) = self.review.as_mut().filter(|r| r.request.library.is_some()) {
                match queue.submit(&review.request) {
                    Ok(id) => self.build = Some(build::Build::new(id)),
                    Err(error) => review.error = Some(error),
                }
            } else if let (Some(Ok(settings)), Some((path, _)), Some(cli)) =
                (&self.settings, &self.selection, &self.relift)
            {
                if self.download {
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
                                    .with_mods(self.mods.as_ref().and_then(|m| m.as_ref().ok())),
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
                        match queue.submit(&review.request) {
                            Ok(id) => self.build = Some(build::Build::new(id)),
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
                        .with_mods(self.mods.as_ref().and_then(|m| m.as_ref().ok())),
                    );
                } else if mods && self.mods.is_none() {
                    let (_, info) = self.selection.as_ref().unwrap();
                    self.mods = Some(mods_view::ModsView::open(
                        cli,
                        settings.project.as_deref().unwrap(),
                        info.selected(self.manual).unwrap(),
                        path,
                        info,
                    ));
                } else {
                    self.resources = Some(resources_view::Resources::open(cli, path, settings));
                }
            } else if let Some((path, previous)) = self.selection.take() {
                let manual = self.manual;
                self.select(path);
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
                        match super::settings_view::open_step(
                            self.relift.as_deref(),
                            self.library.as_deref(),
                            path,
                            info,
                            info.selected(self.manual),
                            Some(&self.defaults),
                        ) {
                            Ok(view) => self.settings = Some(Ok(view)),
                            // No title or no library: stay on Source and say why.
                            Err(super::settings_view::StepError::Source(e)) => self.error = Some(e),
                            Err(super::settings_view::StepError::Settings(e)) => {
                                self.settings = Some(Err(e))
                            }
                        }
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
            bold(14.),
            tone_paper(),
        );
    }

    fn drop_zone(&mut self, ui: &mut Ui, phone: bool) {
        let gap = if phone { 8. } else { 20. };
        let margin = if phone { 14 } else { 25 };
        let frame = egui::Frame::new().inner_margin(margin).show(ui, |ui| {
            ui.set_min_width(ui.available_width());
            ui.spacing_mut().item_spacing = Vec2::splat(gap);
            ui.horizontal_wrapped(|ui| {
                ui.vertical(|ui| {
                    ui.spacing_mut().item_spacing.y = 4.;
                    ui.label(RichText::new("Select a file or folder").font(bold(15.)));
                    ui.label(
                        RichText::new("Your source stays in place.")
                            .small()
                            .color(tone_mut()),
                    );
                });
                for (kind, label) in [
                    (Kind::File, "Choose file…"),
                    (Kind::Folder, "Choose folder…"),
                ] {
                    let focus = !self.focused_once && matches!(kind, Kind::File);
                    self.focused_once = true;
                    if action(ui, label, matches!(kind, Kind::File), focus) {
                        self.error = None;
                        self.picker = Some(kind);
                        self.focus_input = true;
                    }
                }
            });
        });
        let r = frame.response.rect;
        let color = if ui.input(|i| !i.raw.hovered_files.is_empty()) {
            tone_accent()
        } else {
            tone_line()
        };
        let mut outline = Vec::new();
        egui::epaint::tessellator::path::rounded_rectangle(&mut outline, r, 10.0.into());
        outline.push(outline[0]);
        ui.painter().extend(egui::Shape::dashed_line(
            &outline,
            Stroke::new(1.5, color),
            5.,
            4.,
        ));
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
                .vertical_align(Align::Center)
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
            self.select(PathBuf::from(&self.input));
        }
    }

    fn details(&mut self, ui: &mut Ui, phone: bool) {
        let Some((path, info)) = &self.selection else {
            return;
        };
        let mut change = false;
        egui::Frame::new()
            .fill(tone_bg())
            .corner_radius(9)
            .inner_margin(16)
            .show(ui, |ui| {
                ui.set_min_width(ui.available_width());
                ui.horizontal(|ui| {
                    if info.detected == Some("switch") && !info.is_project {
                        if let Some(cover) = self.artwork.get_or_init(|| {
                            crate::inspect::package_art(path).map(|art| {
                                ui.ctx().load_texture(
                                    "source-cover",
                                    art,
                                    egui::TextureOptions::LINEAR,
                                )
                            })
                        }) {
                            ui.add(
                                egui::Image::new(cover)
                                    .fit_to_exact_size(vec2(58., 76.))
                                    .corner_radius(6),
                            );
                        }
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
                    change = ui.link("Change…").nav().clicked();
                });
            });
        {
            ui.add_space(12.);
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
                egui::ComboBox::from_id_salt("source-system")
                    .width(ui.available_width())
                    .selected_text(info.selected(self.manual).map_or("Choose a system", system))
                    .show_ui(ui, |ui| {
                        ui.selectable_value(&mut self.manual, None, "Automatic")
                            .option(ui);
                        for &guest in SOURCE_GUESTS {
                            ui.selectable_value(&mut self.manual, Some(guest), system(guest))
                                .option(ui);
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
        }
        ui.collapsing(RichText::new("Source details").color(tone_accent()), |ui| {
            ui.monospace(path.display().to_string());
        })
        .header_response
        .nav();
        if change {
            *self = Self::default();
        }
    }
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

fn guest_name(id: &str) -> &str {
    match id {
        "switch" => "Nintendo Switch",
        "linux" => "Linux",
        "macos" => "macOS",
        "windows" => "Windows",
        "gb" => "Game Boy",
        "gba" => "Game Boy Advance",
        "nds" => "Nintendo DS",
        "n64" => "Nintendo 64",
        "gc" => "GameCube",
        "sms" => "Master System",
        _ => id,
    }
}

fn action(ui: &mut Ui, label: &str, primary: bool, focus: bool) -> bool {
    let text =
        RichText::new(label)
            .font(bold(14.))
            .color(if primary { tone_paper() } else { tone_ink() });
    let mut b = egui::Button::new(text).min_size(vec2(0., 44.));
    if primary {
        b = b.fill(tone_accent()).stroke(Stroke::NONE);
    }
    let response = ui.add(b).nav();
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
    response.clicked()
}

fn steps(ui: &Ui, rect: Rect, phone: bool, active: usize, names: &[&str]) {
    let p = ui.painter();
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
    for (i, name) in names.iter().enumerate() {
        let r = if phone {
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
        let c = if phone {
            r.center_top() + vec2(0., 15.)
        } else {
            r.left_center() + vec2(27., 0.)
        };
        if i == active {
            p.rect_filled(
                r,
                8,
                if DARK.get() {
                    Color32::from_rgb(33, 39, 51)
                } else {
                    Color32::from_rgb(225, 232, 250)
                },
            );
            p.circle_filled(c, if phone { 11. } else { 13. }, tone_accent());
        } else {
            p.circle_stroke(
                c,
                if phone { 11. } else { 13. },
                Stroke::new(1., tone_soft()),
            );
        }
        let muted = Color32::from_rgb(143, 146, 151);
        if i < active {
            let stroke = Stroke::new(1.4, tone_mut());
            let bend = c + vec2(-1., 3.);
            p.line_segment([c + vec2(-4., 0.), bend], stroke);
            p.line_segment([bend, c + vec2(4., -3.)], stroke);
        } else {
            p.text(
                c,
                Align2::CENTER_CENTER,
                i + 1,
                bold(if phone { 11. } else { 13. }),
                if i == active { tone_paper() } else { muted },
            );
        }
        let (at, align) = if phone {
            (c + vec2(0., 22.), Align2::CENTER_CENTER)
        } else {
            (c + vec2(25., 0.), Align2::LEFT_CENTER)
        };
        p.text(
            at,
            align,
            name,
            if i == active {
                bold(if phone { 10. } else { 14. })
            } else if phone && i < active {
                bold(10.)
            } else {
                egui::FontId::proportional(if phone { 11. } else { 14. })
            },
            if i == active {
                tone_accent()
            } else if i < active {
                tone_ink()
            } else {
                muted
            },
        );
    }
}

#[cfg(test)]
#[test]
fn a_games_mods_name_the_game_by_its_title_never_a_path() {
    let dir = tempfile::tempdir().unwrap();
    let mut view = SourceView::with_test_mods(dir.path());
    view.game = "Pokémon Scarlet".into();
    view.retitle();
    let Some(Ok(mods)) = &view.mods else {
        unreachable!()
    };
    assert_eq!(mods.game_title(), "Pokémon Scarlet");
    assert!(!mods.game_title().contains('/'));
    assert_eq!(view.back_label().as_deref(), Some("Pokémon Scarlet"));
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

#[cfg(test)]
mod tests {
    use super::*;
    use crate::queue::Recorder;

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
            let _ = ctx.run_ui(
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
    fn source_prompt_includes_executables_and_libraries_in_both_layouts() {
        for (width, height) in [(1280., 800.), (390., 844.)] {
            let ctx = Context::default();
            install_fonts(&ctx);
            let mut launcher = Launcher {
                source: Some(Default::default()),
                ..Default::default()
            };
            let out = ctx.run_ui(
                egui::RawInput {
                    screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(width, height))),
                    ..Default::default()
                },
                |ui| launcher.show(ui, &(), &mut Recorder::default()),
            );
            assert!(out.shapes.iter().any(|shape| matches!(&shape.shape,
                egui::Shape::Text(text) if text.galley.text() == "Choose an executable, a library or a relift project."
            )));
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
            let out = ctx.run_ui(Default::default(), |ui| view.details(ui, phone));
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
            assert!(out
                .textures_delta
                .set
                .iter()
                .any(|(_, d)| d.image.size() == [8, 8]));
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
            ctx.run_ui(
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
    fn raw_library_selection_never_starts_a_game_project() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("counter.so");
        crate::fixture_file(&path, b"\x7fELF").unwrap();
        let mut view = SourceView::default();
        view.select(path);
        let (_, info) = view.selection.unwrap();
        assert_eq!(info.selected(Some("linux")), Some("library"));
        assert!(!info.is_project);
        assert!(!dir.path().join("relift.toml").exists());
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
        let request = &view.review.as_ref().expect("import failed").request;
        assert_eq!(request.title, "demo");
        assert!(request.project.starts_with(lib.path()));
        assert_eq!(request.library.as_ref().unwrap().root, file);
        assert!(request.project.join("relift.toml").exists());
        view.review = None;
        view.open_library(&file);
        assert!(view.review.is_none(), "never overwrite an existing project");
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
        let view =
            SourceView::library_project(crate::addons::Project::open(dir.path()).unwrap(), None);
        let request = &view.review.expect("library review").request;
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
                screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(960., 640.))),
                ..Default::default()
            };
            ctx.run_ui(raw, |ui| launcher.show(ui, &(), &mut Recorder::default())).shapes.into_iter().any(|s| matches!(s.shape, egui::Shape::Rect(r) if r.rect.contains(pos2(886.,603.)) && r.fill==tone_accent()))
        };
        assert!(!draw(vec![]));
        draw(vec![egui::DroppedFile {
            path: Some(std::env::current_exe().unwrap()),
            ..Default::default()
        }]);
        assert!(draw(vec![]));
    }

    #[test]
    #[cfg(all(target_os = "linux", target_arch = "x86_64"))]
    #[ignore = "set RELIFT_GBC to a real .gbc dump and RELIFT_BINARY to relift"]
    fn continue_opens_settings_and_back_keeps_the_source() {
        let ctx = Context::default();
        let lib = std::env::temp_dir().join(format!("nav-lib-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&lib);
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
        let exe = std::path::PathBuf::from(std::env::var_os("RELIFT_GBC").expect("RELIFT_GBC"));
        let name = exe.file_name().unwrap().to_string_lossy().into_owned();
        let mut backend = crate::Backend::new(vec![lib.clone()], Some("/usr/bin/false".into()));
        let queue = backend.queue();
        let mut frame = |files: Vec<egui::DroppedFile>, events: Vec<egui::Event>| {
            let raw = egui::RawInput {
                dropped_files: files,
                events,
                screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(960., 1180.))),
                ..Default::default()
            };
            ctx.run_ui(raw, |ui| launcher.show(ui, &(), &mut backend))
                .shapes
                .into_iter()
                .filter_map(|s| match s.shape {
                    egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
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
        frame(vec![], vec![]);
        frame(
            vec![egui::DroppedFile {
                path: Some(exe.clone()),
                ..Default::default()
            }],
            vec![],
        );
        frame(vec![], vec![egui::Event::PointerMoved(pos2(886., 1143.))]);
        frame(vec![], click(pos2(886., 1143.)));
        let settings = frame(vec![], vec![]);
        assert!(settings.contains("Build settings"), "{settings}");
        assert!(
            settings.contains("Step 2 of 7") && settings.contains("Mods"),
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
        frame(vec![], click(pos2(886., 1143.)));
        let mods = frame(vec![], vec![]);
        for label in [
            "Step 3 of 7",
            "+ Import file",
            "Load order",
            "No pending changes",
        ] {
            assert!(mods.contains(label), "{mods}");
        }
        frame(vec![], click(pos2(886., 1143.)));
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
        frame(vec![], click(pos2(886., 1143.)));
        let review = frame(vec![], vec![]);
        let project = std::fs::read_dir(&lib)
            .unwrap()
            .next()
            .unwrap()
            .unwrap()
            .path();
        let output = review::short_path(&project.join("build/host"));
        assert!(review.contains(&output), "{review}");
        for label in [
            "Step 5 of 7",
            "Add to queue",
            "RAM",
            "Output",
            "Program features",
            "Packaging tool",
            "Build tools",
            "Ready offline",
            "Show CLI commands",
            &name,
        ] {
            assert!(review.contains(label), "{review}");
        }
        frame(vec![], click(pos2(886., 1143.)));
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
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(5);
        while !matches!(
            queue.lock().unwrap().jobs()[0].state(),
            crate::JobState::Failed(_)
        ) {
            assert!(std::time::Instant::now() < deadline);
            std::thread::yield_now();
        }
        assert!(frame(vec![], vec![]).contains("Build failed"));
        frame(vec![], click(pos2(74., 1143.)));
        assert!(frame(vec![], vec![]).contains("Review your build"));
        frame(vec![], click(pos2(74., 1143.)));
        assert!(frame(vec![], vec![]).contains("Build resources"));
        frame(vec![], click(pos2(74., 1143.)));
        assert!(frame(vec![], vec![]).contains("Load order"));
        frame(vec![], click(pos2(74., 1143.)));
        assert!(frame(vec![], vec![]).contains("Build settings"));
        let manifest = project.join("relift.toml");
        let original = std::fs::read(&manifest).unwrap();
        relift_cache::write_if_changed(
            &manifest,
            b"[toolchain]\nninja = \"missing-ninja-fixture\"\n",
        )
        .unwrap();
        let next = click(pos2(886., 1143.));
        frame(vec![], next.clone());
        frame(vec![], vec![]);
        frame(vec![], next.clone());
        frame(vec![], vec![]);
        frame(vec![], next.clone());
        let missing = frame(vec![], vec![]);
        assert!(
            missing.contains("Missing: Ninja") && !missing.contains("Add to queue"),
            "{missing}"
        );
        frame(vec![], next.clone());
        let download = frame(vec![], vec![]);
        assert!(
            download.contains("Download build tools") && download.contains("Check again"),
            "{download}"
        );
        relift_cache::write_if_changed(&manifest, &original).unwrap();
        frame(vec![], next);
        let ready = frame(vec![], vec![]);
        assert!(
            ready.contains("Add to queue") && !ready.contains("Download"),
            "{ready}"
        );
        assert_eq!(queue.lock().unwrap().jobs().len(), 1);
        for _ in 0..4 {
            frame(vec![], click(pos2(74., 1143.)));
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
    fn continue_without_a_title_stays_on_source_with_an_error() {
        let ctx = Context::default();
        let lib = std::env::temp_dir().join(format!("nav-none-{}", std::process::id()));
        let mut launcher = Launcher {
            source: Some(Default::default()),
            library_root: Some(lib.clone()),
            ..Default::default()
        };
        let mut frame = |files: Vec<egui::DroppedFile>, events: Vec<egui::Event>| {
            let raw = egui::RawInput {
                dropped_files: files,
                events,
                screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(960., 640.))),
                ..Default::default()
            };
            ctx.run_ui(raw, |ui| launcher.show(ui, &(), &mut Recorder::default()))
                .shapes
                .into_iter()
                .filter_map(|s| match s.shape {
                    egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
                    _ => None,
                })
                .collect::<Vec<_>>()
                .join("\n")
        };
        let at = pos2(886., 603.);
        let press = |pressed| egui::Event::PointerButton {
            pos: at,
            button: egui::PointerButton::Primary,
            pressed,
            modifiers: Default::default(),
        };
        frame(vec![], vec![]);
        frame(
            vec![egui::DroppedFile {
                path: Some(std::env::current_exe().unwrap()),
                ..Default::default()
            }],
            vec![],
        );
        frame(vec![], vec![egui::Event::PointerMoved(at)]);
        frame(
            vec![],
            vec![egui::Event::PointerMoved(at), press(true), press(false)],
        );
        let shown = frame(vec![], vec![]);
        assert!(
            shown.contains("Choose a source") && shown.contains("No title found"),
            "{shown}"
        );
        assert!(!lib.exists(), "no folder without a title");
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
                    .map(|path| egui::DroppedFile {
                        path: Some(path.clone()),
                        ..Default::default()
                    })
                    .collect(),
                ..Default::default()
            };
            ctx.run_ui(raw, |ui| launcher.show(ui, &(), &mut Recorder::default()))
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
        assert!(empty.contains("Select a file or folder"));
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
}
