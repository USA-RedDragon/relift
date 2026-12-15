//! Release consent lives in Settings and shares Activity's download workers.
use super::{addons_view::primary, bold, tone_mut, Launcher, Navigate};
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
        if let Some(root) = super::settings_view::data_dir() {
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
        if u.open && !self.components.installed().0.is_empty() {
            self.components.discover();
        }
        if u.checking() {
            ctx.request_repaint_after(std::time::Duration::from_millis(100));
        }
    }
    pub(super) fn release_settings(&mut self, ui: &mut Ui, phone: bool) {
        super::navigation::rows(ui.ctx());
        let pad = if phone {
            8.
        } else {
            (ui.available_width() * 0.04).min(50.)
        };
        ui.horizontal_top(|ui|{
   ui.spacing_mut().item_spacing.x=0.;ui.add_space(pad);
   ui.vertical(|ui|{
   ui.set_width(ui.available_width()-pad);ui.spacing_mut().item_spacing=egui::vec2(8.,8.);ui.spacing_mut().interact_size.y=44.;
   if phone {ui.spacing_mut().button_padding.x=9.;ui.style_mut().text_styles.insert(egui::TextStyle::Button,egui::FontId::proportional(13.));}
   let u=&mut self.upgrade;
   ui.horizontal(|ui|{
     ui.label(RichText::new("Updates").font(bold(if phone{19.}else{26.})));
     ui.with_layout(egui::Layout::right_to_left(egui::Align::Center),|ui|{
      if ui.add_enabled(u.can_check(),egui::Button::new("Check now")).nav().clicked(){u.check();self.components.refresh();}
     });
   });
   ui.label(RichText::new(format!("{} · Stable releases",u.status)).color(tone_mut()));
   let mut auto=u.auto;
   super::components_view::check_box(ui,&mut auto,"Check automatically",ui.available_width().min(240.));
   if auto!=u.auto{if let Err(e)=u.automatic(auto){u.error=e.to_string();}}
   ui.label(RichText::new("Checks only. You choose what to download and when to install it.").size(13.).color(tone_mut()));
   #[cfg(target_os="linux")]
   if let Some(app)=&mut self.appimage{app.portable(ui);}
   if let Err(e)=release(ui,u,&mut self.components,phone){u.error=e.to_string();}
   if let Err(e)=component_rows(ui,u,&mut self.components,phone){u.error=e.to_string();}
   if !u.error.is_empty() && (u.offer.is_none() || u.state!=Phase::Failed){ui.colored_label(super::source_view::tone_error(),&u.error);}
   ui.add_space(16.);ui.label(RichText::new("Direct downloads come from relift’s GitHub Releases. The launcher, CLI and runtimes update separately.").size(13.).color(tone_mut()));
   });});
        if !self.upgrade.open && self.update_from_start {
            self.update_from_start = false;
            self.preferences_open = false;
        }
    }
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
        let key = egui::Id::new(("deferred", &id, new));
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
    let out = ctx.run_ui(Default::default(), |ui| launcher.release_settings(ui, true));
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
