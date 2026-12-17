use crate::library::{Entry, LibrarySource, LibraryView};
use crate::queue::{QueueEvent, QueueSink};
use egui::{Align, Color32, Context, Key, RichText, Sense, Vec2};
use std::sync::Arc;

/// Window width in points below which the header collapses.
pub const NARROW_WIDTH: f32 = 520.0;

// Each native launcher window paints on its event-loop thread.
thread_local! { static DARK:std::cell::Cell<bool>=const {std::cell::Cell::new(false)}; }
fn tone_accent() -> Color32 {
    if crate::ui::DARK.get() {
        Color32::from_rgb(138, 180, 255)
    } else {
        Color32::from_rgb(0x2f, 0x62, 0xd0)
    }
}
fn tone_paper() -> Color32 {
    if crate::ui::DARK.get() {
        Color32::from_rgb(27, 29, 34)
    } else {
        Color32::WHITE
    }
}
fn tone_ink() -> Color32 {
    if crate::ui::DARK.get() {
        Color32::from_rgb(255, 255, 255)
    } else {
        Color32::from_rgb(0x14, 0x16, 0x1a)
    }
}
fn tone_mut() -> Color32 {
    if crate::ui::DARK.get() {
        Color32::from_rgb(171, 178, 191)
    } else {
        Color32::from_rgb(0x5b, 0x62, 0x70)
    }
}
fn tone_line() -> Color32 {
    if crate::ui::DARK.get() {
        Color32::from_rgb(73, 79, 91)
    } else {
        Color32::from_rgb(0xc4, 0xc9, 0xd2)
    }
}
fn tone_soft() -> Color32 {
    if crate::ui::DARK.get() {
        Color32::from_rgb(43, 46, 53)
    } else {
        Color32::from_rgb(0xe4, 0xe7, 0xed)
    }
}

#[test]
fn dark_palette_applies_to_the_shell_and_text() {
    let ctx = egui::Context::default();
    let mut launcher = Launcher {
        dark: true,
        ..Default::default()
    };
    let _ = ctx.run_ui(Default::default(), |ui| {
        launcher.show(ui, &(), &mut crate::Recorder::default())
    });
    let frame = ctx.run_ui(Default::default(), |ui| {
        launcher.show(ui, &(), &mut crate::Recorder::default())
    });
    assert!(frame
        .shapes
        .iter()
        .any(|s| matches!(&s.shape,egui::Shape::Rect(r) if r.fill==Color32::from_rgb(27,29,34))));
    assert_eq!(
        ctx.global_style().visuals.override_text_color,
        Some(Color32::WHITE)
    );
}

#[test]
fn dark_empty_library_buttons_use_the_dark_on_accent_color() {
    let ctx = egui::Context::default();
    let mut launcher = Launcher {
        dark: true,
        ..Default::default()
    };
    for _ in 0..2 {
        let frame = ctx.run_ui(Default::default(), |ui| {
            launcher.show(ui, &(), &mut crate::Recorder::default())
        });
        for s in frame.shapes {
            if let egui::Shape::Text(t) = s.shape {
                if t.galley.text() == "+ New build" {
                    assert_ne!(
                        t.override_text_color
                            .unwrap_or(t.galley.job.sections[0].format.color),
                        Color32::WHITE
                    );
                }
            }
        }
    }
}
#[test]
fn dark_builder_does_not_paint_a_light_step_rail() {
    let ctx = egui::Context::default();
    let mut app = Launcher {
        dark: true,
        source: Some(Default::default()),
        ..Default::default()
    };
    let _ = ctx.run_ui(Default::default(), |ui| {
        app.show(ui, &(), &mut crate::Recorder::default())
    });
    let frame = ctx.run_ui(Default::default(), |ui| {
        app.show(ui, &(), &mut crate::Recorder::default())
    });
    assert!(!frame.shapes.iter().any(
        |s| matches!(&s.shape,egui::Shape::Rect(r) if r.fill==Color32::from_rgb(247,248,250))
    ));
}

/// Launcher theme: paper card, 8px radius controls, 15px text.
pub fn apply_theme(ctx: &Context) {
    let mut v = if DARK.get() {
        egui::Visuals::dark()
    } else {
        egui::Visuals::light()
    };
    v.panel_fill = tone_paper();
    v.window_fill = tone_paper();
    v.extreme_bg_color = tone_paper();
    v.faint_bg_color = tone_soft();
    v.override_text_color = Some(tone_ink());
    v.selection.bg_fill = tone_accent().gamma_multiply(0.3);
    v.selection.stroke = egui::Stroke::new(1.0, tone_accent());
    let r = egui::CornerRadius::same(8);
    let w = &mut v.widgets;
    for (x, fill) in [
        (&mut w.inactive, tone_paper()),
        (&mut w.hovered, tone_paper()),
        (&mut w.active, tone_soft()),
        (&mut w.noninteractive, tone_paper()),
    ] {
        x.corner_radius = r;
        x.bg_fill = fill;
        x.weak_bg_fill = fill;
        x.bg_stroke = egui::Stroke::new(1.0, tone_line());
        x.fg_stroke = egui::Stroke::new(1.0, tone_ink());
    }
    w.hovered.bg_stroke = egui::Stroke::new(1.0, tone_accent());
    ctx.set_visuals_of(egui::Theme::Light, v.clone());
    ctx.set_visuals_of(egui::Theme::Dark, v);
    ctx.set_theme(if DARK.get() {
        egui::ThemePreference::Dark
    } else {
        egui::ThemePreference::Light
    });
    ctx.global_style_mut(|st| {
        st.spacing.item_spacing = Vec2::new(12.0, 12.0);
        st.spacing.button_padding = Vec2::new(13.0, 9.0);
        st.spacing.interact_size.y = 40.0;
        st.text_styles
            .insert(egui::TextStyle::Body, egui::FontId::proportional(15.0));
        st.text_styles
            .insert(egui::TextStyle::Button, egui::FontId::proportional(15.0));
        st.text_styles
            .insert(egui::TextStyle::Small, egui::FontId::proportional(13.0));
    });
}

fn bold(size: f32) -> egui::FontId {
    egui::FontId::new(size, egui::FontFamily::Name("heading".into()))
}

fn install_fonts(ctx: &Context) {
    let mut fonts = egui::FontDefinitions::default();
    let mut names = fonts.families[&egui::FontFamily::Proportional].clone();
    // Resolve the platform face once. Fall back to the bundled fonts without fontconfig.
    // Tests use the bundled fonts so measured layouts match on every host.
    if let Some(bytes) = (!cfg!(test))
        .then(|| {
            relift_proc::command("fc-match")
                .args(["-f", "%{file}", "Noto Sans:bold"])
                .output()
                .ok()
                .filter(|o| o.status.success())
                .and_then(|o| std::fs::read(String::from_utf8(o.stdout).ok()?).ok())
        })
        .flatten()
    {
        fonts
            .font_data
            .insert("heading".into(), egui::FontData::from_owned(bytes).into());
        names.insert(0, "heading".into());
    }
    fonts
        .families
        .insert(egui::FontFamily::Name("heading".into()), names);
    ctx.set_fonts(fonts);
}

// assets/relift.svg's lift path, partitioned into convex sections, and its reflected compile path.
fn mark(p: &egui::Painter, c: egui::Pos2, side: f32) {
    for (sign, color) in [
        (1., tone_accent()),
        (
            -1.,
            if DARK.get() {
                Color32::from_rgb(94, 234, 212)
            } else {
                Color32::from_rgb(15, 118, 110)
            },
        ),
    ] {
        let point = |x: f32, y: f32| c + egui::vec2((x - 16.) * sign, y - 16.) * (side / 32.);
        for (x, y, r, b) in [
            (1., 22., 8., 25.),
            (5., 20., 8., 22.),
            (5., 17., 12., 20.),
            (9., 15., 12., 17.),
            (9., 12., 12., 15.),
        ] {
            p.rect_filled(egui::Rect::from_two_pos(point(x, y), point(r, b)), 0, color);
        }
        p.add(egui::Shape::convex_polygon(
            vec![
                point(12., 9.),
                point(15., 6.),
                point(15., 15.),
                point(12., 15.),
            ],
            color,
            egui::Stroke::NONE,
        ));
    }
}

fn gear(p: &egui::Painter, c: egui::Pos2) {
    gear_in(p, c, tone_ink());
}
fn gear_in(p: &egui::Painter, c: egui::Pos2, color: Color32) {
    let stroke = egui::Stroke::new(1.6, color);
    let ring = (0..8)
        .flat_map(|i| {
            [(-0.25, 8.), (-0.17, 10.7), (0.17, 10.7), (0.25, 8.)]
                .map(|(a, r)| c + Vec2::angled(i as f32 * std::f32::consts::FRAC_PI_4 + a) * r)
        })
        .collect();
    p.add(egui::Shape::closed_line(ring, stroke));
    p.circle_stroke(c, 3.5, stroke);
}
fn download(p: &egui::Painter, c: egui::Pos2, scale: f32, percent: Option<u64>) {
    let v = |x, y| c + egui::vec2(x, y) * scale;
    let s = egui::Stroke::new(1.5 * scale, tone_accent());
    p.circle_stroke(
        c,
        10. * scale,
        egui::Stroke::new(s.width, Color32::from_rgb(201, 215, 247)),
    );
    if let Some(end) = percent.filter(|n| *n > 0) {
        let arc = (0..=end)
            .map(|n| {
                let (x, y) = (std::f32::consts::TAU * n as f32 / 100.).sin_cos();
                v(10. * x, -10. * y)
            })
            .collect();
        p.add(egui::Shape::line(arc, s));
    } else {
        p.circle_filled(v(0., -10.), scale, tone_accent());
    }
    p.line_segment([v(0., -6.), v(0., 3.)], s);
    p.add(egui::Shape::line(
        vec![v(-4., -1.), v(0., 3.), v(4., -1.)],
        s,
    ));
    p.line_segment([v(-4., 5.), v(4., 5.)], s);
}
fn glyph(p: &egui::Painter, c: egui::Pos2, view: LibraryView) {
    let s = egui::Stroke::new(1.4, tone_accent());
    let square = |x, y, size| {
        p.rect_stroke(
            egui::Rect::from_center_size(c + egui::vec2(x, y), Vec2::splat(size)),
            0,
            s,
            egui::StrokeKind::Middle,
        )
    };
    match view {
        LibraryView::Grid => {
            for x in [-4., 4.] {
                for y in [-4., 4.] {
                    square(x, y, 5.5);
                }
            }
        }
        LibraryView::List => {
            for y in [-5., 0., 5.] {
                p.hline(c.x - 6.5..=c.x + 6.5, c.y + y, s);
            }
        }
        LibraryView::Details => {
            for y in [-4., 4.] {
                square(-5., y, 3.5);
                for (dy, w) in [(-1., 7.), (2., 4.)] {
                    p.hline(c.x - 1.0..=c.x + w, c.y + y + dy, s);
                }
            }
        }
    }
}
fn button(ui: &mut egui::Ui, r: egui::Rect, label: &str, role: Role) -> bool {
    let response = ui
        .interact(r, ui.make_persistent_id((role, label)), Sense::click())
        .on_hover_text(label)
        .on_hover_cursor(egui::CursorIcon::PointingHand);
    if response.hovered() || response.has_focus() {
        ui.painter().rect_stroke(
            r.expand(1.),
            8,
            egui::Stroke::new(1., tone_accent()),
            egui::StrokeKind::Outside,
        );
    }
    response.register(role);
    response.clicked()
}
fn paint_cover(ui: &egui::Ui, cover: egui::Rect, lib: &dyn LibrarySource, id: &str) {
    if !ui.is_rect_visible(cover) {
        return;
    }
    ui.painter().rect_filled(cover, 8, tone_soft());
    let Some(image) = lib.artwork(id) else {
        // Keep the same square-on-portrait treatment as a square game icon.
        let panel = egui::Rect::from_center_size(cover.center(), Vec2::splat(cover.width()));
        ui.painter().rect_filled(panel, 0, tone_paper());
        mark(ui.painter(), panel.center(), panel.width() * 0.48);
        return;
    };
    type Covers =
        egui::cache::FramePublisher<egui::Id, (Arc<egui::ColorImage>, egui::TextureHandle)>;
    let key = ui.make_persistent_id(("cover", id));
    let ctx = ui.ctx();
    let cached = ctx.memory_mut(|m| {
        m.caches
            .cache::<Covers>()
            .get(&key)
            .filter(|(source, _)| Arc::ptr_eq(source, &image))
            .map(|(_, texture)| texture.clone())
    });
    let texture =
        cached.unwrap_or_else(|| ctx.load_texture(id, image.clone(), egui::TextureOptions::LINEAR));
    let size = texture.size_vec2();
    let scaled = size * (cover.size() / size).min_elem();
    let fitted = egui::Rect::from_center_size(cover.center(), scaled);
    let radius = if fitted.size() == cover.size() { 8 } else { 0 };
    let uv = egui::Rect::from_min_max(egui::Pos2::ZERO, egui::pos2(1., 1.));
    ui.painter().add(
        egui::epaint::RectShape::filled(fitted, radius, Color32::WHITE)
            .with_texture(texture.id(), uv),
    );
    ctx.memory_mut(|m| m.caches.cache::<Covers>().set(key, (image, texture)));
}

// Balance two complete lines by measured width. Longer titles keep egui's ellipsis.
fn balanced_title(p: &egui::Painter, title: &str, font: &egui::FontId, width: f32) -> String {
    let measure = |s: &str| {
        p.layout_no_wrap(s.to_owned(), font.clone(), tone_ink())
            .size()
            .x
    };
    if measure(title) <= width || title.contains('\n') || title.len() > 256 {
        return title.into();
    }
    title
        .match_indices(' ')
        .filter_map(|(n, _)| {
            let (a, b) = title.split_at(n);
            let (a, b) = (a.trim_end(), b.trim_start());
            let (left, right) = (measure(a), measure(b));
            (left.max(right) <= width).then_some(((left - right).abs(), a, b))
        })
        .min_by(|a, b| a.0.total_cmp(&b.0))
        .map_or_else(|| title.to_owned(), |(_, a, b)| format!("{a}\n{b}"))
}

type Action = (&'static str, fn(String) -> QueueEvent);
const ACTIONS: [Action; 4] = [
    ("Program settings", QueueEvent::GameSettings),
    ("Mods", QueueEvent::Mods),
    ("Build settings", QueueEvent::BuildSettings),
    ("Runtime", QueueEvent::Runtime),
];

#[test]
fn executable_actions_use_program_settings_without_changing_the_actions() {
    assert_eq!(ACTIONS[0].0, "Program settings");
    assert!(matches!(
        (ACTIONS[0].1)("example".into()),
        QueueEvent::GameSettings(_)
    ));
}

mod components_view;
pub(crate) mod gamepad;
mod hints;
mod keyboard;
mod mods_view;
pub use gamepad::Gamepads;
mod navigation;
pub use navigation::Navigate;
use navigation::{Register, Role};
mod addons_view;
mod preferences;
mod updates;
#[cfg(target_os = "linux")]
pub(crate) use upgrade_view::update_receipt;
mod upgrade_view;
pub use settings_view::default_components_root;
mod queue_view;
mod resources_view;
mod settings_view;

pub(crate) fn game_profile(id: &str) -> Option<std::path::PathBuf> {
    if id.is_empty() || !id.bytes().all(|b| b.is_ascii_hexdigit()) {
        return None;
    }
    Some(
        settings_view::data_dir()?
            .join("launcher-profiles")
            .join(id),
    )
}
mod source_view;

pub struct Launcher {
    upgrade: crate::upgrade::Updates,
    check_updates: bool,
    update_from_start: bool,
    pub dark: bool,
    updates: updates::Updates,
    source: Option<source_view::SourceView>,
    builds: std::collections::VecDeque<source_view::SourceView>,
    /// The relift binary (`--cli`); the Settings step reads its schema.
    pub relift: Option<std::path::PathBuf>,
    /// Where new projects are created: the first scanned library path.
    pub library_root: Option<std::path::PathBuf>,
    pub view: LibraryView,
    pub search: String,
    pub selected: usize,
    expanded: Option<String>,
    action: usize,
    /// The Queue screen is showing (the header's Queue button opens it).
    queue_open: bool,
    preferences_open: bool,
    defaults: preferences::BuildDefaults,
    draft: Option<preferences::Draft>,
    addons: addons_view::Addons,
    #[cfg(target_os = "linux")]
    appimage: Option<preferences::appimage::AppImage>,
    queue_view: queue_view::QueueView,
    /// Downloads, installed components and version pins (the Activity tabs).
    pub components: crate::manager::Manager,
}

impl Default for Launcher {
    fn default() -> Self {
        Self {
            upgrade: crate::upgrade::Updates::new(std::path::PathBuf::new(), None),
            check_updates: false,
            update_from_start: false,
            dark: false,
            updates: Default::default(),
            source: None,
            builds: Default::default(),
            relift: None,
            library_root: None,
            view: LibraryView::Grid,
            search: String::new(),
            selected: 0,
            expanded: None,
            action: 0,
            queue_open: false,
            preferences_open: false,
            defaults: Default::default(),
            draft: None,
            addons: Default::default(),
            #[cfg(target_os = "linux")]
            appimage: preferences::appimage::AppImage::running(),
            queue_view: Default::default(),
            components: Default::default(),
        }
    }
}

impl Launcher {
    pub fn show(
        &mut self,
        root: &mut egui::Ui,
        lib: &dyn LibrarySource,
        queue: &mut dyn QueueSink,
    ) {
        let ctx = root.ctx().clone();
        let ctx = &ctx;
        if !self.preferences_open {
            self.draft = None;
        }
        let focus = navigation::begin(ctx, self.selected);
        let shortcuts = root.is_enabled()
            && !keyboard::active(ctx)
            && ctx.current_pass_index() == 0
            && !egui::Popup::is_any_open(ctx)
            && !self.queue_view.confirming()
            && !self.confirming_uninstall()
            && !self.source.as_ref().is_some_and(|s| s.confirming());
        if shortcuts {
            let pressed = |k| ctx.input(|i| i.key_pressed(k));
            if pressed(Key::F2) {
                self.queue_open = false;
                self.preferences_open = true;
                queue.send(QueueEvent::OpenSettings);
            } else if self.queue_open && (pressed(Key::PageUp) || pressed(Key::PageDown)) {
                self.queue_view.switch(pressed(Key::PageDown));
                navigation::focus_tab(ctx);
            } else if pressed(Key::PageDown) {
                self.queue_open = true;
                self.queue_view.open_tab(components_view::Tab::Queue);
                queue.send(QueueEvent::OpenQueue);
            } else if !self.preferences_open
                && !self.queue_open
                && self.source.is_none()
                && (pressed(Key::PageUp)
                    || ctx.input(|i| i.modifiers.command && i.key_pressed(Key::N)))
            {
                self.source = Some(Default::default());
            }
        }
        self.components.tick();
        self.check_releases(ctx, queue.pending() > 0 || queue.playing());
        if self.components.checking() || self.components.queue().unfinished() > 0 {
            ctx.request_repaint_after(std::time::Duration::from_millis(100));
        }
        let mut entries: Vec<Entry> = Vec::new();
        if self.source.is_none() {
            entries = lib
                .entries()
                .into_iter()
                .filter(|e| {
                    self.search.is_empty()
                        || e.title.to_lowercase().contains(&self.search.to_lowercase())
                })
                .collect();

            self.updates.tick(
                ctx,
                lib,
                &entries,
                self.relift.as_deref(),
                &self.components,
                queue,
            );
            self.selected = self.selected.min(entries.len().saturating_sub(1));
            if let Some(id) = &self.expanded {
                if let Some(index) = entries.iter().position(|entry| &entry.id == id) {
                    self.selected = index;
                } else {
                    self.expanded = None;
                }
            }
            if shortcuts && !self.preferences_open && !self.queue_open {
                if ctx.input(|i| i.key_pressed(Key::Escape)) {
                    if self.expanded.take().is_none() {
                        self.search.clear();
                    }
                } else if matches!(focus, Some(Role::Title(_) | Role::Menu))
                    && ctx.input(|i| i.key_pressed(Key::X))
                {
                    if let Some(entry) = entries.get(self.selected) {
                        self.toggle_menu(self.selected, entry);
                    }
                } else if DARK.replace(self.dark) != self.dark {
                    apply_theme(ctx);
                }
                if ctx.cumulative_pass_nr() == 0 {
                    self.keys(ctx, &entries, queue);
                }
            }
        }
        if DARK.replace(self.dark) != self.dark {
            apply_theme(ctx);
        }
        if ctx.cumulative_pass_nr() == 0 {
            navigation::install(ctx);
            install_fonts(ctx);
            apply_theme(ctx);
            ctx.request_discard("load launcher fonts");
            return;
        }

        let narrow = root.available_width() < NARROW_WIDTH;
        let frame = egui::Frame::new().fill(tone_paper());
        egui::CentralPanel::default().frame(frame).show(root, |ui| {
            let mut viewport = ui.max_rect();
            navigation::footer(
                ui,
                &mut viewport,
                self.source.is_none() && !self.queue_open && !self.preferences_open,
                self.queue_open,
            );
            let p = ui.painter().clone();
            let overlay = self.queue_open || self.preferences_open;
            let h: f32 = if narrow { 57. } else { 65. } - if overlay { 4. } else { 0. };
            let mid = viewport.top() + h.floor() / 2. + 0.5;
            let line = viewport.top() + h;
            p.hline(viewport.x_range(), line, egui::Stroke::new(1., tone_line()));
            let left = viewport.left();
            let right = viewport.right();
            let at = |x| egui::pos2(x, mid);
            mark(
                &p,
                at(left + if narrow { 20. } else { 31. }),
                if narrow { 26. } else { 32. },
            );
            let building = self.source.is_some() || overlay;
            if !building || !narrow {
                p.text(
                    at(left + if narrow { 37. } else { 56. }),
                    egui::Align2::LEFT_CENTER,
                    "relift",
                    bold(15.),
                    tone_ink(),
                );
            }
            if overlay {
                let back = egui::Rect::from_center_size(
                    at(left + if narrow { 62. } else { 130. }),
                    egui::vec2(84., 40.),
                );
                p.text(
                    back.center(),
                    egui::Align2::CENTER_CENTER,
                    "‹ Back",
                    egui::FontId::proportional(if narrow { 13. } else { 14. }),
                    tone_ink(),
                );
                let confirming = self.queue_view.confirming() || self.confirming_uninstall();
                if button(ui, back, "Back", Role::Header)
                    || (ui.is_enabled()
                        && !confirming
                        && !egui::Popup::is_any_open(ctx)
                        && ctx.input(|i| i.key_pressed(Key::Escape)))
                {
                    if self.queue_open {
                        self.queue_open = false;
                        if !self.preferences_open {
                            return;
                        }
                    } else if self.updates.runtime.take().is_some()
                        || self.updates.graphics.take().is_some()
                    {
                        self.preferences_open = false;
                        return;
                    } else if self.upgrade.open {
                        self.upgrade.open = false;
                        if std::mem::take(&mut self.update_from_start) {
                            self.preferences_open = false;
                            return;
                        }
                    } else if self.addons.back() {
                        if !self.addons.open {
                            if let Some(id) =
                                ctx.data(|d| d.get_temp::<egui::Id>(egui::Id::new("addon-tile")))
                            {
                                navigation::restore(ctx, id);
                            }
                        }
                    } else {
                        self.preferences_open = false;
                        return;
                    }
                }
                let body = egui::Rect::from_min_max(egui::pos2(left, line + 1.), viewport.max);
                if !self.queue_open {
                    self.preferences(ui, body);
                    return;
                }
                let games: Vec<String> = lib.entries().into_iter().map(|e| e.title).collect();
                match self
                    .queue_view
                    .show(ui, body, queue, &mut self.components, &games)
                {
                    Some(queue_view::Outcome::NewBuild) => {
                        self.queue_open = false;
                        if let Some(old) = self
                            .source
                            .take()
                            .filter(source_view::SourceView::submitted)
                        {
                            self.builds.push_front(old);
                        }
                        self.source = Some(Default::default());
                    }
                    Some(queue_view::Outcome::Details(id)) => {
                        let at = self.builds.iter().position(|b| b.job_id() == Some(id));
                        if self.source.as_ref().and_then(|s| s.job_id()) == Some(id) {
                            self.queue_open = false;
                        } else if let Some(view) = at.and_then(|i| self.builds.remove(i)) {
                            self.queue_open = false;
                            if let Some(old) = self.source.replace(view) {
                                self.builds.push_back(old);
                            }
                        }
                    }
                    None => {}
                }
                if !self.queue_open {
                    self.preferences_open = false;
                }
                return;
            }
            if building {
                let back = egui::Rect::from_center_size(
                    at(left + if narrow { 78. } else { 150. }),
                    egui::vec2(84., 40.),
                );
                // Left-aligned just after the brand, so a game's title never runs under it.
                p.text(
                    back.center() - egui::vec2(23., 0.),
                    egui::Align2::LEFT_CENTER,
                    format!(
                        "‹ {}",
                        self.source
                            .as_ref()
                            .and_then(|s| s.back_label())
                            .unwrap_or_else(|| "Library".into())
                    ),
                    bold(14.),
                    tone_mut(),
                );
                if button(ui, back, "Library", Role::Header)
                    || (ui.is_enabled()
                        && ctx.input(|i| i.key_pressed(Key::Escape))
                        && !self
                            .source
                            .as_ref()
                            .is_some_and(|s| s.confirming() || s.can_go_back())
                        && !egui::Popup::is_any_open(ctx))
                {
                    if self.source.as_mut().is_some_and(|s| s.up()) {
                        return;
                    }
                    if self.source.as_ref().is_some_and(|s| s.project_mods()) {
                        self.source = None;
                        self.expanded = self.updates.take_return();
                        return;
                    }
                    if let Some(source) = self.source.take().filter(|source| source.submitted()) {
                        self.builds.push_front(source);
                    }
                    return;
                }
            }
            let (settings, q, new) = if building && narrow {
                (right - 77., right - 29., 0.)
            } else if building {
                (right - 138., right - 61., 0.)
            } else if narrow {
                (right - 125., right - 77., right - 29.)
            } else {
                (right - 246., right - 169., right - 64.5)
            };
            let count = self.components.queue().unfinished();
            let pct = (count > 0).then(|| self.components.totals()).and_then(|t| {
                t.size
                    .filter(|s| *s > 0)
                    .map(|s| components_view::percent(t.got, s))
            });
            let label = match (count, pct) {
                (0, _) => "Queue".to_owned(),
                (_, None) => format!("Queue · {count}"),
                (_, Some(pct)) => format!("Queue · {count} · {pct}%"),
            };
            let extra = if narrow || count == 0 {
                0.
            } else {
                p.layout_no_wrap(label.clone(), bold(13.), tone_accent())
                    .size()
                    .x
                    - 40.
            };
            let settings = settings - extra;
            let q = q - extra / 2.;
            gear(&p, at(settings));
            if self.upgrade.offer.is_some()
                && matches!(
                    self.upgrade.state,
                    crate::upgrade::Phase::Offer
                        | crate::upgrade::Phase::Failed
                        | crate::upgrade::Phase::Ready
                )
            {
                p.circle_filled(at(settings) + egui::vec2(12., -12.), 4.5, tone_accent());
            }
            if button(
                ui,
                egui::Rect::from_center_size(at(settings), Vec2::splat(44.)),
                "App settings",
                Role::Header,
            ) {
                self.preferences_open = true;
                queue.send(QueueEvent::OpenSettings);
                return;
            }
            let qr = egui::Rect::from_center_size(
                at(q),
                if narrow {
                    Vec2::splat(44.)
                } else {
                    egui::vec2(92. + extra, 40.)
                },
            );
            let nr = egui::Rect::from_center_size(
                at(new),
                if narrow {
                    Vec2::splat(44.)
                } else {
                    egui::vec2(99., 40.)
                },
            );
            if narrow {
                download(&p, at(q), 1.65, pct);
                if !building {
                    p.circle_filled(at(new), 22., tone_accent());
                    for d in [egui::vec2(7., 0.), egui::vec2(0., 7.)] {
                        p.line_segment(
                            [at(new) - d, at(new) + d],
                            egui::Stroke::new(2.5, tone_paper()),
                        );
                    }
                }
            } else {
                p.rect_filled(qr, 8, tone_soft());
                download(&p, at(q - 24. - extra / 2.), 1., pct);
                p.text(
                    at(q + 15.),
                    egui::Align2::CENTER_CENTER,
                    label,
                    bold(13.),
                    tone_accent(),
                );
                if !building {
                    p.rect_filled(nr, 8, tone_accent());
                    p.text(
                        at(new),
                        egui::Align2::CENTER_CENTER,
                        "+ New build",
                        bold(13.),
                        tone_paper(),
                    );
                }
            }
            if queue.pending() > 0 {
                p.circle_filled(qr.right_top(), 10., tone_accent());
                p.text(
                    qr.right_top(),
                    egui::Align2::CENTER_CENTER,
                    queue.pending(),
                    bold(11.),
                    tone_paper(),
                );
            }
            if button(ui, qr, "Queue", Role::Header) {
                queue.send(QueueEvent::OpenQueue);
                self.queue_open = true;
                self.queue_view.open_tab(components_view::Tab::Queue);
                return;
            }
            if let Some(source) = &mut self.source {
                source.relift.clone_from(&self.relift);
                source.defaults.clone_from(&self.defaults);
                source.library = self
                    .library_root
                    .clone()
                    .or_else(settings_view::default_library_root);
                source.show(
                    ui,
                    egui::Rect::from_min_max(egui::pos2(left, line), viewport.max),
                    queue,
                    &self.components,
                );
                if std::mem::take(&mut source.components_requested) {
                    self.queue_view.open_tab(components_view::Tab::Get);
                    self.queue_open = true;
                } else if source.open_addons() {
                    self.preferences_open = true;
                    self.addons.open();
                } else if source.closed {
                    self.source = None;
                    // A game's Mods go back to that game, not to the whole Library.
                    self.expanded = self.updates.take_return();
                } else if let Some(new) = source.navigate() {
                    self.builds
                        .push_front(self.source.take().expect("current build"));
                    if new {
                        self.source = Some(Default::default());
                    }
                }
                return;
            }
            if button(ui, nr, "New build", Role::Header) {
                self.source = Some(Default::default());
            }
            let inset = if narrow { 11. } else { 19. };
            let cy = line + if narrow { 32. } else { 36. };
            let seg = egui::Rect::from_min_max(
                egui::pos2(right - inset - if narrow { 130. } else { 227. }, cy - 23.),
                egui::pos2(right - inset, cy + 23.),
            );
            let input = egui::Rect::from_min_max(
                egui::pos2(left + inset, cy - 20.),
                egui::pos2(seg.left() - if narrow { 6. } else { 10. }, cy + 20.),
            );
            if ui
                .put(
                    input,
                    egui::TextEdit::singleline(&mut self.search)
                        .vertical_align(Align::Center)
                        .desired_width(input.width())
                        .hint_text(RichText::new("Search library").color(tone_mut()))
                        .margin(egui::Margin::symmetric(11, 0)),
                )
                .nav_field("Search library", &mut self.search)
                .changed()
            {
                self.expanded = None;
                self.selected = 0;
                ctx.request_repaint();
            }
            p.rect_filled(seg, 9, tone_soft());
            let mut x = seg.left() + 3.;
            for (view, width) in [
                (LibraryView::List, 66.),
                (LibraryView::Details, 86.),
                (LibraryView::Grid, 69.),
            ] {
                let w = if narrow { 124. / 3. } else { width };
                let r = egui::Rect::from_min_size(egui::pos2(x, cy - 20.), egui::vec2(w, 40.));
                let active = view == self.view;
                if active {
                    p.rect_filled(
                        r.translate(egui::vec2(0., 1.5)),
                        8,
                        Color32::from_black_alpha(18),
                    );
                    p.rect_filled(r, 8, tone_paper());
                }
                glyph(
                    &p,
                    egui::pos2(if narrow { r.center().x } else { x + 19. }, cy),
                    view,
                );
                if !narrow {
                    p.text(
                        egui::pos2(x + 34., cy),
                        egui::Align2::LEFT_CENTER,
                        view.label(),
                        bold(12.),
                        if active { tone_accent() } else { tone_ink() },
                    );
                }
                if button(ui, r, view.label(), Role::Button) {
                    self.view = view;
                }
                x += w;
            }
            let focus_margin = if self.view == LibraryView::Grid && !entries.is_empty() {
                2.
            } else {
                0.
            };
            let body = egui::Rect::from_min_max(
                egui::pos2(left + inset, seg.bottom() + 14. - focus_margin),
                viewport.max - egui::vec2(inset, 12.),
            );
            ui.scope_builder(egui::UiBuilder::new().max_rect(body), |ui| {
                if entries.is_empty() {
                    self.empty(ui);
                    return;
                }

                egui::ScrollArea::vertical().show(ui, |ui| match self.view {
                    LibraryView::Grid => {
                        ui.add_space(focus_margin);
                        self.grid(ui, &entries, lib, queue);
                    }
                    LibraryView::List => self.rows(ui, &entries, lib, queue, false),
                    LibraryView::Details => self.rows(ui, &entries, lib, queue, true),
                });
            });
        });
    }

    fn toggle_menu(&mut self, index: usize, entry: &Entry) {
        self.selected = index;
        self.action = 0;
        self.expanded = (self.expanded.as_ref() != Some(&entry.id)).then(|| entry.id.clone());
    }

    fn keys(&mut self, ctx: &Context, entries: &[Entry], queue: &mut dyn QueueSink) {
        let count = entries.len();
        let (right, left, enter) = ctx.input(|i| {
            (
                i.key_pressed(Key::ArrowRight) || i.key_pressed(Key::ArrowDown),
                i.key_pressed(Key::ArrowLeft) || i.key_pressed(Key::ArrowUp),
                i.key_pressed(Key::Enter),
            )
        });
        if ctx.input(|i| i.key_pressed(Key::Escape)) {
            self.expanded = None;
            return;
        }
        if let Some(id) = &self.expanded {
            if ctx.input(|i| i.key_pressed(Key::X)) {
                self.expanded = None;
                return;
            }
            if right {
                self.action = (self.action + 1).min(self.updates.menu(id).len() - 1);
            }
            if left {
                self.action = self.action.saturating_sub(1);
            }
            if enter {
                let menu = self.updates.menu(id);
                let event = menu[self.action.min(menu.len() - 1)].1(id.clone());
                self.project_action(id.clone(), event, queue);
                self.expanded = None;
            }
            return;
        }
        if count > 0 {
            if right {
                self.selected = (self.selected + 1).min(count - 1);
            }
            if left {
                self.selected = self.selected.saturating_sub(1);
            }
            let entry = &entries[self.selected];
            if ctx.input(|i| i.key_pressed(Key::X)) {
                self.toggle_menu(self.selected, entry);
            } else if enter {
                queue.send(QueueEvent::Launch(entry.id.clone()));
            }
        }
    }

    fn empty(&mut self, ui: &mut egui::Ui) {
        ui.add_space(60.0);
        ui.vertical_centered(|ui| {
            ui.label(RichText::new("Your library is empty").font(bold(21.)));
            ui.label(RichText::new("Builds you finish appear here.").color(tone_mut()));
            ui.add_space(8.0);
            if ui
                .add(
                    egui::Button::new(
                        RichText::new("+ New build")
                            .font(bold(13.))
                            .color(tone_paper()),
                    )
                    .fill(tone_accent())
                    .stroke(egui::Stroke::NONE)
                    .min_size(Vec2::new(0.0, 40.0)),
                )
                .nav()
                .clicked()
            {
                self.source = Some(Default::default());
            }
        });
    }

    fn grid(
        &mut self,
        ui: &mut egui::Ui,
        entries: &[Entry],
        lib: &dyn LibrarySource,
        queue: &mut dyn QueueSink,
    ) {
        let narrow = ui.available_width() < NARROW_WIDTH;
        let gap = if narrow { 4. } else { 12. };
        let columns = if narrow {
            3.0
        } else {
            ((ui.available_width() + 12.) / 140.).floor().max(1.)
        };
        let width = ((ui.available_width() + gap) / columns - gap)
            .floor()
            .max(20.);
        let art = (width - 12.).min(116.);
        let height = (art * 4. / 3.).round();
        let cell = Vec2::new(width, height + if narrow { 55. } else { 61. });
        let columns = columns as usize;
        for (row, games) in entries.chunks(columns).enumerate() {
            ui.horizontal_top(|ui| {
                ui.spacing_mut().item_spacing.x = gap;
                for (column, e) in games.iter().enumerate() {
                    let i = row * columns + column;
                    let (_, rect) = ui.allocate_space(cell);
                    let tile = ui
                        .interact(
                            rect,
                            ui.make_persistent_id(("launch", &e.id)),
                            Sense::click(),
                        )
                        .on_hover_cursor(egui::CursorIcon::PointingHand);
                    tile.register(Role::Title(i));
                    if tile.has_focus() {
                        self.selected = i;
                    }
                    if self.expanded.as_ref() == Some(&e.id) || tile.has_focus() {
                        ui.painter().rect_filled(rect, 8., tone_soft());
                    }
                    let sel = i == self.selected;
                    let p = ui.painter();
                    let cover = egui::Rect::from_min_size(
                        rect.min + Vec2::new((width - art) / 2., 0.),
                        Vec2::new(art, height),
                    );
                    paint_cover(ui, cover, lib, &e.id);
                    if sel && !navigation::active(ui.ctx()) {
                        p.rect_stroke(
                            cover,
                            8.,
                            egui::Stroke::new(2., tone_accent()),
                            egui::StrokeKind::Outside,
                        );
                    }
                    let font = bold(if narrow { 11. } else { 12. });
                    let mut text = egui::text::LayoutJob::simple(
                        balanced_title(p, &e.title, &font, width),
                        font,
                        tone_ink(),
                        width,
                    );
                    text.halign = Align::Center;
                    text.wrap.max_rows = 2;
                    let galley = p.layout_job(text);
                    p.galley(
                        rect.center_top() + egui::vec2(0., height + 10.),
                        galley,
                        tone_ink(),
                    );
                    if let Some(label) = self.updates.badge(&e.id) {
                        p.text(
                            rect.center_bottom() - egui::vec2(0., 2.),
                            egui::Align2::CENTER_BOTTOM,
                            label,
                            bold(11.),
                            tone_accent(),
                        );
                    }
                    let side = if narrow { 38. } else { 42. };
                    let menu = egui::Rect::from_min_size(
                        cover.right_top() + egui::vec2(-side - 4., 10.),
                        Vec2::splat(side),
                    );
                    let more = ui
                        .interact(
                            menu,
                            ui.make_persistent_id(("manage", &e.id)),
                            Sense::click(),
                        )
                        .on_hover_cursor(egui::CursorIcon::PointingHand);
                    let active =
                        more.hovered() || more.has_focus() || self.expanded.as_ref() == Some(&e.id);
                    p.circle_filled(
                        menu.center(),
                        side / 2.,
                        if active {
                            tone_accent()
                        } else {
                            Color32::from_rgba_unmultiplied(18, 25, 35, 223)
                        },
                    );
                    for y in [-6.5, 0., 6.5] {
                        p.circle_filled(menu.center() + egui::vec2(0., y), 1.9, Color32::WHITE);
                    }
                    if more.clicked() {
                        self.toggle_menu(i, e);
                    } else if tile.clicked() {
                        self.selected = i;
                        self.expanded = None;
                        queue.send(QueueEvent::Launch(e.id.clone()));
                    }
                }
            });
            if let Some(game) = games.iter().find(|e| self.expanded.as_ref() == Some(&e.id)) {
                self.actions(ui, game, queue);
            }
        }
    }

    fn actions(&mut self, ui: &mut egui::Ui, game: &Entry, queue: &mut dyn QueueSink) {
        egui::Frame::new()
            .fill(tone_soft())
            .corner_radius(8)
            .inner_margin(egui::Margin::symmetric(6, 8))
            .show(ui, |ui| {
                ui.set_min_width(ui.available_width());
                ui.spacing_mut().item_spacing = Vec2::splat(6.);
                let info = if game.detail.is_empty() {
                    game.title.clone()
                } else if ui.available_width() < NARROW_WIDTH {
                    format!("{}\n{}", game.title, game.detail)
                } else {
                    format!("{} · {}", game.title, game.detail)
                };
                ui.label(RichText::new(info).small().color(tone_mut()));
                let reasons = self.updates.reasons(&game.id);
                if !reasons.is_empty() {
                    ui.label(
                        RichText::new(reasons.join(" · "))
                            .small()
                            .color(tone_accent()),
                    );
                }
                ui.horizontal_wrapped(|ui| {
                    ui.spacing_mut().button_padding = egui::vec2(8., 6.);
                    for (i, (name, event)) in self.updates.menu(&game.id).iter().enumerate() {
                        let mut button = egui::Button::new(RichText::new(*name).font(bold(13.)));
                        if self.action == i {
                            button = button.stroke(egui::Stroke::new(1., tone_accent()));
                        }
                        let item = ui.add(button);
                        item.register(Role::Menu);
                        if item.has_focus() {
                            self.action = i;
                        }
                        if item.clicked() {
                            self.project_action(game.id.clone(), event(game.id.clone()), queue);
                            self.expanded = None;
                        }
                    }
                });
            });
    }

    fn rows(
        &mut self,
        ui: &mut egui::Ui,
        entries: &[Entry],
        lib: &dyn LibrarySource,
        queue: &mut dyn QueueSink,
        details: bool,
    ) {
        navigation::rows(ui.ctx());
        let thumb = if details {
            Vec2::new(44., 58.)
        } else {
            Vec2::new(32., 36.)
        };
        ui.spacing_mut().item_spacing = Vec2::ZERO;
        for (i, e) in entries.iter().enumerate() {
            ui.horizontal(|ui| {
                let width = (ui.available_width() - 42.).max(1.);
                let (rect, tile) =
                    ui.allocate_exact_size(Vec2::new(width, thumb.y + 10.), Sense::click());
                let tile = tile.on_hover_cursor(egui::CursorIcon::PointingHand);
                tile.widget_info(|| {
                    egui::WidgetInfo::labeled(egui::WidgetType::Button, true, &e.title)
                });
                let p = ui.painter();
                if tile.has_focus() || tile.hovered() || self.expanded.as_ref() == Some(&e.id) {
                    p.rect_filled(rect, 8., tone_soft());
                }
                let cover = egui::Rect::from_min_size(rect.min + egui::vec2(1., 5.), thumb);
                paint_cover(ui, cover, lib, &e.id);
                let mut text = rect.shrink2(egui::vec2(6., 0.));
                text.min.x = cover.right() + 7.;
                if let Some(label) = self.updates.badge(&e.id) {
                    let badge = p.text(
                        text.right_center(),
                        egui::Align2::RIGHT_CENTER,
                        label,
                        bold(11.),
                        tone_accent(),
                    );
                    text.max.x = badge.left() - 5.;
                }
                let line = |label: &str, baseline, font, color| {
                    let mut job =
                        egui::text::LayoutJob::simple_singleline(label.to_owned(), font, color);
                    job.wrap.max_width = text.width().max(1.);
                    job.wrap.max_rows = 1;
                    let galley = p.layout_job(job);
                    let pos = egui::pos2(
                        text.left(),
                        text.center().y + baseline - galley.size().y / 2.,
                    );
                    p.galley(pos, galley, color);
                };
                if details {
                    line(&e.title, -10., bold(15.), tone_ink());
                    line(
                        &e.detail,
                        11.,
                        egui::FontId::proportional(12.),
                        ui.visuals().weak_text_color(),
                    );
                } else {
                    line(&e.title, 0., bold(14.), tone_ink());
                }
                tile.register(Role::Title(i));
                if tile.has_focus() {
                    self.selected = i;
                }
                if tile.clicked() {
                    self.selected = i;
                    self.expanded = None;
                    queue.send(QueueEvent::Launch(e.id.clone()));
                }
                let more = ui.add_sized([42., 40.], egui::Button::new("").frame(false));
                ui.painter().hline(
                    rect.left()..=more.rect.right(),
                    rect.bottom(),
                    ui.visuals().widgets.noninteractive.bg_stroke,
                );
                for y in [-6.5, 0., 6.5] {
                    ui.painter().circle_filled(
                        more.rect.center() + egui::vec2(0., y),
                        1.9,
                        tone_ink(),
                    );
                }
                if more.on_hover_text("Manage").clicked() {
                    self.toggle_menu(i, e);
                }
            });
            if self.expanded.as_ref() == Some(&e.id) {
                self.actions(ui, e, queue);
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::queue::Recorder;

    fn frame(
        l: &mut Launcher,
        lib: &dyn LibrarySource,
        w: f32,
        q: &mut Recorder,
        events: Vec<egui::Event>,
    ) -> usize {
        let ctx = Context::default();
        let raw = egui::RawInput {
            screen_rect: Some(egui::Rect::from_min_size(
                egui::Pos2::ZERO,
                Vec2::new(w, 600.0),
            )),
            events,
            ..Default::default()
        };
        let out = ctx.run_ui(raw, |ui| l.show(ui, lib, q));
        let mut textures = out.textures_delta;
        textures.clear();
        ctx.tessellate(out.shapes, out.pixels_per_point).len()
    }

    #[test]
    fn down_moves_one_grid_row_not_one_tile() {
        struct Six;
        impl LibrarySource for Six {
            fn entries(&self) -> Vec<Entry> {
                (0..6)
                    .map(|n| Entry {
                        id: n.to_string(),
                        title: n.to_string(),
                        detail: String::new(),
                    })
                    .collect()
            }
        }
        let mut launcher = Launcher::default();
        let mut recorder = Recorder::default();
        let ctx = Context::default();
        for events in [
            vec![],
            vec![key(Key::ArrowDown)],
            vec![],
            vec![key(Key::Enter)],
        ] {
            let raw = egui::RawInput {
                screen_rect: Some(egui::Rect::from_min_size(
                    egui::Pos2::ZERO,
                    Vec2::new(390., 844.),
                )),
                events,
                ..Default::default()
            };
            let _ = ctx.run_ui(raw, |ui| launcher.show(ui, &Six, &mut recorder));
        }
        assert_eq!(recorder.0, vec![QueueEvent::Launch("3".into())]);
    }

    #[test]
    fn activity_shoulders_and_start_work_while_focused() {
        let mut launcher = Launcher::default();
        let mut queue = Recorder::default();
        let ctx = Context::default();
        for (press, title) in [
            (None, "relift"),
            (Some(Key::PageDown), "Activity"),
            (Some(Key::PageUp), "Add more"),
            (Some(Key::F2), "App settings"),
        ] {
            let mut labels = vec![];
            for events in [press.map(key).into_iter().collect(), vec![]] {
                let raw = egui::RawInput {
                    events,
                    ..Default::default()
                };
                labels = ctx
                    .run_ui(raw, |ui| launcher.show(ui, &Two, &mut queue))
                    .shapes
                    .into_iter()
                    .filter_map(|s| match s.shape {
                        egui::Shape::Text(t) => Some(t.galley.text().to_string()),
                        _ => None,
                    })
                    .collect();
            }
            assert!(
                labels.iter().any(|s| s == title),
                "missing {title}: {labels:?}"
            );
        }
    }

    struct Two;
    impl LibrarySource for Two {
        fn entries(&self) -> Vec<Entry> {
            ["a", "b"]
                .iter()
                .map(|t| Entry {
                    id: t.to_string(),
                    title: t.to_string(),
                    detail: String::new(),
                })
                .collect()
        }
    }

    #[test]
    fn grid_fits_shared_art_and_refreshes_on_rescan() {
        struct Library(Arc<egui::ColorImage>);
        impl LibrarySource for Library {
            fn entries(&self) -> Vec<Entry> {
                Two.entries()
            }
            fn artwork(&self, id: &str) -> Option<Arc<egui::ColorImage>> {
                (id == "a").then(|| self.0.clone())
            }
        }
        let ctx = Context::default();
        let mut launcher = Launcher::default();
        let mut render = |lib: &Library| {
            let raw = egui::RawInput {
                screen_rect: Some(egui::Rect::from_min_size(
                    egui::Pos2::ZERO,
                    Vec2::new(1280., 800.),
                )),
                ..Default::default()
            };
            ctx.run_ui(raw, |ui| launcher.show(ui, lib, &mut Recorder::default()))
        };
        let mut lib = Library(Arc::new(egui::ColorImage::filled([64, 64], tone_ink())));
        let first = render(&lib);
        fn art(frame: &egui::FullOutput) -> &egui::epaint::RectShape {
            frame
                .shapes
                .iter()
                .find_map(|shape| match &shape.shape {
                    egui::Shape::Rect(r) if r.brush.is_some() => Some(r),
                    _ => None,
                })
                .expect("first tile must paint the embedded artwork")
        }
        let image = art(&first);
        assert_eq!(image.rect.size(), Vec2::splat(116.));
        assert_eq!(image.rect.center(), egui::pos2(91., 215.5));
        assert_eq!(
            image.brush.as_ref().unwrap().uv,
            egui::Rect::from_min_max(egui::Pos2::ZERO, egui::pos2(1., 1.))
        );
        let uploaded = |frame: &egui::FullOutput| {
            frame
                .textures_delta
                .set
                .iter()
                .any(|(_, d)| d.image.size() == [64, 64])
        };
        assert!(uploaded(&first));
        assert!(!uploaded(&render(&lib)));
        lib.0 = Arc::new(egui::ColorImage::filled([64, 64], tone_paper()));
        assert!(uploaded(&render(&lib)));
        lib.0 = Arc::new(egui::ColorImage::filled([32, 64], tone_ink()));
        let portrait = render(&lib);
        let shape = art(&portrait);
        assert_eq!(shape.rect.size(), Vec2::new(77.5, 155.));
        assert_eq!(shape.rect.center(), image.rect.center());
        launcher.dark = true;
        let dark = ctx.run_ui(Default::default(), |ui| {
            launcher.show(ui, &lib, &mut Recorder::default())
        });
        assert_eq!(
            art(&dark).fill,
            Color32::WHITE,
            "the theme must not tint covers"
        );
        for (view, height) in [(LibraryView::List, 36.), (LibraryView::Details, 58.)] {
            launcher.view = view;
            let frame = ctx.run_ui(Default::default(), |ui| {
                launcher.show(ui, &lib, &mut Recorder::default())
            });
            assert_eq!(art(&frame).rect.size(), Vec2::new(height / 2., height));
        }
    }

    #[test]
    fn manage_click_does_not_launch_filtered_tile() {
        let (launcher, q) = click_filtered(&[egui::pos2(132., 169.)]);
        assert!(q.0.is_empty(), "manage must not launch: {:?}", q.0);
        assert_eq!(launcher.expanded.as_deref(), Some("b"));
    }

    #[test]
    fn tile_and_menu_clicks_send_distinct_filtered_actions() {
        let (_, q) = click_filtered(&[egui::pos2(90., 210.)]);
        assert_eq!(q.0, vec![QueueEvent::Launch("b".into())]);
        let (_, q) = click_filtered(&[egui::pos2(132., 169.), egui::pos2(214., 413.)]);
        assert_eq!(q.0, vec![QueueEvent::BuildSettings("b".into())]);
    }

    fn click_filtered(positions: &[egui::Pos2]) -> (Launcher, Recorder) {
        let ctx = Context::default();
        let mut launcher = Launcher {
            search: "b".into(),
            ..Default::default()
        };
        let mut q = Recorder::default();
        let mut render = |events| {
            let raw = egui::RawInput {
                screen_rect: Some(egui::Rect::from_min_size(
                    egui::Pos2::ZERO,
                    Vec2::new(1280., 800.),
                )),
                events,
                ..Default::default()
            };
            let _ = ctx.run_ui(raw, |ui| launcher.show(ui, &Two, &mut q));
        };
        render(vec![]);
        for &pos in positions {
            render(vec![]);
            for pressed in [true, false] {
                render(vec![
                    egui::Event::PointerMoved(pos),
                    egui::Event::PointerButton {
                        pos,
                        button: egui::PointerButton::Primary,
                        pressed,
                        modifiers: Default::default(),
                    },
                ]);
            }
        }
        (launcher, q)
    }

    #[test]
    fn phone_balances_title_instead_of_orphaning_sequel_number() {
        struct Puyo;
        impl LibrarySource for Puyo {
            fn entries(&self) -> Vec<Entry> {
                vec![Entry {
                    id: "puyo".into(),
                    title: "Puyo Puyo™ Tetris® 2".into(),
                    detail: String::new(),
                }]
            }
        }
        let ctx = Context::default();
        let raw = egui::RawInput {
            screen_rect: Some(egui::Rect::from_min_size(
                egui::Pos2::ZERO,
                Vec2::new(300., 800.),
            )),
            ..Default::default()
        };
        let out = ctx.run_ui(raw, |ui| {
            Launcher::default().show(ui, &Puyo, &mut Recorder::default())
        });
        let title = out
            .shapes
            .iter()
            .find_map(|s| match &s.shape {
                egui::Shape::Text(t) if t.galley.text().starts_with("Puyo") => Some(&t.galley),
                _ => None,
            })
            .unwrap();
        assert_eq!(title.text(), "Puyo Puyo™\nTetris® 2");
    }

    #[test]
    fn new_build_and_escape_restore_filtered_library() {
        let ctx = Context::default();
        let mut launcher = Launcher {
            search: "b".into(),
            view: LibraryView::Details,
            expanded: Some("b".into()),
            ..Default::default()
        };
        let mut q = Recorder::default();
        let mut draw = |events| {
            let raw = egui::RawInput {
                screen_rect: Some(egui::Rect::from_min_size(
                    egui::Pos2::ZERO,
                    Vec2::new(390., 844.),
                )),
                events,
                ..Default::default()
            };
            ctx.run_ui(raw, |ui| launcher.show(ui, &Two, &mut q))
                .shapes
                .into_iter()
                .filter_map(|s| match s.shape {
                    egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
                    _ => None,
                })
                .collect::<Vec<_>>()
        };
        draw(vec![]);
        draw(vec![key(Key::PageUp)]);
        assert!(draw(vec![]).contains(&"Choose a source".to_string()));
        egui::Popup::open_id(&ctx, egui::Id::new("settings-choice"));
        assert!(draw(vec![key(Key::Escape)]).contains(&"Choose a source".to_string()));
        egui::Popup::close_all(&ctx);
        draw(vec![key(Key::Escape)]);
        assert!(draw(vec![]).contains(&"Mods".to_string()));
        assert_eq!(launcher.view, LibraryView::Details);
        assert_eq!(launcher.search, "b");
        assert_eq!(launcher.expanded.as_deref(), Some("b"));
        assert!(q.0.is_empty());
    }

    #[test]
    fn keyboard_can_pick_source_without_launching_a_game() {
        let ctx = Context::default();
        let mut launcher = Launcher {
            selected: 1,
            ..Default::default()
        };
        let mut q = Recorder::default();
        let mut draw = |events| {
            let raw = egui::RawInput {
                events,
                ..Default::default()
            };
            ctx.run_ui(raw, |ui| launcher.show(ui, &Two, &mut q))
                .shapes
                .into_iter()
                .filter_map(|s| match s.shape {
                    egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
                    _ => None,
                })
                .collect::<Vec<_>>()
        };
        draw(vec![]);
        draw(vec![key(Key::PageUp)]);
        draw(vec![]);
        draw(vec![key(Key::Enter)]);
        assert!(draw(vec![]).contains(&"File path".to_string()));
        draw(vec![egui::Event::Text("Cargo.toml".into())]);
        draw(vec![key(Key::Enter)]);
        assert!(draw(vec![]).contains(&"Source system".to_string()));
        draw(vec![key(Key::Escape)]);
        draw(vec![]);
        assert!(launcher.source.is_none());
        assert_eq!(launcher.selected, 1);
        assert!(q.0.is_empty());
    }

    #[test]
    fn app_settings_open_from_f2_without_starting_a_download() {
        for (width, height) in [(1280., 800.), (390., 844.)] {
            let mut launcher = Launcher::default();
            let ctx = Context::default();
            let mut q = Recorder::default();
            let mut frame = |key: Option<Key>| {
                let out = ctx.run_ui(
                    egui::RawInput {
                        screen_rect: Some(egui::Rect::from_min_size(
                            egui::Pos2::ZERO,
                            Vec2::new(width, height),
                        )),
                        events: key
                            .into_iter()
                            .map(|key| egui::Event::Key {
                                key,
                                physical_key: None,
                                pressed: true,
                                repeat: false,
                                modifiers: Default::default(),
                            })
                            .collect(),
                        ..Default::default()
                    },
                    |ui| launcher.show(ui, &Two, &mut q),
                );
                out.shapes
                    .into_iter()
                    .filter_map(|s| match s.shape {
                        egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
                        _ => None,
                    })
                    .collect::<Vec<_>>()
            };
            frame(None);
            frame(Some(Key::F2));
            let labels = frame(None);
            for expected in [
                "App settings",
                "Offline components",
                "Installed components",
                "Simultaneous downloads",
                "Default view",
                "New build defaults",
            ] {
                assert!(
                    labels.iter().any(|l| l == expected),
                    "missing {expected}: {labels:?}"
                );
            }
            frame(Some(Key::Escape));
            assert!(!frame(None).iter().any(|l| l == "App settings"));
            assert!(!launcher.components.checking());
        }
    }

    #[test]
    fn components_from_builder_returns_to_the_same_step() {
        for (width, height) in [(1280., 800.), (390., 844.)] {
            let mut launcher = Launcher::default();
            let ctx = Context::default();
            let mut q = Recorder::default();
            let mut frame = |events| {
                ctx.run_ui(
                    egui::RawInput {
                        events,
                        screen_rect: Some(egui::Rect::from_min_size(
                            egui::Pos2::ZERO,
                            Vec2::new(width, height),
                        )),
                        ..Default::default()
                    },
                    |ui| launcher.show(ui, &Two, &mut q),
                )
                .shapes
                .into_iter()
                .filter_map(|s| match s.shape {
                    egui::Shape::Text(t) => {
                        Some((t.galley.text().to_owned(), t.pos + t.galley.size() * 0.5))
                    }
                    _ => None,
                })
                .collect::<std::collections::BTreeMap<_, _>>()
            };
            frame(vec![]);
            frame(vec![key(Key::PageUp)]);
            let labels = frame(vec![]);
            let pos = labels["Components"];
            assert!(pos.x < 80., "Components starts the builder header: {pos:?}");
            assert!(pos.x < labels["Step 1 of 6"].x);
            for pressed in [true, false] {
                frame(vec![
                    egui::Event::PointerMoved(pos),
                    egui::Event::PointerButton {
                        pos,
                        button: egui::PointerButton::Primary,
                        pressed,
                        modifiers: Default::default(),
                    },
                ]);
            }
            assert!(frame(vec![]).contains_key(crate::manager::NO_INDEX));
            frame(vec![key(Key::Escape)]);
            assert!(frame(vec![]).contains_key("Choose a source"));
            assert!(q.0.is_empty());
        }
    }

    #[test]
    fn activity_header_and_download_controls_fit_both_widths() {
        for (width, height, line, selector_y) in [(1280., 800., 61., 458.), (390., 844., 53., 457.)]
        {
            let mut launcher = Launcher {
                queue_open: true,
                ..Default::default()
            };
            let ctx = Context::default();
            let mut q = Recorder::default();
            let out = ctx.run_ui(
                egui::RawInput {
                    screen_rect: Some(egui::Rect::from_min_size(
                        egui::Pos2::ZERO,
                        Vec2::new(width, height),
                    )),
                    ..Default::default()
                },
                |ui| launcher.show(ui, &Two, &mut q),
            );
            let mut text = std::collections::BTreeMap::new();
            let mut header = None;
            for s in &out.shapes {
                match &s.shape {
                    egui::Shape::Text(t) => {
                        if matches!(
                            t.galley.text(),
                            "+ New build" | "+ Add" | "Get relift and runtimes"
                        ) {
                            assert_eq!(
                                t.galley.rows.len(),
                                1,
                                "{} wraps at {width}",
                                t.galley.text()
                            );
                        }
                        text.insert(t.galley.text(), t.pos.y + t.galley.size().y / 2.);
                    }
                    egui::Shape::LineSegment { points, .. }
                        if points[1].x - points[0].x >= width - 1. =>
                    {
                        header.get_or_insert(points[0].y);
                    }
                    _ => {}
                }
            }
            for label in [
                "Get components",
                "Installed",
                "+ Add",
                "Get relift and runtimes",
                "Simultaneous downloads",
            ] {
                assert!(text.contains_key(label), "{label}: {text:?}");
            }
            assert_eq!(header, Some(line));
            let y = text["Simultaneous downloads"];
            assert!((y - selector_y).abs() < 6., "selector at {y} on {width}");
        }
    }

    #[test]
    fn library_shows_download_count_and_known_progress() {
        let mut launcher = Launcher::default();
        let q = launcher.components.queue();
        let dir = tempfile::tempdir().unwrap();
        // Keep the requests open until the frame has been painted.
        let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
        let socket = listener.local_addr().unwrap();
        for i in 0..3 {
            q.add(crate::downloads::Item {
                name: i.to_string(),
                url: format!("http://{socket}/{i}"),
                size: Some(1024),
                sha256: None,
                mirrors: vec![],
                dest: dir.path().join(i.to_string()),
            });
        }
        let ctx = Context::default();
        let mut events = Recorder::default();
        let out = ctx.run_ui(
            egui::RawInput {
                screen_rect: Some(egui::Rect::from_min_size(
                    egui::Pos2::ZERO,
                    Vec2::new(1280., 800.),
                )),
                ..Default::default()
            },
            |ui| launcher.show(ui, &Two, &mut events),
        );
        assert!(out.shapes.iter().any(
            |s| matches!(&s.shape, egui::Shape::Text(t) if t.galley.text()=="Queue · 3 · 0%")
        ));
    }

    #[test]
    fn default_view_is_grid() {
        assert_eq!(Launcher::default().view, LibraryView::Grid);
    }

    #[test]
    fn empty_state_renders_wide_and_narrow() {
        for w in [900.0, 360.0] {
            let mut q = Recorder::default();
            assert!(frame(&mut Launcher::default(), &(), w, &mut q, vec![]) > 0);
        }
    }

    fn key(k: Key) -> egui::Event {
        egui::Event::Key {
            key: k,
            physical_key: Some(k),
            pressed: true,
            repeat: false,
            modifiers: Default::default(),
        }
    }

    #[test]
    fn filtered_actions_and_launch_target_the_same_game() {
        let mut l = Launcher {
            selected: 1,
            search: "b".into(),
            ..Default::default()
        };
        let mut q = Recorder::default();
        for (index, expected) in [
            QueueEvent::GameSettings("b".into()),
            QueueEvent::Mods("b".into()),
            QueueEvent::BuildSettings("b".into()),
            QueueEvent::Runtime("b".into()),
        ]
        .into_iter()
        .enumerate()
        {
            frame(&mut l, &Two, 900., &mut q, vec![key(Key::X)]);
            assert_eq!(l.expanded.as_deref(), Some("b"));
            assert!(q.0.is_empty());
            for _ in 0..index {
                frame(&mut l, &Two, 900., &mut q, vec![key(Key::ArrowRight)]);
            }
            frame(&mut l, &Two, 900., &mut q, vec![key(Key::Enter)]);
            if matches!(expected, QueueEvent::GameSettings(_)) {
                assert!(l.preferences_open);
                l.preferences_open = false;
                l.updates.graphics = None;
            }
            assert_eq!(q.0, vec![expected]);
            q.0.clear();
        }
        frame(&mut l, &Two, 900., &mut q, vec![key(Key::X)]);
        frame(&mut l, &Two, 900., &mut q, vec![key(Key::Escape)]);
        assert!(l.expanded.is_none());
        frame(&mut l, &Two, 900., &mut q, vec![key(Key::Enter)]);
        assert_eq!(q.0, vec![QueueEvent::Launch("b".into())]);
    }

    #[test]
    #[ignore = "requires RELIFT_BINARY"]
    fn project_menu_opens_mods_and_reviews_a_changed_game() {
        let root = tempfile::tempdir().unwrap();
        let cli = std::path::PathBuf::from(std::env::var_os("RELIFT_BINARY").unwrap());
        let project = root.path().join("test");
        std::fs::create_dir(&project).unwrap();
        crate::fixture_file(
            project.join("relift.toml"),
            b"[game]\nguest='gb'\ntitle='a'\n",
        )
        .unwrap();
        let rom = root.path().join("test.gb");
        crate::fixture_file(&rom, vec![0; 32768]).unwrap();
        let inputs = crate::Inputs::new(&project, "gb", Some(&rom), None, vec![]).unwrap();
        crate::rebuild::Receipt::capture(&cli, &project, inputs)
            .unwrap()
            .publish(&project)
            .unwrap();
        crate::fixture_file(&rom, vec![1; 32768]).unwrap();
        let mut launcher = Launcher {
            relift: Some(cli),
            ..Default::default()
        };
        let mut q = Recorder::default();
        struct Game(std::path::PathBuf);
        impl LibrarySource for Game {
            fn entries(&self) -> Vec<Entry> {
                Two.entries()
            }
            fn project(&self, id: &str) -> Option<std::path::PathBuf> {
                (id == "a").then(|| self.0.clone())
            }
        }
        let game = Game(project);
        frame(&mut launcher, &game, 900., &mut q, vec![key(Key::X)]);
        frame(
            &mut launcher,
            &game,
            900.,
            &mut q,
            vec![key(Key::ArrowRight)],
        );
        frame(&mut launcher, &game, 900., &mut q, vec![key(Key::Enter)]);
        assert!(launcher.source.as_ref().unwrap().project_mods());
        launcher.source = None;
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(5);
        while launcher.updates.reasons("a").is_empty() {
            assert!(std::time::Instant::now() < deadline);
            frame(&mut launcher, &game, 900., &mut q, vec![]);
            std::thread::yield_now();
        }
        frame(&mut launcher, &game, 900., &mut q, vec![key(Key::X)]);
        frame(
            &mut launcher,
            &game,
            900.,
            &mut q,
            vec![key(Key::ArrowRight)],
        );
        frame(
            &mut launcher,
            &game,
            900.,
            &mut q,
            vec![key(Key::ArrowRight), key(Key::Enter)],
        );
        assert_eq!(q.0.last(), Some(&QueueEvent::Rebuild("a".into())));
        assert!(launcher.source.is_some());
    }

    #[test]
    fn arrow_moves_focus_and_enter_launches() {
        let mut l = Launcher::default();
        let mut q = Recorder::default();
        frame(
            &mut l,
            &Two,
            900.0,
            &mut q,
            vec![key(Key::ArrowRight), key(Key::Enter)],
        );
        assert_eq!(l.selected, 1);
        assert_eq!(q.0, vec![QueueEvent::Launch("b".into())]);
    }

    #[test]
    fn all_views_render() {
        for v in LibraryView::ALL {
            let mut l = Launcher {
                view: v,
                ..Default::default()
            };
            assert!(frame(&mut l, &Two, 700.0, &mut Recorder::default(), vec![]) > 0);
        }
    }
}
