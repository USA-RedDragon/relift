//! A picked input belongs to the recipe; it never replaces the project selection.
use super::*;
use crate::inspect::original::{check_originals, Check};
use crate::{InputError, InputKind, InputRequirement};
use std::{collections::BTreeMap, path::Path, sync::mpsc};

#[derive(Default)]
pub(super) struct Digests {
    pub(super) hashes: BTreeMap<PathBuf, String>,
    pub(super) automatic: BTreeMap<String, PathBuf>,
}

// Unpinned ROM imports need a baseline but never a CLI override.
// Native library slots also need a baseline before the queued receipt capture.
fn automatic_file(input: &InputRequirement) -> bool {
    input.kind == InputKind::File
        && input.sha256.is_none()
        && (matches!(
            input.key.as_str(),
            "game.program" | "game.disc" | "game.rom"
        ) || input.key.starts_with("library.")
            || input.key.starts_with("library["))
}

struct Checked {
    inputs: Vec<InputRequirement>,
    check: Check,
    digests: Digests,
}

pub(super) struct Original {
    inputs: Vec<InputRequirement>,
    active: usize,
    picks: BTreeMap<String, PathBuf>,
    pending: mpsc::Receiver<Checked>,
    pub(super) digests: Digests,
    result: Option<Result<PathBuf, InputError>>,
    pub picking: bool,
    focus: bool,
    resume_settings: bool,
    silent: bool,
}

impl Original {
    // Never hash an image on the UI thread. Existing unpinned inputs still
    // have to satisfy the resolver’s header, directory or ABI checks.
    fn available(files: &dyn crate::platform::Files, inputs: &[InputRequirement]) -> bool {
        inputs.iter().all(|input| input.available(files))
    }

    pub(super) fn needs_check(services: &crate::platform::Services, project: &Path) -> bool {
        let files = services.files.as_ref();
        !crate::project_inputs(files, project).is_ok_and(|inputs| Self::available(files, &inputs))
    }

    pub fn check(services: &crate::platform::Services, project: &Path) -> Option<Self> {
        Self::check_with_rom(services, project, None)
    }

    pub(super) fn check_rebuild(
        services: &crate::platform::Services,
        project: &Path,
        guest: &str,
    ) -> Option<Self> {
        let receipt = services
            .files
            .reviews_originals()
            .then(|| crate::rebuild::load(project).ok().flatten())
            .flatten();
        let saved = receipt
            .as_ref()
            .filter(|receipt| receipt.inputs.guest == guest)
            .and_then(|receipt| receipt.inputs.bound_rom());
        Self::check_with_rom(services, project, saved)
    }

    fn check_with_rom(
        services: &crate::platform::Services,
        project: &Path,
        saved: Option<(&Path, &str)>,
    ) -> Option<Self> {
        let files = services.files.as_ref();
        let (inputs, result, silent) = match crate::project_inputs(files, project) {
            Ok(inputs) if Self::available(files, &inputs) => {
                if !files.reviews_originals() || !inputs.iter().any(automatic_file) {
                    return None;
                }
                (inputs, None, true)
            }
            Ok(inputs) => (inputs, None, false),
            Err(e) => (vec![], Some(Err(e)), false),
        };
        let saved = saved.filter(|(path, _)| {
            path.is_absolute()
                && files.safe_input(path)
                && inputs.iter().any(|input| {
                    input.key == "game.rom"
                        && input.kind == InputKind::File
                        && input.sha256.is_some()
                })
        });
        let picks = saved
            .map(|(path, _)| BTreeMap::from([("game.rom".into(), path.to_owned())]))
            .unwrap_or_default();
        let mut original = Self {
            inputs,
            active: 0,
            picks,
            pending: mpsc::channel().1,
            digests: Digests::default(),
            silent: silent || saved.is_some(),
            result,
            picking: false,
            focus: true,
            resume_settings: false,
        };
        if original.result.is_none() {
            original.verify(services, saved.map(|(_, hash)| hash.to_owned()));
        }
        Some(original)
    }

    pub(super) fn restoring(&self) -> bool {
        self.silent && !self.picks.is_empty()
    }

    /// A direct import has only the binary header and interface to validate.
    /// Never extend this synchronous path to pinned or additional inputs.
    pub(super) fn bind_library(
        &mut self,
        services: &crate::platform::Services,
        source: PathBuf,
        abi: PathBuf,
    ) -> std::io::Result<()> {
        let picks = BTreeMap::from([("library.root".into(), source), ("library.abi".into(), abi)]);
        if self.inputs.len() != picks.len()
            || self
                .inputs
                .iter()
                .any(|input| input.sha256.is_some() || !picks.contains_key(&input.key))
        {
            return Err(std::io::Error::other("Unexpected imported library inputs."));
        }
        let (index, result) = check_originals(services.files.as_ref(), &mut self.inputs, &picks, 0);
        self.active = index;
        self.result = Some(result);
        if let Some(Err(error)) = &self.result {
            return Err(std::io::Error::other(error.to_string()));
        }
        self.picks = picks;
        // Keep the synchronous import validation above, but bind the bytes
        // on the same background path as manual replacement picks.
        self.silent = true;
        self.verify(services, None);
        Ok(())
    }

    fn verify(&mut self, services: &crate::platform::Services, saved_hash: Option<String>) {
        let files = services.files.clone();
        let mut inputs = self.inputs.clone();
        let picks = self.picks.clone();
        let active = self.active;
        let (send, pending) = mpsc::channel();
        // Each choice owns a receiver. Replacing it discards all late replies.
        self.resume_settings = false;
        self.pending = pending;
        self.digests = Digests::default();
        self.result = None;
        self.picking = false;
        self.focus = true;
        crate::platform::tasks::spawn(move || {
            let mut resolved = BTreeMap::new();
            let mut check = crate::inspect::original::resolve_originals(
                files.as_ref(),
                &mut inputs,
                &picks,
                active,
                &mut resolved,
            );
            // Tie the review baseline to this exact picker generation. Never
            // consult the scan cache or open large files when painting Review.
            let mut digests = Digests::default();
            if check.1.is_ok() {
                for (index, input) in inputs.iter().enumerate() {
                    let automatic = !picks.contains_key(&input.key);
                    if input.kind != InputKind::File || (automatic && !automatic_file(input)) {
                        continue;
                    }
                    let path = &resolved[&input.key];
                    if automatic && files.reviews_originals() {
                        digests.automatic.insert(input.key.clone(), path.clone());
                    }
                    if digests.hashes.contains_key(path) {
                        continue;
                    }
                    match files.original_digest(path) {
                        Ok(Some(hash))
                            if input.key == "game.rom"
                                && saved_hash.as_ref().is_some_and(|old| *old != hash) =>
                        {
                            check = (index, Err(InputError::Mismatch));
                            break;
                        }
                        Ok(Some(hash)) => {
                            digests.hashes.insert(path.clone(), hash);
                        }
                        Ok(None) => (),
                        Err(e) => {
                            check = (index, Err(InputError::Read(e)));
                            break;
                        }
                    }
                }
            }
            let _ = send.send(Checked {
                inputs,
                check,
                digests,
            });
        });
    }

    pub fn poll(&mut self, ctx: &Context) {
        if self.result.is_none() {
            match self.pending.try_recv() {
                Ok(Checked {
                    inputs,
                    check: (index, result),
                    digests,
                }) => {
                    self.digests = digests;
                    self.inputs = inputs;
                    self.active = index;
                    self.result = Some(result);
                }
                Err(mpsc::TryRecvError::Empty) => {
                    ctx.request_repaint_after(std::time::Duration::from_millis(40));
                }
                Err(mpsc::TryRecvError::Disconnected) => {
                    self.result = Some(Err(InputError::Read(std::io::Error::other(
                        "Could not check the project input.",
                    ))))
                }
            }
        }
    }

    #[cfg(test)]
    pub(super) fn finish_check(&mut self) {
        let Checked {
            inputs,
            check: (index, result),
            digests,
        } = self
            .pending
            .recv_timeout(std::time::Duration::from_secs(3))
            .unwrap();
        self.digests = digests;
        self.inputs = inputs;
        self.active = index;
        self.result = Some(result);
    }

    pub(super) fn prompt(&self) -> bool {
        !self.silent || matches!(self.result, Some(Err(_)))
    }

    pub(super) fn checking(&self) -> bool {
        !self.picking && self.result.is_none()
    }

    pub fn ready(&self) -> bool {
        !self.picking && matches!(self.result, Some(Ok(_)))
    }

    pub(super) fn request_settings(&mut self) {
        self.resume_settings = self.inputs.iter().any(|input| input.sha256.is_some());
    }

    pub(super) fn take_settings_request(&mut self) -> bool {
        self.result.is_some() && std::mem::take(&mut self.resume_settings) && self.ready()
    }

    pub fn focus_continue(&mut self) -> bool {
        self.prompt() && self.ready() && std::mem::take(&mut self.focus)
    }

    pub(super) fn bindings(&self) -> BTreeMap<String, PathBuf> {
        if self.ready() {
            self.picks
                .iter()
                .filter(|(key, _)| self.inputs.iter().any(|input| &input.key == *key))
                .map(|(key, path)| (key.clone(), path.clone()))
                .collect()
        } else {
            BTreeMap::new()
        }
    }

    pub(super) fn key(&self) -> Option<&str> {
        self.inputs.get(self.active).map(|input| input.key.as_str())
    }

    fn folder(&self) -> bool {
        self.inputs
            .get(self.active)
            .is_some_and(|input| input.kind == InputKind::Directory)
    }

    fn message(&self) -> (String, Color32) {
        let pinned = self
            .inputs
            .get(self.active)
            .is_some_and(|input| input.sha256.is_some());
        let picked = self.key().is_some_and(|key| self.picks.contains_key(key));
        match &self.result {
            None => ("Checking project inputs…".into(), tone_mut()),
            Some(Ok(_)) if !pinned => (
                "This input will be used for this build.".into(),
                tone_good(),
            ),
            Some(Ok(_)) if picked => (
                "SHA-256 matches the project. This file will be used for this build.".into(),
                tone_good(),
            ),
            Some(Ok(_)) => ("Found in the project. SHA-256 matches.".into(), tone_good()),
            Some(Err(InputError::Mismatch)) if !pinned => (
                "This input doesn’t match the project. Choose another copy.".into(),
                tone_error(),
            ),
            Some(Err(InputError::Mismatch)) => (
                "The SHA-256 checksum doesn’t match this project. Choose a different copy.".into(),
                tone_error(),
            ),
            Some(Err(InputError::Invalid(e) | InputError::Read(e))) => {
                (e.to_string(), tone_error())
            }
            Some(Err(InputError::Missing(_))) if self.key() == Some("game.rom") => (
                "The original game is missing. Choose your copy for this project.".into(),
                tone_mut(),
            ),
            Some(Err(InputError::Missing(e))) => (e.to_string(), tone_mut()),
        }
    }

    pub(super) fn pick_label(&self) -> Option<&'static str> {
        match &self.result {
            None => None,
            Some(Ok(_)) if self.folder() => Some("Change folder…"),
            Some(Ok(_)) => Some("Change file…"),
            Some(Err(InputError::Missing(_))) if self.folder() => Some("Choose folder…"),
            Some(Err(InputError::Missing(_))) => Some("Choose file…"),
            _ => Some("Choose another…"),
        }
        .filter(|_| !self.picking && self.key().is_some())
    }

    pub(super) fn take_picker_focus(&mut self) -> bool {
        std::mem::take(&mut self.focus)
    }

    fn show(&mut self, ui: &mut Ui, phone: bool, footer_picker: bool) -> bool {
        let button = if footer_picker {
            None
        } else {
            self.pick_label()
        };
        let mut choose = false;
        let frame = egui::Frame::new()
            .inner_margin(if phone { 14 } else { 25 })
            .show(ui, |ui| {
                ui.set_min_width(ui.available_width());
                let details = |ui: &mut Ui| {
                    ui.spacing_mut().item_spacing.y = 5.;
                    ui.label(
                        RichText::new(match self.key() {
                            Some("game.rom") => "Original game",
                            Some("game.program") => "Original program",
                            Some(key) if key.ends_with(".root") => "Library file",
                            Some(key) if key.ends_with(".abi") => "Library interface",
                            Some(key) => key,
                            None => "Project input",
                        })
                        .font(bold(15.)),
                    );
                    let file = self
                        .key()
                        .and_then(|key| self.picks.get(key))
                        .or_else(|| self.result.as_ref()?.as_ref().ok())
                        .or_else(|| self.inputs.get(self.active)?.candidates.first());
                    if let Some(name) = file.and_then(|p| p.file_name()) {
                        ui.label(
                            RichText::new(name.to_string_lossy())
                                .size(13.)
                                .color(tone_mut()),
                        );
                    }
                    let (msg, color) = self.message();
                    ui.label(RichText::new(msg).size(13.).color(color));
                };
                let Some(label) = button else {
                    details(ui);
                    return;
                };
                let width = if phone {
                    ui.available_width()
                } else if self.folder() || label == "Choose another…" {
                    155.
                } else {
                    116.
                };
                let primary = !self.ready();
                let focus = self.focus && primary;
                let mut pick = |ui: &mut Ui| {
                    ui.spacing_mut().interact_size.x = width;
                    choose = action(ui, label, primary, focus);
                };
                if phone {
                    details(ui);
                    ui.add_space(7.);
                    ui.vertical_centered(pick);
                } else {
                    ui.horizontal(|ui| {
                        ui.vertical(|ui| {
                            ui.set_width(
                                (ui.available_width() - width - ui.spacing().item_spacing.x)
                                    .max(1.),
                            );
                            details(ui);
                        });
                        pick(ui);
                    });
                }
            });
        if button.is_some() && !self.ready() {
            self.focus = false;
        }
        dashed(ui, frame.response.rect);
        if !self.picking {
            ui.label(
                RichText::new("Choosing an input won’t replace relift.toml.")
                    .size(13.)
                    .color(tone_mut()),
            );
        }
        choose
    }
}

impl SourceView {
    pub(super) fn pick_original(&mut self, path: PathBuf) {
        let Some(original) = &mut self.original else {
            return;
        };
        let Some(key) = original.key().map(str::to_owned) else {
            return;
        };
        original.silent = false;
        original.picks.insert(key, path);
        original.verify(&self.services, None);
        self.error = None;
    }

    pub(super) fn start_original_picker(&mut self, ctx: &Context) {
        let original = self.original.as_mut().expect("project input");
        self.services.picker.start(if original.folder() {
            crate::platform::PickKind::Folder
        } else {
            crate::platform::PickKind::File
        });
        original.picking = true;
        self.input.clear();
        self.focus_input = true;
        ctx.request_repaint();
    }

    pub(super) fn original_details(
        &mut self,
        ui: &mut Ui,
        phone: bool,
        web_phone: bool,
        footer_picker: bool,
    ) {
        if web_phone {
            self.original_panel(ui, phone, footer_picker);
            ui.add_space(3.);
        }
        let (project, info) = self.selection.as_ref().expect("project input");
        let mut change = false;
        egui::Frame::new()
            .fill(tone_bg())
            .corner_radius(9)
            .inner_margin(if phone { 14 } else { 18 })
            .show(ui, |ui| {
                ui.set_min_width(ui.available_width());
                ui.horizontal(|ui| {
                    let (r, _) = ui.allocate_exact_size(vec2(30., 36.), egui::Sense::hover());
                    let at = |x, y| r.min + vec2(x, y);
                    let stroke = Stroke::new(1.6, tone_accent());
                    ui.painter().add(egui::Shape::line(
                        vec![
                            at(4., 2.),
                            at(18., 2.),
                            at(26., 10.),
                            at(26., 34.),
                            at(4., 34.),
                            at(4., 2.),
                        ],
                        stroke,
                    ));
                    for (a, b) in [
                        (at(18., 2.), at(18., 11.)),
                        (at(18., 11.), at(26., 11.)),
                        (at(9., 18.), at(21., 18.)),
                        (at(9., 23.), at(18., 23.)),
                    ] {
                        ui.painter().line_segment([a, b], stroke);
                    }
                    ui.vertical(|ui| {
                        ui.set_width((ui.available_width() - 76.).max(1.));
                        ui.spacing_mut().item_spacing.y = 5.;
                        let title = info.title().unwrap_or_else(|| review::short_path(project));
                        ui.add(egui::Label::new(RichText::new(title).font(bold(15.))).truncate());
                        ui.label(
                            RichText::new("relift.toml · Existing project")
                                .size(if phone { 12. } else { 13. })
                                .color(tone_mut()),
                        );
                    });
                    change = ui
                        .link(
                            RichText::new("Change…")
                                .font(super::super::control(15.))
                                .color(tone_accent()),
                        )
                        .nav()
                        .clicked();
                });
            });
        ui.add_space(2.);
        ui.horizontal(|ui| {
            ui.spacing_mut().interact_size.y = 22.;
            ui.label(RichText::new("Source system").font(bold(15.)));
            ui.with_layout(egui::Layout::right_to_left(Align::Center), |ui| {
                ui.label(source_system(info, info.detected.unwrap_or("Unknown")))
            });
        });
        ui.separator();
        if !web_phone {
            ui.add_space(3.);
            self.original_panel(ui, phone, footer_picker);
        }
        if change {
            self.reset_source();
        }
    }

    fn original_panel(&mut self, ui: &mut Ui, phone: bool, footer_picker: bool) {
        let original = self.original.as_mut().expect("project input");
        if !original.picking && original.show(ui, phone, footer_picker) {
            self.start_original_picker(ui.ctx());
        } else if original.picking {
            let kind = if original.folder() {
                Kind::Folder
            } else {
                Kind::File
            };
            self.path_entry(ui, kind);
        }
    }
}
