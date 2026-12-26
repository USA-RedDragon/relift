#[cfg(target_os = "linux")]
pub(super) mod appimage;
use super::{bold, components_view::Tab, tone_ink, tone_line, tone_mut, Launcher, LibraryView};
use crate::ui::{Navigate, Register};
use egui::{vec2, RichText, Ui};

#[derive(Clone, Debug, serde::Serialize, serde::Deserialize)]
#[serde(default)]
pub(super) struct BuildDefaults {
    pub ram: u64,
    pub cpu: u32,
    pub dev: bool,
    pub targets: Vec<String>,
}

impl Default for BuildDefaults {
    fn default() -> Self {
        Self {
            ram: 24,
            cpu: 0,
            dev: false,
            targets: vec!["host".into()],
        }
    }
}

pub(super) struct Draft {
    build: BuildDefaults,
    view: LibraryView,
    limit: usize,
    targets: Option<TargetInventory>,
    error: String,
}

/// Only the available choices belong to the CLI. Selections live in the draft.
struct TargetInventory {
    cli: Option<std::path::PathBuf>,
    generation: u64,
    choices: Vec<(String, String)>,
}

impl Draft {
    fn controls(
        &mut self,
        ui: &mut Ui,
        phone: bool,
        cli: Option<&std::path::Path>,
        generation: u64,
    ) {
        let build = &mut self.build;
        ui.label(RichText::new("New build defaults").font(bold(16.)));
        ui.label(RichText::new("Existing projects keep their saved settings. You can change these defaults for a single build in Builder.").size(13.).color(tone_mut()));
        ui.add_space(20.);
        ui.horizontal(|ui| {
            ui.label("RAM budget");
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                ui.label(RichText::new(format!("{} GiB", build.ram)).font(bold(15.)));
            });
        });
        ui.separator();
        let slider = ui
            .scope(|ui| {
                ui.spacing_mut().slider_width = ui.available_width();
                ui.spacing_mut().interact_size.y = 36.;
                ui.set_opacity(0.);
                ui.add(
                    egui::Slider::new(&mut build.ram, 2..=48)
                        .handle_shape(egui::style::HandleShape::Circle)
                        .show_value(false),
                )
            })
            .inner;
        slider.register(super::Role::Slider);
        let track = slider.rect.x_range().shrink(slider.rect.height() / 2.5);
        let y = slider.rect.center().y;
        let x = egui::remap(build.ram as f32, 2.0..=48.0, track);
        let accent = super::tone_accent();
        let painter = ui.painter();
        painter.hline(track, y, egui::Stroke::new(8., tone_line()));
        painter.hline(track.min..=x, y, egui::Stroke::new(8., accent));
        painter.circle_filled(egui::pos2(x, y), 7.5, accent);
        ui.add_space(14.);
        let cpu = |n: u32| {
            if n == 0 {
                "Use available CPUs".to_string()
            } else {
                n.to_string()
            }
        };
        field(
            ui,
            phone,
            240.,
            "CPU limit",
            "Maximum parallel jobs",
            &cpu(build.cpu),
            |ui| {
                for n in [0, 1, 2, 4, 8, 16, 32] {
                    ui.selectable_value(&mut build.cpu, n, cpu(n)).option(ui);
                }
            },
        );
        field(
            ui,
            phone,
            240.,
            "Build type",
            "",
            if build.dev { "Development" } else { "Release" },
            |ui| {
                for (dev, label) in [(false, "Release"), (true, "Development")] {
                    ui.selectable_value(&mut build.dev, dev, label).option(ui);
                }
            },
        );
        let toggle = ui
            .horizontal(|ui| {
                let (r, _) = ui.allocate_exact_size(vec2(9., 14.), egui::Sense::hover());
                let c = r.center();
                let arrow = if self.targets.is_some() {
                    [vec2(-5., -3.), vec2(5., -3.), vec2(0., 4.)]
                } else {
                    [vec2(-4., -5.), vec2(4., 0.), vec2(-4., 5.)]
                };
                ui.painter().add(egui::Shape::convex_polygon(
                    arrow.map(|v| c + v).to_vec(),
                    accent,
                    egui::Stroke::NONE,
                ));
                ui.link(RichText::new("Default targets").color(accent))
                    .nav()
                    .clicked()
            })
            .inner;
        if toggle && self.targets.is_some() {
            self.targets = None;
        } else if toggle
            || self
                .targets
                .as_ref()
                .is_some_and(|t| t.cli.as_deref() != cli || t.generation != generation)
        {
            self.targets = Some(TargetInventory {
                cli: cli.map(Into::into),
                generation,
                choices: super::settings_view::default_targets(cli),
            });
        }
        if let Some(targets) = &self.targets {
            let columns = if phone {
                2
            } else {
                (ui.available_width() / 180.).floor() as usize
            };
            for row in targets.choices.chunks(columns.max(1)) {
                ui.columns(columns.max(1), |cols| {
                    for ((id, label), ui) in row.iter().zip(cols) {
                        let mut checked = build.targets.contains(id);
                        ui.spacing_mut().icon_width = 19.;
                        ui.spacing_mut().interact_size.y = 40.;
                        let response = ui.checkbox(&mut checked, RichText::new(label).size(13.));
                        response.register(super::Role::Toggle);
                        if response.changed() {
                            if checked {
                                build.targets.push(id.clone());
                            } else {
                                build.targets.retain(|t| t != id);
                            }
                        }
                    }
                });
            }
        }
    }
}

fn tile(ui: &mut Ui, phone: bool, label: &str, description: &str) -> bool {
    let (rect, response) = ui.allocate_exact_size(
        vec2(ui.available_width(), if phone { 52. } else { 63. }),
        egui::Sense::click(),
    );
    if label == "Upscalers and add-ons" {
        ui.ctx()
            .data_mut(|d| d.insert_temp(egui::Id::unique("addon-tile"), response.id));
    }
    if label == "Licenses" {
        ui.ctx()
            .data_mut(|d| d.insert_temp(super::licenses::tile_id(), response.id));
        crate::platform::test_run_target(label, rect);
    }
    let p = ui.painter();
    p.rect_stroke(
        rect,
        8,
        egui::Stroke::new(
            1.,
            if response.hovered() || response.has_focus() {
                super::tone_accent()
            } else {
                tone_line()
            },
        ),
        egui::StrokeKind::Inside,
    );
    let at = rect.left_center() + vec2(if phone { 9. } else { 14. }, 0.);
    p.text(
        at - vec2(0., 11.),
        egui::Align2::LEFT_CENTER,
        label,
        egui::FontId::proportional(if phone { 14. } else { 15. }),
        tone_ink(),
    );
    p.text(
        at + vec2(0., 11.),
        egui::Align2::LEFT_CENTER,
        description,
        egui::FontId::proportional(13.),
        tone_mut(),
    );
    p.text(
        rect.right_center() - vec2(11., 0.),
        egui::Align2::CENTER_CENTER,
        "›",
        bold(14.),
        tone_ink(),
    );
    response
        .on_hover_cursor(egui::CursorIcon::PointingHand)
        .nav()
        .clicked()
}

pub(super) fn field(
    ui: &mut Ui,
    phone: bool,
    desktop_width: f32,
    label: &str,
    help: &str,
    value: &str,
    options: impl FnOnce(&mut Ui),
) {
    let width = ui.available_width();
    let name = |ui: &mut Ui| {
        ui.label(label);
        if !help.is_empty() {
            ui.label(RichText::new(help).size(13.).color(tone_mut()));
        }
    };
    let select = |ui: &mut Ui| {
        ui.spacing_mut().interact_size.y = 44.;
        egui::ComboBox::from_id_salt(label)
            .width(if phone { width } else { desktop_width })
            .selected_text(value)
            .show_ui(ui, options)
            .response
            .nav();
    };
    if phone {
        name(ui);
        select(ui);
    } else {
        ui.horizontal(|ui| {
            ui.vertical(name);
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), select);
        });
    }
    ui.add_space(4.);
    ui.separator();
    ui.add_space(6.);
}

impl Launcher {
    pub fn restore_preferences(&mut self) {
        if let Some(dir) = super::settings_view::data_dir() {
            self.load_preferences(&dir.join("preferences.json"));
        }
    }

    fn load_preferences(&mut self, path: &std::path::Path) {
        let Some(settings) = std::fs::read(path)
            .ok()
            .and_then(|b| serde_json::from_slice::<serde_json::Value>(&b).ok())
        else {
            return;
        };
        self.defaults = serde_json::from_value(settings["build"].clone()).unwrap_or_default();
        self.defaults.ram = self.defaults.ram.clamp(2, 48);
        self.defaults.cpu = self.defaults.cpu.min(32);
        self.addons.folder = settings["extra_libraries"].as_str().map(Into::into);
        if let Some(view) = LibraryView::ALL
            .into_iter()
            .find(|v| settings["view"] == v.label())
        {
            self.view = view;
        }
        if let Some(n) = settings["downloads"]
            .as_u64()
            .and_then(|n| usize::try_from(n).ok())
        {
            self.components.set_limit(n);
        }
    }

    pub(super) fn save_preferences(&self, path: &std::path::Path) -> std::io::Result<()> {
        let data = serde_json::json!({"build": self.defaults,"extra_libraries":self.addons.folder,"view":self.view.label(),"downloads":self.components.limit()});
        if let Some(parent) = path.parent() {
            std::fs::create_dir_all(parent)?;
        }
        relift_cache::write_if_changed(path, data.to_string().as_bytes())?;
        Ok(())
    }

    #[cfg(target_os = "linux")]
    pub(super) fn confirming_uninstall(&self) -> bool {
        self.appimage.as_ref().is_some_and(|app| app.confirming)
    }
    #[cfg(not(target_os = "linux"))]
    pub(super) fn confirming_uninstall(&self) -> bool {
        false
    }

    pub(super) fn preferences(&mut self, ui: &mut Ui, body: egui::Rect) {
        let width = body.width();
        let phone = width <= 730.;
        let releases = self.upgrade.open;
        let pad = if releases && width <= 600. {
            14.
        } else if releases {
            (width * 0.05).clamp(24., 64.)
        } else if phone {
            7.
        } else {
            15.
        };
        let body = body.shrink2(vec2(pad, 0.));
        ui.scope_builder(egui::UiBuilder::new().max_rect(body), |ui| {
            // The handle must never cover the last word of a release note.
            let scroll = &mut ui.spacing_mut().scroll;
            scroll.floating = true;
            scroll.floating_width = 5.;
            scroll.bar_width = 9.;
            scroll.floating_allocated_width = 0.;
            scroll.dormant_handle_opacity = 0.4;
            scroll.active_handle_opacity = 0.5;
            scroll.interact_handle_opacity = 0.65;
            egui::ScrollArea::vertical()
                .id_salt("preferences")
                .auto_shrink([false, false])
                .show(ui, |ui| {
                    let width = ui.available_width() - if releases { 0. } else { 11. };
                    ui.set_width(width);
                    ui.spacing_mut().item_spacing.y = 8.;
                    ui.add_space(if releases { 14. } else { 15. });
                    if self.updates.runtime.is_some() || self.updates.graphics.is_some() {
                        self.runtime_settings(ui);
                        return;
                    }
                    if self.upgrade.open {
                        self.release_settings(ui, phone);
                        return;
                    }
                    if self.addons.open {
                        self.addon_settings(ui);
                        return;
                    }
                    super::navigation::rows(ui.ctx());
                    ui.label(RichText::new("App settings").font(bold(21.)));
                    ui.add_space(5.);
                    let detail = if self.upgrade.offer.is_some()
                        && self.upgrade.state != crate::upgrade::Phase::Skipped
                    {
                        "1 update to review"
                    } else {
                        "Check versions and manage updates"
                    };
                    if crate::upgrade::SUPPORTED && tile(ui, phone, "Updates", detail) {
                        self.upgrade.open = true;
                        self.upgrade.prompt = false;
                        super::upgrade_view::focus_automatic_update(ui.ctx());
                        ui.ctx().request_repaint();
                    }
                    if tile(ui, phone, "Upscalers and add-ons", "Extra libraries folder") {
                        self.addons.open();
                    }
                    if tile(
                        ui,
                        phone,
                        "Licenses",
                        "Licenses for relift, fonts and downloads",
                    ) {
                        self.licenses.enter(ui.ctx());
                    }
                    ui.add_space(10.);
                    ui.label(RichText::new("Downloads").font(bold(16.)));
                    let count = self.components.installed().0.len();
                    for (tab, name, detail) in [
                        (
                            Tab::Get,
                            "Offline components",
                            "Get relift, tools and runtimes for more platforms".to_string(),
                        ),
                        (
                            Tab::Installed,
                            "Installed components",
                            format!("{count} installed on this device"),
                        ),
                    ] {
                        if tile(ui, phone, name, &detail) {
                            if tab == Tab::Get {
                                self.components.refresh();
                            }
                            self.queue_view.open_tab(tab);
                            self.queue_open = true;
                        }
                    }
                    ui.add_space(15.);
                    let draft = self.draft.get_or_insert_with(|| Draft {
                        build: self.defaults.clone(),
                        view: self.view,
                        limit: self.components.limit(),
                        targets: None,
                        error: String::new(),
                    });
                    field(
                        ui,
                        phone,
                        240.,
                        "Simultaneous downloads",
                        "Also applies to the current queue.",
                        &draft.limit.to_string(),
                        |ui| {
                            for n in 1..=crate::downloads::MAX_SIMULTANEOUS {
                                ui.selectable_value(&mut draft.limit, n, n.to_string())
                                    .option(ui);
                            }
                        },
                    );

                    ui.label(RichText::new("Library").font(bold(16.)));
                    ui.add_space(14.);
                    field(
                        ui,
                        phone,
                        240.,
                        "Default view",
                        "",
                        draft.view.label(),
                        |ui| {
                            for v in LibraryView::ALL {
                                ui.selectable_value(&mut draft.view, v, v.label())
                                    .option(ui);
                            }
                        },
                    );
                    let cli = self.relift.as_deref();
                    draft.controls(ui, phone, cli, self.components.cli_generation(cli));
                    if !draft.error.is_empty() {
                        ui.colored_label(ui.visuals().error_fg_color, &draft.error);
                    }
                    let save = ui
                        .horizontal(|ui| {
                            ui.spacing_mut().interact_size.y = 44.;
                            if ui.button("Cancel").nav().clicked() {
                                self.preferences_open = false;
                            }
                            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                                ui.add_enabled_ui(!draft.build.targets.is_empty(), |ui| {
                                    super::addons_view::primary(ui, "Save settings")
                                })
                                .inner
                            })
                            .inner
                        })
                        .inner;
                    if save {
                        let old = (self.view, self.components.limit(), self.defaults.clone());
                        self.view = draft.view;
                        self.components.set_limit(draft.limit);
                        self.defaults.clone_from(&draft.build);
                        let result = super::settings_view::data_dir()
                            .ok_or_else(|| std::io::Error::other("No settings folder"))
                            .and_then(|dir| self.save_preferences(&dir.join("preferences.json")));
                        if let Err(e) = result {
                            self.view = old.0;
                            self.components.set_limit(old.1);
                            self.defaults = old.2;
                            if let Some(draft) = &mut self.draft {
                                draft.error = format!("Could not save settings: {e}");
                            }
                        } else {
                            self.preferences_open = false;
                        }
                    }
                    #[cfg(target_os = "linux")]
                    if let Some(app) = &mut self.appimage {
                        app.show(ui);
                    }
                });
        });
    }
}
#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn build_defaults_keep_targets_side_by_side_and_draw_the_budget_thumb() {
        for width in [390., 1280.] {
            let ctx = egui::Context::default();
            super::super::install_fonts(&ctx);
            let mut draft = Draft {
                build: Default::default(),
                view: LibraryView::Grid,
                limit: 3,
                error: String::new(),
                targets: Some(TargetInventory {
                    cli: None,
                    generation: 0,
                    choices: vec![
                        ("host".into(), "This device".into()),
                        ("android-arm64".into(), "Android · ARM64".into()),
                    ],
                }),
            };
            let output = crate::test_frame(
                &ctx,
                egui::RawInput {
                    screen_rect: Some(egui::Rect::from_min_size(
                        egui::Pos2::ZERO,
                        vec2(width, 844.),
                    )),
                    ..Default::default()
                },
                |ui| draft.controls(ui, width < 730., None, 0),
            );
            let pos = |label: &str| {
                output
                    .shapes
                    .iter()
                    .find_map(|s| match &s.shape {
                        egui::Shape::Text(t) if t.galley.text() == label => Some(t.pos),
                        _ => None,
                    })
                    .unwrap()
            };
            assert_eq!(pos("This device").y, pos("Android · ARM64").y);
            assert!(pos("Default targets").y < pos("This device").y);
            assert!(output.shapes.iter().any(|s|matches!(&s.shape,egui::Shape::Circle(c) if c.radius==7.5 && c.fill==super::super::tone_accent())));
        }
    }

    #[cfg(unix)]
    #[test]
    fn expanded_targets_follow_the_selected_cli_without_resetting_the_draft() {
        use std::os::unix::fs::PermissionsExt;
        let dir = tempfile::tempdir().unwrap();
        let cli = dir.path().join("relift");
        crate::fixture_file(
            &cli,
            r#"#!/bin/sh
[ "$*" = 'settings --json' ] || exit 1
echo call >> "$0.calls"
echo '{"x-relift-targets":[{"id":"android-arm64","os":"Android","arch":"ARM64"}]}'
"#,
        )
        .unwrap();
        std::fs::set_permissions(&cli, std::fs::Permissions::from_mode(0o700)).unwrap();
        let mut draft = Draft {
            build: BuildDefaults {
                targets: vec!["android-arm64".into()],
                ..Default::default()
            },
            view: LibraryView::Grid,
            limit: 3,
            targets: Some(TargetInventory {
                cli: None,
                generation: 0,
                choices: super::super::settings_view::default_targets(None),
            }),
            error: String::new(),
        };
        let ctx = egui::Context::default();
        super::super::install_fonts(&ctx);
        // Selection changes once, then a managed reinstall reuses its path.
        for generation in [0, 0, 1, 1] {
            let frame = crate::test_frame(&ctx, Default::default(), |ui| {
                draft.controls(ui, false, Some(&cli), generation)
            });
            assert!(frame.shapes.iter().any(|s| matches!(&s.shape,
                egui::Shape::Text(t) if t.galley.text() == "Android · ARM64")));
        }
        assert_eq!(draft.build.targets, ["android-arm64"]);
        assert_eq!(
            std::fs::read_to_string(cli.with_extension("calls")).unwrap(),
            "call\ncall\n"
        );
    }

    #[test]
    fn new_build_defaults_survive_changes_to_other_preferences() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("preferences.json");
        let defaults =
            serde_json::json!({"ram":8,"cpu":2,"dev":true,"targets":["host","android-arm64"]});
        crate::fixture_file(&path, serde_json::json!({"build":defaults}).to_string()).unwrap();
        let mut launcher = Launcher::default();
        launcher.load_preferences(&path);
        launcher.components.set_limit(4);
        launcher.save_preferences(&path).unwrap();
        let saved: serde_json::Value =
            serde_json::from_slice(&std::fs::read(path).unwrap()).unwrap();
        assert_eq!(saved["build"], defaults);
    }

    #[test]
    #[ignore = "set RELIFT_BINARY and RELIFT_GBC for real settings"]
    fn new_build_defaults_only_seed_a_new_project() {
        use super::super::{resources_view::Resources, settings_view::open_step};
        use std::path::PathBuf;
        let dir = tempfile::tempdir().unwrap();
        let path = PathBuf::from(std::env::var_os("RELIFT_GBC").unwrap());
        let cli = PathBuf::from(std::env::var_os("RELIFT_BINARY").unwrap());
        let info = crate::inspect_source(&path).unwrap();
        let defaults = BuildDefaults {
            ram: 4,
            cpu: 1,
            dev: true,
            targets: vec!["android-arm64".into()],
        };
        let open = || {
            open_step(
                Some(&cli),
                Some(dir.path()),
                &path,
                &info,
                info.detected,
                Some(&defaults),
            )
            .unwrap()
        };
        let first = open();
        assert!(first.development());
        assert_eq!(first.target_ids().collect::<Vec<_>>(), ["android-arm64"]);
        let resources = Resources::open(&cli, &path, &first).unwrap();
        assert_eq!(resources.budget_gib(), 4);
        assert_eq!(resources.jobs(), 1);
        let second = open();
        assert!(!second.development());
        assert_eq!(second.target_ids().collect::<Vec<_>>(), ["host"]);
    }

    #[test]
    fn settings_survive_a_restart_with_the_same_data_directory() {
        let tmp = tempfile::tempdir().unwrap();
        let path = tmp.path().join("preferences.json");
        let mut first = Launcher {
            view: LibraryView::Details,
            ..Default::default()
        };
        first.components.set_limit(5);
        first.save_preferences(&path).unwrap();
        let mut next = Launcher::default();
        next.load_preferences(&path);
        assert_eq!(next.view, LibraryView::Details);
        assert_eq!(next.components.limit(), 5);
    }
}
