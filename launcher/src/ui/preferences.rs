#[cfg(target_os = "linux")]
pub(super) mod appimage;
use super::{bold, components_view::Tab, tone_ink, tone_line, tone_mut, Launcher, LibraryView};
use crate::ui::{Navigate, Register};
use egui::{vec2, RichText, Ui};

fn tile(ui: &mut Ui, phone: bool, label: &str, description: &str) -> bool {
    let (rect, response) = ui.allocate_exact_size(
        vec2(ui.available_width(), if phone { 52. } else { 63. }),
        egui::Sense::click(),
    );
    if label == "Upscalers and add-ons" {
        ui.ctx()
            .data_mut(|d| d.insert_temp(egui::Id::new("addon-tile"), response.id));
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
        let data = serde_json::json!({"extra_libraries":self.addons.folder,"view":self.view.label(),"downloads":self.components.limit()});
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
        let phone = body.width() <= 730.;
        let body = body.shrink2(vec2(if phone { 7. } else { 15. }, 0.));
        ui.scope_builder(egui::UiBuilder::new().max_rect(body), |ui| {
            // The handle must never cover the last word of a release note.
            let scroll = &mut ui.spacing_mut().scroll;
            scroll.floating = true;
            scroll.floating_width = 5.;
            scroll.bar_width = 9.;
            scroll.floating_allocated_width = 11.;
            scroll.dormant_handle_opacity = 0.4;
            scroll.active_handle_opacity = 0.5;
            scroll.interact_handle_opacity = 0.65;
            egui::ScrollArea::vertical()
                .id_salt("preferences")
                .auto_shrink([false, false])
                .show(ui, |ui| {
                    ui.spacing_mut().item_spacing.y = 8.;
                    ui.add_space(15.);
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
                    ui.label(RichText::new("App settings").font(bold(21.)));
                    ui.add_space(5.);
                    let detail = if self.upgrade.offer.is_some()
                        && self.upgrade.state != crate::upgrade::Phase::Skipped
                    {
                        "1 update to review"
                    } else {
                        "Check versions and manage updates"
                    };
                    if tile(ui, phone, "Updates", detail) {
                        self.upgrade.open = true;
                        self.upgrade.prompt = false;
                    }
                    if tile(ui, phone, "Upscalers and add-ons", "Extra libraries folder") {
                        self.addons.open();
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
                            self.queue_view.open_tab(tab);
                            self.queue_open = true;
                        }
                    }
                    ui.add_space(15.);
                    let before = (self.view, self.components.limit());
                    let mut limit = self.components.limit();
                    field(
                        ui,
                        phone,
                        240.,
                        "Simultaneous downloads",
                        "Also applies to the current queue.",
                        &limit.to_string(),
                        |ui| {
                            for n in 1..=crate::downloads::MAX_SIMULTANEOUS {
                                ui.selectable_value(&mut limit, n, n.to_string()).option(ui);
                            }
                        },
                    );
                    if limit != self.components.limit() {
                        self.components.set_limit(limit);
                    }
                    ui.label(RichText::new("Library").font(bold(16.)));
                    ui.add_space(14.);
                    field(
                        ui,
                        phone,
                        240.,
                        "Default view",
                        "",
                        self.view.label(),
                        |ui| {
                            for v in LibraryView::ALL {
                                ui.selectable_value(&mut self.view, v, v.label()).option(ui);
                            }
                        },
                    );
                    if before != (self.view, limit) {
                        if let Some(dir) = super::settings_view::data_dir() {
                            if let Err(e) = self.save_preferences(&dir.join("preferences.json")) {
                                eprintln!("Could not save launcher preferences: {e}");
                            }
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
