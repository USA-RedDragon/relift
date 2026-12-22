//! The Activity tabs that belong to the component manager: the Downloads section of the Queue,
//! Get components and Installed. Every figure shown is a measured byte count or a value from the
//! release's index; nothing is estimated before there is a rate to estimate from.
use super::source_view::build::remaining;
use super::source_view::tone_error;
use super::*;
use crate::components::{Component, Tool};
use crate::downloads::{bytes, eta_ms, DownloadId, State, View};
use crate::manager::Manager;
use egui::{pos2, vec2, Rect, Sense, Stroke};
use std::time::Duration;

/// The three Activity tabs.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub(super) enum Tab {
    #[default]
    Queue,
    Get,
    Installed,
}

/// A question waiting for the user's answer.
#[derive(Clone, Debug, PartialEq, Eq)]
pub(super) enum Confirm {
    Download(DownloadId),
    Remove { id: String, version: String },
}

fn tone_good() -> Color32 {
    if crate::ui::DARK.get() {
        Color32::from_rgb(94, 234, 212)
    } else {
        Color32::from_rgb(0x1a, 0x7f, 0x4b)
    }
}
fn tone_well() -> Color32 {
    if crate::ui::DARK.get() {
        Color32::from_rgb(14, 15, 18)
    } else {
        Color32::from_rgb(0xee, 0xf0, 0xf4)
    }
}

#[cfg(target_os = "linux")]
pub(super) fn outlined(label: &str) -> egui::Button<'_> {
    egui::Button::new(RichText::new(label).font(bold(13.)).color(tone_ink()))
        .fill(tone_paper())
        .stroke(Stroke::new(1., tone_line()))
}

fn primary(label: &str) -> egui::Button<'_> {
    egui::Button::new(RichText::new(label).font(bold(14.)).color(tone_paper())).fill(tone_accent())
}

/// "7 sec", "3 min": whole units, as the build screen says them.
pub(super) fn elapsed_text(d: Duration) -> String {
    let s = d.as_secs();
    if s < 120 {
        format!("{s} sec elapsed")
    } else {
        format!("{} min elapsed", s / 60)
    }
}

/// The right-hand word of a file's row.
pub(super) fn file_status(v: &View) -> String {
    match &v.state {
        State::Queued => "Queued".into(),
        State::Paused => "Paused".into(),
        State::Cancelling => "Stopping".into(),
        State::Done => "Ready".into(),
        State::Failed(_) => "Failed".into(),
        State::Cancelled => "Cancelled".into(),
        State::Active => match (v.size, v.rate) {
            (Some(size), Some(rate)) if rate > 0 => {
                remaining(size.saturating_sub(v.got).saturating_mul(1000) / rate)
            }
            _ => "Downloading".into(),
        },
    }
}

/// The small line under a file's bar.
pub(super) fn file_detail(v: &View) -> String {
    if let State::Failed(why) = &v.state {
        return why.clone();
    }
    let have = match v.size {
        Some(size) => format!("{} of {}", bytes(v.got), bytes(size)),
        None => format!("{} downloaded", bytes(v.got)),
    };
    match (&v.state, v.rate) {
        (State::Active, Some(rate)) => format!("{have} · {}/s", bytes(rate)),
        _ => have,
    }
}

/// The bold line over the whole queue.
pub(super) fn headline(views: &[View]) -> String {
    let active = views.iter().filter(|v| v.state == State::Active).count();
    let queued = views.iter().filter(|v| v.state == State::Queued).count();
    let paused = views.iter().filter(|v| v.state == State::Paused).count();
    if active + queued + paused == 0 {
        let failed = views
            .iter()
            .filter(|v| matches!(v.state, State::Failed(_)))
            .count();
        return match failed {
            0 if views.iter().any(|v| v.state == State::Cancelling) => "Stopping downloads".into(),
            0 if views.iter().any(|v| v.state == State::Cancelled) => "Downloads cancelled".into(),
            0 => "Downloads complete".into(),
            1 => "1 download failed".into(),
            n => format!("{n} downloads failed"),
        };
    }
    if active == 0 {
        return if paused > 0 {
            "Paused".into()
        } else {
            "Starting downloads".into()
        };
    }
    format!("{active} downloading · {} queued", queued + paused)
}

/// What the one transfer button does, or `None` when there is nothing to pause or resume.
pub(super) fn transfer_label(views: &[View]) -> Option<&'static str> {
    if views
        .iter()
        .any(|v| matches!(v.state, State::Active | State::Queued))
    {
        Some("Pause")
    } else if views.iter().any(|v| v.state == State::Paused) {
        Some("Resume")
    } else {
        None
    }
}

pub(super) fn bar(ui: &mut egui::Ui, width: f32, height: f32, fraction: Option<f32>) {
    let (rail, _) = ui.allocate_exact_size(vec2(width, height), Sense::hover());
    ui.painter().rect_filled(rail, height / 2., tone_soft());
    if let Some(f) = fraction {
        let mut fill = rail;
        fill.set_width(rail.width() * f.clamp(0., 1.));
        ui.painter().rect_filled(fill, height / 2., tone_accent());
    }
}

fn fraction(got: u64, size: Option<u64>) -> Option<f32> {
    size.filter(|s| *s > 0).map(|s| got as f32 / s as f32)
}

pub(super) fn percent(got: u64, size: u64) -> u64 {
    if size == 0 {
        0
    } else {
        (got.min(size) as u128 * 100 / size as u128) as u64
    }
}

/// Paints a link-style button and says whether it was clicked.
fn link(ui: &mut egui::Ui, label: &str, phone: bool) -> bool {
    let font = super::typography::Link::ComponentSelection { phone }.font();
    ui.add(
        egui::Button::new(RichText::new(label).font(font).color(tone_accent()))
            .fill(Color32::TRANSPARENT)
            .stroke(Stroke::NONE),
    )
    .nav()
    .clicked()
}

/// The Downloads section of the Queue tab.
pub(super) fn downloads(
    ui: &mut egui::Ui,
    phone: bool,
    mgr: &mut Manager,
    ask: &mut Option<Confirm>,
    goto: &mut Option<Tab>,
) -> bool {
    let mut views = mgr.views();
    let ready = !views.is_empty() && views.iter().all(|v| v.state == State::Done);
    // Running files first and finished ones last, so what is happening is what you see.
    views.sort_by_key(|v| match v.state {
        State::Active | State::Cancelling => 0,
        State::Queued => 1,
        State::Paused => 2,
        State::Failed(_) => 3,
        State::Cancelled => 4,
        State::Done => 5,
    });
    ui.horizontal(|ui| {
        ui.label(RichText::new("Downloads").font(bold(17.)));
        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
            if ui
                .add_sized(
                    [if phone { 55. } else { 71. }, 44.],
                    secondary_button("+ Add", phone),
                )
                .nav()
                .clicked()
            {
                *goto = Some(Tab::Get);
            }
        });
    });
    if views.is_empty() {
        ui.add_space(if phone { 12. } else { 10. });
        ui.label(RichText::new("No downloads queued.").color(tone_mut()));
        ui.add_space(14.);
        if ui
            .add_sized(
                [if phone { 152. } else { 182. }, 44.],
                egui::Button::new(
                    RichText::new("Get relift and runtimes")
                        .font(bold(if phone { 12. } else { 14. }))
                        .color(tone_paper()),
                )
                .fill(tone_accent()),
            )
            .nav()
            .clicked()
        {
            *goto = Some(Tab::Get);
        }
        ui.add_space(10.);
    } else {
        let t = mgr.totals();
        ui.spacing_mut().item_spacing.y = 4.;
        ui.horizontal(|ui| {
            ui.label(RichText::new(headline(&views)).font(bold(15.)));
            if let Some(size) = t.size {
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    ui.label(RichText::new(format!("{}%", percent(t.got, size))).font(bold(15.)));
                });
            }
        });
        bar(ui, ui.available_width(), 12., fraction(t.got, t.size));
        ui.add_space(2.);
        ui.horizontal(|ui| {
            let have = match t.size {
                Some(size) => format!("{} of {}", bytes(t.got), bytes(size)),
                None => format!("{} downloaded", bytes(t.got)),
            };
            ui.label(
                RichText::new(format!("{have} · {}", elapsed_text(mgr.elapsed())))
                    .size(13.)
                    .color(tone_mut()),
            );
            let status = if ready {
                Some("Ready".to_owned())
            } else {
                eta_ms(&t).map(remaining)
            };
            if let Some(text) = status {
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    ui.label(RichText::new(text).size(13.).color(tone_mut()));
                });
            }
        });
    }
    let selector = |ui: &mut egui::Ui, mgr: &mut Manager| {
        ui.label("Simultaneous downloads");
        let mut limit = mgr.limit();
        let pick = |ui: &mut egui::Ui, limit: &mut usize| {
            ui.spacing_mut().interact_size.y = 44.;
            egui::ComboBox::from_id_salt("simultaneous-downloads")
                .width(75.)
                .selected_text(limit.to_string())
                .show_ui(ui, |ui| {
                    for n in 1..=crate::downloads::MAX_SIMULTANEOUS {
                        ui.selectable_value(limit, n, n.to_string()).option(ui);
                    }
                })
                .response
                .nav();
        };
        if phone {
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                pick(ui, &mut limit)
            });
        } else {
            pick(ui, &mut limit);
        }
        if limit != mgr.limit() {
            mgr.set_limit(limit);
        }
    };
    let mut leave = false;
    let mut transfer = |ui: &mut egui::Ui, mgr: &mut Manager, width: f32| {
        if ready {
            let width = if width > 0. { width } else { 100. };
            leave = ui
                .add_sized([width, 44.], primary("Continue"))
                .nav()
                .clicked();
        } else if let Some(label) = transfer_label(&views) {
            let width = if width > 0. {
                width
            } else if label == "Pause" {
                68.
            } else {
                84.
            };
            if ui.add_sized([width, 44.], primary(label)).nav().clicked() {
                if label == "Pause" {
                    mgr.queue().pause_all();
                } else {
                    mgr.queue().resume_all();
                }
            }
        }
    };
    if phone {
        // The button takes its own row, as the mock's phone layout does.
        ui.horizontal(|ui| selector(ui, mgr));
        transfer(ui, mgr, ui.available_width());
    } else {
        ui.horizontal(|ui| {
            selector(ui, mgr);
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                transfer(ui, mgr, 0.);
            });
        });
    }
    for v in &views {
        ui.separator();
        file_row(ui, phone, v, mgr, ask);
    }
    ui.add_space(8.);
    leave
}

fn file_row(
    ui: &mut egui::Ui,
    phone: bool,
    v: &View,
    mgr: &mut Manager,
    ask: &mut Option<Confirm>,
) {
    ui.spacing_mut().item_spacing.y = 6.;
    egui::Sides::new().shrink_left().wrap().show(
        ui,
        |ui| {
            ui.label(RichText::new(&v.name).size(14.));
        },
        |ui| {
            let live = matches!(
                v.state,
                State::Queued | State::Active | State::Paused | State::Cancelling
            );
            if live && v.state != State::Cancelling {
                let (label, width) = if phone {
                    ("Cancel", 76.)
                } else {
                    ("Cancel download", 132.)
                };
                if ui
                    .add_sized([width, 36.], secondary_button(label, phone))
                    .nav()
                    .clicked()
                {
                    *ask = Some(Confirm::Download(v.id));
                }
            }
            if matches!(v.state, State::Failed(_) | State::Cancelled)
                && ui
                    .add_sized([88., 36.], secondary_button("Try again", phone))
                    .nav()
                    .clicked()
            {
                mgr.queue().retry(v.id);
            }
            let color = match v.state {
                State::Failed(_) => tone_error(),
                State::Done => tone_good(),
                _ => tone_mut(),
            };
            ui.label(RichText::new(file_status(v)).size(13.).color(color));
            if v.state == State::Done {
                // Drawn, not typed: the check glyph is not in every font.
                let (tick, _) = ui.allocate_exact_size(vec2(14., 14.), Sense::hover());
                let p = ui.painter();
                p.line_segment(
                    [
                        tick.left_top() + vec2(1., 7.5),
                        tick.left_top() + vec2(5., 11.5),
                    ],
                    Stroke::new(2., tone_good()),
                );
                p.line_segment(
                    [
                        tick.left_top() + vec2(5., 11.5),
                        tick.left_top() + vec2(13., 2.5),
                    ],
                    Stroke::new(2., tone_good()),
                );
            }
        },
    );
    match v.state {
        State::Done | State::Cancelled | State::Failed(_) => {}
        _ => bar(ui, ui.available_width(), 6., fraction(v.got, v.size)),
    }
    if v.state != State::Done {
        ui.label(RichText::new(file_detail(v)).size(12.).color(tone_mut()));
    }
}

pub(super) fn check_box(ui: &mut egui::Ui, on: &mut bool, label: &str, width: f32) {
    let (rect, response) = ui.allocate_exact_size(vec2(width, 42.), Sense::click());
    response.register(Role::Toggle);
    if response.clicked() {
        *on = !*on;
    }
    response.widget_info(|| {
        egui::WidgetInfo::selected(egui::WidgetType::Checkbox, ui.is_enabled(), *on, label)
    });
    paint_checkbox(ui, rect, &response, *on);
    ui.painter().text(
        pos2(rect.left() + 32., rect.center().y),
        egui::Align2::LEFT_CENTER,
        label,
        egui::FontId::proportional(13.),
        tone_ink(),
    );
}

fn paint_checkbox(ui: &egui::Ui, rect: Rect, response: &egui::Response, on: bool) {
    let b = Rect::from_center_size(pos2(rect.left() + 13., rect.center().y), vec2(19., 19.));
    let p = ui.painter();
    if on {
        p.rect_filled(b, 4, tone_accent());
        p.line_segment(
            [b.left_top() + vec2(4.5, 10.), b.left_top() + vec2(8., 13.5)],
            Stroke::new(2., tone_paper()),
        );
        p.line_segment(
            [
                b.left_top() + vec2(8., 13.5),
                b.left_top() + vec2(14.5, 5.5),
            ],
            Stroke::new(2., tone_paper()),
        );
    } else {
        p.rect_stroke(b, 4, Stroke::new(1.5, tone_mut()), egui::StrokeKind::Inside);
    }
    if response.has_focus() {
        p.rect_stroke(
            b.expand(3.),
            6,
            Stroke::new(2., tone_accent()),
            egui::StrokeKind::Outside,
        );
    }
}

/// A grid of check boxes: the picks in `chosen` change as the user ticks.
fn choices(
    ui: &mut egui::Ui,
    phone: bool,
    items: &[(String, String)],
    chosen: &mut std::collections::BTreeSet<String>,
) {
    let width = ui.available_width();
    let columns = if phone {
        2
    } else {
        ((width / 180.).floor() as usize).max(1)
    };
    let cell = width / columns as f32;
    ui.spacing_mut().item_spacing = vec2(0., 0.);
    for row in items.chunks(columns) {
        ui.horizontal(|ui| {
            for (id, label) in row {
                let mut on = chosen.contains(id);
                check_box(ui, &mut on, label, cell);
                if on {
                    chosen.insert(id.clone());
                } else {
                    chosen.remove(id);
                }
            }
        });
    }
    ui.spacing_mut().item_spacing = vec2(12., 8.);
}

fn section(ui: &mut egui::Ui, title: &str, phone: bool, all: &mut bool, clear: &mut bool) {
    ui.horizontal(|ui| {
        ui.label(RichText::new(title).font(bold(15.)));
        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
            ui.spacing_mut().item_spacing.x = 0.;
            ui.spacing_mut().button_padding.x = 5.;
            *clear = link(ui, "Clear", phone);
            *all = link(ui, "All", phone);
        });
    });
}

#[derive(Clone, Default)]
struct ScreenFxSelection {
    offer: Option<Component>,
    error: Option<String>,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum ScreenFxStatus {
    Available,
    Installed,
    Queued,
    Unavailable,
    Unlisted,
}

fn screenfx_row(
    ui: &mut egui::Ui,
    mgr: &Manager,
    selection: &mut ScreenFxSelection,
) -> ScreenFxStatus {
    let tool = Tool::ScreenFx;
    let offer = mgr.tool_offer(tool);
    let installed = mgr
        .installed()
        .versions(&tool.id(mgr.host()))
        .into_iter()
        .any(|p| tool.accepts_version(&p.version));
    let status = if installed {
        ScreenFxStatus::Installed
    } else if mgr.tool_state(tool).is_some_and(|(_, state)| {
        matches!(
            state,
            State::Queued | State::Active | State::Paused | State::Cancelling
        )
    }) {
        ScreenFxStatus::Queued
    } else if offer.is_some() {
        ScreenFxStatus::Available
    } else if mgr.catalog().is_ok_and(|catalog| {
        catalog
            .components
            .iter()
            .any(|item| item.native_tool() == Some(tool))
    }) {
        ScreenFxStatus::Unavailable
    } else {
        *selection = ScreenFxSelection::default();
        return ScreenFxStatus::Unlisted;
    };
    let available = status == ScreenFxStatus::Available;
    if !available
        || selection
            .offer
            .as_ref()
            .is_some_and(|selected| Some(selected) != offer)
    {
        *selection = ScreenFxSelection::default();
    }
    ui.label(RichText::new("Optional").font(bold(15.)));
    let stamp = match status {
        ScreenFxStatus::Available => "Not installed",
        ScreenFxStatus::Installed => "Installed",
        ScreenFxStatus::Queued => "Queued",
        ScreenFxStatus::Unavailable | ScreenFxStatus::Unlisted => "Unavailable",
    };
    let stamp =
        ui.painter()
            .layout_no_wrap(stamp.into(), egui::FontId::proportional(13.), tone_mut());
    let label = ui
        .painter()
        .layout_no_wrap(tool.label().into(), bold(15.), tone_ink());
    let help = ui.painter().layout(
        "Display effects for games built with Vulkan. Supports Linux, macOS, and Windows on x64 or ARM64, and Android and iOS on ARM64.".into(),
        egui::FontId::proportional(13.), tone_mut(),
        (ui.available_width() - stamp.size().x - 69.).max(1.),
    );
    let text_height = label.size().y + 3. + help.size().y;
    let (row, response) = ui.allocate_exact_size(
        vec2(ui.available_width(), (text_height + 22.).max(60.)),
        if available {
            Sense::click()
        } else {
            Sense::hover()
        },
    );
    let response = if available {
        response.on_hover_cursor(egui::CursorIcon::PointingHand)
    } else {
        response
    };
    if available {
        response.register(Role::Toggle);
        if response.clicked() {
            selection.offer = if selection.offer.is_some() {
                None
            } else {
                offer.cloned()
            };
            selection.error = None;
        }
    }
    let checked = selection.offer.is_some() || status == ScreenFxStatus::Installed;
    response.widget_info(|| {
        egui::WidgetInfo::selected(
            egui::WidgetType::Checkbox,
            available && ui.is_enabled(),
            checked,
            tool.label(),
        )
    });
    let p = ui.painter();
    p.rect_filled(row, 10, tone_well());
    p.rect_stroke(
        row,
        10,
        Stroke::new(1., tone_line()),
        egui::StrokeKind::Inside,
    );
    paint_checkbox(ui, row.translate(vec2(10., 0.)), &response, checked);
    let at = pos2(row.left() + 43., row.center().y - text_height / 2.);
    let label_height = label.size().y;
    p.galley(at, label, tone_ink());
    p.galley(at + vec2(0., label_height + 3.), help, tone_mut());
    p.galley(
        pos2(row.right() - 12. - stamp.size().x, at.y),
        stamp,
        tone_mut(),
    );
    status
}

/// Get components: pick what to fetch; review the total before expanding the file list.
pub(super) fn get(
    ui: &mut egui::Ui,
    rect: Rect,
    phone: bool,
    mgr: &mut Manager,
    goto: &mut Option<Tab>,
) {
    mgr.discover();
    let catalog = mgr.catalog().cloned().map_err(str::to_string);
    ui.scope_builder(egui::UiBuilder::new().max_rect(rect), |ui| {
        ui.style_mut().spacing.scroll = egui::style::ScrollStyle::solid();
        egui::ScrollArea::vertical()
            .id_salt("get-components")
            .auto_shrink([false, false])
            .show(ui, |ui| {
                ui.spacing_mut().item_spacing.y = 8.;
                ui.add_space(17.);
                let Ok(catalog) = &catalog else {
                    ui.label(RichText::new("Get components").font(bold(if phone { 24. } else { 28. })));
                    ui.label(RichText::new(catalog.as_ref().err().cloned().unwrap_or_default()).color(tone_mut()));
                    return;
                };
                ui.horizontal(|ui| {
                    ui.label(RichText::new("Get components").font(bold(if phone { 24. } else { 28. })));
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        if ui.add_sized([if phone { 120. } else { 150. }, 44.], secondary_button("Select everything", phone)).nav().clicked() {
                            mgr.selection.guests =
                                catalog.guests().into_iter().map(|(id, _)| id).collect();
                            mgr.selection.hosts =
                                catalog.hosts().into_iter().map(|(id, _)| id).collect();
                        }
                    });
                });
                ui.label(
                    RichText::new(
                        "Choose what you want to build and where it will run. Shared tools download once.",
                    )
                    .size(13.)
                    .color(tone_mut()),
                );
                ui.add_space(8.);
                cli_well(ui, phone, mgr);
                ui.add_space(8.);
                let (mut all, mut clear) = (false, false);
                section(ui, "Source platforms", phone, &mut all, &mut clear);
                let guests = catalog.guests();
                if all {
                    mgr.selection.guests = guests.iter().map(|(id, _)| id.clone()).collect();
                }
                if clear {
                    mgr.selection.guests.clear();
                }
                choices(ui, phone, &guests, &mut mgr.selection.guests);
                ui.add_space(10.);
                section(ui, "Build targets", phone, &mut all, &mut clear);
                let hosts = catalog.hosts();
                if all {
                    mgr.selection.hosts = hosts.iter().map(|(id, _)| id.clone()).collect();
                }
                if clear {
                    mgr.selection.hosts.clear();
                }
                choices(ui, phone, &hosts, &mut mgr.selection.hosts);
                if hosts.iter().any(|(id, _)| id.starts_with("ios-") || id.starts_with("macos-")) {
                    ui.add_space(8.);
                    ui.label(RichText::new("Apple SDKs and signing tools require a Mac and are not included.").size(13.).color(tone_mut()));
                }
                ui.add_space(8.);
                let key = ui.make_persistent_id("screenfx-selection");
                let mut screenfx = ui.data(|data| data.get_temp::<ScreenFxSelection>(key)).unwrap_or_default();
                let status = screenfx_row(ui, mgr, &mut screenfx);
                let plan = mgr.plan();
                download_bar(ui, mgr, goto, &plan, status, &mut screenfx);
                if let Some(error) = &screenfx.error {
                    ui.label(RichText::new(error).color(tone_error()));
                }
                egui::CollapsingHeader::new(RichText::new("Files to download").font(bold(14.)).color(tone_accent()))
                    .id_salt("files-to-download")
                    .show(ui, |ui| {
                        if let Some(why) = &plan.refusal {
                            ui.label(RichText::new(why).color(tone_error()));
                        } else if plan.fetch.is_empty() && screenfx.offer.is_none() {
                            ui.label(RichText::new("Nothing new to download.").color(tone_mut()));
                        }
                        for c in plan.fetch.iter().chain(&screenfx.offer) {
                            ui.horizontal(|ui| {
                                ui.label(c.title());
                                ui.with_layout(
                                    egui::Layout::right_to_left(egui::Align::Center),
                                    |ui| {
                                        ui.label(RichText::new(bytes(c.size)).color(tone_mut()));
                                    },
                                );
                            });
                        }
                    });
                ui.data_mut(|data| data.insert_temp(key, screenfx));
                ui.add_space(12.);
            });
    });
}

fn download_bar(
    ui: &mut egui::Ui,
    mgr: &mut Manager,
    goto: &mut Option<Tab>,
    plan: &crate::components::Plan,
    status: ScreenFxStatus,
    screenfx: &mut ScreenFxSelection,
) {
    let sel = &mgr.selection;
    let (_, strip) = ui.allocate_space(vec2(ui.available_width(), 64.));
    ui.painter().rect_filled(strip, 0, tone_paper());
    ui.painter()
        .hline(strip.x_range(), strip.top(), Stroke::new(1., tone_line()));
    let picked = sel.cli || (!sel.guests.is_empty() && !sel.hosts.is_empty());
    let selected = screenfx.offer.is_some();
    let optional_only = plan.fetch.is_empty()
        && (selected
            || (!picked
                && matches!(
                    status,
                    ScreenFxStatus::Available | ScreenFxStatus::Installed | ScreenFxStatus::Queued
                )));
    let count = plan.fetch.len() + usize::from(selected);
    let size = bytes(
        plan.bytes()
            .saturating_add(screenfx.offer.as_ref().map_or(0, |c| c.size)),
    );
    let headline = if optional_only {
        if selected {
            "ScreenFX selected."
        } else if status == ScreenFxStatus::Installed {
            "ScreenFX installed."
        } else {
            "Nothing new to download."
        }
        .to_owned()
    } else if selected {
        format!("{count} files · {size}")
    } else if !picked {
        "Select a source and target".to_string()
    } else if plan.refusal.is_some() {
        "These versions do not work together".to_string()
    } else if plan.fetch.is_empty() && plan.installed.is_empty() && plan.queued == 0 {
        "No matching release".to_string()
    } else if plan.fetch.is_empty() {
        "Already installed or queued".to_string()
    } else {
        format!("{count} file{} · {size}", if count == 1 { "" } else { "s" })
    };
    let sub = if optional_only {
        if selected {
            size
        } else {
            String::new()
        }
    } else if selected {
        "ScreenFX selected.".to_owned()
    } else {
        format!(
            "{} source{} · {} target{}",
            sel.guests.len(),
            if sel.guests.len() == 1 { "" } else { "s" },
            sel.hosts.len(),
            if sel.hosts.len() == 1 { "" } else { "s" }
        )
    };
    ui.painter().text(
        pos2(
            strip.left() + 2.,
            if sub.is_empty() {
                strip.center().y
            } else {
                strip.top() + 24.
            },
        ),
        egui::Align2::LEFT_CENTER,
        headline,
        bold(15.),
        tone_ink(),
    );
    ui.painter().text(
        pos2(strip.left() + 2., strip.top() + 48.),
        egui::Align2::LEFT_CENTER,
        sub,
        egui::FontId::proportional(13.),
        tone_mut(),
    );
    let go = Rect::from_center_size(pos2(strip.right() - 56., strip.center().y), vec2(104., 44.));
    if download_button(ui, go, count > 0) {
        if let Some(offer) = &screenfx.offer {
            if let Err(why) = mgr.download_tool(&[Tool::ScreenFx.label().into()], offer) {
                screenfx.error = Some(why);
                return;
            }
            *screenfx = ScreenFxSelection::default();
        }
        if !plan.fetch.is_empty() {
            mgr.download_selected();
        }
        *goto = Some(Tab::Queue);
    }
}

pub(super) fn download_button(ui: &mut egui::Ui, go: Rect, enabled: bool) -> bool {
    let builder = egui::UiBuilder::new()
        .max_rect(go)
        .layout(egui::Layout::centered_and_justified(
            egui::Direction::TopDown,
        ));
    let response = ui
        .scope_builder(if enabled { builder } else { builder.disabled() }, |ui| {
            ui.add(primary("Download"))
        })
        .inner;
    if enabled {
        response.register(Role::Footer(0));
    }
    enabled && response.clicked()
}

fn cli_well(ui: &mut egui::Ui, phone: bool, mgr: &mut Manager) {
    let cli = mgr.catalog().ok().and_then(|c| {
        c.components
            .iter()
            .find(|c| c.kind == crate::Kind::Cli && c.host == mgr.host())
            .cloned()
    });
    let installed = cli
        .as_ref()
        .is_some_and(|c| mgr.installed().has(&c.id(), &c.version));
    let queued = cli.as_ref().is_some_and(|c| {
        mgr.views().iter().any(|v| {
            v.name == c.title() && matches!(v.state, State::Queued | State::Active | State::Paused)
        })
    });
    let status = match (&cli, installed, queued) {
        (None, ..) => "This release lists no relift CLI for this device.".to_string(),
        (Some(c), true, _) => format!("Installed · version {}", c.version),
        (Some(_), _, true) => "Queued".to_string(),
        (Some(c), ..) => format!("Not installed · version {} · {}", c.version, bytes(c.size)),
    };
    egui::Frame::new()
        .fill(tone_well())
        .corner_radius(12)
        .inner_margin(16)
        .show(ui, |ui| {
            ui.set_width(ui.available_width());
            ui.spacing_mut().item_spacing.y = 6.;
            let title = match &cli {
                None => "relift CLI",
                Some(c)
                    if mgr.catalog().is_ok_and(|catalog| {
                        catalog.prereleases.contains(&format!("cli-v{}", c.version))
                    }) =>
                {
                    "relift CLI · Preview"
                }
                Some(_) => "relift CLI · Stable",
            };
            ui.label(RichText::new(title).font(bold(15.)));
            ui.label(RichText::new(status).size(13.).color(tone_mut()));
            ui.visuals_mut().hyperlink_color = tone_accent();
            let offer_cli = cli.is_some() && !installed && !queued;
            let actions = |ui: &mut egui::Ui| {
                let width = ui.available_width();
                if phone {
                    ui.spacing_mut().item_spacing.y = 8.;
                }
                if offer_cli
                    && ui
                        .add_sized(
                            [if phone { width } else { 156. }, 44.],
                            secondary_button("Install relift CLI only", phone),
                        )
                        .nav()
                        .clicked()
                {
                    mgr.download_cli_only();
                }
                ui.add_sized(
                    [if phone { width } else { 150. }, 44.],
                    egui::Hyperlink::from_label_and_url(
                        "Get launcher releases…",
                        "https://github.com/USA-RedDragon/relift/releases",
                    ),
                )
                .nav();
            };
            if phone {
                ui.vertical_centered(actions);
            } else {
                ui.horizontal_wrapped(actions);
            }
            if offer_cli {
                let mut on = mgr.selection.cli;
                let label = "Also get the relift CLI with this download";
                let width = ui.fonts_mut(|fonts| {
                    fonts
                        .layout_no_wrap(label.into(), egui::FontId::proportional(13.), tone_ink())
                        .size()
                        .x
                        + 40.
                });
                check_box(ui, &mut on, label, width.min(ui.available_width()));
                mgr.selection.cli = on;
            }
        });
}

/// Installed: every version on disk, with its size, a Remove button and per-game version pins.
pub(super) fn installed(
    ui: &mut egui::Ui,
    phone: bool,
    mgr: &mut Manager,
    games: &[String],
    ask: &mut Option<Confirm>,
    goto: &mut Option<Tab>,
) {
    // The mock sets this list 50 px in from both edges on a wide window.
    let margin = if phone { 0 } else { 50 };
    egui::Frame::new()
        .inner_margin(egui::Margin::symmetric(margin, 0))
        .show(ui, |ui| installed_body(ui, phone, mgr, games, ask, goto));
}

fn installed_body(
    ui: &mut egui::Ui,
    phone: bool,
    mgr: &mut Manager,
    games: &[String],
    ask: &mut Option<Confirm>,
    goto: &mut Option<Tab>,
) {
    ui.add_space(17.);
    ui.horizontal(|ui| {
        ui.label(RichText::new("Installed").font(bold(if phone { 24. } else { 28. })));
        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
            if ui
                .add_sized([100., 44.], secondary_button("Add more", phone))
                .nav()
                .clicked()
            {
                *goto = Some(Tab::Get);
            }
        });
    });
    ui.label(
        RichText::new("Shared across projects on this device")
            .size(13.)
            .color(tone_mut()),
    );
    let have = mgr.installed().clone();
    if have.0.is_empty() {
        ui.label(RichText::new("No components installed yet.").color(tone_mut()));
        return;
    }
    for p in &have.0 {
        ui.separator();
        let games_on = mgr.pins().games_on(&p.id, &p.version);
        ui.horizontal(|ui| {
            ui.vertical(|ui| {
                ui.spacing_mut().item_spacing.y = 2.;
                ui.label(RichText::new(&p.title).size(15.));
                let mut line = format!("Version {} · {}", p.version, bytes(p.size));
                if !games_on.is_empty() {
                    line.push_str(&format!(" · pinned for {}", games_on.join(", ")));
                }
                ui.label(RichText::new(line).size(13.).color(tone_mut()));
            });
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if ui
                    .add_sized([88., 40.], secondary_button("Remove", phone))
                    .nav()
                    .clicked()
                {
                    *ask = Some(Confirm::Remove {
                        id: p.id.clone(),
                        version: p.version.clone(),
                    });
                }
            });
        });
    }
    // A pin only means something when there is more than one version to pick from.
    let pinnable: Vec<String> = {
        let mut ids: Vec<String> = have
            .0
            .iter()
            .filter(|p| p.kind == crate::Kind::Runtime)
            .map(|p| p.id.clone())
            .collect();
        ids.sort();
        ids.dedup();
        ids.into_iter()
            .filter(|id| have.versions(id).len() > 1)
            .collect()
    };
    for id in pinnable {
        let versions: Vec<String> = have
            .versions(&id)
            .iter()
            .map(|p| p.version.clone())
            .collect();
        let title = have.versions(&id)[0].title.clone();
        ui.separator();
        ui.label(RichText::new(format!("Version for each game · {title}")).font(bold(15.)));
        if games.is_empty() {
            ui.label(RichText::new("No games in the library yet.").color(tone_mut()));
        }
        for game in games {
            let current = mgr.pins().get(game, &id).map(str::to_string);
            let mut chosen = current.clone();
            ui.horizontal(|ui| {
                ui.label(game);
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    ui.spacing_mut().interact_size.y = 40.;
                    egui::ComboBox::from_id_salt(("pin", &id, game))
                        .width(if phone { 130. } else { 190. })
                        .selected_text(match &chosen {
                            Some(v) => format!("Version {v}"),
                            None => format!("Newest ({})", versions[0]),
                        })
                        .show_ui(ui, |ui| {
                            ui.selectable_value(
                                &mut chosen,
                                None,
                                format!("Newest ({})", versions[0]),
                            )
                            .option(ui);
                            for v in &versions {
                                ui.selectable_value(
                                    &mut chosen,
                                    Some(v.clone()),
                                    format!("Version {v}"),
                                )
                                .option(ui);
                            }
                        })
                        .response
                        .nav();
                });
            });
            if chosen != current {
                mgr.pin(game, &id, chosen.as_deref());
            }
        }
    }
    ui.add_space(12.);
}

#[cfg(test)]
#[path = "screenfx_tests.rs"]
mod screenfx_tests;

#[cfg(test)]
mod tests {
    use super::*;

    fn view(state: State, got: u64, size: Option<u64>, rate: Option<u64>) -> View {
        View {
            id: DownloadId(0),
            name: "Game Boy runtime · Linux".into(),
            state,
            got,
            size,
            rate,
        }
    }

    #[test]
    fn a_running_file_names_its_measured_rate_and_time_left() {
        let v = view(State::Active, 6_000_000, Some(18_000_000), Some(2_000_000));
        assert_eq!(file_detail(&v), "6.0 MB of 18 MB · 2.0 MB/s");
        // 12 MB left at 2 MB/s is 6 s, said in the build screen's own words.
        assert_eq!(file_status(&v), "About 5 sec left");
    }

    #[test]
    fn a_file_with_no_rate_yet_gets_no_estimate() {
        let v = view(State::Active, 1_000, Some(18_000_000), None);
        assert_eq!(file_status(&v), "Downloading");
        assert_eq!(file_detail(&v), "1 kB of 18 MB");
        let unknown = view(State::Active, 5_000_000, None, Some(1_000_000));
        assert_eq!(file_status(&unknown), "Downloading");
        assert_eq!(file_detail(&unknown), "5.0 MB downloaded · 1.0 MB/s");
    }

    #[test]
    fn rows_say_queued_paused_ready_and_failed_in_plain_words() {
        assert_eq!(
            file_status(&view(State::Queued, 0, Some(1), None)),
            "Queued"
        );
        assert_eq!(
            file_status(&view(State::Paused, 0, Some(1), None)),
            "Paused"
        );
        assert_eq!(file_status(&view(State::Done, 1, Some(1), None)), "Ready");
        let failed = view(
            State::Failed("The file did not match its checksum.".into()),
            0,
            Some(1),
            None,
        );
        assert_eq!(file_status(&failed), "Failed");
        assert_eq!(file_detail(&failed), "The file did not match its checksum.");
    }

    #[test]
    fn the_headline_counts_running_and_waiting_files_and_the_button_follows() {
        let views = vec![
            view(State::Active, 0, Some(1), None),
            view(State::Active, 0, Some(1), None),
            view(State::Active, 0, Some(1), None),
            view(State::Queued, 0, Some(1), None),
            view(State::Queued, 0, Some(1), None),
        ];
        assert_eq!(headline(&views), "3 downloading · 2 queued");
        assert_eq!(transfer_label(&views), Some("Pause"));
        let paused = vec![view(State::Paused, 5, Some(9), None)];
        assert_eq!(headline(&paused), "Paused");
        assert_eq!(transfer_label(&paused), Some("Resume"));
        let done = vec![view(State::Done, 1, Some(1), None)];
        assert_eq!(headline(&done), "Downloads complete");
        assert_eq!(transfer_label(&done), None);
        let failed = vec![view(State::Failed("x".into()), 0, Some(1), None)];
        assert_eq!(headline(&failed), "1 download failed");
    }

    #[test]
    fn elapsed_time_is_whole_seconds_then_minutes() {
        assert_eq!(elapsed_text(Duration::from_millis(7400)), "7 sec elapsed");
        assert_eq!(elapsed_text(Duration::from_secs(190)), "3 min elapsed");
    }

    #[test]
    fn percent_never_passes_a_hundred() {
        assert_eq!(percent(50, 200), 25);
        assert_eq!(percent(300, 200), 100);
        assert_eq!(percent(0, 0), 0);
    }
}
