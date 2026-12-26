//! Bundled mods as list rows and their options screen, drawn as builder-29.
use super::*;
use crate::options::{show, Bundled, Kind, Opt};
use serde_json::Value;

fn number(v: &Value) -> f64 {
    v.as_f64().unwrap_or_default()
}
fn text(v: &Value) -> String {
    v.as_str().map_or_else(|| v.to_string(), str::to_owned)
}

/// What a value reads as to the player.
pub(super) fn label(o: &Opt, v: &Value) -> String {
    match &o.kind {
        Kind::Bool => if v == &Value::Bool(true) { "On" } else { "Off" }.into(),
        Kind::Choice(c) => c
            .iter()
            .find(|(k, _)| *k == text(v))
            .map_or_else(|| text(v), |(_, l)| l.clone()),
        Kind::Range { unit, .. } => show(unit, number(v)),
    }
}

/// builder-29's h1: 24 px, 23 on a phone.
pub(super) const fn title_size(phone: bool) -> f32 {
    if phone {
        23.
    } else {
        24.
    }
}

fn idle_note() -> &'static str {
    "Options match what the game last started with."
}

fn primary(ui: &mut Ui, label: &str) -> bool {
    ui.add(
        egui::Button::new(RichText::new(label).font(bold(13.)).color(tone_paper()))
            .fill(tone_accent())
            .min_size(vec2(0., 44.)),
    )
    .nav()
    .clicked()
}

/// A drawn slider: a rail, the filled part and a handle, with arrow keys when focused. Returns the value.
fn rail(ui: &mut Ui, name: &str, v: f64, (min, max): (f64, f64), step: f64, unit: &str) -> f64 {
    let width = ui.available_width();
    let (r, _) = ui.allocate_exact_size(vec2(width, 28.), egui::Sense::hover());
    let id = ui.make_persistent_id(("rail", name));
    let response = ui.interact(
        r,
        id,
        egui::Sense::click_and_drag() | egui::Sense::focusable_noninteractive(),
    );
    response.register(Role::Slider);
    let value_w = 70.;
    let track = Rect::from_min_max(
        pos2(r.left() + 9., r.center().y - 3.),
        pos2(r.right() - value_w, r.center().y + 3.),
    );
    let snap = |x: f64| (((x.clamp(min, max) - min) / step).round() * step + min).clamp(min, max);
    let mut value = v;
    if let Some(p) = response
        .interact_pointer_pos()
        .filter(|_| response.dragged() || response.clicked())
    {
        let t = f64::from(((p.x - track.left()) / track.width()).clamp(0., 1.));
        value = snap(min + t * (max - min));
        response.request_focus();
    }
    if response.has_focus() {
        let keys = ui
            .input(|i| i.key_pressed(Key::ArrowRight) as i8 - i.key_pressed(Key::ArrowLeft) as i8);
        if keys != 0 {
            value = snap(v + f64::from(keys) * step);
        }
    }
    let t = ((value - min) / (max - min)).clamp(0., 1.) as f32;
    let x = track.left() + t * track.width();
    let p = ui.painter();
    p.rect_filled(track, 3, Color32::from_rgb(0xdd, 0xe1, 0xe8));
    p.rect_filled(
        Rect::from_min_max(track.min, pos2(x, track.max.y)),
        3,
        tone_accent(),
    );
    p.circle_filled(pos2(x, track.center().y), 9., tone_accent());
    p.circle_filled(pos2(x, track.center().y), 3.5, tone_paper());
    if response.has_focus() {
        p.circle_stroke(
            pos2(x, track.center().y),
            12.,
            Stroke::new(2., tone_accent()),
        );
    }
    p.text(
        pos2(r.right(), r.center().y),
        Align2::RIGHT_CENTER,
        show(unit, value),
        bold(15.),
        tone_ink(),
    );
    ui.horizontal(|ui| {
        ui.add_space(9.);
        ui.label(RichText::new(show(unit, min)).small().color(tone_mut()));
        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
            ui.add_space(value_w - 9.);
            ui.label(RichText::new(show(unit, max)).small().color(tone_mut()));
        });
    });
    value
}

impl ModsView {
    pub(super) fn bundled_rows(&mut self, ui: &mut Ui, phone: bool) {
        let mut moved = None;
        for i in 0..self.catalog.len() {
            if let Some(to) = ui
                .push_id(("bundled", i), |ui| self.bundled_row(ui, i, phone))
                .inner
            {
                moved = Some((i, to));
            }
        }
        if let Some((from, to)) = moved {
            self.move_bundled(from, to);
        }
    }

    /// Move a bundled mod to a new place in the player's order, kept in the project.
    pub(super) fn move_bundled(&mut self, from: usize, to: usize) {
        if from >= self.catalog.len() || to >= self.catalog.len() || from == to {
            return;
        }
        let prior = match self.prior_order.as_ref() {
            Some(prior) => prior,
            None => {
                let sidecar = if self.browser.is_some() {
                    None
                } else {
                    match crate::options::order_snapshot(&self.model.project) {
                        Ok(sidecar) => sidecar,
                        Err(e) => {
                            self.note = e.to_string();
                            return;
                        }
                    }
                };
                self.prior_order.insert(PriorOrder {
                    names: self.catalog.iter().map(|m| m.name.clone()).collect(),
                    sidecar,
                })
            }
        };
        let m = self.catalog.remove(from);
        self.catalog.insert(to, m);
        let restored = self.catalog.iter().map(|m| &m.name).eq(&prior.names);
        let save = if self.browser.is_some() {
            Ok(())
        } else if restored {
            crate::options::restore_order(&self.model.project, prior.sidecar.as_deref())
        } else {
            crate::options::save_order(&self.model.project, &self.catalog)
        };
        if let Err(e) = save {
            let m = self.catalog.remove(to);
            self.catalog.insert(from, m);
            self.note = e.to_string();
        } else {
            self.note.clear();
            self.bundled_focus = self.bundled_focus.map(|f| if f == from { to } else { f });
        }
        if self.catalog.iter().map(|m| &m.name).eq(&prior.names) {
            self.prior_order = None;
        }
    }

    fn changed_count(&self, m: &Bundled) -> usize {
        self.values.as_ref().map_or(0, |v| v.count(m))
    }

    /// One bundled mod's row: the same chrome as an imported file's (Options slot, arrows, •••).
    /// Returns where the player asked to move it.
    fn bundled_row(&mut self, ui: &mut Ui, i: usize, phone: bool) -> Option<usize> {
        let m = self.catalog[i].clone();
        let width = ui.available_width();
        let options = !m.options.is_empty();
        let changed = self.changed_count(&m);
        let fixed = self.bundled_only() && !self.browser_order();
        let side = if fixed {
            if options {
                slot(phone)
            } else {
                0.
            }
        } else {
            trailing(phone)
        };
        let text_w = width - 33. - side - 8.;
        let name = ui.painter().layout(
            m.label.clone(),
            bold(13.),
            tone_ink(),
            if self.bundled_only() {
                text_w
            } else {
                f32::INFINITY
            },
        );
        let inline = self.bundled_only() && changed > 0 && (phone || name.size().x + 90. > text_w);
        let desc = ui.painter().layout(
            if inline {
                format!("{changed} changed · {}", m.description)
            } else {
                m.description.clone()
            },
            egui::FontId::proportional(12.),
            tone_mut(),
            text_w,
        );
        let lines = desc.rows.len().max(1) as f32;
        let height = (name.size().y + desc.size().y + 26. + 1.5 * (lines - 1.)).max(55.);
        let (r, _) = ui.allocate_exact_size(vec2(width, height), egui::Sense::hover());
        ui.painter()
            .hline(r.x_range(), r.top(), Stroke::new(1., tone_line()));
        let check = Rect::from_center_size(
            r.left_center() + vec2(14., 0.),
            Vec2::splat(if phone { 22. } else { 20. }),
        );
        if self.on(&m) {
            ui.painter().rect_filled(check, 2, tone_accent());
            for (a, b) in [((-6., 0.), (-2., 4.)), ((-2., 4.), (6., -5.))] {
                ui.painter().line_segment(
                    [
                        check.center() + vec2(a.0, a.1),
                        check.center() + vec2(b.0, b.1),
                    ],
                    Stroke::new(2.8, tone_paper()),
                );
            }
        } else {
            ui.painter().rect_stroke(
                check,
                2,
                Stroke::new(1., tone_mut()),
                egui::StrokeKind::Inside,
            );
        }
        let top = r.top() + 13.;
        let left = r.left() + 33.;
        ui.painter()
            .galley(pos2(left, top), name.clone(), tone_ink());
        ui.painter()
            .galley(pos2(left, top + name.size().y + 3.), desc, tone_mut());
        // Navigation treats touching edges as overlap. Keep horizontal moves on
        // this row even when the next toggle spans the full width.
        let hit = if self.bundled_only() {
            r.shrink2(vec2(0., 1.))
        } else {
            r
        };
        let label_rect = hit.with_max_x(r.right() - side);
        if button(ui, label_rect, &format!("Toggle {}", m.label), Role::Toggle) {
            if let Some(v) = &mut self.values {
                if let Err(e) = v.toggle(&m) {
                    self.note = e.to_string();
                }
            }
        }
        if options {
            let rect = Rect::from_min_size(
                pos2(r.right() - side, r.top()),
                vec2(slot(phone) - if phone { 2. } else { 6. }, height),
            );
            let c = rect.center();
            if phone {
                gear_in(ui.painter(), c, tone_accent());
            } else {
                gear_in(ui.painter(), pos2(rect.left() + 12., c.y), tone_accent());
                ui.painter().text(
                    pos2(rect.left() + 26., c.y),
                    Align2::LEFT_CENTER,
                    "Options ›",
                    bold(13.),
                    tone_accent(),
                );
            }
            if changed > 0 && !phone && !inline {
                ui.painter().text(
                    pos2(left + name.size().x + 10., top + 7.),
                    Align2::LEFT_CENTER,
                    format!("{changed} changed"),
                    bold(11.),
                    tone_accent(),
                );
            }
            let label = format!("Options {}", m.label);
            if button(ui, rect, &label, Role::Button) {
                self.options = Some(i);
                self.from = Some(ui.make_persistent_id((Role::Button, label.as_str())));
            }
        }
        if fixed {
            return None;
        }
        let last = self.catalog.len();
        let mut moved = None;
        match controls(ui, r, phone, (i != 0, i + 1 != last)) {
            Some(1) => moved = Some(i - 1),
            Some(2) => moved = Some(i + 1),
            Some(_) => {
                self.focus = None;
                self.bundled_focus = (self.bundled_focus != Some(i)).then_some(i);
            }
            None => {}
        }
        if self.bundled_focus == Some(i) {
            let (mut earlier, mut later) = (false, false);
            ui.horizontal_wrapped(|ui| {
                ui.add_space(33.);
                ui.spacing_mut().button_padding = vec2(10., 4.);
                ui.spacing_mut().item_spacing = vec2(6., 6.);
                if phone {
                    let action = |ui: &mut Ui, label, up| {
                        if self.browser_order() {
                            order_action(ui, label, up)
                        } else {
                            small(ui, label, tone_ink())
                        }
                    };
                    ui.add_enabled_ui(i != 0, |ui| earlier = action(ui, "Move earlier", true));
                    ui.add_enabled_ui(i + 1 != last, |ui| later = action(ui, "Move later", false));
                    if self.browser_order() {
                        ui.end_row();
                        ui.add_space(33.);
                    }
                }
                // The CLI has no way to replace or drop a mod the game ships with.
                ui.add_enabled_ui(false, |ui| {
                    small(ui, "Import newer copy", tone_ink());
                    small(ui, "Remove from project", tone_error());
                });
            });
            ui.label(
                RichText::new("Bundled with the game: a game update replaces it.")
                    .small()
                    .color(tone_mut()),
            );
            ui.add_space(8.);
            if earlier {
                moved = Some(i - 1);
            } else if later {
                moved = Some(i + 1);
            }
        }
        moved
    }

    pub(super) fn options_header(&self, m: &Bundled) -> (String, String, String) {
        let changed = self.changed_count(m);
        (
            format!("{} options", m.label),
            self.title.clone(),
            if changed == 0 {
                "All at default".into()
            } else {
                format!("{changed} changed from default")
            },
        )
    }

    pub(super) fn options_screen(&mut self, ui: &mut Ui, phone: bool) {
        let Some(m) = self.options.and_then(|i| self.catalog.get(i)).cloned() else {
            self.options = None;
            return;
        };
        ui.spacing_mut().button_padding = vec2(10., 6.);
        ui.spacing_mut().item_spacing = vec2(6., 8.);
        let (title, subtitle, state) = self.options_header(&m);
        let changed = self.changed_count(&m);
        ui.label(RichText::new(title).font(bold(title_size(phone))));
        ui.label(RichText::new(subtitle).color(tone_mut()));
        ui.add_space(14.);
        let line = ui.label(RichText::new("Options").font(bold(15.))).rect;
        ui.painter().text(
            pos2(ui.max_rect().right(), line.center().y),
            Align2::RIGHT_CENTER,
            state,
            egui::FontId::proportional(12.),
            tone_mut(),
        );
        let pending: Vec<_> = m
            .options
            .iter()
            .filter(|o| !o.live && self.values.as_ref().is_some_and(|v| v.changed(o)))
            .map(|o| o.label.clone())
            .collect();
        well(ui, |ui| {
            if self.bundled_only() && m.options.iter().all(|o| !o.live) {
                let heading = if pending.is_empty() {
                    "No pending changes"
                } else {
                    "Applies next launch"
                };
                ui.label(RichText::new(heading).font(bold(15.)));
                ui.label(
                    RichText::new("Changes apply the next time you launch. No rebuild needed.")
                        .size(13.)
                        .color(tone_mut()),
                );
            } else if pending.is_empty() {
                ui.label(RichText::new("No pending changes").font(bold(15.)));
                ui.label(RichText::new(idle_note()).small().color(tone_mut()));
            } else {
                ui.label(RichText::new("Applies next launch").font(bold(15.)));
                ui.label(
                    RichText::new(format!(
                        "{} applies the next time you launch. No rebuild needed.",
                        pending.join(", ")
                    ))
                    .small()
                    .color(tone_mut()),
                );
            }
        });
        for o in &m.options {
            ui.add_space(8.);
            ui.separator();
            self.option(ui, o);
        }
        ui.add_space(4.);
        let mut reset = false;
        let mut done = false;
        ui.horizontal(|ui| {
            ui.add_enabled_ui(changed > 0, |ui| {
                reset = ui
                    .add(
                        egui::Button::new(
                            RichText::new("Reset all to defaults").font(typography::reset_all()),
                        )
                        .min_size(vec2(0., 44.)),
                    )
                    .nav()
                    .clicked();
            });
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                done = primary(ui, "Done");
            });
        });
        if reset {
            if let Some(v) = &mut self.values {
                if let Err(e) = v.reset(&m) {
                    self.note = e.to_string();
                }
            }
        }
        if done {
            self.close_options();
        }
    }

    fn option(&mut self, ui: &mut Ui, o: &Opt) {
        let current = self
            .values
            .as_ref()
            .map_or_else(|| o.default.clone(), |v| v.get(o).clone());
        if self.bundled_only() && matches!(o.kind, Kind::Bool) && !o.live {
            let mut checked = current == Value::Bool(true);
            let response = ui
                .scope(|ui| {
                    ui.spacing_mut().icon_width = 20.;
                    ui.spacing_mut().interact_size.y = 44.;
                    ui.checkbox(&mut checked, RichText::new(&o.label).font(bold(14.)))
                })
                .inner;
            response.register(Role::Toggle);
            if response.changed() {
                self.set(o, checked.into());
            }
            if !o.text.is_empty() {
                ui.label(RichText::new(&o.text).small().color(tone_mut()));
            }
            ui.label(
                RichText::new(format!("Default: {} · Next launch", label(o, &o.default)))
                    .small()
                    .color(tone_mut()),
            );
            return;
        }
        let changed = current != o.default;
        let line = ui.label(RichText::new(&o.label).font(bold(14.))).rect;
        if changed {
            ui.painter().text(
                pos2(ui.max_rect().right(), line.center().y),
                Align2::RIGHT_CENTER,
                "Changed from default",
                bold(12.),
                tone_accent(),
            );
        }
        if !o.text.is_empty() {
            ui.label(RichText::new(&o.text).small().color(tone_mut()));
        }
        let mut next = None;
        match &o.kind {
            Kind::Bool | Kind::Choice(_) => {
                let choices: Vec<(Value, String)> = match &o.kind {
                    Kind::Choice(c) => c
                        .iter()
                        .map(|(k, l)| (Value::from(k.clone()), l.clone()))
                        .collect(),
                    _ => vec![
                        (Value::Bool(false), "Off".into()),
                        (Value::Bool(true), "On".into()),
                    ],
                };
                ui.horizontal_wrapped(|ui| {
                    for (value, name) in &choices {
                        let on = *value == current;
                        let mut b = egui::Button::new(
                            RichText::new(if on {
                                format!("     {name}")
                            } else {
                                name.clone()
                            })
                            .font(
                                if matches!(&o.kind, Kind::Choice(_)) {
                                    typography::enum_choice(on)
                                } else {
                                    bold(13.)
                                },
                            ),
                        )
                        .min_size(vec2(0., 40.));
                        if on {
                            b = b
                                .fill(Color32::from_rgb(0xe3, 0xec, 0xfb))
                                .stroke(Stroke::new(1., tone_accent()));
                        }
                        let r = ui.add(b).nav();
                        if on {
                            let c = pos2(r.rect.left() + 16., r.rect.center().y);
                            for (a, b) in [((-4., 0.), (-1., 3.)), ((-1., 3.), (5., -4.))] {
                                ui.painter().line_segment(
                                    [c + vec2(a.0, a.1), c + vec2(b.0, b.1)],
                                    Stroke::new(2., tone_accent()),
                                );
                            }
                        }
                        if r.clicked() {
                            next = Some(value.clone());
                        }
                    }
                });
            }
            Kind::Range {
                min,
                max,
                step,
                whole,
                unit,
            } => {
                let v = number(&current);
                let value = rail(ui, &o.label, v, (*min, *max), *step, unit);
                if (value - v).abs() > f64::EPSILON {
                    next = Some(if *whole {
                        Value::from(value.round() as i64)
                    } else {
                        Value::from(value)
                    });
                }
            }
        }
        let default = label(o, &o.default);
        let when = if o.live {
            "Applies while playing"
        } else {
            "Applies at launch"
        };
        ui.horizontal_wrapped(|ui| {
            let pending = changed && !o.live;
            ui.label(
                RichText::new(format!(
                    "{when}{} · Default: {default}",
                    if pending { " · Pending" } else { "" }
                ))
                .small()
                .color(tone_mut()),
            );
            if changed
                && link(
                    ui,
                    &format!("Reset to {default}"),
                    typography::Link::OptionReset,
                )
            {
                next = Some(o.default.clone());
            }
        });
        if let Some(v) = next {
            self.set(o, v);
        }
    }
}

#[cfg(test)]
pub(in crate::ui) mod tests {
    use super::*;
    use crate::options::parse;

    const DOC: &str = r#"{"bundled":[{"name":"s","label":"Shadows","description":"Sharper.","key":"mod.s"},{"name":"g","label":"Grass","description":"Farther.","key":"mod.g"}],
      "settings":[{"key":"mod.s","type":"bool","default":true},{"key":"mod.g","type":"bool","default":true},
      {"key":"a","label":"Scale","type":"enum","choices":["1","2"],"choice_labels":["1 · 1024 px","2 · 2048 px"],"default":"2","mod":"s"},
      {"key":"b","label":"Distance","type":"float","min":1.0,"max":2.0,"step":0.1,"default":1.5,"apply":"live","number_format":"0.0x","mod":"s"}]}"#;

    pub(in crate::ui) fn view(dir: &Path) -> ModsView {
        let catalog = parse(DOC.as_bytes()).unwrap();
        ModsView {
            model: Mods::open(Path::new("none"), dir, "switch", None).unwrap(),
            live: vec![],
            has_build: true,
            bundled: true,
            title: "Game".into(),
            focus: None,
            bundled_focus: None,
            from: None,
            restore: None,
            reasons: vec![],
            prior_order: None,
            values: crate::options::Values::open(dir).ok(),
            switches: Default::default(),
            options: None,
            catalog,
            browser: None,
            picker: None,
            note: String::new(),
        }
    }

    #[test]
    fn values_read_as_the_player_words() {
        let m = parse(DOC.as_bytes()).unwrap();
        assert_eq!(label(&m[0].options[0], &Value::from("1")), "1 · 1024 px");
        assert_eq!(label(&m[0].options[1], &Value::from(1.5)), "1.5×");
    }

    #[test]
    fn the_button_and_the_box_agree_on_a_pending_rebuild() {
        let dir = tempfile::tempdir().unwrap();
        let mut v = view(dir.path());
        assert_eq!(v.finish_label(), "Done");
        assert_eq!(v.summary().0, "No pending changes");
        v.reasons = vec!["Bundled mods changed".into()];
        assert_eq!(v.finish_label(), "Review rebuild");
        assert_eq!(v.summary().0, "Rebuild required");
        assert!(v.summary().1.contains("Bundled mods changed"));
        // An edited file is already counted by the rows' own difference.
        v.reasons = vec!["Updated: a.ips".into(), "Code patches changed".into()];
        assert_eq!(v.finish_label(), "Done");
    }

    #[test]
    fn the_options_header_names_the_mod_the_game_and_what_changed() {
        let dir = tempfile::tempdir().unwrap();
        let mut v = view(dir.path());
        let m = v.catalog[0].clone();
        assert_eq!(
            v.options_header(&m),
            (
                "Shadows options".into(),
                "Game".into(),
                "All at default".into()
            )
        );
        let o = m.options[0].clone();
        v.set(&o, Value::from("1"));
        assert_eq!(v.options_header(&m).2, "1 changed from default");
    }

    #[test]
    fn bundled_order_tracks_saved_moves_across_receipt_refresh_and_undo() {
        let dir = tempfile::tempdir().unwrap();
        let mut v = view(dir.path());
        v.catalog.reverse(); // Opening order need not match inventory order.
        for reasons in [vec![], vec!["Bundled mods changed".to_owned()]] {
            v.reasons.clone_from(&reasons);
            let prior = (v.finish_label(), v.summary());
            v.move_bundled(0, 1);
            assert_eq!(v.finish_label(), "Review rebuild");
            v.reasons.clone_from(&reasons); // The project supplies receipt reasons each frame.
            assert_eq!(v.summary().0, "Rebuild required");
            assert_eq!(v.summary().1.matches("Bundled mods changed").count(), 1);
            v.move_bundled(1, 0);
            assert_eq!((v.finish_label(), v.summary()), prior);
            assert_eq!(v.reasons, reasons);
        }
    }

    #[test]
    fn keyboard_reorders_focused_bundled_mod_control() {
        let dir = tempfile::tempdir().unwrap();
        let mut v = view(dir.path());
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        let mut later = egui::Id::NULL;
        let mut draw = |events| {
            crate::test_frame(
                &ctx,
                egui::RawInput {
                    events,
                    ..Default::default()
                },
                |ui| {
                    ui.set_max_width(720.);
                    let row = egui::IdSalt::new(("bundled", 0usize));
                    later = ui
                        .make_persistent_id(row)
                        .with((Role::Button, "Move later"));
                    v.bundled_rows(ui, false);
                },
            );
            later
        };
        let later = draw(vec![]);
        assert!(ctx.read_response(later).is_some_and(|r| r.enabled()));
        ctx.memory_mut(|m| m.request_focus(later));
        assert!(ctx.memory(|m| m.has_focus(later)));
        draw(vec![egui::Event::Key {
            key: egui::Key::Enter,
            physical_key: Some(egui::Key::Enter),
            pressed: true,
            repeat: false,
            modifiers: egui::Modifiers::NONE,
        }]);
        assert_eq!(
            v.catalog
                .iter()
                .map(|m| m.name.as_str())
                .collect::<Vec<_>>(),
            ["g", "s"]
        );
        assert_eq!(crate::options::load_order(dir.path()), ["g", "s"]);
    }

    #[test]
    fn discard_restores_the_opening_bundled_order() {
        for original in [None, Some(&b"[ \"g\", \"s\" ]\n"[..])] {
            let dir = tempfile::tempdir().unwrap();
            let mut v = view(dir.path());
            let order = dir.path().join(".relift-mods/bundled-order.json");
            if let Some(bytes) = original {
                std::fs::create_dir_all(order.parent().unwrap()).unwrap();
                crate::fixture_file(&order, bytes).unwrap();
                crate::options::apply_order(
                    &mut v.catalog,
                    &crate::options::load_order(dir.path()),
                );
            }
            let opening = v.catalog.clone();
            v.move_bundled(0, 1);
            assert_ne!(v.catalog, opening);
            assert_eq!(v.finish_label(), "Review rebuild");
            assert!(order.is_file());

            let ctx = egui::Context::default();
            crate::ui::install_fonts(&ctx);
            let mut frame = |events| {
                crate::test_frame(
                    &ctx,
                    egui::RawInput {
                        events,
                        ..Default::default()
                    },
                    |ui| {
                        ui.set_max_width(720.);
                        v.show(ui, false, &[]);
                    },
                )
            };
            let out = frame(vec![]);
            let pos = out
                .shapes
                .iter()
                .find_map(|s| match &s.shape {
                    egui::Shape::Text(t) if t.galley.text() == "Discard changes" => {
                        Some(t.pos + t.galley.rect.center().to_vec2())
                    }
                    _ => None,
                })
                .unwrap();
            let press = |pressed| egui::Event::PointerButton {
                pos,
                button: egui::PointerButton::Primary,
                pressed,
                modifiers: egui::Modifiers::NONE,
            };
            frame(vec![egui::Event::PointerMoved(pos), press(true)]);
            frame(vec![press(false)]);
            let out = frame(vec![]);

            assert_eq!(std::fs::read(&order).ok().as_deref(), original);
            assert_eq!(v.catalog, opening);
            assert_eq!(v.finish_label(), "Done");
            let labels = out
                .shapes
                .iter()
                .filter_map(|s| match &s.shape {
                    egui::Shape::Text(t) if matches!(t.galley.text(), "Shadows" | "Grass") => {
                        Some(t.galley.text())
                    }
                    _ => None,
                })
                .collect::<Vec<_>>();
            assert_eq!(
                labels,
                opening.iter().map(|m| m.label.as_str()).collect::<Vec<_>>()
            );
        }
    }

    #[test]
    fn failed_bundled_order_save_keeps_catalog_focus_and_pending_status() {
        for pending in [false, true] {
            let dir = tempfile::tempdir().unwrap();
            let mut v = view(dir.path());
            if pending {
                v.move_bundled(0, 1);
            }
            v.bundled_focus = Some(0);
            let catalog = v.catalog.clone();
            let prior = (v.finish_label(), v.summary());
            let file = dir.path().join(".relift-mods/bundled-order.json");
            if pending {
                std::fs::remove_file(&file).unwrap();
            }
            std::fs::create_dir_all(&file).unwrap(); // Block saving even as root.
            v.move_bundled(0, 1);
            assert!(!v.note.is_empty());
            assert_eq!(v.catalog, catalog);
            assert_eq!(v.bundled_focus, Some(0));
            assert_eq!((v.finish_label(), v.summary()), prior);
            std::fs::remove_dir(file).unwrap();
            v.move_bundled(0, 1);
            assert!(v.note.is_empty());
            assert_eq!(v.rebuild_pending(), !pending);
        }
    }

    #[test]
    fn moving_a_bundled_mod_keeps_the_new_order_in_the_project() {
        let dir = tempfile::tempdir().unwrap();
        let mut v = view(dir.path());
        v.move_bundled(0, 1);
        assert_eq!(v.catalog[0].name, "g");
        let mut again = v.catalog.clone();
        again.reverse();
        crate::options::apply_order(&mut again, &crate::options::load_order(dir.path()));
        assert_eq!(again[0].name, "g");
        v.move_bundled(0, 5);
        assert_eq!(v.catalog[0].name, "g", "past the end does nothing");
    }

    #[test]
    fn headings_use_the_mockups_size_and_the_idle_box_its_words() {
        assert_eq!(title_size(false), 24.);
        assert_eq!(title_size(true), 23.);
        assert_eq!(
            idle_note(),
            "Options match what the game last started with."
        );
    }

    #[test]
    fn back_goes_up_one_level_from_options_to_the_list() {
        let dir = tempfile::tempdir().unwrap();
        let mut v = view(dir.path());
        assert!(!v.back());
        v.options = Some(0);
        assert!(v.back());
        assert!(v.options.is_none() && !v.back());
    }

    #[test]
    fn a_choice_button_saves_and_reset_all_restores_the_default() {
        let dir = tempfile::tempdir().unwrap();
        let mut v = view(dir.path());
        let o = v.catalog[0].options[0].clone();
        v.set(&o, Value::from("1"));
        assert_eq!(v.changed_count(&v.catalog[0].clone()), 1);
        assert!(crate::options::Values::open(dir.path())
            .unwrap()
            .changed(&o));
        let m = v.catalog[0].clone();
        v.values.as_mut().unwrap().reset(&m).unwrap();
        assert_eq!(v.changed_count(&m), 0);
    }
}
