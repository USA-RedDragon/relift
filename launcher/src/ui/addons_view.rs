//! Only inspect a folder the player selected. Editing never changes a launch.
use super::{bold, tone_accent, tone_line, tone_mut, Launcher, Navigate, Register};
use crate::addons::{self, Addon};
use egui::{RichText, Ui};
use std::path::PathBuf;

#[derive(Default)]
pub(super) struct Addons {
    pub folder: Option<PathBuf>,
    pub open: bool,
    draft: Option<PathBuf>,
    editing: bool,
    input: String,
    rows: Vec<Addon>,
    error: String,
    details: Option<usize>,
    remove: Option<usize>,
    moved: Option<PathBuf>,
    checking: Option<crate::platform::tasks::Task<Vec<(usize, String)>>>,
    checked: Option<web_time::Instant>,
}
#[test]
fn saved_folder_keeps_the_actions_and_describes_its_library() {
    let dir = tempfile::tempdir().unwrap();
    crate::fixture_file(
        dir.path().join("relift.toml"),
        b"[library]\nnamespace='demo'\nguest='windows'\nroot='demo.dll'\nabi='api.toml'\n",
    )
    .unwrap();
    let mut launcher = Launcher::default();
    launcher.addons.folder = Some(dir.path().to_owned());
    launcher.addons.open();
    let ctx = egui::Context::default();
    super::install_fonts(&ctx);
    let out = crate::test_frame(&ctx, Default::default(), |ui| launcher.addon_settings(ui));
    for label in [
        "Cancel",
        "Save settings",
        "demo",
        "Build library",
        "Active mods: None",
    ] {
        assert!(
            out.shapes
                .iter()
                .any(|s| matches!(&s.shape,egui::Shape::Text(t) if t.galley.text()==label)),
            "{label}"
        );
    }
}
#[test]
fn removal_requires_confirmation_and_keeps_originals() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("meter.so");
    crate::fixture_file(&path, b"original").unwrap();
    let mut launcher = Launcher::default();
    launcher.addons.folder = Some(dir.path().to_owned());
    launcher.addons.open();
    let ctx = egui::Context::default();
    super::install_fonts(&ctx);
    let out = crate::test_frame(&ctx, Default::default(), |ui| launcher.addon_settings(ui));
    assert!(out
        .shapes
        .iter()
        .any(|s| matches!(&s.shape,egui::Shape::Text(t) if t.galley.text()=="Remove from folder")));
    assert!(path.exists());
    launcher.addons.remove = Some(0);
    assert!(launcher.addons.back());
    assert!(launcher.addons.open && launcher.addons.remove.is_none() && path.exists());
    let saved = move_aside(dir.path(), &launcher.addons.rows[0]).unwrap();
    assert!(!path.exists());
    assert_eq!(std::fs::read(saved.join("meter.so")).unwrap(), b"original");
    assert!(addons::scan(dir.path()).unwrap().is_empty());
}
// Keep removed binaries recoverable. Only loose files selected by the user
// are eligible: a project, its inputs and its mods never move.
fn move_aside(dir: &std::path::Path, item: &Addon) -> std::io::Result<PathBuf> {
    use std::fs;
    for source in &item.files {
        if source.parent() != Some(dir) || !fs::symlink_metadata(source)?.is_file() {
            return Err(std::io::Error::other(
                "The folder changed. Choose it again.",
            ));
        }
    }
    let saved = tempfile::Builder::new()
        .prefix("Removed-")
        .tempdir_in(dir)?
        .keep();
    for (index, source) in item.files.iter().enumerate() {
        if let Err(e) = fs::rename(source, saved.join(source.file_name().unwrap())) {
            for moved in &item.files[..index] {
                if !moved.exists() {
                    let _ = fs::rename(saved.join(moved.file_name().unwrap()), moved);
                }
            }
            return Err(std::io::Error::other(format!(
                "Check {} and {}: {e}",
                dir.display(),
                saved.display()
            )));
        }
    }
    Ok(saved)
}
impl Addons {
    pub fn open(&mut self) {
        self.open = true;
        self.select(self.folder.clone());
    }
    fn changes(&mut self, cli: Option<&std::path::Path>) {
        if self
            .checking
            .as_ref()
            .is_some_and(|task| task.is_finished())
        {
            if let Some(results) = self.checking.take().unwrap().join() {
                for (i, reason) in results {
                    self.rows[i].status = reason;
                }
            }
        }
        let Some(cli) = cli else { return };
        if self.checking.is_some() || self.checked.is_some_and(|t| t.elapsed().as_secs() < 10) {
            return;
        }
        self.checked = Some(web_time::Instant::now());
        let paths: Vec<_> = self
            .rows
            .iter()
            .enumerate()
            .filter_map(|(i, r)| Some((i, r.project.clone()?)))
            .collect();
        if paths.is_empty() {
            return;
        }
        let cli = cli.to_owned();
        self.checking = Some(crate::platform::tasks::spawn(move || {
            paths
                .into_iter()
                .filter_map(|(i, project)| {
                    let status = match project.reason(&cli) {
                        Ok(Some(why)) => format!("Rebuild · {why}"),
                        Ok(None) if project.built().ok().flatten().is_some() => {
                            "Built library".into()
                        }
                        Ok(None) => return None,
                        Err(e) => format!("Check inputs: {e}"),
                    };
                    Some((i, status))
                })
                .collect()
        }));
    }
    pub fn back(&mut self) -> bool {
        if !self.open {
            return false;
        }
        if self.remove.take().is_some() {
            return true;
        }
        if self.editing {
            self.editing = false;
        } else if self.details.take().is_none() {
            self.open = false;
        }
        true
    }
    fn select(&mut self, path: Option<PathBuf>) {
        self.error.clear();
        self.editing = false;
        self.details = None;
        self.remove = None;
        self.moved = None;
        self.draft = path;
        self.rows.clear();
        self.checking = None;
        self.checked = None;
        if let Some(dir) = &self.draft {
            match addons::scan(dir) {
                Ok(rows) => self.rows = rows,
                Err(e) => self.error = e.to_string(),
            }
        }
    }
}
pub(super) fn primary(ui: &mut Ui, text: &str) -> bool {
    ui.add(egui::Button::new(RichText::new(text).color(super::tone_paper())).fill(tone_accent()))
        .nav()
        .clicked()
}
impl Launcher {
    pub fn extra_libraries(&self) -> Option<&std::path::Path> {
        self.addons.folder.as_deref()
    }
    pub(super) fn addon_settings(&mut self, ui: &mut Ui) {
        self.addons.changes(self.relift.as_deref());
        let mut save = false;
        let inset = ((ui.available_width() - 760.) / 2.).max(0.);
        ui.horizontal_top(|ui| {
            ui.spacing_mut().item_spacing.x = 0.;
            ui.add_space(inset);
            ui.vertical(|ui| {
                let a = &mut self.addons;
                ui.set_width(ui.available_width().min(760.));
                ui.spacing_mut().item_spacing = egui::vec2(8., 8.);
                ui.spacing_mut().interact_size.y = 44.;
                ui.visuals_mut().hyperlink_color = tone_accent();
                ui.label(RichText::new("Upscalers and add-ons").font(bold(
                    if ui.available_width() < 500. {
                        20.
                    } else {
                        26.
                    },
                )));
                ui.label(
                    RichText::new(
                        "Games look beside the executable and in this folder when they start.",
                    )
                    .color(tone_mut()),
                );
                ui.add_space(14.);
                ui.label(RichText::new("Extra libraries folder").font(bold(17.)));
                ui.label(
                    RichText::new("Choose only a folder you trust.")
                        .size(13.)
                        .color(tone_mut()),
                );
                if let Some(dir) =
                    ui.input(|i| i.raw.dropped_files.first().map(|f| f.path().to_owned()))
                {
                    a.select(Some(dir));
                }
                egui::Frame::new()
                    .stroke((1., tone_line()))
                    .corner_radius(8)
                    .inner_margin(10)
                    .show(ui, |ui| {
                        ui.set_min_width(ui.available_width());
                        if a.editing {
                            ui.add(
                                egui::TextEdit::singleline(&mut a.input)
                                    .desired_width(f32::INFINITY),
                            )
                            .nav_field("Folder", &mut a.input);
                            ui.horizontal(|ui| {
                                if ui.button("Cancel").nav().clicked() {
                                    a.editing = false;
                                }
                                if primary(ui, "Choose folder") {
                                    match PathBuf::from(a.input.trim()).canonicalize() {
                                        Ok(p) if p.is_dir() => a.select(Some(p)),
                                        _ => a.error = "Choose an existing folder.".into(),
                                    }
                                }
                            });
                        } else {
                            ui.horizontal_wrapped(|ui| {
                                ui.label(
                                    a.draft
                                        .as_ref()
                                        .map(|p| p.display().to_string())
                                        .unwrap_or_else(|| "Not set".into()),
                                );
                                if ui
                                    .button(if a.draft.is_some() {
                                        "Change…"
                                    } else {
                                        "Choose folder…"
                                    })
                                    .nav()
                                    .clicked()
                                {
                                    a.input = a
                                        .draft
                                        .as_ref()
                                        .map(|p| p.display().to_string())
                                        .unwrap_or_default();
                                    a.editing = true;
                                }
                                if a.draft.is_some() && ui.link("Clear").nav().clicked() {
                                    a.select(None);
                                }
                            });
                        }
                    });
                if !a.editing && a.error.is_empty() {
                    ui.horizontal(|ui| {
                        if ui.button("Cancel").nav().clicked() {
                            a.open = false;
                        }
                        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                            if primary(ui, "Save settings") {
                                save = true;
                            }
                        });
                    });
                }
                if save {
                    let old = a.folder.clone();
                    a.folder = a.draft.clone();
                    let result = super::settings_view::data_dir()
                        .ok_or_else(|| std::io::Error::other("Missing data folder"))
                        .and_then(|d| self.save_preferences(&d.join("preferences.json")));
                    match result {
                        Ok(()) => self.addons.open = false,
                        Err(e) => {
                            self.addons.folder = old;
                            self.addons.error = e.to_string();
                        }
                    }
                }
                let a = &mut self.addons;
                if !a.error.is_empty() {
                    ui.colored_label(super::source_view::tone_error(), &a.error);
                } else if a.draft.is_some() && a.rows.is_empty() {
                    ui.label("No libraries found in this folder.");
                }
                if let Some(dir)=&a.moved {ui.label(format!("Files moved to {}",dir.display()));}
                let mut grab=false;
                for (i, item) in a.rows.iter().enumerate() {
                    ui.add_space(8.);
                    ui.separator();
                    ui.add_space(6.);
                    ui.horizontal_wrapped(|ui| {
                        ui.label(RichText::new(&item.name).font(bold(16.)));
                        ui.label(RichText::new(&item.status).size(13.).color(tone_mut()));
                        if matches!(item.status.as_str(),"Built library"|"Shared library") {
                            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center),|ui|{
                                ui.label(RichText::new("Ready").font(bold(13.)).color(if super::DARK.get(){egui::Color32::from_rgb(94,234,212)}else{egui::Color32::from_rgb(15,118,110)}));
                            });
                        }
                    });
                    if let Some(mods) = &item.mods {
                        ui.label(RichText::new(format!("Active mods: {mods}")).color(tone_mut()));
                    }
                    if let Some(mode) = item.mode {
                        ui.label(if mode == "fsr4" {
                            "Upscaler · Uses a matching loader and provider."
                        } else {
                            "Upscaler · Renders at a lower resolution and scales to your display."
                        });
                    }
                    ui.horizontal_wrapped(|ui| {
                        if let Some(project) = &item.project {
                            if ui
                                .button(if item.status.starts_with("Rebuild") {
                                    "Review rebuild"
                                } else if item.files.is_empty() {
                                    "Build library"
                                } else {
                                    "Rebuild"
                                })
                                .nav()
                                .clicked()
                            {
                                self.source =
                                    Some(super::source_view::SourceView::library_project(
                                        project.clone(),
                                        self.relift.clone(),
                                    ));
                                a.open = false;
                                self.preferences_open = false;
                            }
                        }
                        if ui
                            .button(if a.details == Some(i) {
                                "Hide files"
                            } else {
                                "Show files"
                            })
                            .nav()
                            .clicked()
                        {
                            a.details = if a.details == Some(i) { None } else { Some(i) };
                        }
                        if item.files.first().is_some_and(|p|p.parent()==a.draft.as_deref()) && ui.add(egui::Button::new(RichText::new("Remove from folder").color(super::source_view::tone_error())).frame(false)).nav().clicked(){a.remove=Some(i);grab=true;}
                    });
                    if a.details == Some(i) {
                        for path in &item.files {
                            ui.label(path.display().to_string());
                        }
                    }
                }
                if let Some(index)=a.remove {
                    use super::queue_view::{Choice,confirm_modal};
                    let item=&a.rows[index];
                    let title=format!("Remove {}?",item.name);
                    let body="Move the add-on files to a Removed subfolder. Games will stop using them on next launch. The project and mods will be kept.";
                    match confirm_modal(ui,egui::Id::unique("remove-addon"),ui.available_width().clamp(220.,400.)-40.,grab,&title,body,["Cancel","Remove from folder"]) {
                      Choice::Open=>{},Choice::Keep=>a.remove=None,
                      Choice::Stop=>{
                       a.remove=None;
                       if let Some(dir)=a.draft.clone(){
                           match move_aside(&dir,item){Ok(saved)=>{a.select(Some(dir));a.moved=Some(saved);},Err(e)=>a.error=e.to_string()}
                       }
                      }
                    }
                }
            });
        });
    }
}
