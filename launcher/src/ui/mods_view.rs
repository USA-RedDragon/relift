//! The same load-order editor serves the build wizard and a library project.
use super::*;
use crate::mods::{Mods, Row};
use crate::ui::source_view::tone_error;
use egui::{pos2, vec2, Align2, Rect, Stroke, Ui};
use std::path::{Path, PathBuf};

pub(super) struct ModsView {
    pub model: Mods,
    pub live: Vec<Row>,
    pub bundled: bool,
    title: String,
    focus: Option<usize>,
    /// The bundled row whose ••• menu is open.
    bundled_focus: Option<usize>,
    /// The Options button that opened the options screen, so going back lands on it again.
    from: Option<egui::Id>,
    restore: Option<egui::Id>,
    pub(super) catalog: Vec<crate::options::Bundled>,
    values: Option<crate::options::Values>,
    /// The bundled mod whose options are open.
    pub(super) options: Option<usize>,
    /// Why the last build is out of date (the receipt's reasons), beside the rows' own changes.
    pub(super) reasons: Vec<String>,
    picker: Option<Picker>,
    note: String,
}

struct Picker {
    folder: bool,
    replace: Option<usize>,
    paths: Vec<PathBuf>,
}

fn action(ui: &mut Ui, label: &str) -> bool {
    ui.add(egui::Button::new(RichText::new(label).font(bold(13.))).min_size(vec2(0., 44.)))
        .nav()
        .clicked()
}

/// A small action button for a row's menu.
fn small(ui: &mut Ui, label: &str, color: Color32) -> bool {
    ui.add(
        egui::Button::new(RichText::new(label).font(bold(13.)).color(color))
            .min_size(vec2(0., 36.)),
    )
    .nav()
    .clicked()
}

#[test]
fn switch_mod_rows_explain_when_changes_take_effect() {
    let dir = tempfile::tempdir().unwrap();
    let mut view = test_view(dir.path());
    view.catalog.clear();
    for code in [false, true] {
        view.model.rows.push(Row {
            name: format!("Mod {code}"),
            enabled: false,
            code,
            data: !code,
            revision: 1,
            source: PathBuf::new(),
            digest: String::new(),
            file: PathBuf::new(),
        });
    }
    let ctx = egui::Context::default();
    crate::ui::install_fonts(&ctx);
    for phone in [false, true] {
        let out = ctx.run_ui(Default::default(), |ui| {
            ui.set_max_width(if phone { 360. } else { 720. });
            view.show(ui, phone, &[]);
        });
        let boxes = out
            .shapes
            .iter()
            .filter_map(|s| match &s.shape {
                egui::Shape::Rect(r) if r.rect.size() == Vec2::splat(22.) => Some(r.rect.top()),
                _ => None,
            })
            .collect::<Vec<_>>();
        assert_eq!(boxes.len(), 2);
        assert_eq!(boxes[1] - boxes[0], if phone { 60. } else { 55. });
        for want in [
            "+ Import folder",
            "IPS or PCHTXT files · Atmosphère or Ryujinx folders",
            "Code patch, applied when the game is built",
            "Files loaded when the game starts",
        ] {
            assert!(out.shapes.iter().any(|s| matches!(&s.shape,egui::Shape::Text(t) if t.galley.text()==want && t.galley.size().x <= s.clip_rect.width())),"{want}");
        }
    }
}

#[test]
fn applying_files_to_an_existing_project_without_a_receipt() {
    let dir = tempfile::tempdir().unwrap();
    let root = dir.path();
    let file = PathBuf::from("stage/Textures");
    std::fs::create_dir_all(root.join(".relift-mods").join(&file).join("romfs")).unwrap();
    let mut view = test_view(root);
    view.model.rows.push(Row {
        name: "Textures".into(),
        enabled: true,
        code: false,
        data: true,
        revision: 1,
        source: root.join("Textures"),
        digest: "files".into(),
        file,
    });
    assert_eq!(view.finish_label(), "Apply at launch");
    view.apply().unwrap();
    assert_eq!(crate::mods::launch_args(root).len(), 2);
    assert!(crate::rebuild::load(root).unwrap().is_none());
    view.model.rows[0].enabled = false;
    view.apply().unwrap();
    assert!(crate::mods::launch_args(root).is_empty());
}

#[test]
fn dark_panel_contrast() {
    let ctx = egui::Context::default();
    crate::ui::install_fonts(&ctx);

    let old = crate::ui::DARK.replace(true);
    let out = ctx.run_ui(Default::default(), |ui| {
        well(ui, |ui| {
            ui.label("No pending changes");
        });
    });
    crate::ui::DARK.set(old);
    assert!(out
        .shapes
        .iter()
        .any(|s| matches!(&s.shape,egui::Shape::Rect(r) if r.fill==Color32::from_rgb(14,15,18))));
}
fn well(ui: &mut Ui, body: impl FnOnce(&mut Ui)) {
    ui.add_space(10.);
    egui::Frame::new()
        .fill(super::source_view::tone_bg())
        .inner_margin(16)
        .corner_radius(9)
        .show(ui, |ui| {
            ui.set_min_width(ui.available_width());
            body(ui);
        });
}

fn link(ui: &mut Ui, label: &str) -> bool {
    ui.add(
        egui::Button::new(RichText::new(label).color(tone_accent()).font(bold(15.))).frame(false),
    )
    .nav()
    .clicked()
}

/// Width of a row's reorder and menu buttons.
const fn arrow_w(phone: bool) -> f32 {
    if phone {
        38.
    } else {
        40.
    }
}

/// The room every row keeps for its Options button, so the arrows line up whether a mod has options or not.
const fn slot(phone: bool) -> f32 {
    if phone {
        46.
    } else {
        102.
    }
}

/// Width right of a row's text: the Options slot, the arrows (not on phones) and •••.
fn trailing(phone: bool) -> f32 {
    slot(phone) + arrow_w(phone) * if phone { 1. } else { 3. }
}

/// Draw a row's up, down and ••• buttons at its right edge; the one clicked: 1 earlier, 2 later, 3 menu.
fn controls(ui: &mut Ui, r: Rect, phone: bool, (up, down): (bool, bool)) -> Option<u8> {
    let w = arrow_w(phone);
    let left = r.right() - w * if phone { 1. } else { 3. };
    let mut event = None;
    for (k, name, enabled) in [
        (1, "Move earlier", up),
        (2, "Move later", down),
        (3, "Manage", true),
    ] {
        if phone && k != 3 {
            continue;
        }
        let rect = Rect::from_min_size(
            pos2(
                if phone {
                    left
                } else {
                    left + f32::from(k - 1) * w
                },
                r.top(),
            ),
            vec2(w, r.height()),
        );
        let c = rect.center();
        if k == 3 {
            for dx in [-6., 0., 6.] {
                ui.painter()
                    .circle_filled(c + vec2(dx, 0.), 1.7, tone_ink());
            }
        } else {
            let sign = if k == 1 { -1. } else { 1. };
            let tip = c + vec2(0., 4. * sign);
            let stroke = Stroke::new(1., if enabled { tone_ink() } else { tone_line() });
            for d in [
                vec2(0., -8. * sign),
                vec2(-2., -2. * sign),
                vec2(2., -2. * sign),
            ] {
                ui.painter().line_segment([tip, tip + d], stroke);
            }
        }
        if enabled && button(ui, rect, name, Role::Button) {
            event = Some(k);
        }
    }
    event
}

mod options_ui;
use crate::mods::signature;
#[cfg(test)]
pub(super) use options_ui::tests::view as test_view;

impl ModsView {
    pub fn open(
        cli: &Path,
        project: &Path,
        guest: &str,
        path: &Path,
        info: &crate::SourceInspection,
    ) -> Result<Self, String> {
        let mut model = Mods::open(cli, project, guest, (!info.is_project).then_some(path))
            .map_err(|e| e.to_string())?;
        let live = crate::mods::applied(project).map_err(|e| e.to_string())?;
        let bundled = !crate::rebuild::inventory(cli, project)
            .map_err(|e| e.to_string())?
            .is_empty();
        if let Err(e) = model.refresh() {
            model.conflict = Some(e.to_string());
        }
        let title = if guest == "switch" {
            info.title()
        } else {
            None
        }
        .unwrap_or_else(|| source_view::review::short_path(path));
        let mut catalog = if bundled {
            crate::options::load(cli, project).map_err(|e| e.to_string())?
        } else {
            vec![]
        };
        crate::options::apply_order(&mut catalog, &crate::options::load_order(project));
        let values = crate::options::Values::open(project).ok();
        Ok(Self {
            catalog,
            values,
            reasons: vec![],
            options: None,
            model,
            title,
            live,
            bundled,
            focus: None,
            bundled_focus: None,
            from: None,
            restore: None,
            picker: None,
            note: String::new(),
        })
    }

    /// One step up: the options screen goes back to the list. False when already at the list.
    pub fn back(&mut self) -> bool {
        self.close_options()
    }

    fn close_options(&mut self) -> bool {
        self.restore = self.from.take();
        self.options.take().is_some()
    }

    #[cfg(test)]
    pub fn game_title(&self) -> &str {
        &self.title
    }

    /// The game's display title, never a path or the project's folder name.
    pub fn set_title(&mut self, title: &str) {
        self.title = title.to_owned();
    }

    /// A rebuild is pending: a code patch changed, or the last build is stale for a reason the rows do
    /// not show (the rows' own changes are `changed`).
    pub fn rebuild_pending(&self) -> bool {
        self.changed(true)
            || self
                .reasons
                .iter()
                .any(|r| !r.starts_with("Updated:") && r != "Code patches changed")
    }

    /// The primary button: Done unless something is pending.
    pub fn finish_label(&self) -> &'static str {
        if self.rebuild_pending() {
            "Review rebuild"
        } else if self.changed(false) {
            "Apply at launch"
        } else {
            "Done"
        }
    }

    /// The box under the list: what is pending and what that means.
    fn summary(&self) -> (&'static str, String) {
        if let Some(e) = &self.model.conflict {
            ("Conflicting code patches", e.clone())
        } else if self.rebuild_pending() {
            let why = self
                .reasons
                .iter()
                .filter(|r| !r.starts_with("Updated:") && *r != "Code patches changed")
                .cloned()
                .collect::<Vec<_>>();
            let mut detail = String::new();
            if !why.is_empty() {
                detail = format!("{}. ", why.join(" · "));
            }
            detail.push_str("Recompile affected code and relink. Keep the working build until the replacement succeeds.");
            ("Rebuild required", detail)
        } else if self.changed(false) {
            ("Applies next launch", "No rebuild required.".into())
        } else {
            (
                "No pending changes",
                "Enabled mods match the last build.".into(),
            )
        }
    }

    fn on(&self, m: &crate::options::Bundled) -> bool {
        self.values.as_ref().map_or(m.on, |v| v.is_on(m))
    }

    fn set(&mut self, o: &crate::options::Opt, v: serde_json::Value) {
        if let Some(values) = &mut self.values {
            if let Err(e) = values.set(o, v) {
                self.note = e.to_string();
            }
        }
    }

    pub fn apply(&self) -> Result<(), String> {
        self.model.apply().map_err(|e| e.to_string())
    }

    pub fn changed(&self, code: bool) -> bool {
        signature(&self.model.rows, code) != signature(&self.live, code)
    }

    pub fn changes(&self) -> String {
        let mut changes = Vec::new();
        for row in self.model.rows.iter().filter(|r| r.enabled) {
            let previous = self.live.iter().find(|r| r.name == row.name && r.enabled);
            let change = match previous {
                None => "Enabled",
                Some(old) if old.digest != row.digest => "Updated",
                _ => continue,
            };
            changes.push(format!("{change}: {}", row.name));
        }
        for old in self.live.iter().filter(|r| r.enabled) {
            let change = match self.model.rows.iter().find(|r| r.name == old.name) {
                None => "Removed",
                Some(r) if !r.enabled => "Disabled",
                _ => continue,
            };
            changes.push(format!("{change}: {}", old.name));
        }
        if changes.is_empty() && (self.changed(true) || self.changed(false)) {
            return "Load order changed".into();
        }
        changes.join(" · ")
    }

    fn choose(&mut self, folder: bool, replace: Option<usize>) {
        let mut paths = std::env::var_os(if cfg!(windows) { "USERPROFILE" } else { "HOME" })
            .map(PathBuf::from)
            .and_then(|home| home.join("Downloads").read_dir().ok())
            .into_iter()
            .flatten()
            .flatten()
            .map(|e| e.path())
            .filter(|p| {
                if folder {
                    return p.is_dir() && !p.is_symlink();
                }
                let ext = p
                    .extension()
                    .unwrap_or_default()
                    .to_string_lossy()
                    .to_ascii_lowercase();
                p.is_file()
                    && !p.is_symlink()
                    && match self.model.guest.as_str() {
                        "switch" => matches!(ext.as_str(), "ips" | "pchtxt" | "zip"),
                        _ => matches!(ext.as_str(), "ips" | "ups" | "bps" | "zip"),
                    }
            })
            .collect::<Vec<_>>();
        paths.sort();
        self.picker = Some(Picker {
            folder,
            replace,
            paths,
        });
        self.focus = None;
        self.note.clear();
    }

    fn import(&mut self, path: &Path) {
        let replace = self.picker.take().and_then(|p| p.replace);
        let name = path.file_name().unwrap_or_default().to_string_lossy();
        let update = replace.is_some() || self.model.rows.iter().any(|r| r.name == name);
        self.note = match self.model.import(path, replace) {
            Ok(()) if update => format!("Updated {name} in place."),
            Ok(()) => format!("Imported {name}."),
            Err(e) => e.to_string(),
        };
        self.focus = None;
    }

    fn pick(&mut self, ui: &mut Ui) {
        let Some(picker) = &self.picker else {
            return;
        };
        let mut choice = None;
        let mut cancel = false;
        well(ui, |ui| {
            let kind = if picker.folder { "folder" } else { "file" };
            ui.label(RichText::new(format!("Downloads / Choose a {kind}")).font(bold(15.)));
            for path in &picker.paths {
                let name = path.file_name().unwrap_or_default().to_string_lossy();
                let tag = if self.model.rows.iter().any(|r| r.name == name) {
                    "Update existing"
                } else if path.join("romfs").is_dir() {
                    "RomFS"
                } else if path
                    .extension()
                    .is_some_and(|s| s.eq_ignore_ascii_case("zip"))
                {
                    "ZIP"
                } else {
                    "Code patch"
                };
                let button = ui
                    .add_sized([ui.available_width(), 44.], egui::Button::new(""))
                    .nav();
                let r = button.rect;
                let text = ui
                    .painter()
                    .layout_no_wrap(name.into_owned(), bold(13.), tone_ink());
                ui.painter()
                    .with_clip_rect(r.shrink2(vec2(12., 0.)).with_max_x(r.right() - 106.))
                    .galley(
                        pos2(r.left() + 12., r.center().y - text.size().y / 2.),
                        text,
                        tone_ink(),
                    );
                ui.painter().text(
                    r.right_center() - vec2(12., 0.),
                    Align2::RIGHT_CENTER,
                    tag,
                    egui::FontId::proportional(12.),
                    tone_mut(),
                );
                if button.clicked() {
                    choice = Some(path.clone());
                }
            }
            cancel = link(ui, "Cancel");
        });
        if cancel {
            self.picker = None;
        }
        if let Some(path) = choice {
            self.import(&path);
        }
    }

    fn row(&mut self, ui: &mut Ui, i: usize, phone: bool) -> std::io::Result<()> {
        let row = &self.model.rows[i];
        let (r, _) = ui.allocate_exact_size(
            vec2(ui.available_width(), if phone { 60. } else { 55. }),
            egui::Sense::hover(),
        );
        let p = ui.painter();
        p.hline(r.x_range(), r.top(), Stroke::new(1., tone_line()));
        let label = r.with_max_x(r.right() - (trailing(phone) - slot(phone)));
        let check = Rect::from_center_size(r.left_center() + vec2(15., 0.), Vec2::splat(22.));
        if row.enabled {
            p.rect_filled(check, 2, tone_accent());
            p.line_segment(
                [
                    check.center() + vec2(-6., 0.),
                    check.center() + vec2(-2., 4.),
                ],
                Stroke::new(2.8, tone_paper()),
            );
            p.line_segment(
                [
                    check.center() + vec2(-2., 4.),
                    check.center() + vec2(6., -5.),
                ],
                Stroke::new(2.8, tone_paper()),
            );
        } else {
            if DARK.get() {
                p.rect_filled(check, 2, Color32::from_gray(59));
            }
            p.rect_stroke(
                check,
                2,
                Stroke::new(1., tone_mut()),
                egui::StrokeKind::Inside,
            );
        }
        let mut note = if row.code {
            "Code patch, applied when the game is built"
        } else {
            "Files loaded when the game starts"
        }
        .to_owned();
        if row.revision > 1 {
            note.push_str(&format!(" · Revision {}", row.revision));
        }
        let clipped = p.with_clip_rect(label.intersect(ui.clip_rect()));
        clipped.text(
            label.left_center() + vec2(36., -9.),
            Align2::LEFT_CENTER,
            &row.name,
            egui::FontId::proportional(13.),
            tone_ink(),
        );
        clipped.text(
            label.left_center() + vec2(36., 10.),
            Align2::LEFT_CENTER,
            note,
            egui::FontId::proportional(12.),
            tone_mut(),
        );
        let mut event = button(ui, label, &row.name, Role::Toggle).then_some(0);
        let last = self.model.rows.len();
        if let Some(k) = controls(ui, r, phone, (i != 0, i + 1 != last)) {
            event = Some(k);
        }
        if let Some(k) = event {
            self.note.clear();
            self.bundled_focus = None;
            self.focus = if k == 3 && self.focus != Some(i) {
                Some(i)
            } else {
                None
            };
            match k {
                0 => self.model.toggle(i)?,
                1 => self.model.move_to(i, i - 1)?,
                2 => self.model.move_to(i, i + 1)?,
                _ => {}
            }
        }
        if self.focus == Some(i) {
            let (mut remove, mut earlier, mut later) = (false, false, false);
            let last = self.model.rows.len();
            ui.horizontal_wrapped(|ui| {
                ui.add_space(33.);
                ui.spacing_mut().button_padding = vec2(10., 4.);
                ui.spacing_mut().item_spacing = vec2(6., 6.);
                if phone {
                    ui.add_enabled_ui(i != 0, |ui| earlier = small(ui, "Move earlier", tone_ink()));
                    ui.add_enabled_ui(i + 1 != last, |ui| {
                        later = small(ui, "Move later", tone_ink())
                    });
                }
                if small(ui, "Import newer copy", tone_ink()) {
                    self.choose(self.model.rows[i].source.is_dir(), Some(i));
                }
                remove = small(ui, "Remove from project", tone_error());
            });
            ui.add_space(8.);
            if earlier {
                self.model.move_to(i, i - 1)?;
                self.focus = Some(i - 1);
            } else if later {
                self.model.move_to(i, i + 1)?;
                self.focus = Some(i + 1);
            }
            if remove {
                self.model.remove(i)?;
                self.focus = None;
                self.picker = None;
                self.note = "Removed from this project. Original files kept.".into();
            }
        }
        Ok(())
    }

    pub fn show(&mut self, ui: &mut Ui, phone: bool, dropped: &[Option<PathBuf>]) {
        if let Some(id) = self.restore.take() {
            super::navigation::restore(ui.ctx(), id);
        }
        if self.options.is_some() {
            return self.options_screen(ui, phone);
        }
        ui.spacing_mut().button_padding = vec2(10., 6.);
        ui.spacing_mut().item_spacing = vec2(6., 8.);
        ui.label(RichText::new("Mods").font(bold(options_ui::title_size(phone))));
        ui.label(RichText::new(&self.title).color(tone_mut()));
        ui.add_space(16.);
        let switch = self.model.guest == "switch";
        ui.horizontal_wrapped(|ui| {
            if action(ui, "+ Import file") {
                self.choose(false, None);
            }
            if switch && action(ui, "+ Import folder") {
                self.choose(true, None);
            }
        });
        ui.label(
            RichText::new(if switch {
                "IPS or PCHTXT files · Atmosphère or Ryujinx folders"
            } else {
                "IPS, UPS or BPS"
            })
            .small()
            .color(tone_mut()),
        );
        if let [Some(path)] = dropped {
            self.import(path);
        }
        self.pick(ui);
        if !self.note.is_empty() {
            ui.label(RichText::new(&self.note).small().color(tone_mut()));
        }
        ui.add_space(6.);
        let count = self.model.rows.iter().filter(|r| r.enabled).count()
            + self.catalog.iter().filter(|m| self.on(m)).count();
        let line = ui.label(RichText::new("Load order").font(bold(15.))).rect;
        ui.painter().text(
            pos2(ui.max_rect().right(), line.center().y),
            Align2::RIGHT_CENTER,
            format!("{count} enabled · First to last"),
            egui::FontId::proportional(12.),
            tone_mut(),
        );
        ui.scope(|ui| {
            ui.spacing_mut().item_spacing.y = 0.;
            self.bundled_rows(ui, phone);
            for i in 0..self.model.rows.len() {
                if i >= self.model.rows.len() {
                    break;
                }
                if let Err(e) = ui.push_id(i, |ui| self.row(ui, i, phone)).inner {
                    self.note = e.to_string();
                }
            }
        });
        well(ui, |ui| {
            let (heading, detail) = self.summary();
            ui.label(RichText::new(heading).font(bold(15.)));
            let changes = self.changes();
            if !changes.is_empty() {
                ui.label(RichText::new(changes).small().color(tone_mut()));
            }
            ui.label(RichText::new(detail).small().color(tone_mut()));
        });
        ui.add_space(10.);
        if link(ui, "Discard changes") {
            self.focus = None;
            self.picker = None;
            self.note = self
                .model
                .save(self.live.clone())
                .err()
                .map(|e| e.to_string())
                .unwrap_or_default();
        }
    }
}
