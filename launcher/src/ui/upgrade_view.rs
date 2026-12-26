//! Release consent lives in Settings and shares Activity's download workers.
use super::{addons_view::primary, bold, tone_mut, Launcher, Navigate, Register, Role};
use crate::{
    upgrade::{Phase, Updates, CURRENT},
    DownloadState, Manager,
};
use egui::{RichText, Ui};

#[cfg(target_os = "linux")]
pub(crate) fn update_receipt(
    target: &std::path::Path,
    hash: &str,
    install: impl FnOnce() -> std::io::Result<()>,
) -> std::io::Result<()> {
    let root = super::settings_view::data_dir()
        .ok_or_else(|| std::io::Error::other("Missing launcher data folder."))?;
    super::preferences::appimage::update_receipt(
        &root.join("launcher-install.json"),
        target,
        &crate::downloads::sha256_of(target)?,
        hash,
        install,
    )
}

impl Launcher {
    pub fn start_checks(&mut self, index: Option<&str>) {
        if crate::upgrade::SUPPORTED {
            let root = super::settings_view::data_dir().unwrap_or_default();
            self.upgrade = Updates::new(root, index);
            if let Err(e) = self.upgrade.resume(CURRENT) {
                self.upgrade.error = e.to_string();
            }
            self.check_updates = true;
        }
    }
    /// The successful launch handshake must follow a real window presentation.
    pub fn presented(&mut self) -> bool {
        let applying = self.upgrade.install && !self.upgrade.busy;
        if self.upgrade.presented() {
            return true;
        }
        if applying && self.upgrade.state == Phase::Failed {
            self.preferences_open = true;
            self.update_from_start = true;
        }
        false
    }
    pub(super) fn check_releases(&mut self, ctx: &egui::Context, busy: bool) {
        let u = &mut self.upgrade;
        if self.check_updates && u.due() {
            u.check();
        }
        u.poll(&self.components);
        u.busy = busy || self.components.queue().unfinished() != 0;
        if u.prompt
            && self.source.is_none()
            && !self.preferences_open
            && !self.queue_open
            && !u.busy
        {
            u.prompt = false;
            u.open = true;
            self.preferences_open = true;
            self.update_from_start = true;
        }
        if u.checking() {
            ctx.request_repaint_after(std::time::Duration::from_millis(100));
        }
    }
    pub(super) fn release_settings(&mut self, ui: &mut Ui, phone: bool) {
        super::navigation::rows(ui.ctx());
        let u = &mut self.upgrade;
        let width = ui.available_width();
        ui.spacing_mut().item_spacing = egui::vec2(8., 0.);
        ui.spacing_mut().interact_size.y = 44.;
        ui.horizontal(|ui| {
            ui.set_width(width);
            ui.label(RichText::new("Updates").font(bold(if phone { 19. } else { 28. })));
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if phone {
                    ui.spacing_mut().button_padding.x = 8.;
                }
                let button = super::outlined_button(
                    "Check now",
                    super::control(if phone { 13. } else { 15. }),
                );
                if ui.add_enabled(u.can_check(), button).nav().clicked() {
                    u.check();
                }
            });
        });
        ui.add_space(6.);
        updates_copy(
            ui,
            &u.status,
            15.,
            22.,
            if u.check_failed {
                super::source_view::tone_error()
            } else {
                tone_mut()
            },
        );
        ui.add_space(10.);
        if automatic_checkbox(ui, u.auto()).clicked() {
            let _ = u.automatic(!u.auto());
        }
        if let Some(error) = &u.preference_error {
            ui.colored_label(super::source_view::tone_error(), error);
        }
        ui.add_space(4.);
        updates_copy(
            ui,
            "Checks only. You choose what to download and when to install it.",
            13.,
            19.,
            tone_mut(),
        );
        ui.add_space(18.);
        let (line, _) =
            ui.allocate_exact_size(egui::vec2(ui.available_width(), 1.), egui::Sense::hover());
        ui.painter().hline(
            line.x_range(),
            line.center().y,
            egui::Stroke::new(1., super::tone_line()),
        );
        ui.add_space(18.);
        updates_copy(ui, "Check now checks GitHub once for launcher updates. It doesn’t change your automatic check setting.", 13., 19., tone_mut());
        ui.spacing_mut().item_spacing.y = 8.;
        #[cfg(target_os = "linux")]
        if let Some(app) = &mut self.appimage {
            ui.add_space(16.);
            app.portable(ui);
        }
        if let Err(e) = release(ui, u, &mut self.components, phone) {
            u.error = e.to_string();
        }
        if let Err(e) = component_rows(ui, u, &mut self.components, phone) {
            u.error = e.to_string();
        }
        if !u.error.is_empty() && (u.offer.is_none() || u.state != Phase::Failed) {
            ui.colored_label(super::source_view::tone_error(), &u.error);
        }
        if !self.upgrade.open && self.update_from_start {
            self.update_from_start = false;
            self.preferences_open = false;
        }
    }
}
fn updates_copy(ui: &mut Ui, text: &str, size: f32, line: f32, color: egui::Color32) {
    let mut job = egui::text::LayoutJob::simple(
        text.to_owned(),
        egui::FontId::proportional(size),
        color,
        ui.available_width(),
    );
    job.sections[0].format.line_height = Some(line);
    ui.label(job);
}

pub(super) fn automatic_update_control() -> egui::Id {
    egui::Id::unique("automatic-launcher-updates")
}

pub(super) fn focus_automatic_update(ctx: &egui::Context) {
    ctx.data_mut(|data| data.insert_temp(automatic_update_control(), true));
}

fn automatic_checkbox(ui: &mut Ui, on: bool) -> egui::Response {
    use super::{control, tone_accent, tone_ink, tone_paper, tone_soft, DARK};
    use egui::{pos2, vec2, Align2, Color32, Rect, Sense, Stroke, StrokeKind};

    let label = "Check for launcher updates automatically";
    let id = automatic_update_control();
    let (_, rect) = ui.allocate_space(vec2(ui.available_width(), 44.));
    let response = ui.interact(rect, id, Sense::click());
    if ui.ctx().data_mut(|data| data.remove_temp::<bool>(id)) == Some(true) {
        response.request_focus();
    }
    response.register(Role::Toggle);
    response.widget_info(|| {
        egui::WidgetInfo::selected(egui::Role::CheckBox, ui.is_enabled(), on, label)
    });
    let p = ui.painter();
    if response.has_focus() && super::navigation::active(ui.ctx()) {
        p.rect_stroke(rect, 8, Stroke::new(6., tone_soft()), StrokeKind::Outside);
    }
    let square = Rect::from_center_size(rect.left_center() + vec2(10., 0.), vec2(20., 20.));
    let outline = Color32::from_gray(if DARK.get() { 133 } else { 118 });
    let surface = if DARK.get() {
        Color32::from_gray(59)
    } else {
        tone_paper()
    };
    p.rect(
        square,
        3,
        if on { tone_accent() } else { surface },
        Stroke::new(1., if on { tone_accent() } else { outline }),
        StrokeKind::Inside,
    );
    if on {
        p.add(egui::Shape::line(
            [vec2(4., 10.), vec2(8., 14.), vec2(16., 6.)]
                .into_iter()
                .map(|v| square.min + v)
                .collect(),
            Stroke::new(2., tone_paper()),
        ));
    }
    p.text(
        pos2(rect.left() + 30., rect.center().y),
        Align2::LEFT_CENTER,
        label,
        control(14.),
        tone_ink(),
    );
    response.on_hover_cursor(egui::CursorIcon::PointingHand)
}

fn heading(ui: &mut Ui, phone: bool, name: &str, current: &str, version: &str) {
    ui.add_space(8.);
    ui.separator();
    ui.add_space(5.);
    ui.scope(|ui| {
        ui.spacing_mut().interact_size.y = 24.;
        ui.horizontal(|ui| {
            ui.label(RichText::new(name).font(bold(17.)));
            let versions = |ui: &mut Ui| {
                let (from, to) = if phone {
                    (current, version)
                } else {
                    (version, current)
                };
                ui.label(RichText::new(from).font(bold(15.)));
                let (rect, _) = ui.allocate_exact_size(egui::vec2(12., 16.), egui::Sense::hover());
                let p = ui.painter();
                let c = rect.center();
                let stroke = egui::Stroke::new(1.5, super::tone_ink());
                for start in [egui::vec2(-5., 0.), egui::vec2(1., -4.), egui::vec2(1., 4.)] {
                    p.line_segment([c + start, c + egui::vec2(5., 0.)], stroke);
                }
                ui.label(RichText::new(to).font(bold(15.)));
            };
            if phone {
                versions(ui);
            } else {
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), versions);
            }
        });
    });
}

pub(super) fn has_actionable_component_offer(
    ctx: &egui::Context,
    updates: &Updates,
    manager: &Manager,
) -> bool {
    let offers = manager.upgrades();
    if offers.is_empty() {
        return false;
    }
    let active = manager.views();
    offers.iter().any(|(_, component)| {
        let id = component.id();
        let version = &component.version;
        if let Some(item) = active.iter().find(|item| {
            manager.component_of(item.id) == Some(component)
                && item.state != DownloadState::Cancelled
        }) {
            return matches!(item.state, DownloadState::Failed(_));
        }
        let deferred = egui::Id::unique(("deferred", &id, version));
        !updates.hidden(&id, version)
            && !ctx
                .data(|data| data.get_temp::<bool>(deferred))
                .unwrap_or_default()
    })
}

fn component_rows(
    ui: &mut Ui,
    u: &mut Updates,
    m: &mut Manager,
    phone: bool,
) -> std::io::Result<()> {
    for (old, component) in m.upgrades() {
        let id = component.id();
        let title = component.title();
        let name = title.split_once(" · ").map_or(title.as_str(), |p| p.0);
        let new = &component.version;
        let key = egui::Id::unique(("deferred", &id, new));
        let deferred = ui
            .ctx()
            .data(|d| d.get_temp::<bool>(key))
            .unwrap_or_default();
        heading(
            ui,
            phone,
            name,
            old.trim_start_matches('v'),
            new.trim_start_matches('v'),
        );
        let origin = if u.local() {
            "Local release"
        } else {
            "GitHub Releases"
        };
        ui.label(
            RichText::new(format!(
                "{} · {origin} · {}",
                crate::bytes(component.size),
                component.host_label.as_deref().unwrap_or(&component.host)
            ))
            .size(13.)
            .color(tone_mut()),
        );
        if let Some(v) = m.views().into_iter().find(|v| {
            m.component_of(v.id) == Some(&component) && v.state != DownloadState::Cancelled
        }) {
            super::components_view::bar(
                ui,
                ui.available_width(),
                12.,
                v.size.map(|n| v.got as f32 / n.max(1) as f32),
            );
            ui.label(format!(
                "{} · {}",
                super::components_view::file_detail(&v),
                super::components_view::file_status(&v)
            ));
            ui.horizontal_wrapped(|ui| {
                if matches!(v.state, DownloadState::Failed(_)) {
                    if primary(ui, "Download again") {
                        m.queue().retry(v.id);
                    }
                } else if v.state == DownloadState::Paused {
                    if ui.button("Resume").nav().clicked() {
                        m.queue().resume(v.id);
                    }
                } else if ui.button("Pause").nav().clicked() {
                    m.queue().pause(v.id);
                }
                if ui.button("Cancel download").nav().clicked() {
                    m.queue().cancel(v.id);
                }
            });
        } else if u.hidden(&id, new) {
            ui.label(format!(
                "Version {new} skipped. You’ll still see newer releases."
            ));
            if ui.button("Show this version").nav().clicked() {
                u.hide_component(&id, None)?;
            }
        } else {
            ui.label(
                RichText::new(if component.kind == crate::Kind::Runtime {
                    "Rebuild games to use this runtime. Pinned games keep their current version."
                } else {
                    "New builds can use this version without changing existing games."
                })
                .color(tone_mut()),
            );
            ui.label(
                RichText::new(if deferred {
                    "Remind me later"
                } else {
                    "Download, verify and install alongside the current version."
                })
                .size(14.)
                .color(tone_mut()),
            );
            ui.horizontal_wrapped(|ui| -> std::io::Result<()> {
                if primary(ui, "Update") {
                    m.queue_all(vec![component.clone()]);
                }
                if !deferred && ui.button("Not now").nav().clicked() {
                    ui.ctx().data_mut(|d| d.insert_temp(key, true));
                }
                if ui.button("Skip this version").nav().clicked() {
                    u.hide_component(&id, Some(new))?;
                }
                Ok(())
            })
            .inner?;
        }
    }
    Ok(())
}

#[cfg(all(test, not(target_arch = "wasm32")))]
mod consent_tests;

#[test]
fn failed_verification_explains_the_failure_above_retry() {
    let ctx = egui::Context::default();
    super::install_fonts(&ctx);
    let mut launcher = Launcher::default();
    launcher.upgrade.offer = Some(crate::releases::Offer {
        version: "2.0.0".into(),
        hash: "c".repeat(64),
        url: String::new(),
        note: String::new(),
        size: 75,
    });
    launcher.upgrade.state = Phase::Failed;
    launcher.upgrade.error = "Checksum mismatch".into();
    let out = crate::test_frame(&ctx, Default::default(), |ui| {
        launcher.release_settings(ui, true)
    });
    let items: Vec<_> = out
        .shapes
        .iter()
        .filter_map(|s| match &s.shape {
            egui::Shape::Text(t) => Some(t.galley.text()),
            _ => None,
        })
        .collect();
    assert_eq!(
        items.iter().filter(|s| **s == "Checksum mismatch").count(),
        1
    );
    let at = |word| items.iter().position(|s| *s == word).unwrap();
    assert!(at("Checksum mismatch") < at("Download again"));
}
fn release(ui: &mut Ui, u: &mut Updates, m: &mut Manager, phone: bool) -> std::io::Result<()> {
    let Some(offer) = u.offer.clone() else {
        return Ok(());
    };
    heading(ui, phone, "Launcher", CURRENT, &offer.version);
    let source = if u.local() {
        "Local release"
    } else {
        "GitHub Releases"
    };
    ui.label(
        RichText::new(format!(
            "{} · {source}{}",
            crate::bytes(offer.size),
            if u.state == Phase::Deferred {
                " · Remind me later"
            } else {
                ""
            }
        ))
        .size(13.)
        .color(tone_mut()),
    );
    if !offer.note.is_empty() {
        ui.label(RichText::new(offer.note).color(tone_mut()));
    }
    match u.state {
        Phase::Offer | Phase::Deferred | Phase::Failed => {
            if u.state == Phase::Failed {
                ui.colored_label(super::source_view::tone_error(), &u.error);
            } else {
                ui.label(
                    RichText::new("Download and verify now. Installation is a separate choice.")
                        .size(14.)
                        .color(tone_mut()),
                );
            }
            ui.horizontal_wrapped(|ui| -> std::io::Result<()> {
                if primary(
                    ui,
                    if u.state == Phase::Failed {
                        "Download again"
                    } else {
                        "Update"
                    },
                ) {
                    u.download(m)?;
                }
                if u.state != Phase::Deferred && ui.button("Not now").nav().clicked() {
                    u.defer();
                }
                if ui.button("Skip this version").nav().clicked() {
                    u.skip()?;
                }
                Ok(())
            })
            .inner?;
        }
        Phase::Skipped => {
            ui.label(format!(
                "Version {} skipped. You’ll still see newer releases.",
                offer.version
            ));
            if ui.button("Show this version").nav().clicked() {
                u.unskip()?;
            }
        }
        Phase::Transfer(id) => {
            if let Some(v) = m.views().into_iter().find(|v| v.id == id) {
                let paused = v.state == DownloadState::Paused;
                let progress = (v.got as f32 / offer.size as f32).clamp(0., 1.);
                super::components_view::bar(ui, ui.available_width(), 12., Some(progress));
                let eta = crate::eta_ms(&crate::Totals {
                    got: v.got,
                    size: v.size,
                    rate: v.rate,
                })
                .map(|ms| format!(" · About {} sec left", ms.div_ceil(1000)))
                .unwrap_or_default();
                if v.got >= offer.size {
                    ui.label("Checking the download against the release’s SHA-256 checksum…");
                } else {
                    ui.label(format!(
                        "{}{} of {}{}",
                        if paused {
                            "Paused · "
                        } else if v.state == DownloadState::Queued {
                            "Waiting · "
                        } else {
                            ""
                        },
                        crate::bytes(v.got),
                        crate::bytes(offer.size),
                        eta
                    ));
                }
                ui.horizontal_wrapped(|ui| {
                    if ui
                        .button(if paused { "Resume" } else { "Pause" })
                        .nav()
                        .clicked()
                    {
                        if paused {
                            m.queue().resume(id)
                        } else {
                            m.queue().pause(id)
                        }
                    }
                    if ui.button("Cancel download").nav().clicked() {
                        m.queue().cancel(id);
                    }
                });
            }
        }
        Phase::Ready => {
            ui.label(RichText::new(if u.busy{"Checksum verified. A game, build or download is active. Restart is available when it finishes."}else if cfg!(target_os="android"){"Checksum verified. Android will ask you to confirm installation."}else{"Checksum verified. Restart to use the new launcher. The previous version is kept until startup succeeds."}).color(if super::DARK.get(){egui::Color32::from_rgb(94,234,212)}else{egui::Color32::from_rgb(15,118,110)}).size(14.));
            ui.horizontal_wrapped(|ui| -> std::io::Result<()> {
                if ui
                    .add_enabled_ui(!u.busy, |ui| {
                        primary(
                            ui,
                            if cfg!(target_os = "android") {
                                "Install now"
                            } else {
                                "Restart now"
                            },
                        )
                    })
                    .inner
                {
                    u.install = true;
                }
                if ui.button("Install on next start").nav().clicked() {
                    u.schedule(true)?;
                }
                if ui.button("Discard").nav().clicked() {
                    u.discard()?;
                }
                Ok(())
            })
            .inner?;
        }
        Phase::Later => {
            ui.label("Verified · Will install on next start.");
            if ui.button("Cancel installation").nav().clicked() {
                u.schedule(false)?;
            }
        }
    }
    Ok(())
}
