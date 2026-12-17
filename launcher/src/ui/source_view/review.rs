//! Review the exact commands that will run, in the selected project.
use super::*;
use resources_view::{estimate, Resources};
use settings_view::SettingsView;
use std::path::Path;

pub(super) struct Review {
    interface: Vec<(String, Vec<String>)>,
    mod_path: String,
    pub(super) reason: Option<String>,
    rows: Vec<(&'static str, String, usize)>,
    pub(super) request: crate::BuildRequest,
    pub(super) missing: Vec<String>,
    pub(super) error: Option<String>,
    pub(super) targets: String,
}

impl Review {
    pub(super) fn library(project: crate::addons::Project) -> std::io::Result<Self> {
        let request = project.request()?;
        let rows = vec![
            ("Source", short_path(&project.root), 0),
            ("Project", short_path(&project.path.join("relift.toml")), 0),
            (
                "Build for",
                format!("{} · Shared and static library", request.targets),
                0,
            ),
            ("Output folder", short_path(&project.output()), 0),
        ];
        // Read once on entering Review, never while painting a frame. Only
        // describe declared functions; an unreadable interface is not empty.
        let mut interface = Vec::new();
        let abi = std::fs::read_to_string(&project.abi)
            .ok()
            .and_then(|text| toml::from_str::<toml::Table>(&text).ok());
        if let Some(abi) = abi {
            for (key, verb) in [("export", "the library offers"), ("import", "it needs")] {
                let Some(entries) = abi.get(&format!("{key}s")).and_then(toml::Value::as_table)
                else {
                    continue;
                };
                let n = entries.len();
                let s = if n == 1 { "" } else { "s" };
                let title = format!("{n} {key}{s} · function{s} {verb}");
                let functions = entries
                    .iter()
                    .map(|(name, sig)| {
                        format!(
                            "{name} · {}",
                            sig.as_str()
                                .map(str::to_owned)
                                .unwrap_or_else(|| sig.to_string())
                        )
                    })
                    .collect();
                interface.push((title, functions));
            }
        }
        Ok(Self {
            interface,
            rows,
            targets: request.targets.clone(),
            request,
            missing: vec![],
            error: None,
            reason: project
                .built()?
                .map(|_| format!("{} · {} library", project.namespace, project.guest)),
            mod_path: String::new(),
        })
    }
    pub(super) fn new(
        path: &Path,
        info: &SourceInspection,
        manual: Option<&'static str>,
        settings: &SettingsView,
        resources: &Resources,
        components: &crate::manager::Manager,
    ) -> Self {
        let project = settings.project.as_ref().expect("probed project");
        let guest = info.selected(manual).expect("checked source");
        let jobs = resources.jobs().to_string();
        let mut commands = Vec::new();
        let mut error = None;
        let title = info.title().unwrap_or_else(|| {
            project
                .file_name()
                .unwrap_or_default()
                .to_string_lossy()
                .into_owned()
        });
        let mut targets = settings.target_labels();
        let mut host_dir = None;
        for ((label, id), dir) in targets
            .iter_mut()
            .zip(settings.target_ids())
            .zip(resources.outputs())
        {
            if id == "host" {
                host_dir = Some(dir.to_owned());
                if cfg!(target_os = "linux")
                    && settings.appimage()
                    && matches!(guest, "switch" | "gb" | "gba" | "sms")
                {
                    label.push_str(" AppImage");
                }
            } else if id.starts_with("android-") {
                label.push_str(" APK");
            }
        }
        let targets = targets.join(" · ");
        if !info.is_project {
            match std::path::absolute(path)
                .ok()
                .and_then(|p| p.into_os_string().into_string().ok())
            {
                Some(source) => commands.push(vec![
                    "import".into(),
                    source,
                    "--progress".into(),
                    "json".into(),
                ]),
                None => error = Some("The source path cannot be passed to relift.".into()),
            }
        }
        let mut used = Vec::new();
        for (id, label) in settings.target_ids().zip(settings.target_labels()) {
            let host = if id == "host" { components.host() } else { id };
            let runtime = components.runtime_for(guest, host, &title);
            if let Some(why) = components.incompatible(guest, host, &title) {
                error.get_or_insert(why);
            }
            commands.push(build_args(
                id,
                &jobs,
                settings.development(),
                settings.appimage(),
                runtime.as_ref(),
            ));
            used.push((label, runtime));
        }
        let host_version = settings
            .target_ids()
            .zip(&used)
            .find(|(id, _)| *id == "host")
            .and_then(|(_, (_, r))| r.as_ref().map(|r| r.version.clone()));
        let inputs = match crate::Inputs::new(
            project,
            guest,
            (!info.is_project).then_some(path),
            host_version,
            vec![],
        ) {
            Ok(inputs) => Some(inputs),
            Err(e) => {
                error = Some(e.to_string());
                None
            }
        };
        let runtime = runtime_note(&used);
        let missing = resources.missing();
        let tools = if missing.is_empty() {
            "Ready offline".into()
        } else {
            format!("Missing: {}", missing.join(", "))
        };
        let mut budget = format!("{} GiB RAM · {jobs} jobs", resources.budget);
        if let Some(ms) = resources.time_ms() {
            budget.push_str(&format!(" · {}", estimate(ms)));
        }
        let outputs = settings
            .target_ids()
            .zip(resources.outputs())
            .map(|(id, dir)| {
                if id == "host" {
                    short_path(&project.join("build").join(id))
                } else {
                    short_path(dir)
                }
            })
            .collect::<Vec<_>>()
            .join("\n");
        let mut rows = vec![
            (
                "Source",
                format!("{} · {}", short_path(path), source_system(info, guest)),
                0,
            ),
            ("Project", short_path(project), 1),
            ("Targets", targets.clone(), 1),
            (
                "Build type",
                if settings.development() {
                    "Development"
                } else {
                    "Release"
                }
                .into(),
                1,
            ),
            (
                "Program features",
                if info.is_project {
                    "Project settings"
                } else if guest == "linux" {
                    "From application metadata"
                } else {
                    "On by default"
                }
                .into(),
                1,
            ),
            ("Output", outputs, 1),
            ("Build tools", tools, 2),
            ("Build resources", budget, 2),
        ];
        if let Some(packaging) = resources.packaging() {
            rows.insert(6, ("Packaging tool", packaging.into(), 2));
        }
        Self {
            interface: Vec::new(),
            reason: None,
            rows,
            mod_path: String::new(),
            request: crate::BuildRequest {
                library: None,
                inputs,
                title,
                project: project.clone(),
                commands,
                target_ms: resources.target_ms(),
                host_dir,
                targets: targets.clone(),
                runtime,
            },
            missing,
            error,
            targets,
        }
    }
    pub(super) fn with_mods(mut self, view: Option<&mods_view::ModsView>) -> Self {
        if let Some(view) = view {
            if let Some(inputs) = &mut self.request.inputs {
                inputs.rows.clone_from(&view.model.rows);
            }
            if view.bundled {
                let at = usize::from(
                    self.request
                        .commands
                        .first()
                        .is_some_and(|a| a[0] == "import"),
                );
                self.request.commands.insert(
                    at,
                    vec!["mods".into(), "verify".into(), "--no-build".into()],
                );
            }
            let names = view
                .model
                .rows
                .iter()
                .filter(|r| r.enabled)
                .map(|r| r.name.as_str())
                .collect::<Vec<_>>();
            if !names.is_empty() {
                self.rows.insert(2, ("Mods", names.join(" · "), 3));
            }
            let changes = view.changes();
            if !changes.is_empty() {
                self.rows.insert(2, ("Mod changes", changes, 3));
            }
            for args in &mut self.request.commands {
                if args.first().is_some_and(|c| c == "build") {
                    for path in view.model.build_paths() {
                        args.push("--mods".into());
                        args.push(
                            path.strip_prefix(&view.model.project)
                                .unwrap()
                                .display()
                                .to_string(),
                        );
                    }
                }
            }
        }
        self
    }
    pub(super) fn show_interface(&self, ui: &mut Ui) {
        for (title, functions) in &self.interface {
            ui.collapsing(RichText::new(title).color(tone_accent()), |ui| {
                for function in functions {
                    wrapped_value(ui, function);
                }
            })
            .header_response
            .nav();
            ui.separator();
        }
    }
    pub(super) fn rows_output(&self) -> impl Iterator<Item = &str> {
        self.rows
            .iter()
            .filter(|r| r.0 == "Output")
            .map(|r| r.1.as_str())
    }
    pub(super) fn show(&mut self, ui: &mut Ui, phone: bool) -> Option<usize> {
        let (title, detail) = match &self.reason {
            Some(why) if self.request.library.is_some() => ("Review rebuild", why.clone()),
            Some(why) => (
                "Review rebuild",
                format!("{why}. Keep the working build until the replacement succeeds."),
            ),
            None => (
                "Review your build",
                "Check your choices before building.".to_string(),
            ),
        };
        ui.label(RichText::new(title).font(bold(if phone { 24. } else { 28. })));
        ui.label(RichText::new(detail).color(tone_mut()));
        if let Some(error) = &self.error {
            ui.colored_label(tone_error(), error);
        }
        let library = self.request.library.is_some();
        ui.add_space(if library {
            24.
        } else if phone {
            12.
        } else {
            4.
        });
        ui.spacing_mut().item_spacing.y = if phone { 7. } else { 1. };
        ui.visuals_mut().widgets.noninteractive.bg_stroke.color = tone_soft();
        ui.visuals_mut().hyperlink_color = tone_accent();
        let mut edit = None;
        for (label, value, step) in &self.rows {
            ui.push_id(label, |ui| {
                ui.horizontal(|ui| {
                    ui.vertical(|ui| {
                        let width = (ui.available_width() - 68.).max(1.);
                        ui.set_width(width);
                        ui.spacing_mut().item_spacing.y = 4.;
                        ui.label(RichText::new(*label).font(bold(15.)));
                        wrapped_value(ui, value);
                    });
                    if self.request.library.is_some() && *label != "Source" {
                        return;
                    }
                    let response = ui.add_sized(
                        [48., 44.],
                        egui::Button::new(
                            RichText::new("Edit").font(bold(14.)).color(tone_accent()),
                        )
                        .frame(false),
                    );
                    if response.has_focus() || response.hovered() {
                        ui.painter().rect_stroke(
                            response.rect,
                            8,
                            Stroke::new(1., tone_accent()),
                            egui::StrokeKind::Inside,
                        );
                    }
                    response.register(Role::Button);
                    if response.clicked() {
                        edit = Some(*step);
                    }
                    if response.gained_focus() {
                        response.scroll_to_me(None);
                    }
                });
                ui.add(egui::Separator::default().spacing(if library {
                    22.
                } else if phone {
                    6.
                } else {
                    5.
                }));
            });
        }
        if let Some(mut project) = self
            .request
            .library
            .clone()
            .filter(|p| p.guest == "windows")
        {
            ui.label(RichText::new("Mods").font(bold(15.)));
            if let Some(path) = &project.locked_mod {
                wrapped_value(ui, &format!("Project mod: {}", short_path(path)));
            }
            let mut remove = None;
            for (index, path) in project.mods.iter().enumerate() {
                ui.horizontal_wrapped(|ui| {
                    ui.label(path.display().to_string());
                    if ui.button("Remove").nav().clicked() {
                        remove = Some(index);
                    }
                });
            }
            if let Some(index) = remove {
                project.mods.remove(index);
            }
            ui.horizontal(|ui| {
                ui.add(
                    egui::TextEdit::singleline(&mut self.mod_path)
                        .desired_width((ui.available_width() - 118.).max(1.))
                        .hint_text("Mod file (.toml)"),
                )
                .nav_field("Mod file", &mut self.mod_path);
                if ui.button("Add mod").nav().clicked() {
                    let file = project.path.join(self.mod_path.trim());
                    if file.is_file() && !project.active_mods().any(|m| m == &file) {
                        project.mods.push(file);
                        self.mod_path.clear();
                        self.error = None;
                    } else {
                        self.error = Some("Choose a new mod file.".into());
                    }
                }
            });
            if self.request.library.as_ref() != Some(&project) {
                match project.request() {
                    Ok(req) => {
                        self.request = req;
                        self.error = None;
                    }
                    Err(e) => self.error = Some(e.to_string()),
                }
            }
        }
        ui.visuals_mut().widgets.inactive.fg_stroke.color = tone_accent();
        ui.visuals_mut().widgets.open.fg_stroke.color = tone_accent();
        self.show_interface(ui);
        ui.collapsing(
            RichText::new("Show CLI commands").color(tone_accent()),
            |ui| {
                for args in &self.request.commands {
                    ui.monospace(format!(
                        "relift {}",
                        args.iter()
                            .map(|a| if a.contains(char::is_whitespace) {
                                format!("{a:?}")
                            } else {
                                a.clone()
                            })
                            .collect::<Vec<_>>()
                            .join(" ")
                    ));
                }
            },
        )
        .header_response
        .nav();
        ui.add_space(74.);
        edit
    }
}
/// Which runtime each target builds with, in plain words (shown on the Result screen).
pub(super) fn runtime_note(used: &[(String, Option<crate::components::RuntimeUse>)]) -> String {
    let own = "The runtime built into relift";
    let said = |r: &Option<crate::components::RuntimeUse>| {
        r.as_ref().map_or_else(|| own.to_string(), |r| r.describe())
    };
    match used {
        [(_, only)] => said(only),
        _ => used
            .iter()
            .map(|(label, r)| format!("{label}: {}", said(r)))
            .collect::<Vec<_>>()
            .join("\n"),
    }
}

/// The `relift build` arguments for one target. A runtime that is installed (or pinned for this
/// game) is handed to the CLI as its `runtime-dir`; without one the CLI uses its own.
pub(super) fn build_args(
    id: &str,
    jobs: &str,
    development: bool,
    appimage: bool,
    runtime: Option<&crate::components::RuntimeUse>,
) -> Vec<String> {
    let mut args: Vec<String> = [
        "build",
        "--target",
        id,
        "--jobs",
        jobs,
        "--progress",
        "json",
        "--color",
        "never",
    ]
    .map(String::from)
    .to_vec();
    if development {
        args.push("--dev".into());
    }
    if id == "host" && cfg!(target_os = "linux") {
        args.extend([
            "--package.appimage".into(),
            if appimage { "always" } else { "never" }.into(),
        ]);
    }
    if let Some(runtime) = runtime {
        args.extend(runtime.args());
    }
    args
}

/// Keep path components intact, including the filename or output folder.
/// Long intermediate paths may collapse; the tooltip keeps the exact path.
fn display_path(ui: &Ui, line: &str) -> String {
    let fits = |s: &str| {
        ui.painter()
            .layout_no_wrap(s.to_owned(), egui::FontId::proportional(13.), tone_mut())
            .size()
            .x
            <= ui.available_width() - 2.
    };
    if fits(line) {
        return line.to_owned();
    }
    let (path, suffix) = line.split_once(" · ").unwrap_or((line, ""));
    let Some((first, sep)) = path.match_indices(['/', '\\']).next() else {
        return line.to_owned();
    };
    let split = path
        .match_indices(['/', '\\'])
        .map(|(at, _)| at + 1)
        .collect::<Vec<_>>();
    let prefix = &path[..=first];
    let mut compact = path.to_owned();
    if !fits(path) {
        compact = split
            .iter()
            .map(|&i| format!("{prefix}…{sep}{}", &path[i..]))
            .find(|s| fits(s))
            .unwrap_or_else(|| format!("{prefix}…{sep}\n{}", &path[*split.last().unwrap()..]));
    }
    if !suffix.is_empty() {
        compact.push('\n');
        compact.push_str(suffix);
    }
    compact
}

pub(super) fn wrapped_value(ui: &mut Ui, value: &str) {
    if value.contains(['/', '\\']) && !value.starts_with("Project mod: ") {
        for line in value.lines() {
            let shown = display_path(ui, line);
            for part in shown.lines() {
                ui.add(
                    egui::Label::new(RichText::new(part).size(13.).color(tone_mut())).truncate(),
                )
                .on_hover_text(line);
            }
        }
        return;
    }
    let mut layout = egui::text::LayoutJob::simple(
        value.to_owned(),
        egui::FontId::proportional(13.),
        tone_mut(),
        ui.available_width(),
    );
    layout.wrap.break_anywhere = true;
    ui.add(egui::Label::new(layout).wrap());
}

pub(in crate::ui) fn short_path(path: &Path) -> String {
    if let Some(home) = std::env::home_dir() {
        if let Ok(relative) = path.strip_prefix(home) {
            return format!("~/{}", relative.display());
        }
    }
    path.display().to_string()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::components::RuntimeUse;

    fn runtime(version: &str, pinned: bool) -> RuntimeUse {
        RuntimeUse {
            title: "Game Boy runtime".into(),
            version: version.into(),
            pinned,
            dir: format!("/data/components/runtime-gb-linux-x64/{version}").into(),
        }
    }

    #[test]
    #[ignore = "set RELIFT_SWITCH2_NUP and RELIFT_BINARY to a real Switch 2 package and CLI"]
    fn review_keeps_switch_generation_and_build_requirements() {
        let dir = tempfile::tempdir().unwrap();
        let path = PathBuf::from(std::env::var_os("RELIFT_SWITCH2_NUP").unwrap());
        let cli = PathBuf::from(std::env::var_os("RELIFT_BINARY").unwrap());
        let info = inspect_source(&path).unwrap();
        assert_eq!(info.detected, Some("switch"));
        let settings = settings_view::open_step(
            Some(&cli),
            Some(dir.path()),
            &path,
            &info,
            info.detected,
            None,
        )
        .expect("real CLI settings");
        let resources = Resources::open(&cli, &path, &settings).unwrap();
        let mut review = Review::new(
            &path,
            &info,
            None,
            &settings,
            &resources,
            &crate::manager::Manager::default(),
        );
        let row = |name| review.rows.iter().find(|r| r.0 == name).unwrap().1.as_str();
        assert!(
            row("Source").ends_with("Nintendo Switch 2"),
            "{}",
            row("Source")
        );
        assert!(!row("Packaging tool").is_empty());
        assert!(!row("Build tools").is_empty());
        assert!(row("Build resources").contains("GiB RAM"));
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        let frame = ctx.run_ui(Default::default(), |ui| {
            review.show(ui, true);
        });
        assert!(frame.shapes.iter().any(|s|matches!(&s.shape,egui::Shape::Text(t) if t.galley.text()=="Edit"&&t.galley.job.sections[0].format.font_id==bold(14.))));
    }
    #[cfg(target_os = "linux")]
    #[test]
    #[ignore = "set RELIFT_BINARY and RELIFT_GBC for real settings"]
    fn executable_only_does_not_require_or_force_an_appimage() {
        let dir = tempfile::tempdir().unwrap();
        let path = PathBuf::from(std::env::var_os("RELIFT_GBC").unwrap());
        let cli = PathBuf::from(std::env::var_os("RELIFT_BINARY").unwrap());
        let info = inspect_source(&path).unwrap();
        let mut settings = settings_view::open_step(
            Some(&cli),
            Some(dir.path()),
            &path,
            &info,
            info.detected,
            None,
        )
        .unwrap();
        settings.values.insert(
            "package.appimage".into(),
            toml::Value::String("never".into()),
        );
        let resources = Resources::open(&cli, &path, &settings).unwrap();
        let review = Review::new(
            &path,
            &info,
            None,
            &settings,
            &resources,
            &crate::manager::Manager::default(),
        );
        assert!(review
            .request
            .commands
            .last()
            .unwrap()
            .windows(2)
            .any(|pair| pair == ["--package.appimage", "never"]));
        assert!(!review.request.targets.contains("AppImage"));
        assert!(resources.packaging().is_none());
        let mut state = Ok(settings);
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        let frame = ctx.run_ui(Default::default(), |ui| {
            settings_view::show(ui, false, &mut state)
        });
        for label in ["Linux package", "Executable only"] {
            assert!(
                frame
                    .shapes
                    .iter()
                    .any(|s| matches!(&s.shape, egui::Shape::Text(t) if t.galley.text()==label)),
                "missing {label}"
            );
        }
    }
    #[test]
    fn long_review_paths_keep_the_last_directory_whole() {
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        let value =
            "~/Projects/group/subfolder/deep/long-project-directory/library/Mario_Kart_World";
        let out = ctx.run_ui(Default::default(), |ui| {
            ui.set_width(185.);
            wrapped_value(ui, value);
        });
        let lines = out
            .shapes
            .iter()
            .filter_map(|s| match &s.shape {
                egui::Shape::Text(t) => Some(t.galley.text()),
                _ => None,
            })
            .collect::<Vec<_>>()
            .join("\n");
        assert!(
            lines.starts_with("~/") && lines.contains('…') && lines.ends_with("Mario_Kart_World"),
            "{lines}"
        );
    }
    #[test]
    fn library_review_describes_input_project_and_interface() {
        let dir = tempfile::tempdir().unwrap();
        crate::fixture_file(
            dir.path().join("relift.toml"),
            b"[library]\nnamespace='adder'\nguest='linux'\nroot='libadder.so'\nabi='abi.toml'\n",
        )
        .unwrap();
        crate::fixture_file(
            dir.path().join("abi.toml"),
            b"[exports]\nadd='u64(u64,u64)'\nsub='u64(u64,u64)'\n[imports]\nnotify='u64(u64)'\n",
        )
        .unwrap();
        let project = crate::addons::Project::open(dir.path()).unwrap();
        let mut review = Review::library(project).unwrap();
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        let out = ctx.run_ui(egui::RawInput::default(), |ui| {
            review.show(ui, false);
        });
        let text: Vec<_> = out
            .shapes
            .iter()
            .filter_map(|s| match &s.shape {
                egui::Shape::Text(t) => Some(t.galley.text()),
                _ => None,
            })
            .collect();
        for label in [
            "Project",
            "Build for",
            "Output folder",
            "2 exports · functions the library offers",
            "1 import · function it needs",
        ] {
            assert!(text.contains(&label), "{label}: {text:?}");
        }
    }

    #[test]
    fn a_pinned_runtime_version_reaches_the_cli_command_line() {
        let pinned = runtime("0.9.0", true);
        let args = build_args("host", "8", false, true, Some(&pinned));
        let at = args.iter().position(|a| a == "--runtime-dir").unwrap();
        assert_eq!(args[at + 1], "/data/components/runtime-gb-linux-x64/0.9.0");
        let none = build_args("host", "8", false, true, None);
        assert!(!none.iter().any(|a| a == "--runtime-dir"));
    }
}
