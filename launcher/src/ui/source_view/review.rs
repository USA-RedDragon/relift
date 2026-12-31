//! Review the exact commands that will run, in the selected project.
use super::*;
use resources_view::{estimate, Resources};
use settings_view::SettingsView;
use std::collections::BTreeMap;
use std::path::Path;

pub(super) struct Review {
    interface: Vec<(String, Vec<String>)>,
    library_title: Option<String>,
    library_description: Option<String>,
    library_mods: Option<mods_view::ModsView>,
    library_jobs: Option<u32>,
    pub(super) reason: Option<String>,
    rows: Vec<(&'static str, String, usize)>,
    pub(super) request: crate::BuildRequest,
    pub(super) missing: Vec<String>,
    pub(super) error: Option<String>,
    pub(super) targets: String,
    /// Browser builds have no native inputs to identify the selected project guest.
    web_project_guest: Option<&'static str>,
    /// web-1's review: its own copy, and no Edit links except Details on the tools row.
    plain: bool,
}

fn library_target() -> String {
    let host = match std::env::consts::OS {
        "linux" => "Linux",
        "windows" => "Windows",
        "macos" => "macOS",
        "android" => "Android",
        "ios" => "iOS",
        other => other,
    };
    let arch = match std::env::consts::ARCH {
        "x86_64" => "x86-64",
        "aarch64" => "ARM64",
        other => other,
    };
    let ext = match std::env::consts::OS {
        "windows" => "dll",
        "macos" | "ios" => "dylib",
        _ => "so",
    };
    format!("{host} {arch} · Shared library (.{ext})")
}

fn library_mod_names(project: &crate::addons::Project) -> String {
    let mods = project
        .active_mods()
        .filter_map(|p| p.file_name())
        .map(|name| name.to_string_lossy())
        .collect::<Vec<_>>();
    if mods.is_empty() {
        "None enabled".into()
    } else {
        mods.join(", ")
    }
}

impl Review {
    #[cfg(test)]
    pub(super) fn library(project: crate::addons::Project) -> std::io::Result<Self> {
        Self::selected_library(project, None)
    }

    pub(super) fn selected_library(
        mut project: crate::addons::Project,
        original: Option<&original::Original>,
    ) -> std::io::Result<Self> {
        let request = if let Some(original) = original {
            let picks = original.bindings();
            let mut resolved = original.digests.automatic.clone();
            resolved.extend(picks.clone());
            let selected = |field: &str| {
                resolved
                    .get(&format!("{}.{field}", project.prefix))
                    .cloned()
                    .ok_or_else(|| {
                        std::io::Error::other(format!("Missing reviewed library {field}"))
                    })
            };
            project.root = selected("root")?;
            project.abi = selected("abi")?;
            let mut inputs = crate::rebuild::Inputs::library();
            inputs.set_reviewed_originals(&project.path, &resolved, &original.digests.hashes)?;
            let mut request = project.request()?;
            request.originals = picks;
            request.inputs = Some(inputs);
            request
        } else {
            project.request()?
        };
        let windows = project.guest == "windows";
        let source = if windows {
            "Windows library (.dll)"
        } else {
            "Linux library (.so)"
        };
        let rows = vec![
            ("Source", source.into(), 0),
            (
                "Project",
                format!("{} · relift.toml", short_path(&project.path)),
                1,
            ),
            ("Mods", library_mod_names(&project), 2),
            ("Build for", library_target(), 1),
            ("Output folder", short_path(&project.output()), 1),
        ];
        let abi = std::fs::read_to_string(&project.abi)
            .ok()
            .and_then(|text| toml::from_str::<toml::Table>(&text).ok());
        let title_value = |key| abi.as_ref()?.get(key)?.as_str().filter(|s| !s.is_empty());
        let name = title_value("name").unwrap_or(&project.namespace);
        let title =
            title_value("version").map_or_else(|| name.to_owned(), |v| format!("{name} {v}"));
        let description = if windows {
            format!("{title} · Windows DLL · x86-64")
        } else {
            let arch = std::fs::File::open(&project.root)
                .ok()
                .and_then(|mut file| {
                    use std::io::Read;
                    let mut header = [0; 20];
                    file.read_exact(&mut header).ok()?;
                    match &header[18..] {
                        [62, 0] => Some("x86-64"),
                        [183, 0] => Some("ARM64"),
                        _ => None,
                    }
                });
            arch.map_or_else(
                || format!("{title} · Linux shared object"),
                |arch| format!("{title} · Linux shared object · {arch}"),
            )
        };
        let interface = abi.map_or_else(Vec::new, |abi| {
            let functions = |key| {
                abi.get(key)
                    .and_then(toml::Value::as_table)
                    .map(|entries| entries.keys().cloned().collect::<Vec<_>>())
                    .unwrap_or_default()
            };
            let exports = functions("exports");
            let mut imports = functions("imports");
            if windows {
                if let Ok(image) = std::fs::read(&project.root) {
                    if let Ok(pe) = relift_objfile::pe::Pe::parse(&image) {
                        for module in pe.imports().into_iter().chain(pe.delay_imports()) {
                            for entry in module.entries {
                                use relift_objfile::pe::ImportName;
                                let symbol = match entry.name {
                                    ImportName::Name(_, name) => name,
                                    ImportName::Ordinal(ordinal) => format!("#{ordinal}"),
                                };
                                let qualified = format!("{}!{symbol}", module.dll);
                                if !imports
                                    .iter()
                                    .any(|name| name.eq_ignore_ascii_case(&qualified))
                                {
                                    imports.push(qualified);
                                }
                            }
                        }
                    }
                }
            }
            vec![
                (
                    format!("{} exports · functions the library offers", exports.len()),
                    exports,
                ),
                (
                    format!("{} imports · functions it needs", imports.len()),
                    imports,
                ),
            ]
        });
        Ok(Self {
            interface,
            rows,
            targets: request.targets.clone(),
            request,
            missing: vec![],
            error: None,
            plain: false,
            web_project_guest: None,
            reason: project
                .built()?
                .map(|_| format!("{} · {} library", project.namespace, project.guest)),
            library_title: Some(title),
            library_description: Some(description),
            library_mods: None,
            library_jobs: None,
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
        if crate::platform::profile::CURRENT.plain_review {
            return Self::web(path, info, manual, settings, resources);
        }
        let title = info.title().unwrap_or_else(|| {
            settings
                .project
                .as_ref()
                .expect("probed project")
                .file_name()
                .unwrap_or_default()
                .to_string_lossy()
                .into_owned()
        });
        Self::native(path, info, manual, settings, resources, components, title)
    }

    pub(super) fn native(
        path: &Path,
        info: &SourceInspection,
        manual: Option<&'static str>,
        settings: &SettingsView,
        resources: &Resources,
        components: &crate::Manager,
        title: String,
    ) -> Self {
        let project = settings.project.as_ref().expect("probed project");
        let guest = info.selected(manual).expect("checked source");
        let jobs = resources.jobs().to_string();
        let mut commands = Vec::new();
        let mut error = None;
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
                Some(source) => {
                    let mut import =
                        vec!["import".into(), source, "--progress".into(), "json".into()];
                    if manual.is_some() {
                        import.extend(["--guest".into(), guest.into()]);
                    }
                    commands.push(import);
                }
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
                resources.appimage(settings),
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
            Ok(mut inputs) => {
                inputs.settings = Some(crate::rebuild::BuildSettings {
                    targets: settings.target_ids().map(str::to_owned).collect(),
                    development: settings.development(),
                    appimage: (cfg!(target_os = "linux")
                        && settings.target_ids().any(|id| id == "host"))
                    .then(|| settings.appimage()),
                    resources: resources.choices(),
                });
                Some(inputs)
            }
            Err(e) => {
                error = Some(e.to_string());
                None
            }
        };
        let runtime = runtime_note(&used);
        let missing = resources.missing_for(components);
        let tools = if missing.is_empty() {
            "Ready offline".into()
        } else {
            format!("Missing: {}", missing.join(", "))
        };
        let mut budget = format!("{} RAM · {jobs} jobs", resources.budget_amount());
        if let Some(ms) = resources.measured_time_ms() {
            budget.push_str(&format!(" · {} estimated", estimate(ms)));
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
            plain: false,
            web_project_guest: None,
            interface: Vec::new(),
            reason: None,
            rows,
            library_title: None,
            library_description: None,
            library_mods: None,
            library_jobs: None,
            request: crate::BuildRequest {
                cache_namespace: resources.cache_namespace().map(Path::to_owned),
                source: None,
                originals: Default::default(),
                kind: crate::platform::BuildKind::Game,
                web_jobs: 0,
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
    /// The browser's review, as web-1 draws it: the local source, the one wasm output, where the
    /// project lives, the memory budget and the tools the page fetches once. Nothing is installed
    /// or downloaded as a separate step, so nothing is missing.
    pub(super) fn web(
        path: &Path,
        info: &SourceInspection,
        manual: Option<&'static str>,
        settings: &SettingsView,
        resources: &Resources,
    ) -> Self {
        use crate::platform::BuildKind;
        let kind = if info.is_project && info.detected == Some("library") {
            BuildKind::Library
        } else {
            BuildKind::Game
        };
        let project = settings.project.clone().unwrap_or_default();
        let (source, stem) = settings_view::web_names(path, info);
        let output = crate::web_library::output_name(&stem);
        let title = if stem.is_empty() {
            project
                .file_name()
                .unwrap_or_default()
                .to_string_lossy()
                .into_owned()
        } else {
            stem
        };
        let jobs = resources.jobs().to_string();
        let mut commands = Vec::new();
        if !info.is_project {
            let mut import = vec![
                "import".into(),
                path.to_string_lossy().into_owned(),
                "--progress".into(),
                "json".into(),
            ];
            if let Some(guest) = manual {
                import.extend(["--guest".into(), guest.into()]);
            }
            commands.push(import);
        }
        for id in settings.target_ids() {
            commands.push(build_args(id, &jobs, settings.development(), false, None));
        }
        let rows = vec![
            ("Source", source, 0),
            ("Output", output, 1),
            ("Project", "This browser".to_owned(), 1),
            ("RAM budget", resources.budget_amount(), 2),
            (
                "Build tools",
                "Download the compiler, CLI and runtime once.".to_owned(),
                2,
            ),
        ];
        Self {
            interface: Vec::new(),
            reason: None,
            rows,
            library_title: None,
            library_description: None,
            library_mods: None,
            library_jobs: None,
            request: crate::BuildRequest {
                cache_namespace: None,
                source: Some(path.to_path_buf()),
                originals: Default::default(),
                kind,
                web_jobs: 0,
                library: None,
                inputs: None,
                title,
                project,
                commands,
                target_ms: Vec::new(),
                host_dir: None,
                targets: "WebAssembly".into(),
                runtime: match kind {
                    BuildKind::Library => "Library · wasm32-wasip1",
                    BuildKind::Game => "Game Boy runtime · wasm32-wasip1 pack",
                }
                .into(),
            },
            missing: Vec::new(),
            error: None,
            targets: "WebAssembly".into(),
            plain: true,
            web_project_guest: info.detected.filter(|_| info.is_project),
        }
    }

    pub(super) fn with_selection(self, original: Option<&original::Original>) -> Self {
        match original {
            Some(original) => self.bind_originals(original.bindings(), &original.digests),
            None => self,
        }
    }

    #[cfg(test)]
    fn with_originals(self, originals: BTreeMap<String, PathBuf>) -> Self {
        self.bind_originals(originals, &original::Digests::default())
    }

    /// Bind selected files to the reviewed project without changing its source or commands.
    fn bind_originals(
        mut self,
        originals: BTreeMap<String, PathBuf>,
        digests: &original::Digests,
    ) -> Self {
        if (!originals.is_empty() || !digests.automatic.is_empty())
            && !self
                .request
                .commands
                .iter()
                .any(|args| args.first().is_some_and(|v| v == "import"))
        {
            if let Some(inputs) = self.request.inputs.as_mut() {
                // Automatic paths belong in the baseline, never in the explicit
                // overrides: the worker must still resolve safe candidates.
                let mut reviewed = digests.automatic.clone();
                reviewed.extend(originals.clone());
                if let Err(error) =
                    inputs.set_reviewed_originals(&self.request.project, &reviewed, &digests.hashes)
                {
                    self.error.get_or_insert_with(|| error.to_string());
                }
                if !originals.is_empty() {
                    let paths = originals
                        .values()
                        .map(|path| short_path(path))
                        .collect::<Vec<_>>();
                    self.rows.insert(1, ("Original game", paths.join(" · "), 0));
                }
            }
            self.request.originals = originals;
        }
        self
    }

    pub(super) fn with_rebuild(mut self, reasons: Option<&[String]>) -> Self {
        if let Some(reasons) = reasons {
            self.reason = Some(reasons.join(" · "));
        }
        self
    }

    pub(super) fn with_mods(mut self, view: Option<&mods_view::ModsView>) -> Self {
        if let Some(view) = view {
            let guest = self
                .request
                .inputs
                .as_ref()
                .map(|i| i.guest.as_str())
                .or(self.web_project_guest);
            // DS hooks build from the manifest. Their options are saved separately
            // for launch, never as external patches or Switch fingerprints.
            if guest != Some(view.model.guest.as_str()) {
                return self;
            }
            if view.bundled_only() {
                if view.bundled
                    && !view.catalog.is_empty()
                    && view.model.project == self.request.project
                {
                    let summary = format!("{} enabled · Next launch", view.enabled_bundled());
                    let at = if self.plain || !self.request.originals.is_empty() {
                        3
                    } else {
                        2
                    };
                    self.rows.insert(at, ("Bundled mods", summary, 3));
                }
                return self;
            }
            let Some(inputs) = &mut self.request.inputs else {
                return self;
            };
            inputs.rows.clone_from(&view.model.rows);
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
                .enabled_bundled_names()
                .chain(
                    view.model
                        .rows
                        .iter()
                        .filter(|r| r.enabled)
                        .map(|r| r.name.as_str()),
                )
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
    pub(super) fn mark_library_rebuild(&mut self) {
        let project = self.request.library.as_ref().unwrap();
        self.reason = Some(format!("{} · {} library", project.namespace, project.guest));
    }

    pub(super) fn show_library_settings(&self, ui: &mut Ui, phone: bool) {
        let project = self.request.library.as_ref().unwrap();
        ui.label(RichText::new("Library settings").font(bold(if phone { 24. } else { 28. })));
        ui.label(
            RichText::new(format!("{} · {} library", project.namespace, project.guest))
                .color(tone_mut()),
        );
        ui.add_space(12.);
        for (label, value) in [
            ("Project folder", short_path(&project.path)),
            ("Export definitions", short_path(&project.abi)),
            ("Output folder", short_path(&project.output())),
            ("Build for", self.targets.clone()),
        ] {
            ui.label(RichText::new(label).font(bold(15.)));
            wrapped_value(ui, &value);
            ui.separator();
        }
    }

    pub(super) fn set_library_resources(&mut self, resources: &Resources) {
        let jobs = resources.jobs();
        if self.library_jobs.replace(jobs).is_some() {
            let args = &mut self.request.commands[0];
            args.truncate(args.len() - 2);
        }
        self.request.commands[0].extend(["--jobs".into(), jobs.to_string()]);
        let ram = format!("{} GiB", resources.budget_gib());
        let value = resources.measured_time_ms().map_or_else(
            || ram.clone(),
            |ms| format!("{ram} · {} estimated", estimate(ms)),
        );
        if let Some(row) = self.rows.iter_mut().find(|r| r.0 == "Resources") {
            row.1 = value;
        } else {
            self.rows.push(("Resources", value, 3));
        }
    }

    pub(super) fn show_library_mods(
        &mut self,
        ui: &mut Ui,
        phone: bool,
        cli: Option<&Path>,
        dropped: &[PathBuf],
    ) {
        let project = self.request.library.as_ref().unwrap();
        let view = self.library_mods.get_or_insert_with(|| {
            mods_view::ModsView::library(
                project,
                self.library_title.clone().unwrap_or_default(),
                cli,
            )
        });
        view.show(ui, phone, dropped);
        let mut updated = project.clone();
        updated.mods = view.model.build_paths();
        updated.mod_rows = view.model.rows[view.model.fixed..].to_vec();
        if updated == *project {
            return;
        }
        match updated.request() {
            Ok(req) => {
                self.request.commands = req.commands;
                if let Some(jobs) = self.library_jobs {
                    self.request.commands[0].extend(["--jobs".into(), jobs.to_string()]);
                }
                if let Some(row) = self.rows.iter_mut().find(|r| r.0 == "Mods") {
                    row.1 = library_mod_names(&updated);
                }
                self.request.library = req.library;
                self.error = None;
            }
            Err(error) => self.error = Some(error.to_string()),
        }
    }

    pub(super) fn acknowledge_library_build(&mut self) {
        if let Some(view) = &mut self.library_mods {
            view.acknowledge_library_build();
        }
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
    pub(super) fn initial_native_review(&self) -> bool {
        !self.plain && self.reason.is_none() && self.request.library.is_none()
    }

    pub(super) fn with_initial_details(
        mut self,
        settings: &SettingsView,
        resources: &Resources,
        files: &dyn crate::platform::Files,
    ) -> Self {
        if !self.initial_native_review() {
            return self;
        }
        let existing = settings.has_recipe();
        let qualifier = if existing {
            "Use existing relift.toml"
        } else {
            "Create relift.toml"
        };
        let features = self.request.inputs.as_ref().and_then(|inputs| {
            let guest = &inputs.guest;
            if existing {
                let bytes = files.read(&self.request.project.join("relift.toml")).ok()?;
                let recipe: toml::Table = toml::from_str(std::str::from_utf8(&bytes).ok()?).ok()?;
                if let Some(value) = recipe.get("game").and_then(|game| game.get("game")) {
                    return value.as_bool();
                }
            }
            if guest == "linux"
                && self
                    .request
                    .commands
                    .first()
                    .is_some_and(|args| args.first().is_some_and(|arg| arg == "import"))
            {
                return None;
            }
            Some(guest != "linux")
        });
        let targets = settings
            .target_labels()
            .into_iter()
            .map(|label| {
                let format = if label.starts_with("Linux ") {
                    if resources.appimage(settings) {
                        " AppImage"
                    } else {
                        " executable"
                    }
                } else if label.starts_with("Windows ") {
                    " .exe"
                } else if label.starts_with("Android ") {
                    " APK"
                } else if label.starts_with("iOS ") {
                    " .app"
                } else {
                    ""
                };
                format!("{label}{format}")
            })
            .collect::<Vec<_>>()
            .join(" · ");
        self.rows.retain(|r| r.0 != "Build type");
        for (label, value, _) in &mut self.rows {
            match *label {
                "Project" => value.push_str(&format!(" · {qualifier}")),
                "Targets" => value.clone_from(&targets),
                "Program features" => {
                    *label = "Game features";
                    if let Some(on) = features {
                        *value = if on { "On" } else { "Off" }.into();
                    }
                }
                "Build resources" => {
                    *value = resources.budget_amount();
                    if let Some(ms) = resources.measured_time_ms() {
                        value.push_str(&format!(" · {} estimated", estimate(ms)));
                    }
                }
                _ => {}
            }
        }
        self.rows.sort_by_key(|(label, _, _)| match *label {
            "Source" => 0,
            "Original game" => 1,
            "Project" => 2,
            "Mod changes" => 3,
            "Mods" | "Bundled mods" => 4,
            "Targets" => 5,
            "Game features" => 6,
            "Packaging tool" => 7,
            "Build tools" => 8,
            "Build resources" => 9,
            _ => 10,
        });
        self
    }

    pub(super) fn show(&mut self, ui: &mut Ui, phone: bool) -> Option<usize> {
        let initial = self.initial_native_review();
        let (title, detail) = match &self.reason {
            Some(_) if self.request.library.is_some() => (
                "Review rebuild",
                self.library_description.clone().unwrap_or_default(),
            ),
            Some(why) if why.is_empty() => (
                "Review rebuild",
                "Keep the working build until the replacement succeeds.".to_string(),
            ),
            Some(why) => (
                "Review rebuild",
                format!("{why}. Keep the working build until the replacement succeeds."),
            ),
            None if self.request.library.is_some() => (
                "Review your build",
                self.library_description.clone().unwrap_or_default(),
            ),
            None if self.plain => (
                "Review your build",
                "Sources stay on this device. Only build tools come from relift releases."
                    .to_string(),
            ),
            None => (
                "Review your build",
                "No changes have been made.".to_string(),
            ),
        };
        ui.label(RichText::new(title).font(bold(if phone { 24. } else { 28. })));
        ui.label(RichText::new(detail).color(tone_mut()));
        if let Some(error) = &self.error {
            ui.colored_label(tone_error(), error);
        }
        let library = self.request.library.is_some();
        ui.add_space(if initial {
            20.
        } else if library && !phone {
            24.
        } else if phone {
            12.
        } else {
            4.
        });
        ui.spacing_mut().item_spacing.y = if initial {
            0.
        } else if phone {
            7.
        } else {
            1.
        };
        ui.visuals_mut().widgets.noninteractive.bg_stroke.color = tone_soft();
        ui.visuals_mut().hyperlink_color = tone_accent();
        let mut edit = None;
        for (label, value, step) in &self.rows {
            if initial && *label == "Output" {
                continue;
            }
            ui.push_id(label, |ui| {
                ui.horizontal(|ui| {
                    if self.plain && *label != "Build tools" {
                        ui.label(RichText::new(*label).font(bold(15.)));
                        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                            ui.label(RichText::new(value).color(tone_mut()));
                        });
                        return;
                    }
                    ui.vertical(|ui| {
                        let width = (ui.available_width() - 68.).max(1.);
                        ui.set_width(width);
                        ui.spacing_mut().item_spacing.y = 4.;
                        ui.label(RichText::new(*label).font(bold(15.)));
                        wrapped_value(ui, value);
                    });
                    if self.plain && *label != "Build tools" {
                        return;
                    }
                    let response = ui.add_sized(
                        [if self.plain { 64. } else { 48. }, 44.],
                        egui::Button::new(
                            RichText::new(if self.plain { "Details" } else { "Edit" })
                                .font(if self.plain {
                                    bold(14.)
                                } else {
                                    typography::Link::ReviewEdit.font()
                                })
                                .color(tone_accent()),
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
                ui.add(egui::Separator::default().spacing(if initial {
                    24.
                } else if library {
                    if phone {
                        12.
                    } else {
                        24.
                    }
                } else if phone {
                    6.
                } else {
                    5.
                }));
            });
        }

        ui.visuals_mut().widgets.inactive.fg_stroke.color = tone_accent();
        ui.visuals_mut().widgets.open.fg_stroke.color = tone_accent();
        self.show_interface(ui);
        if !self.plain && !library {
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
        }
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

    #[test]
    fn short_paths_abbreviate_home_and_preserve_other_paths() {
        let home = std::env::home_dir().expect("home directory");
        let child = home.join("relift-test").join("build");
        assert_eq!(
            short_path(&child),
            format!("~/{}", child.strip_prefix(&home).unwrap().display())
        );
        let other = home.with_file_name("relift-unrelated-home").join("build");
        assert_eq!(short_path(&other), other.display().to_string());
    }

    #[test]
    fn short_paths_preserve_windows_style_paths_outside_home() {
        let path = Path::new(r"Z:\other\project\build");
        assert_eq!(short_path(path), path.display().to_string());
    }

    #[test]
    #[ignore = "requires RELIFT_BINARY with the native GB build tools"]
    fn imported_external_mod_order_reaches_the_native_rebuild() {
        use crate::{JobState, QueueSink};
        use std::fs;
        use std::time::{Duration, Instant};

        let dir = tempfile::tempdir().unwrap();
        let project = dir.path().join("project");
        fs::create_dir(&project).unwrap();
        let cli =
            std::path::absolute(std::env::var_os("RELIFT_BINARY").expect("RELIFT_BINARY")).unwrap();
        let recipe = project.join("relift.toml");
        let mut config = "cache-dir = '.fixture-cache'\n".to_owned();
        if let Some(runtime) = std::env::var_os("RELIFT_TEST_GB_RUNTIME") {
            let runtime = std::path::absolute(runtime).unwrap();
            let runtime = toml::Value::String(runtime.to_str().unwrap().into());
            config.push_str(&format!("runtime-dir = {runtime}\n"));
        }
        crate::fixture_file(&recipe, config).unwrap();
        let cart = dir.path().join("cart.gb");
        let mut rom = vec![0; 0x8000];
        rom[0x100..0x104].copy_from_slice(&[0, 0xc3, 0x50, 0x01]);
        rom[0x134..0x138].copy_from_slice(b"BASE");
        rom[0x150..0x152].copy_from_slice(&[0x18, 0xfe]);
        crate::fixture_file(&cart, &rom).unwrap();
        let imported = relift_proc::command(&cli)
            .current_dir(&project)
            .arg("import")
            .arg(&cart)
            .output()
            .unwrap();
        assert!(
            imported.status.success(),
            "{}",
            String::from_utf8_lossy(&imported.stderr)
        );

        let mut info = SourceInspection::named_for_test("gb", "Cart");
        info.is_project = true;
        let mut settings =
            SettingsView::new_in(&crate::platform::Disk::ambient(), vec![], Some(&project))
                .unwrap();
        settings.values.insert(
            "package.appimage".into(),
            toml::Value::String("never".into()),
        );
        let open = || mods_view::ModsView::open(&cli, &project, "gb", &recipe, &info).unwrap();
        let names =
            |rows: &[crate::mods::Row]| rows.iter().map(|row| row.name.clone()).collect::<Vec<_>>();
        let mut view = open();
        for (name, offset, byte) in [
            ("Alpha patch.ips", 0x34, b'A'),
            ("Zulu patch.ips", 0x34, b'Z'),
            ("Disabled patch.ips", 0x35, b'X'),
        ] {
            let path = dir.path().join(name);
            let patch = [b"PATCH\0\x01".as_slice(), &[offset, 0, 1, byte], b"EOF"].concat();
            crate::fixture_file(&path, patch).unwrap();
            view.model.import(&path, None).unwrap();
        }
        view.model.toggle(2).unwrap();
        let original_order = ["Alpha patch.ips", "Zulu patch.ips", "Disabled patch.ips"];
        let swapped_order = ["Zulu patch.ips", "Alpha patch.ips", "Disabled patch.ips"];
        let mut backend = crate::Backend::new(vec![], Some(cli.clone()));
        for (order, winner) in [(original_order, b'Z'), (swapped_order, b'A')] {
            let view = open();
            assert!(view.model.conflict.is_none(), "{:?}", view.model.conflict);
            assert_eq!(view.finish_label(), "Review rebuild");
            assert_eq!(names(&view.model.rows), order);
            assert!(!view.model.rows[2].enabled);
            let resources = Resources::open(&cli, &recipe, &settings).unwrap();
            let review = Review::new(
                &recipe,
                &info,
                None,
                &settings,
                &resources,
                &crate::manager::Manager::default(),
            )
            .with_mods(Some(&view));
            assert!(review.error.is_none(), "{:?}", review.error);
            let request = review.request;
            let built_rom = request.host_dir.as_ref().unwrap().join("c/rom.bin");
            assert_eq!(request.commands.len(), 1);
            let args = &request.commands[0];
            assert_eq!(args[0], "build");
            assert!(!args.iter().any(|a| a == "verify"));
            let id = backend.submit(&request).unwrap();
            let deadline = Instant::now() + Duration::from_secs(90);
            let job = loop {
                let job = backend.job(id).unwrap();
                if matches!(
                    job.state(),
                    JobState::Done | JobState::Failed(_) | JobState::Cancelled
                ) {
                    break job;
                }
                assert!(Instant::now() < deadline, "{:?}", job.state());
                std::thread::yield_now();
            };
            assert_eq!(job.state(), &JobState::Done, "{:?}", job.progress.lines);
            let built = fs::read(built_rom).unwrap();
            let mut expected = rom.clone();
            expected[0x134] = winner;
            assert_eq!(built[0x134], winner, "last enabled IPS must win");
            assert_eq!(built[0x135], b'A', "disabled IPS must not modify its byte");
            assert!(built == expected, "unexpected changes in the rebuilt ROM");
            assert_eq!(fs::read(&cart).unwrap(), rom);
            assert_eq!(
                args.windows(2)
                    .filter(|a| a[0] == "--mods")
                    .map(|a| Path::new(&a[1]).file_name().unwrap())
                    .collect::<Vec<_>>(),
                order[..2]
            );
            let applied = crate::mods::applied(&project).unwrap();
            assert_eq!(applied, view.model.rows);
            let mut reopened = open();
            assert_eq!(reopened.model.rows, applied);
            assert_eq!(reopened.finish_label(), "Done");
            eprintln!(
                "built {order:?}; bytes 0x134..=0x135 = {winner:#04x} 0x41; persisted receipt matches reopened rows"
            );
            if order == original_order {
                reopened.model.move_to(1, 0).unwrap();
                assert_eq!(
                    names(&crate::mods::applied(&project).unwrap()),
                    original_order
                );
                assert_eq!(reopened.finish_label(), "Review rebuild");
            }
        }
    }

    #[test]
    fn review_uses_measured_sub_gib_budget() {
        let mut settings = SettingsView::default();
        settings.project = Some(PathBuf::from("project"));
        let output = crate::platform::CliOutput {
            code: Some(0),
            stdout: serde_json::to_vec(&serde_json::json!({
                "cpus": 2, "jobs": 1, "job_bytes": 104857600,
                "available_bytes": 367001600,
                "logs": [], "tools": {}
            }))
            .unwrap(),
            ..Default::default()
        };
        let resources = Resources::from_output(&output, &settings).unwrap();
        let review = Review::new(
            Path::new("cart"),
            &SourceInspection::named_for_test("gb", "Cart"),
            None,
            &settings,
            &resources,
            &crate::manager::Manager::default(),
        );
        let row = &review
            .rows
            .iter()
            .find(|r| r.0 == "Build resources")
            .unwrap()
            .1;
        assert!(row.starts_with("350 MiB RAM"), "{row}");
    }

    #[cfg(not(target_arch = "wasm32"))]
    #[test]
    fn review_resource_row_shows_budget_without_reference_duration() {
        let mut settings = SettingsView::default();
        settings.project = Some(PathBuf::from("project"));
        let output = crate::platform::CliOutput {
            code: Some(0),
            stdout: serde_json::to_vec(&serde_json::json!({
                "cpus": 8, "jobs": 8, "job_bytes": 1073741824u64,
                "available_bytes": 21474836480u64,
                "logs": ["/nonexistent-relift-test-build-log"], "tools": {},
                "work": ["image", 4194304]
            }))
            .unwrap(),
            ..Default::default()
        };
        let resources = Resources::from_output(&output, &settings).unwrap();
        assert!(resources.time_ms().is_some());
        let review = Review::new(
            Path::new("cart"),
            &SourceInspection::named_for_test("gb", "Cart"),
            None,
            &settings,
            &resources,
            &crate::manager::Manager::default(),
        );
        let summary = |review: &Review| {
            review
                .rows
                .iter()
                .find(|r| r.0 == "Build resources")
                .unwrap()
                .1
                .clone()
        };
        let base = summary(&review);
        let initial = review.with_initial_details(
            &settings,
            &resources,
            &crate::platform::MemFiles::default(),
        );
        let budget = resources.budget_amount();
        assert_eq!(
            [base, summary(&initial)],
            [format!("{budget} RAM · {} jobs", resources.jobs()), budget]
        );
    }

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
        let frame = crate::test_frame(&ctx, Default::default(), |ui| {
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
        let frame = crate::test_frame(&ctx, Default::default(), |ui| {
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
        let out = crate::test_frame(&ctx, Default::default(), |ui| {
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
    #[cfg(target_os = "linux")]
    #[test]
    fn host_appimage_preflight_matches_the_build_command() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("cart");
        crate::fixture_file(&path, b"cart").unwrap();
        crate::fixture_file(dir.path().join("relift.toml"), b"").unwrap();
        let mut settings =
            SettingsView::new_in(&crate::platform::Disk::ambient(), vec![], Some(dir.path()))
                .unwrap();
        for (guest, capability, preference, runtime, expected, missing) in [
            ("n64", Some(false), "always", None, "never", false),
            ("nds", Some(false), "always", None, "never", false),
            ("nds", Some(true), "always", Some(true), "always", false),
            ("gb", Some(true), "always", Some(false), "always", true),
            ("gb", Some(true), "never", None, "never", false),
            ("gb", None, "always", None, "always", true),
            ("gb", None, "never", None, "never", false),
        ] {
            settings.values.insert(
                "package.appimage".into(),
                toml::Value::String(preference.into()),
            );
            let mut answer = serde_json::json!({
                "cpus": 2, "jobs": 2, "job_bytes": 1073741824,
                "logs": ["build/host/.ninja_log"], "tools": {"Ninja": true}
            });
            if let Some(supported) = capability {
                answer["appimage_supported"] = supported.into();
            }
            if let Some(ready) = runtime {
                answer["tools"]["AppImage tool"] = true.into();
                answer["tools"]["AppImage runtime"] = ready.into();
            }
            let output = crate::platform::CliOutput {
                code: Some(0),
                stdout: serde_json::to_vec(&answer).unwrap(),
                ..Default::default()
            };
            let resources = Resources::from_output(&output, &settings).unwrap();
            assert_eq!(resources.needs_download(), missing, "{guest}: {answer}");
            let review = Review::new(
                &path,
                &SourceInspection::named_for_test(guest, "Cart"),
                None,
                &settings,
                &resources,
                &crate::manager::Manager::default(),
            );
            let build = review.request.commands.last().unwrap();
            assert!(
                build
                    .windows(2)
                    .any(|pair| pair == ["--package.appimage", expected]),
                "{guest}: {build:?}"
            );
        }
    }

    #[test]
    fn builds_sharing_a_reported_native_cache_wait_until_cancellation_finishes() {
        let root = tempfile::tempdir().unwrap();
        let mut queue = crate::jobs::BuildQueue::with_limit(2);
        let shared = root.path().join("cache/projects/game");
        let isolated = root.path().join("cache/projects/other");
        let mut submit = |project: &str, cache: Option<&Path>| {
            let project = root.path().join(project);
            std::fs::create_dir_all(&project).unwrap();
            let recipe = project.join("relift.toml");
            crate::fixture_file(&recipe, b"").unwrap();
            let settings = SettingsView::new(vec![], Some(&project)).unwrap();
            let output = crate::platform::CliOutput {
                code: Some(0),
                stdout: serde_json::to_vec(&serde_json::json!({
                    "cpus": 2, "jobs": 2, "job_bytes": 1073741824,
                    "logs": ["build/host/.ninja_log"], "tools": {"Ninja": true},
                    "cache_namespace": cache,
                }))
                .unwrap(),
                ..Default::default()
            };
            let resources = Resources::from_output(&output, &settings).unwrap();
            let mut info = SourceInspection::named_for_test("gb", "Example");
            info.is_project = true;
            let review = Review::new(
                &recipe,
                &info,
                None,
                &settings,
                &resources,
                &crate::manager::Manager::default(),
            );
            let id = queue.enqueue("g", "", &[], &[]);
            queue.job_mut(id).unwrap().request = Some(review.request);
            id
        };
        let first = submit("one/game", Some(&shared));
        let same = submit("two/game", Some(&shared));
        let legacy = submit("three/legacy", None);
        let different = submit("four/game", Some(&isolated));
        assert_eq!(queue.start_next(), Some(first));
        assert_eq!(queue.start_next(), Some(different));
        queue.complete(different).unwrap();
        queue.request_cancel(first).unwrap();
        assert_eq!(queue.start_next(), None);
        queue.acknowledge_cancel(first).unwrap();
        assert_eq!(queue.start_next(), Some(same));
        assert_eq!(queue.start_next(), None);
        queue.complete(same).unwrap();
        assert_eq!(queue.start_next(), Some(legacy));
    }

    fn windows_library_fixture(root: &Path) -> Review {
        crate::fixture_file(
            root.join("relift.toml"),
            b"[library]\nnamespace='scaler'\nguest='windows'\nroot='scaler.dll'\nabi='api.toml'\n",
        )
        .unwrap();
        crate::fixture_file(
            root.join("api.toml"),
            b"namespace='scaler'\nname='Frame scaler'\nversion='1.0'\n[exports]\nadd='u64(u64)'\n",
        )
        .unwrap();
        Review::library(crate::addons::Project::open(root).unwrap()).unwrap()
    }

    fn paint_library_text(show: impl FnOnce(&mut Ui)) -> Vec<String> {
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        let mut show = Some(show);
        let out = crate::test_frame(&ctx, Default::default(), |ui| show.take().unwrap()(ui));
        out.shapes
            .iter()
            .filter_map(|shape| match &shape.shape {
                egui::Shape::Text(text) => Some(text.galley.text().to_owned()),
                _ => None,
            })
            .collect()
    }

    #[test]
    fn windows_library_mods_paints_the_shared_load_order() {
        let dir = tempfile::tempdir().unwrap();
        let mut review = windows_library_fixture(dir.path());
        let text = paint_library_text(|ui| review.show_library_mods(ui, false, None, &[]));
        for label in [
            "Frame scaler 1.0",
            "+ Import file",
            "+ Import folder",
            "C source files or mod folders",
            "Load order",
            "0 enabled · First to last",
            "First build",
            "Enabled mods are applied when you first build the game.",
            "Discard changes",
        ] {
            assert!(text.iter().any(|line| line == label), "{label}: {text:?}");
        }
        assert!(!text.iter().any(|line| line.contains("Mod file")));
    }

    #[test]
    fn windows_library_review_paints_source_type_and_both_interface_counts() {
        let dir = tempfile::tempdir().unwrap();
        let mut review = windows_library_fixture(dir.path());
        let text = paint_library_text(|ui| {
            review.show(ui, false);
        });
        for label in [
            "Frame scaler 1.0 · Windows DLL · x86-64",
            "Windows library (.dll)",
            "1 exports · functions the library offers",
            "0 imports · functions it needs",
        ] {
            assert!(text.iter().any(|line| line == label), "{label}: {text:?}");
        }
        assert!(!text.iter().any(|line| {
            line.contains("scaler.dll") || line.contains("Check your choices before building.")
        }));
    }

    #[test]
    fn library_review_shows_the_resolved_binary_and_exports() {
        for mask in 0..4 {
            check_library_review(mask, false);
        }
    }

    #[test]
    fn indexed_library_review_ignores_a_declared_abi_that_appeared_after_selection() {
        check_library_review(3, true);
    }

    fn check_library_review(mask: u8, indexed: bool) {
        use crate::fixture_file as file;
        let dir = tempfile::tempdir().unwrap();
        let base = dir.path().canonicalize().unwrap();
        let project = base.join("local project");
        std::fs::create_dir(&project).unwrap();
        let recipe = project.join("relift.toml");
        let (header, prefix) = if indexed {
            ("[[library]]", "library[0]")
        } else {
            ("[library]", "library")
        };
        file(
            &recipe,
            format!("{header}\nguest='linux'\nnamespace='demo'\nroot='demo.so'\nabi='abi.toml'\n"),
        )
        .unwrap();
        let binary = if mask & 1 == 0 {
            project.join("demo.so")
        } else {
            base.join("selected root.so")
        };
        let abi = if mask & 2 == 0 {
            project.join("abi.toml")
        } else {
            base.join("selected abi.toml")
        };
        file(&binary, b"\x7fELF").unwrap();
        file(&abi, b"namespace='demo'\n[exports]\nadd='u64(u64,u64)'\n").unwrap();

        let mut view = SourceView::default();
        if indexed {
            // The source inspector only recognizes the single-table spelling.
            view.original = original::Original::check(&view.services, &project);
        } else {
            view.select(recipe);
            assert_eq!(view.selection.as_ref().unwrap().0, project);
        }
        if let Some(original) = view.original.as_mut() {
            original.finish_check();
        }
        let mut picks = BTreeMap::new();
        for (bit, key, path) in [(1, "root", &binary), (2, "abi", &abi)] {
            if mask & bit != 0 {
                view.pick_original(path.clone());
                view.original.as_mut().unwrap().finish_check();
                picks.insert(format!("{prefix}.{key}"), path.clone());
            }
        }
        if let Some(original) = &view.original {
            assert!(original.ready());
        }
        if indexed {
            file(
                project.join("abi.toml"),
                b"namespace='demo'\n[exports]\nsub='u64(u64,u64)'\n",
            )
            .unwrap();
        }
        view.open_library(&project);
        let review = view.review.expect("library review");
        assert!(review.error.is_none(), "{:?}", review.error);
        assert_eq!(review.request.originals, picks, "mask={mask}");
        let source = review.rows.iter().find(|row| row.0 == "Source").unwrap();
        assert_eq!(source.1, "Linux library (.so)", "mask={mask}");
        assert_eq!(review.request.library.as_ref().unwrap().root, binary);
        assert_eq!(
            review.interface,
            [
                (
                    "1 exports · functions the library offers".to_owned(),
                    vec!["add".to_owned()]
                ),
                ("0 imports · functions it needs".to_owned(), vec![]),
            ],
            "mask={mask}"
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
        let originals = BTreeMap::from([("library.root".into(), dir.path().join("other.so"))]);
        let mut review = Review::library(project)
            .unwrap()
            .with_originals(originals.clone());
        assert_eq!(review.request.originals, originals);
        assert!(review.request.library.is_some());
        assert!(review.request.source.is_none());
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        let out = crate::test_frame(&ctx, egui::RawInput::default(), |ui| {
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
            "1 imports · functions it needs",
        ] {
            assert!(text.contains(&label), "{label}: {text:?}");
        }
    }

    #[cfg(unix)]
    #[test]
    fn queued_library_rejects_changes_to_the_reviewed_binary_or_interface() {
        queued_library("[library]", "library");
        queued_library("[[library]]", "library[0]");
    }

    #[cfg(unix)]
    fn queued_library(header: &str, prefix: &str) {
        use crate::{fixture_file as file, Backend, JobState, QueueSink};
        use std::{fs, os::unix::fs::PermissionsExt};
        for field in ["root", "abi"] {
            let slot = format!("{prefix}.{field}");
            let dir = tempfile::tempdir().unwrap();
            let project = dir.path().canonicalize().unwrap();
            let recipe = project.join("relift.toml");
            file(
                &recipe,
                format!("{header}\nnamespace='demo'\nguest='linux'\nroot='demo.so'\nabi='missing.toml'\n"),
            )
            .unwrap();
            let binary = project.join("demo.so");
            let abi = project.join("selected.toml");
            file(&binary, b"\x7fELFa").unwrap();
            file(&abi, b"namespace='demo'\n[exports]\nadd='u64(u64)'\n").unwrap();
            let mut view = SourceView::default();
            view.select(recipe);
            let (selected, info) = view.selection.as_ref().expect("selected library project");
            assert_eq!(selected, &project);
            assert!(
                info.is_project && info.detected == Some("library"),
                "{header}"
            );
            view.original.as_mut().unwrap().finish_check();
            view.pick_original(abi.clone());
            view.original.as_mut().unwrap().finish_check();
            view.open_library(&project);
            let request = view.review.unwrap().request;
            assert_eq!(
                request.originals,
                BTreeMap::from([(format!("{prefix}.abi"), abi.clone())])
            );
            let cli = project.join("probe");
            file(&cli, b"#!/bin/sh\ntouch ran\n").unwrap();
            fs::set_permissions(&cli, fs::Permissions::from_mode(0o755)).unwrap();
            let mut backend = Backend::new(vec![], Some(cli));
            let blocker = backend.enqueue("other", "", &["probe".into()]);
            let queue = backend.queue();
            {
                let mut q = queue.lock().unwrap();
                q.job_mut(blocker).unwrap().request = Some(request.clone());
                assert_eq!(q.start_next(), Some(blocker));
            }
            let id = backend.submit(&request).unwrap();
            assert_eq!(backend.job(id).unwrap().state(), &JobState::Waiting);
            let (path, replacement) = if field == "root" {
                (binary, b"\x7fELFb".as_slice())
            } else {
                (
                    abi,
                    b"namespace='demo'\n[exports]\nsub='u64(u64)'\n".as_slice(),
                )
            };
            let old = fs::metadata(&path).unwrap();
            assert_eq!(old.len(), replacement.len() as u64);
            file(&path, replacement).unwrap();
            fs::File::open(&path)
                .unwrap()
                .set_modified(old.modified().unwrap())
                .unwrap();
            assert_eq!(
                fs::metadata(&path).unwrap().modified().unwrap(),
                old.modified().unwrap()
            );
            queue.lock().unwrap().complete(blocker).unwrap();
            backend.start_worker().unwrap().join().unwrap();
            let end = std::time::Instant::now() + std::time::Duration::from_secs(10);
            while matches!(backend.job(id).unwrap().state(), JobState::Active) {
                assert!(std::time::Instant::now() < end);
                std::thread::yield_now();
            }
            let job = backend.job(id).unwrap();
            assert!(!project.join("ran").exists(), "{slot}: {:?}", job.state());
            assert!(
                matches!(job.state(), JobState::Failed(e) if e.contains(&format!("Original changed: {slot}"))),
                "{slot}: {:?}",
                job.state()
            );
            assert!(!project.join(".relift-library.json").exists());
        }
    }
    #[cfg(unix)]
    #[test]
    fn queued_disc_rejects_an_edit_even_with_restored_size_and_time() {
        for target in ["host", "other"] {
            queued_disc(target, true);
            queued_disc(target, false);
        }
    }

    #[cfg(unix)]
    fn queued_disc(target: &str, picked_by_user: bool) {
        use crate::{Backend, JobState, QueueSink};
        use std::{
            fs,
            io::{Seek, SeekFrom, Write},
            os::unix::fs::PermissionsExt,
        };
        let dir = tempfile::tempdir().unwrap();
        let project = dir.path();
        let recipe = project.join("relift.toml");
        crate::fixture_file(
            &recipe,
            b"[game]\nguest='ps1'\ntitle='Demo'\ndisc='missing'\n",
        )
        .unwrap();
        let cli = project.join("probe");
        crate::fixture_file(
            &cli,
            b"#!/bin/sh\ntouch ran\nmkdir -p out\ntouch out/result\necho output: $PWD/out/result\n",
        )
        .unwrap();
        fs::set_permissions(&cli, fs::Permissions::from_mode(0o755)).unwrap();
        let path = project.join(if picked_by_user {
            "picked.bin"
        } else {
            "missing"
        });
        let mut file = fs::File::create_new(&path).unwrap();
        file.set_len((32 << 20) + 1).unwrap();
        let modified = file.metadata().unwrap().modified().unwrap();
        let mut view = SourceView::default();
        view.original = original::Original::check(&view.services, project);
        if picked_by_user {
            view.pick_original(path.clone());
        }
        let picked = view.original.as_mut().expect("verify automatic discs too");
        picked.finish_check();
        assert!(picked.ready());
        let settings =
            SettingsView::new_in(&crate::platform::Disk::ambient(), vec![], Some(project)).unwrap();
        let mut info = SourceInspection::named_for_test("ps1", "Demo");
        info.is_project = true;
        let review = Review::new(
            &recipe,
            &info,
            None,
            &settings,
            &Resources::for_test(2),
            &crate::manager::Manager::default(),
        )
        .with_selection(Some(picked));
        assert!(review.error.is_none(), "{:?}", review.error);
        assert_eq!(
            review.rows.iter().any(|row| row.0 == "Original game"),
            picked_by_user
        );
        let mut request = review.request;
        assert_eq!(request.originals.contains_key("game.disc"), picked_by_user);
        request.host_dir = Some(project.join("out"));
        request.commands = vec![vec!["build".into(), "--target".into(), target.into()]];
        let mut backend = Backend::new(vec![], Some(cli));
        let blocker = backend.enqueue("other", "", &["probe".into()]);
        let queue = backend.queue();
        {
            let mut q = queue.lock().unwrap();
            q.job_mut(blocker).unwrap().request = Some(request.clone());
            assert_eq!(q.start_next(), Some(blocker));
        }
        // Only the worker should reopen a file the picker has verified.
        let away = project.join("away");
        fs::rename(&path, &away).unwrap();
        let id = backend.submit(&request).unwrap();
        fs::rename(&away, &path).unwrap();
        assert_eq!(backend.job(id).unwrap().state(), &JobState::Waiting);
        file.seek(SeekFrom::End(-1)).unwrap();
        file.write_all(b"x").unwrap();
        file.set_modified(modified).unwrap();
        assert_eq!(file.metadata().unwrap().modified().unwrap(), modified);
        queue.lock().unwrap().complete(blocker).unwrap();
        backend.start_worker().unwrap().join().unwrap();
        // The worker spawned by submit may have won the race to start the job.
        let end = std::time::Instant::now() + std::time::Duration::from_secs(10);
        while matches!(backend.job(id).unwrap().state(), JobState::Active) {
            assert!(std::time::Instant::now() < end);
            std::thread::yield_now();
        }
        let job = backend.job(id).unwrap();
        assert!(
            !project.join("ran").exists(),
            "child ran: {:?}",
            job.state()
        );
        assert!(
            matches!(job.state(), JobState::Failed(e) if e.contains("Original changed: game.disc")),
            "{:?}",
            job.state()
        );
        assert!(crate::rebuild::load(project).unwrap().is_none());
    }

    #[cfg(unix)]
    #[test]
    fn queued_unpinned_rom_host_rejects_edit_with_restored_size_and_time() {
        queued_unpinned_rom("host", true);
    }

    #[cfg(unix)]
    #[test]
    fn queued_unpinned_rom_host_builds_unchanged_without_an_override() {
        queued_unpinned_rom("host", false);
    }

    #[cfg(unix)]
    #[test]
    fn queued_unpinned_rom_nonhost_rejects_edit_with_restored_size_and_time() {
        queued_unpinned_rom("other", true);
    }

    #[cfg(unix)]
    #[test]
    fn queued_unpinned_rom_nonhost_builds_unchanged_without_an_override() {
        queued_unpinned_rom("other", false);
    }

    #[cfg(unix)]
    #[test]
    fn queued_unpinned_rom_implicit_cache_tracks_only_existing_imports() {
        for target in ["host", "other"] {
            for changed in [true, false] {
                queued_rom(target, changed, "gb");
            }
        }
    }

    #[cfg(unix)]
    fn queued_unpinned_rom(target: &str, changed: bool) {
        queued_rom(target, changed, "nds");
    }

    #[cfg(unix)]
    fn queued_rom(target: &str, changed: bool, guest: &'static str) {
        use crate::{Backend, JobState, QueueSink};
        use std::{
            fs,
            io::{Seek, SeekFrom, Write},
            os::unix::fs::PermissionsExt,
        };

        let dir = tempfile::tempdir().unwrap();
        let project = dir.path();
        let recipe = project.join("relift.toml");
        let (rom, image) = if guest == "gb" {
            crate::fixture_file(
                &recipe,
                b"cache-dir='cache'\n[game]\nguest='gb'\ntitle='Demo'\n",
            )
            .unwrap();
            let files = crate::platform::Disk::ambient();
            assert!(crate::project_inputs(&files, project).unwrap().is_empty());
            let import = project
                .join("cache/projects")
                .join(project.file_name().unwrap())
                .join("import");
            fs::create_dir_all(&import).unwrap();
            let mut image = vec![0; 0x8000];
            image[0x101] = 0xc3;
            image[0x14d] = 0xe7; // Header checksum for an all-zero title and fields.
            (import.join("rom.gb"), image)
        } else {
            // Without --original the CLI reads import_dir/rom.nds, not game.rom.
            crate::fixture_file(
                &recipe,
                b"[game]\nguest='nds'\ntitle='Demo'\nimport_dir='local'\nrom='decoy.nds'\n",
            )
            .unwrap();
            let image = crate::inspect::ds_fixture();
            crate::fixture_file(project.join("decoy.nds"), &image).unwrap();
            fs::create_dir(project.join("local")).unwrap();
            let rom = project.join("local/rom.nds");
            (rom, image)
        };
        let mut file = fs::File::create_new(&rom).unwrap();
        file.write_all(&image).unwrap();
        let modified = file.metadata().unwrap().modified().unwrap();
        let cli = project.join("probe");
        crate::fixture_file(
            &cli,
            b"#!/bin/sh\nprintf '%s\\n' \"$@\" > ran\nmkdir -p out\ntouch out/result\necho output: $PWD/out/result\n",
        )
        .unwrap();
        fs::set_permissions(&cli, fs::Permissions::from_mode(0o755)).unwrap();

        let view = SourceView::default();
        let mut original = original::Original::check(&view.services, project);
        if let Some(check) = &mut original {
            check.finish_check();
            assert!(check.ready());
        }
        let settings =
            SettingsView::new_in(&crate::platform::Disk::ambient(), vec![], Some(project)).unwrap();
        let mut info = SourceInspection::named_for_test(guest, "Demo");
        info.is_project = true;
        let review = Review::new(
            &recipe,
            &info,
            None,
            &settings,
            &Resources::for_test(2),
            &crate::manager::Manager::default(),
        )
        .with_selection(original.as_ref());
        assert!(review.error.is_none(), "{:?}", review.error);
        assert!(!review.rows.iter().any(|row| row.0 == "Original game"));
        let mut request = review.request;
        assert!(request.originals.is_empty());
        request.host_dir = Some(project.join("out"));
        request.commands = vec![vec!["build".into(), "--target".into(), target.into()]];
        let mut backend = Backend::new(vec![], Some(cli));
        let blocker = backend.enqueue("other", "", &["probe".into()]);
        let queue = backend.queue();
        {
            let mut q = queue.lock().unwrap();
            q.job_mut(blocker).unwrap().request = Some(request.clone());
            assert_eq!(q.start_next(), Some(blocker));
        }
        let id = backend.submit(&request).unwrap();
        assert_eq!(backend.job(id).unwrap().state(), &JobState::Waiting);
        if changed {
            file.seek(SeekFrom::Start(0x200)).unwrap();
            file.write_all(b"edit").unwrap();
            file.set_modified(modified).unwrap();
            let meta = file.metadata().unwrap();
            assert_eq!(meta.len(), image.len() as u64);
            assert_eq!(meta.modified().unwrap(), modified);
        }
        queue.lock().unwrap().complete(blocker).unwrap();
        backend.start_worker().unwrap().join().unwrap();
        // The worker spawned by submit may have won the race to start the job.
        let end = std::time::Instant::now() + std::time::Duration::from_secs(10);
        while matches!(backend.job(id).unwrap().state(), JobState::Active) {
            assert!(std::time::Instant::now() < end);
            std::thread::yield_now();
        }
        let job = backend.job(id).unwrap();
        let ran = project.join("ran");
        if changed {
            assert!(!ran.exists(), "{target} child ran: {:?}", job.state());
            assert!(
                matches!(job.state(), JobState::Failed(e) if e.contains("Original changed: game.rom")),
                "{target}: {:?}",
                job.state()
            );
            assert!(crate::rebuild::load(project).unwrap().is_none());
        } else {
            assert_eq!(job.state(), &JobState::Done, "{target}");
            assert_eq!(
                fs::read_to_string(ran).unwrap(),
                format!("build\n--target\n{target}\n")
            );
            assert_eq!(
                crate::rebuild::load(project).unwrap().is_some(),
                target == "host"
            );
        }
    }

    #[test]
    fn nds_original_stays_separate_from_the_recipe() {
        let dir = tempfile::tempdir().unwrap();
        let project = dir.path().join("project");
        std::fs::create_dir(&project).unwrap();
        let recipe = project.join("relift.toml");
        let original = dir.path().join("my copy.nds");
        let manifest = b"[game]\nguest='nds'\n";
        crate::fixture_file(&recipe, manifest).unwrap();
        crate::fixture_file(&original, b"cart").unwrap();
        let settings =
            SettingsView::new_in(&crate::platform::Disk::ambient(), vec![], Some(&project))
                .unwrap();
        let mut info = SourceInspection::named_for_test("nds", "Cart");
        info.is_project = true;
        let review = Review::new(
            &recipe,
            &info,
            None,
            &settings,
            &Resources::for_test(2),
            &crate::manager::Manager::default(),
        );
        let originals = BTreeMap::from([("game.rom".into(), original.clone())]);
        let missing = Review::new(
            &recipe,
            &info,
            None,
            &settings,
            &Resources::for_test(2),
            &crate::manager::Manager::default(),
        )
        .with_originals(BTreeMap::from([(
            "game.rom".into(),
            dir.path().join("missing.nds"),
        )]));
        assert!(missing.error.is_some());
        let review = review.with_originals(originals.clone());
        assert_eq!(review.request.originals, originals);
        assert!(review.request.source.is_none());
        assert_eq!(review.request.project, project);
        assert!(!review.request.commands.is_empty());
        assert!(review.request.commands.iter().all(|a| a[0] == "build"));
        assert_eq!(review.rows[1], ("Original game", short_path(&original), 0));
        assert!(review.rows[0].1.contains("relift.toml"));
        assert_eq!(std::fs::read(recipe).unwrap(), manifest);
    }

    #[test]
    fn nds_bundled_mods_keep_settings_and_the_reviewed_build_plan() {
        let dir = tempfile::tempdir().unwrap();
        // Keep the selected spelling distinct from the canonical host path.
        let project = &dir.path().join("child/..");
        std::fs::create_dir(dir.path().join("child")).unwrap();
        let path = project.join("cart.nds");
        crate::fixture_file(&path, b"cart").unwrap();
        crate::fixture_file(project.join("relift.toml"), b"[game]\nguest='nds'\n").unwrap();
        std::fs::create_dir(project.join(".relift-mods")).unwrap();
        let options = project.join(".relift-mods/options.json");
        let saved = br#"{"mod.s":true,"mod.g":false,"a":"1"}"#;
        crate::fixture_file(&options, saved).unwrap();
        let settings =
            SettingsView::new_in(&crate::platform::Disk::ambient(), vec![], Some(project)).unwrap();
        let mut view = mods_view::ModsView::from_ds_inventory(
            std::sync::Arc::new(crate::platform::Disk::ambient()),
            project.clone(),
            "Cart".into(),
            crate::platform::CliOutput {
                code: Some(0),
                stdout: br#"{"bundled":[{"name":"s","key":"mod.s"},{"name":"g","key":"mod.g"}]}"#
                    .to_vec(),
                ..Default::default()
            },
        )
        .unwrap();
        // Even a stale selection must not enter DS commands or the build receipt.
        view.model.rows.push(crate::mods::Row {
            name: "old".into(),
            enabled: true,
            code: true,
            data: true,
            revision: 1,
            source: project.join("old"),
            digest: "old".into(),
            file: "stage/old".into(),
        });
        for is_project in [false, true] {
            let mut info = SourceInspection::named_for_test("nds", "Cart");
            info.is_project = is_project;
            let mut review = Review::new(
                &path,
                &info,
                None,
                &settings,
                &Resources::for_test(2),
                &crate::manager::Manager::default(),
            );
            review
                .request
                .commands
                .push(build_args("android-arm64", "2", true, false, None));
            let plan = review.request.commands.clone();
            let review = review.with_mods(Some(&view));
            assert_eq!(review.request.commands, plan);
            let mods: Vec<_> = review.rows.iter().filter(|r| r.2 == 3).cloned().collect();
            assert_eq!(
                mods,
                [("Bundled mods", "1 enabled · Next launch".into(), 3)]
            );
            assert!(!review.rows.iter().any(|r| r.1 == "old"));
            assert!(review.request.inputs.unwrap().rows.is_empty());
            assert_eq!(std::fs::read(&options).unwrap(), saved);
        }
    }

    #[test]
    fn review_lists_enabled_bundled_and_external_mods_in_load_order() {
        let dir = tempfile::tempdir().unwrap();
        let project = dir.path();
        let path = project.join("input");
        crate::fixture_file(&path, b"game").unwrap();
        crate::fixture_file(project.join("relift.toml"), b"").unwrap();
        let settings =
            SettingsView::new_in(&crate::platform::Disk::ambient(), vec![], Some(project)).unwrap();
        let mut view = mods_view::test_view(project);
        let mut disabled = view.catalog[0].clone();
        disabled.name = "off".into();
        disabled.label = "Disabled".into();
        disabled.key = "mod.off".into();
        disabled.on = false;
        view.catalog.push(disabled);
        view.catalog.swap(0, 1);
        let review = || {
            Review::new(
                &path,
                &SourceInspection::named_for_test("switch", "Game"),
                None,
                &settings,
                &Resources::for_test(2),
                &crate::manager::Manager::default(),
            )
        };
        let check = |view: &mods_view::ModsView, want: &str| {
            let review = review().with_mods(Some(view));
            assert_eq!(
                review
                    .rows
                    .iter()
                    .find(|r| r.0 == "Mods")
                    .map(|r| r.1.as_str()),
                Some(want)
            );
            assert_eq!(
                review.request.inputs.unwrap().rows.len(),
                view.model.rows.len()
            );
        };
        check(&view, "Grass · Shadows");
        view.model.rows.push(crate::mods::Row {
            name: "external.ips".into(),
            enabled: true,
            code: true,
            data: false,
            revision: 1,
            source: project.join("external.ips"),
            digest: String::new(),
            file: "stage/external.ips".into(),
        });
        check(&view, "Grass · Shadows · external.ips");
    }

    #[test]
    fn bundled_switch_verification_stays_between_import_and_build_for_switch_only() {
        let dir = tempfile::tempdir().unwrap();
        let project = dir.path();
        let path = project.join("input");
        crate::fixture_file(&path, b"game").unwrap();
        crate::fixture_file(project.join("relift.toml"), b"").unwrap();
        let settings =
            SettingsView::new_in(&crate::platform::Disk::ambient(), vec![], Some(project)).unwrap();
        let view = mods_view::test_view(project);
        // A previous Switch view must not add commands to a newly selected DS source.
        for guest in ["switch", "nds"] {
            let review = Review::new(
                &path,
                &SourceInspection::named_for_test(guest, "Game"),
                None,
                &settings,
                &Resources::for_test(2),
                &crate::manager::Manager::default(),
            );
            let mut expected = review.request.commands.clone();
            if guest == "switch" {
                expected.insert(1, vec!["mods".into(), "verify".into(), "--no-build".into()]);
            }
            assert_eq!(review.with_mods(Some(&view)).request.commands, expected);
        }
    }

    #[test]
    fn the_reviewed_manual_guest_reaches_the_native_import() {
        let project = tempfile::tempdir().unwrap();
        let source = project.path().join("demo.rom");
        crate::fixture_file(&source, b"synthetic source").unwrap();
        crate::fixture_file(project.path().join("relift.toml"), b"").unwrap();
        let settings = SettingsView::new(vec![], Some(project.path())).unwrap();
        let info = crate::SourceInspection::named_for_test("gb", "Example");
        for manual in [Some("gba"), None] {
            let review = Review::new(
                &source,
                &info,
                manual,
                &settings,
                &Resources::for_test(1),
                &crate::manager::Manager::default(),
            );
            let args = &review.request.commands[0];
            assert_eq!(args[0], "import");
            assert_eq!(
                args.windows(2)
                    .find(|pair| pair[0] == "--guest")
                    .map(|pair| pair[1].as_str()),
                manual
            );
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

    #[test]
    fn the_web_review_has_web_1_rows_and_a_build_that_needs_no_download() {
        let files = crate::platform::MemFiles::default();
        crate::platform::Files::write(&files, Path::new("library/pad/relift.toml"), b"").unwrap();
        let mut settings =
            SettingsView::new_in(&files, vec![], Some(Path::new("library/pad"))).unwrap();
        settings.set_web_target_for_test();
        let resources = Resources::for_test(1);
        let info = crate::SourceInspection::named_for_test("gb", "Pad");
        let review = Review::web(
            Path::new("input/pad.gb"),
            &info,
            None,
            &settings,
            &resources,
        );
        let forced = Review::web(
            Path::new("input/pad.gb"),
            &info,
            Some("sms"),
            &settings,
            &resources,
        );
        assert!(forced.request.commands[0].ends_with(&["--guest".into(), "sms".into()]));
        assert!(!review.request.commands[0]
            .iter()
            .any(|arg| arg == "--guest"));
        let row = |name: &str| {
            review
                .rows
                .iter()
                .find(|r| r.0 == name)
                .map(|r| r.1.clone())
                .unwrap_or_default()
        };
        assert_eq!(row("Source"), "pad.gb");
        assert_eq!(row("Output"), "pad.wasm");
        assert_eq!(row("Project"), "This browser");
        assert_eq!(row("RAM budget"), "1 GiB");
        assert_eq!(
            row("Build tools"),
            "Download the compiler, CLI and runtime once."
        );
        assert!(review.missing.is_empty() && review.error.is_none());
        let build = review.request.commands.last().unwrap();
        assert_eq!(build[..3], ["build", "--target", "wasm32-wasip1"]);
        assert!(review.request.inputs.is_none());
        assert_eq!(review.request.targets, "WebAssembly");
        assert_eq!(review.request.kind, crate::platform::BuildKind::Game);
    }

    #[test]
    fn web_review_keeps_the_project_title_but_shows_the_download_leaf() {
        use crate::platform::{Files, MemFiles};
        let files = MemFiles::default();
        let project = Path::new("input/project-8");
        files
            .write(
                &project.join("relift.toml"),
                "[game]\nguest='nds'\ntitle='島: A/B\\C!'\n".as_bytes(),
            )
            .unwrap();
        let info = crate::inspect_in(&files, project).unwrap();
        let mut settings = SettingsView::new_in(&files, vec![], Some(project)).unwrap();
        settings.set_web_target_for_test();
        let review = Review::web(project, &info, None, &settings, &Resources::for_test(1));
        assert_eq!(review.request.title, r"島: A/B\C!");
        assert_eq!(review.rows[0].1, review.request.title);
        assert_eq!(review.rows[1].1, "島_ A_B_C!.wasm");
    }

    #[test]
    fn web_project_title_survives_review_and_offline_reopen() {
        use crate::platform::{BuildCall, BuildInput, Files, MemFiles};
        use crate::web_library::{entries, open, Pending};

        let files = MemFiles::default();
        let project = Path::new("input/project-1");
        files
            .write(
                &project.join("relift.toml"),
                b"[game]\nguest='nds'\ntitle='Lake Circuit 1.2'\n",
            )
            .unwrap();
        let info = crate::inspect_in(&files, project).unwrap();
        let mut settings = SettingsView::new_in(&files, vec![], Some(project)).unwrap();
        settings.set_web_target_for_test();
        let mut review = Review::web(project, &info, None, &settings, &Resources::for_test(1));
        let text = web_review_text(&mut review);
        assert!(
            text.lines().any(|line| line == "Lake Circuit 1.2")
                && text.contains("Lake Circuit 1.2.wasm")
                && !text.contains("project-1"),
            "{text}"
        );
        let request = review.request;
        assert_eq!(request.project, project);
        assert_eq!(request.source.as_deref(), Some(project));
        let call = BuildCall {
            kind: crate::platform::BuildKind::Game,
            input: BuildInput::project(&files, &request.project).unwrap(),
            guest: Some("nds".into()),
            originals: Default::default(),
            jobs: 1,
        };
        Pending::capture(&files, &request.project, &request.title, &call)
            .publish(&files, Path::new("program.wasm"), b"program", None)
            .unwrap()
            .recv()
            .unwrap()
            .unwrap();
        let entry = entries(&files).pop().unwrap();
        assert_eq!(entry.title, "Lake Circuit 1.2");
        assert_eq!(open(&files, &entry.id).unwrap().title, entry.title);
    }

    #[test]
    fn web_review_shows_only_the_selected_ds_projects_bundled_options() {
        use crate::platform::{Files, MemFiles};
        let files = std::sync::Arc::new(MemFiles::default());
        let project = Path::new("picked/cart");
        files
            .write(&project.join("relift.toml"), b"[game]\nguest='nds'\n")
            .unwrap();
        let mut settings = SettingsView::new_in(files.as_ref(), vec![], Some(project)).unwrap();
        settings.set_web_target_for_test();
        let review = |guest| {
            let mut info = SourceInspection::named_for_test(guest, "Cart");
            info.is_project = true;
            Review::web(project, &info, None, &settings, &Resources::for_test(1))
        };
        let originals = BTreeMap::from([
            ("game.rom".into(), PathBuf::from("picked/1/cart.bin")),
            ("game.data".into(), PathBuf::from("picked/2/cart.bin")),
        ]);
        let web = review("gb").with_originals(originals.clone());
        assert_eq!(web.request.originals, originals);
        assert_eq!(web.request.source.as_deref(), Some(project));
        assert!(!web.request.commands.is_empty());
        assert!(web.request.commands.iter().all(|a| a[0] == "build"));
        for (on, expected) in [
            (true, "2 enabled · Next launch"),
            (false, "1 enabled · Next launch"),
        ] {
            files
                .write(
                    &project.join(".relift-mods/options.json"),
                    format!(r#"{{"mod.base":true,"mod.overlay":{on}}}"#).as_bytes(),
                )
                .unwrap();
            let mut view = mods_view::ModsView::from_ds_inventory(
                files.clone(), project.into(), "Cart".into(),
                crate::platform::CliOutput {
                    code: Some(0),
                    stdout: br#"{"bundled":[{"name":"Base","key":"mod.base"},{"name":"Overlay","key":"mod.overlay"}]}"#.to_vec(),
                    ..Default::default()
                },
            ).unwrap();
            let web = review("nds");
            let plan = web.request.commands.clone();
            let mut web = web.with_mods(Some(&view));
            assert!(web.request.inputs.is_none());
            assert_eq!(web.request.commands, plan);
            let text = web_review_text(&mut web);
            assert!(
                text.contains("Bundled mods") && text.contains(expected),
                "{text}"
            );
            assert_eq!(review("gb").with_mods(Some(&view)).rows, review("gb").rows);
            view.model.project = "picked/other".into();
            assert_eq!(
                review("nds").with_mods(Some(&view)).rows,
                review("nds").rows
            );
        }
    }

    fn web_review_text(review: &mut Review) -> String {
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        crate::test_frame(&ctx, Default::default(), |ui| {
            review.show(ui, false);
        })
        .shapes
        .into_iter()
        .filter_map(|s| match s.shape {
            egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
            _ => None,
        })
        .collect::<Vec<_>>()
        .join("\n")
    }

    #[test]
    fn the_web_review_draws_web_1_copy_and_only_a_details_link() {
        let files = crate::platform::MemFiles::default();
        crate::platform::Files::write(&files, Path::new("library/pad/relift.toml"), b"").unwrap();
        let mut settings =
            SettingsView::new_in(&files, vec![], Some(Path::new("library/pad"))).unwrap();
        settings.set_web_target_for_test();
        let info = crate::SourceInspection::named_for_test("gb", "Pad");
        let mut review = Review::web(
            Path::new("input/pad.gb"),
            &info,
            None,
            &settings,
            &Resources::for_test(1),
        );
        let text = web_review_text(&mut review);
        assert!(
            text.contains(
                "Sources stay on this device. Only build tools come from relift releases."
            ),
            "{text}"
        );
        assert!(text.contains("Details"), "{text}");
        assert!(
            !text.contains("Edit") && !text.contains("Check your choices"),
            "{text}"
        );
    }

    #[test]
    fn the_web_review_puts_each_value_to_the_right_on_its_label_line() {
        let files = crate::platform::MemFiles::default();
        crate::platform::Files::write(&files, Path::new("library/pad/relift.toml"), b"").unwrap();
        let mut settings =
            SettingsView::new_in(&files, vec![], Some(Path::new("library/pad"))).unwrap();
        settings.set_web_target_for_test();
        let info = crate::SourceInspection::named_for_test("gb", "Pad");
        let mut review = Review::web(
            Path::new("input/pad.gb"),
            &info,
            None,
            &settings,
            &Resources::for_test(1),
        );
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        let raw = egui::RawInput {
            screen_rect: Some(egui::Rect::from_min_size(
                egui::Pos2::ZERO,
                egui::vec2(700., 800.),
            )),
            ..Default::default()
        };
        let out = crate::test_frame(&ctx, raw, |ui| {
            review.show(ui, false);
        });
        let find = |text: &str| {
            out.shapes
                .iter()
                .find_map(|s| match &s.shape {
                    egui::Shape::Text(t) if t.galley.text() == text => {
                        Some(t.visual_bounding_rect())
                    }
                    _ => None,
                })
                .unwrap_or_else(|| panic!("no {text}"))
        };
        let (label, value) = (find("Source"), find("pad.gb"));
        assert!(
            value.left() > label.right() + 100.,
            "value right-aligned: {label:?} {value:?}"
        );
        assert!(
            (value.center().y - label.center().y).abs() < 6.,
            "same line: {label:?} {value:?}"
        );
    }
}
