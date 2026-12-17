//! Scan receipts off the paint thread. A missing receipt is an unmanaged build.
use super::*;
use std::{
    collections::{BTreeMap, BTreeSet},
    path::{Path, PathBuf},
    time::{Duration, Instant},
};

type Changes = BTreeMap<String, Vec<String>>;

#[derive(Default)]
pub(super) struct Updates {
    projects: BTreeMap<String, PathBuf>,
    changes: Changes,
    pending: BTreeSet<String>,
    scan: Option<std::thread::JoinHandle<Changes>>,
    next: Option<Instant>,
    back_to: Option<String>,
    titles: BTreeMap<String, String>,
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

pub(super) struct RuntimeEditor {
    title: String,
    receipt: Result<crate::rebuild::Inputs, String>,
    chosen: Option<String>,
}

impl RuntimeEditor {
    fn open(title: String, project: &Path, manager: &crate::Manager) -> Self {
        let receipt = crate::rebuild::load(project)
            .map_err(|e| format!("Could not read the build record: {e}"))
            .and_then(|r| {
                r.map(|r| r.inputs)
                    .ok_or_else(|| "No build record found for this program.".to_string())
            });
        let chosen = receipt.as_ref().ok().and_then(|inputs| {
            let id = format!("runtime-{}-{}", inputs.guest, manager.host());
            manager.pins().get(&title, &id).map(str::to_owned)
        });
        Self {
            title,
            receipt,
            chosen,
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
        let inputs = match &self.receipt {
            Ok(inputs) => inputs,
            Err(message) => {
                ui.label(message);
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
        if self.scan.is_some() {
            ctx.request_repaint_after(Duration::from_millis(100));
            return;
        }
        let now = Instant::now();
        if self.next.is_some_and(|t| t > now)
            && entries.iter().all(|e| self.projects.contains_key(&e.id))
        {
            return;
        }
        self.next = Some(now + Duration::from_secs(4));
        self.titles = entries
            .iter()
            .map(|e| (e.id.clone(), e.title.clone()))
            .collect();
        self.projects = entries
            .iter()
            .filter_map(|e| Some((e.id.clone(), lib.project(&e.id)?)))
            .collect();
        let Some(cli) = cli else {
            return;
        };
        if self.projects.is_empty() {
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
            work.push((e.id.clone(), project.clone(), built, runtime));
        }
        let cli = cli.to_owned();
        self.scan = Some(std::thread::spawn(move || {
            work.into_iter()
                .map(|(id, dir, built, runtime)| {
                    let changes = built
                        .reasons(&cli, &dir, runtime.as_deref())
                        .unwrap_or_else(|e| vec![e.to_string()]);
                    (id, changes)
                })
                .collect()
        }));
        ctx.request_repaint_after(Duration::from_millis(100));
    }

    pub fn title(&self, id: &str) -> Option<&str> {
        self.titles.get(id).map(String::as_str)
    }
    pub fn take_return(&mut self) -> Option<String> {
        self.back_to.take()
    }
    pub fn reasons(&self, id: &str) -> &[String] {
        self.changes.get(id).map_or(&[], Vec::as_slice)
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
    /// Opens the Build settings of the project in `project`, as the project
    /// menu does. Does nothing without a relift CLI.
    pub fn open_build_settings(&mut self, project: &std::path::Path) {
        if let Some(cli) = &self.relift {
            self.source = Some(source_view::SourceView::existing(
                cli,
                project,
                &QueueEvent::BuildSettings(String::new()),
                &self.components,
            ));
        }
    }

    pub(super) fn project_action(
        &mut self,
        id: String,
        event: QueueEvent,
        queue: &mut dyn QueueSink,
    ) {
        queue.send(event.clone());
        if matches!(event, QueueEvent::GameSettings(_)) {
            self.updates.graphics = Some(Graphics::open(
                self.updates.title(&id).unwrap_or(&id).to_owned(),
                self.updates.projects.get(&id),
                super::game_profile(&id),
            ));
            self.preferences_open = true;
            return;
        }
        let (Some(cli), Some(project)) = (&self.relift, self.updates.projects.get(&id)) else {
            return;
        };
        if matches!(event, QueueEvent::Runtime(_)) {
            self.updates.runtime = Some(RuntimeEditor::open(
                self.updates.title(&id).unwrap_or_default().to_owned(),
                project,
                &self.components,
            ));
            self.preferences_open = true;
            return;
        }
        self.updates.back_to = Some(id.clone());
        let game = self.updates.title(&id).unwrap_or_default().to_owned();
        self.source = Some(source_view::SourceView::existing(
            cli,
            project,
            &event,
            &self.components,
        ));
        if let Some(view) = &mut self.source {
            view.game = game;
            view.retitle();
        }
        self.updates.next = None;
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn desktop_upscaler_selector_is_320_points_wide() {
        let ctx = Context::default();
        install_fonts(&ctx);
        let mut graphics = Graphics::open("Test".into(), None, None);
        graphics.choices.push(("dlss", "NVIDIA DLSS"));
        let out = ctx.run_ui(Default::default(), |ui| {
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
            "Hello".into(),
            QueueEvent::GameSettings("Hello".into()),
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
        let out = ctx.run_ui(raw, |ui| {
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
    fn runtime_action_explains_missing_receipt_instead_of_opening_all_components() {
        let project = tempfile::tempdir().unwrap();
        let mut launcher = Launcher {
            relift: Some(project.path().join("relift")),
            ..Default::default()
        };
        launcher
            .updates
            .projects
            .insert("a".into(), project.path().into());
        launcher.updates.titles.insert("a".into(), "Hello".into());
        let mut queue = crate::queue::Recorder::default();
        launcher.project_action("a".into(), QueueEvent::Runtime("a".into()), &mut queue);
        assert!(!launcher.queue_open);
        let ctx = Context::default();
        let out = ctx.run_ui(Default::default(), |ui| launcher.show(ui, &(), &mut queue));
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
        launcher.updates.projects.insert("a".into(), project.into());
        launcher.updates.titles.insert("a".into(), "Hello".into());
        let mut queue = crate::queue::Recorder::default();
        launcher.project_action("a".into(), QueueEvent::Runtime("a".into()), &mut queue);
        let ctx = Context::default();
        let out = ctx.run_ui(Default::default(), |ui| launcher.show(ui, &(), &mut queue));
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
        u.changes
            .insert("a".into(), vec!["Game file changed".into()]);
        assert_eq!(u.badge("a"), Some("Update"));
        assert_eq!(u.menu("a")[2].0, "Review rebuild");
        u.pending.insert("a".into());
        assert_eq!(u.badge("a"), Some("Build queued"));
        assert!(u.menu("a").iter().all(|(n, _)| *n != "Review rebuild"));
    }
}
