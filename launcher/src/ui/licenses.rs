//! App settings → Licenses: independent list/reader scroll regions and stable focus on Back.
use super::{
    bold, mark, navigation, tone_accent, tone_ink, tone_line, tone_mut, tone_paper, tone_soft,
    Navigate, Register, Role,
};
use crate::{
    manager::Manager,
    notices::{File, MISSING},
};
use egui::{
    pos2, vec2, Align2, Color32, FontId, Id, Key, Rect, RichText, ScrollArea, Sense, Stroke,
    StrokeKind, Ui, UiBuilder,
};
use std::sync::OnceLock;

const PHONE: f32 = 650.;
const GPL: &str = include_str!("../../NOTICE");
const COPYING: &str = include_str!("../../COPYING");
const GAME_NOTICES: &str = include_str!(concat!(env!("OUT_DIR"), "/launcher-game-notices.json"));

#[derive(serde::Deserialize)]
struct GameNotice {
    name: String,
    license: String,
    group: Option<String>,
    #[serde(default)]
    links: Vec<(String, String)>,
    files: Vec<File>,
}

fn game_notices() -> &'static [GameNotice] {
    static GAME_NOTICE_LIST: OnceLock<Vec<GameNotice>> = OnceLock::new();
    GAME_NOTICE_LIST
        .get_or_init(|| serde_json::from_str(GAME_NOTICES).expect("generated game notices"))
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
enum Entry {
    Launcher,
    Component(usize),
    Font(usize),
    Game(usize),
}

type Source = (&'static str, &'static str);
type Component = (&'static str, &'static str, &'static str, Source);

const COMPONENTS: &[Component] = &[
    (
        "cli",
        "relift command-line tool",
        "MIT",
        ("relift source", "https://github.com/USA-RedDragon/relift"),
    ),
    (
        "runtime",
        "relift runtime",
        "MIT and third-party terms",
        (
            "relift runtime source",
            "https://github.com/USA-RedDragon/relift/tree/main/runtime",
        ),
    ),
    (
        "llvm",
        "LLVM for the browser",
        "Apache 2.0 with LLVM exceptions",
        ("LLVM source", "https://github.com/llvm/llvm-project/tree/llvmorg-22.1.8"),
    ),
    (
        "wasi-libc",
        "wasi-libc",
        "Apache 2.0, LLVM exceptions and MIT",
        (
            "wasi-libc source",
            "https://github.com/WebAssembly/wasi-libc/tree/2e6fb9d8ee0cdf9e431fbcabe8af3115de000a13",
        ),
    ),
];
const FONTS: &[(&str, &str, &str, &str)] = &[
    (
        "Ubuntu Light",
        "Ubuntu Font Licence 1.0",
        "UFL.txt",
        include_str!("../../licenses/verbatimfonttexts/UFL.txt"),
    ),
    (
        "Noto Emoji",
        "SIL Open Font License 1.1",
        "OFL.txt",
        include_str!("../../licenses/verbatimfonttexts/OFL.txt"),
    ),
    (
        "Hack",
        "MIT and Bitstream Vera License",
        "Hack-Regular.txt",
        include_str!("../../licenses/verbatimfonttexts/Hack-Regular.txt"),
    ),
    (
        "Emoji Icon Font",
        "MIT",
        "emoji-icon-font-mit-license.txt",
        include_str!("../../licenses/verbatimfonttexts/emoji-icon-font-mit-license.txt"),
    ),
];

impl Entry {
    fn caption(self) -> (&'static str, String) {
        match self {
            Self::Launcher => ("relift Launcher", "GNU General Public License (GPL)".into()),
            Self::Component(i) => (COMPONENTS[i].1, COMPONENTS[i].2.into()),
            Self::Font(i) => (FONTS[i].0, FONTS[i].1.into()),
            Self::Game(i) => (&game_notices()[i].name, game_notices()[i].license.clone()),
        }
    }

    fn sources(self) -> Vec<(&'static str, String)> {
        match self {
            Self::Launcher => vec![("GNU GPL license texts", "https://www.gnu.org/licenses/licenses.html#GPL".into())],
            Self::Component(i) => {
                let (name, url) = COMPONENTS[i].3;
                vec![(name, url.into())]
            }
            Self::Font(i) => vec![("Font source", format!(
                "https://raw.githubusercontent.com/emilk/egui/4c9460b644b27168d16fdadf646f4390aab2250f/crates/epaint_default_fonts/fonts/{}", FONTS[i].2
            ))],
            Self::Game(i) => game_notices()[i].links.iter().map(|(name, url)| (name.as_str(), url.clone())).collect(),
        }
    }

    fn local_files(self) -> Vec<File> {
        let file = |path: &str, text: &str| File {
            path: path.into(),
            text: text.into(),
        };
        match self {
            Self::Launcher => vec![file("", GPL), file("", COPYING)],
            Self::Font(i) => vec![file("", FONTS[i].3)],
            Self::Game(i) => game_notices()[i].files.clone(),
            Self::Component(_) => Vec::new(),
        }
    }
}

#[derive(Default)]
pub(super) struct Page {
    pub(super) open: bool,
    reader: Option<Reader>,
    session: u64,
    row_focus: Option<Id>,
    focus_first: bool,
    returning: bool,
    index_scroll: Option<ScrollPosition>,
}

struct Reader {
    entry: Entry,
    files: Option<Result<Vec<File>, ()>>,
    pending: Option<std::sync::mpsc::Receiver<crate::platform::notice::Read>>,
    long_documents: std::collections::HashMap<usize, LongDocument>,
    wants_focus: bool,
    scroll: Option<ScrollPosition>,
    omitted_by_limit: bool,
}

impl Reader {
    fn new(entry: Entry, manager: &Manager, guest: Option<&str>, ctx: &egui::Context) -> Self {
        let mut reader = Self {
            entry,
            files: None,
            pending: None,
            long_documents: Default::default(),
            wants_focus: true,
            scroll: None,
            omitted_by_limit: false,
        };
        match entry {
            Entry::Component(i) => reader.load_component(COMPONENTS[i].0, manager, guest, ctx),
            _ => reader.files = Some(Ok(entry.local_files())),
        }
        reader
    }

    fn load_component(
        &mut self,
        key: &str,
        manager: &Manager,
        guest: Option<&str>,
        ctx: &egui::Context,
    ) {
        let (send, recv) = std::sync::mpsc::channel();
        let ctx = ctx.clone();
        crate::platform::notice::installed(key, manager, guest, move |reply| {
            let _ = send.send(reply);
            ctx.request_repaint();
        });
        self.pending = Some(recv);
        self.poll();
    }

    fn poll(&mut self) {
        if let Some(reply) = self.pending.as_ref().and_then(|r| r.try_recv().ok()) {
            self.pending = None;
            self.files = Some(reply.map(|(files, omitted)| {
                self.omitted_by_limit = omitted;
                files
            }));
        }
    }
}

pub(super) fn tile_id() -> Id {
    Id::unique("licenses-settings-tile")
}

impl Page {
    pub(super) fn enter(&mut self, ctx: &egui::Context) {
        self.session = self.session.wrapping_add(1);
        self.open = true;
        self.reader = None;
        self.row_focus = None;
        self.focus_first = true;
        self.index_scroll = None;
        ctx.request_repaint();
    }

    pub(super) fn showing(&self) -> bool {
        self.open
    }

    pub(super) fn restore_settings_focus(&mut self, ctx: &egui::Context) {
        if std::mem::take(&mut self.returning) {
            if let Some(id) = ctx.data(|d| d.get_temp::<Id>(tile_id())) {
                navigation::restore(ctx, id);
            }
        }
    }

    pub(super) fn show(&mut self, ui: &mut Ui, manager: &Manager, guest: Option<&str>) {
        let viewport = ui.max_rect();
        let phone = viewport.width() <= PHONE;
        let sides = if phone { 8. } else { 22. };
        let width = (viewport.width() - sides * 2.).clamp(1., 1006.);
        let left = viewport.center().x - width / 2.;
        let window = Rect::from_min_max(
            pos2(left, viewport.top() + if phone { 8. } else { 16. }),
            pos2(
                left + width,
                viewport.bottom() - if phone { 9. } else { 22. },
            ),
        );
        ui.painter().rect_filled(viewport, 0, backdrop());
        let shadow = egui::epaint::Shadow {
            offset: [0, 7],
            blur: 24,
            spread: 0,
            color: Color32::from_black_alpha(12),
        };
        ui.painter().add(shadow.as_shape(window, 9));
        ui.painter().rect(
            window,
            9,
            tone_paper(),
            Stroke::new(1., tone_line()),
            StrokeKind::Inside,
        );
        let head = window.top() + if phone { 55. } else { 61. };
        let foot = window.bottom() - 42.;
        let p = ui.painter();
        p.hline(
            window.x_range().shrink(1.),
            head,
            Stroke::new(1., tone_line()),
        );
        p.hline(
            window.x_range().shrink(1.),
            foot,
            Stroke::new(1., tone_line()),
        );
        let mid = (window.top() + head) / 2.;
        mark(
            p,
            pos2(left + if phone { 24. } else { 31. }, mid),
            if phone { 26. } else { 32. },
        );
        if !phone {
            p.text(
                pos2(left + 56., mid),
                Align2::LEFT_CENTER,
                "relift",
                bold(15.),
                tone_ink(),
            );
        }
        let back = Rect::from_center_size(
            pos2(left + if phone { 73. } else { 128. }, mid),
            vec2(66., 40.),
        );
        let back_res = ui.interact(back, ui.scope_id().with("licenses-back"), Sense::click());
        back_res.register(Role::Header);
        back_res.widget_info(|| {
            egui::WidgetInfo::labeled(egui::Role::Button, back_res.enabled(), "Back")
        });
        if back_res.hovered() {
            ui.painter().rect_filled(back, 8, tone_soft());
        }
        ui.painter().text(
            back.center(),
            Align2::CENTER_CENTER,
            "‹ Back",
            FontId::proportional(14.),
            tone_ink(),
        );
        if back_res.clicked()
            || (ui.is_enabled()
                && ui.input(|i| {
                    i.key_pressed(Key::Escape)
                        || (self.reader.is_some() && i.key_pressed(Key::ArrowLeft))
                }))
        {
            if self.reader.take().is_some() {
                if let Some(id) = self.row_focus.take() {
                    navigation::restore(ui.ctx(), id);
                }
            } else {
                self.open = false;
                self.returning = true;
                ui.ctx().request_repaint();
                return;
            }
        }
        hints(
            ui,
            Rect::from_min_max(pos2(left + 2., foot), window.max - vec2(2., 1.)),
            phone,
            self.reader.is_some(),
        );
        let inset = if phone { 9. } else { 14. };
        let body = Rect::from_min_max(
            pos2(left + inset, head + if phone { 13. } else { 16. }),
            pos2(window.right() - inset, foot - 1.),
        );
        ui.scope_builder(
            UiBuilder::new().max_rect(body).id_salt("license-body"),
            |ui| {
                ui.set_clip_rect(body);
                ui.spacing_mut().item_spacing.y = 0.;
                ui.set_width(body.width());
                navigation::rows(ui.ctx());
                if let Some(reader) = &mut self.reader {
                    reader.poll();
                    show_reader(ui, reader, self.session, phone);
                } else if let Some((entry, id)) = index(
                    ui,
                    self.session,
                    phone,
                    std::mem::take(&mut self.focus_first),
                    &mut self.index_scroll,
                ) {
                    self.reader = Some(Reader::new(entry, manager, guest, ui.ctx()));
                    self.row_focus = Some(id);
                    ui.ctx().request_repaint();
                }
            },
        );
    }
}

fn backdrop() -> Color32 {
    if super::DARK.get() {
        Color32::from_rgb(14, 15, 18)
    } else {
        Color32::from_rgb(238, 240, 244)
    }
}

fn text(ui: &mut Ui, label: impl Into<String>, font: FontId, color: Color32) {
    ui.add(
        egui::Label::new(RichText::new(label.into()).font(font).color(color))
            .wrap()
            .selectable(false),
    );
}

fn label_lines(ui: &mut Ui, label: &str, font: FontId, color: Color32, line_height: f32) {
    let mut layout = egui::text::LayoutJob::simple(label.into(), font, color, ui.available_width());
    layout.sections[0].format.line_height = Some(line_height);
    ui.add(egui::Label::new(layout).wrap().selectable(false));
}

fn header(ui: &mut Ui, breadcrumb: &str, heading: &str, sub: &str, phone: bool) {
    let mut rect = ui.available_rect_before_wrap();
    rect.min.x += if phone { 4. } else { 1. };
    ui.scope_builder(UiBuilder::new().max_rect(rect), |ui| {
        label_lines(ui, breadcrumb, FontId::proportional(13.), tone_mut(), 19.);
        ui.add_space(4.);
        label_lines(ui, heading, bold(21.), tone_ink(), 25.);
        ui.add_space(5.);
        label_lines(ui, sub, FontId::proportional(15.), tone_mut(), 22.);
    });
}

fn scroll_style(ui: &mut Ui) {
    let scroll = &mut ui.spacing_mut().scroll;
    scroll.floating = false;
    scroll.foreground_color = false;
    scroll.fade.strength = 0.;
    scroll.bar_width = 9.;
    scroll.bar_inner_margin = 3.;
    scroll.bar_outer_margin = 0.;
    let widgets = &mut ui.visuals_mut().widgets;
    for style in [
        &mut widgets.inactive,
        &mut widgets.hovered,
        &mut widgets.active,
    ] {
        style.bg_fill = tone_accent();
        style.weak_bg_fill = tone_accent();
    }
    ui.visuals_mut().extreme_bg_color = tone_soft();
}

fn index(
    ui: &mut Ui,
    session: u64,
    phone: bool,
    focus_first: bool,
    position: &mut Option<ScrollPosition>,
) -> Option<(Entry, Id)> {
    header(
        ui,
        "App settings",
        "Licenses",
        "Licenses for relift and the software it uses or downloads.",
        phone,
    );
    ui.add_space(12.);
    scroll_style(ui);
    let height = ui.available_height();
    let mut scroll = ScrollArea::vertical()
        .id_salt(("license-index", session))
        .auto_shrink([false, false]);
    if let Some(offset) = position.and_then(|s| s.request(ui, false, height)) {
        scroll = scroll.vertical_scroll_offset(offset);
    }
    let out = scroll.show(ui, |ui| {
        ui.add_space(8.);
        let mut chosen = None;
        let mut group = |heading, entries: &mut dyn Iterator<Item = Entry>| {
            ui.add_space(1.);
            text(ui, heading, bold(16.), tone_ink());
            ui.add_space(8.);
            for entry in entries {
                let response = choice(ui, entry, phone);
                if focus_first && entry == Entry::Launcher {
                    navigation::restore(ui.ctx(), response.id);
                }
                let focused = ui.memory(|m| m.has_focus(response.id));
                if response.clicked()
                    || (response.enabled()
                        && focused
                        && ui.input(|i| i.key_pressed(Key::ArrowRight)))
                {
                    chosen = Some((entry, response.id));
                }
                ui.add_space(7.);
            }
            ui.add_space(20.);
        };
        group("Launcher", &mut std::iter::once(Entry::Launcher));
        group(
            "Downloaded components",
            &mut (0..COMPONENTS.len()).map(Entry::Component),
        );
        group("Launcher fonts", &mut (0..FONTS.len()).map(Entry::Font));
        for section in [
            "Screen shaders",
            "Game fonts",
            "Game components",
            "Other game notices",
        ] {
            group(
                section,
                &mut game_notices()
                    .iter()
                    .enumerate()
                    .filter(|(_, n)| n.group.as_deref().unwrap_or("Game components") == section)
                    .map(|(i, _)| Entry::Game(i)),
            );
        }
        chosen
    });
    *position = Some(ScrollPosition::from_output(&out));
    out.inner
}

fn chevron(ui: &Ui, center: egui::Pos2) {
    let points = [
        center + vec2(-2.2, -5.),
        center + vec2(2.2, 0.),
        center + vec2(-2.2, 5.),
    ];
    ui.painter().add(egui::Shape::line(
        points.to_vec(),
        Stroke::new(1.5, tone_mut()),
    ));
}

fn choice(ui: &mut Ui, entry: Entry, phone: bool) -> egui::Response {
    let (name, subtitle) = entry.caption();
    let inset = if phone { 10. } else { 12. };
    let width = (ui.available_width() - if phone { 5. } else { 9. }).max(1.);
    let text_width = (width - inset - 28.).max(1.);
    let p = ui.painter();
    let name_galley = p.layout(name.into(), bold(15.), tone_ink(), text_width);
    let subtitle_galley = p.layout(subtitle, FontId::proportional(13.), tone_mut(), text_width);
    let text_h = name_galley.size().y + subtitle_galley.size().y + 2.;
    let (area, _) =
        ui.allocate_exact_size(vec2(width + 3., (text_h + 14.).max(55.)), Sense::hover());
    let rect = area.translate(vec2(3., 0.));
    let rect = Rect::from_min_size(rect.min, vec2(width, rect.height()));
    let response = ui.interact(rect, ui.scope_id().with(entry), Sense::click());
    response.register(Role::LicenseRow);
    response
        .widget_info(|| egui::WidgetInfo::labeled(egui::Role::Button, response.enabled(), name));
    if ui.is_rect_visible(rect) {
        let p = ui.painter();
        let focused = ui.memory(|m| m.has_focus(response.id));
        let highlighted = response.hovered() || focused;
        let fill = if response.hovered() {
            tone_paper().lerp_to_gamma(tone_accent(), 0.06)
        } else {
            tone_paper()
        };
        p.rect(
            rect,
            8,
            fill,
            Stroke::new(
                1.,
                if highlighted {
                    tone_accent()
                } else {
                    tone_line()
                },
            ),
            StrokeKind::Inside,
        );
        if focused {
            p.rect_stroke(
                rect.expand(3.),
                11,
                Stroke::new(2., tone_accent()),
                StrokeKind::Inside,
            );
        }
        let left = rect.left() + inset;
        let y = rect.center().y - text_h / 2.;
        let h = name_galley.size().y;
        p.galley(pos2(left, y), name_galley, tone_ink());
        p.galley(pos2(left, y + h + 2.), subtitle_galley, tone_mut());
        chevron(ui, rect.right_center() - vec2(17., 0.));
    }
    response.on_hover_cursor(egui::CursorIcon::PointingHand)
}

fn reader_focus(id: Id, session: u64, entry: Entry) -> Id {
    id.with(("license-document", session, entry))
}

fn source_link(ui: &mut Ui, label: &str, url: &str, inset: f32) {
    let accent = tone_accent();
    let galley = ui
        .painter()
        .layout_no_wrap(label.into(), FontId::proportional(14.), accent);
    let text_width = galley.size().x;
    let (r, res) = ui.allocate_exact_size(vec2(text_width + inset + 20., 44.), Sense::click());
    let res = res.nav().on_hover_cursor(egui::CursorIcon::PointingHand);
    res.widget_info(|| egui::WidgetInfo::labeled(egui::Role::Link, res.enabled(), label));
    let p = ui.painter();
    let at = pos2(r.left() + inset, r.center().y - galley.size().y / 2.);
    let bottom = at.y + galley.size().y - 1.;
    p.galley(at, galley, accent);
    let stroke = Stroke::new(1., accent);
    p.hline(at.x..=at.x + text_width, bottom, stroke);
    let c = pos2(at.x + text_width + 13., r.center().y);
    p.add(egui::Shape::line(
        vec![
            c + vec2(4., 0.),
            c + vec2(4., 5.),
            c + vec2(-5., 5.),
            c + vec2(-5., -4.),
            c + vec2(0., -4.),
        ],
        stroke,
    ));
    p.line_segment([c + vec2(-1., 1.), c + vec2(5., -5.)], stroke);
    p.add(egui::Shape::line(
        vec![c + vec2(1., -5.), c + vec2(5., -5.), c + vec2(5., -1.)],
        stroke,
    ));
    if res.clicked() {
        ui.ctx().open_url(egui::OpenUrl::new_tab(url));
    }
}

fn show_reader(ui: &mut Ui, reader: &mut Reader, session: u64, phone: bool) {
    let (title, sub) = reader.entry.caption();
    header(ui, "App settings / Licenses", title, &sub, phone);
    let sources = reader.entry.sources();
    if sources.is_empty() {
        ui.add_space(12.);
    } else {
        ui.horizontal_wrapped(|ui| {
            for (label, url) in sources {
                source_link(ui, label, &url, if phone { 4. } else { 1. });
            }
        });
        ui.add_space(11.);
    }
    let body = ui.available_rect_before_wrap();
    let body = Rect::from_min_max(body.min, body.max - vec2(0., if phone { 8. } else { 14. }));
    let focus_id = reader_focus(ui.scope_id(), session, reader.entry);
    let focus = ui.interact(body, focus_id, Sense::click());
    focus.register(Role::LicenseReader);
    if std::mem::take(&mut reader.wants_focus) {
        navigation::restore(ui.ctx(), focus_id);
    }
    let p = ui.painter();
    p.rect_filled(body, 9, backdrop());
    let focused = ui.memory(|m| m.has_focus(focus_id));
    if focused {
        p.rect_stroke(body, 9, Stroke::new(2., tone_accent()), StrokeKind::Inside);
    }
    let reader_rect = body.shrink2(vec2(3., 3.));
    ui.scope_builder(UiBuilder::new().max_rect(reader_rect), |ui| {
        ui.set_clip_rect(reader_rect);
        scroll_style(ui);
        let margin = if phone { 10. } else { 16. };
        let mut scroll = ScrollArea::vertical()
            .id_salt(focus_id)
            .auto_shrink([false, false]);
        if let Some(y) = reader
            .scroll
            .and_then(|s| s.request(ui, focused, reader_rect.height()))
        {
            scroll = scroll.vertical_scroll_offset(y);
        }
        let out = scroll.show(ui, |ui| {
            ui.add_space(margin);
            ui.horizontal_top(|ui| {
                ui.add_space(margin);
                ui.vertical(|ui| {
                    ui.set_width((ui.available_width() - margin).clamp(1., 760.));
                    if reader.omitted_by_limit {
                        doc_line(
                            ui,
                            "Some notice files exceed the reader’s size limit and are not shown.",
                            true,
                        );
                        ui.add_space(12.);
                    }
                    match &reader.files {
                        None => {
                            doc_line(ui, "Reading the component’s notice…", false);
                        }
                        Some(Err(())) => {
                            doc_line(
                                ui,
                                "Could not read the license notice for this component.",
                                false,
                            );
                        }
                        Some(Ok(files)) if files.is_empty() => {
                            doc_line(ui, MISSING, false);
                        }
                        Some(Ok(files)) => {
                            for (i, file) in files.iter().enumerate() {
                                if i > 0 {
                                    ui.add_space(15.);
                                }
                                if files.len() > 1 && !file.path.is_empty() {
                                    doc_line(ui, &file.path, true);
                                    ui.add_space(8.);
                                }
                                if file.text.len() > 32 * 1024 {
                                    reader
                                        .long_documents
                                        .entry(i)
                                        .or_insert_with(|| LongDocument::new(&file.text))
                                        .show(ui);
                                } else {
                                    document(ui, &file.text);
                                }
                            }
                        }
                    };
                });
            });
            ui.add_space(margin);
        });
        let position = ScrollPosition::from_output(&out);
        navigation::document_scroll(ui.ctx(), position.offset > 0.);
        reader.scroll = Some(position);
    });
}

#[derive(Clone, Copy)]
struct ScrollPosition {
    offset: f32,
    max: f32,
}

impl ScrollPosition {
    fn from_output(out: &egui::scroll_area::ScrollAreaOutput<impl Sized>) -> Self {
        Self {
            offset: out.state.clamped_offset().y,
            max: (out.content_size.y - out.inner_rect.height()).max(0.),
        }
    }

    fn request(self, ui: &Ui, arrows: bool, height: f32) -> Option<f32> {
        if !ui.is_enabled() {
            return None;
        }
        let step = ui.input(|i| {
            if i.key_pressed(Key::PageDown) {
                height * 0.83
            } else if i.key_pressed(Key::PageUp) {
                -height * 0.83
            } else if i.key_pressed(Key::End) {
                self.max - self.offset
            } else if i.key_pressed(Key::Home) {
                -self.offset
            } else if arrows && i.key_pressed(Key::ArrowDown) {
                40.
            } else if arrows && i.key_pressed(Key::ArrowUp) {
                -40.
            } else {
                0.
            }
        });
        let delta = step + super::gamepad::right_scroll(ui.ctx());
        (delta != 0.).then(|| (self.offset + delta).clamp(0., self.max))
    }
}

fn doc_line(ui: &mut Ui, value: &str, emph: bool) {
    let font = if emph {
        bold(15.)
    } else {
        FontId::proportional(15.)
    };
    let mut layout =
        egui::text::LayoutJob::simple(value.into(), font, tone_ink(), ui.available_width());
    layout.sections[0].format.line_height = Some(23.25);
    ui.add(egui::Label::new(layout).wrap().selectable(true));
}

fn document(ui: &mut Ui, value: &str) {
    let value = value.replace("\r\n", "\n");
    for (i, part) in value.trim().split("\n\n").enumerate() {
        if i > 0 {
            ui.add_space(15.);
        }
        paragraph(ui, part);
    }
}

fn paragraph(ui: &mut Ui, part: &str) {
    let rule = |line: &str| {
        line.len() >= 8 && (line.bytes().all(|b| b == b'=') || line.bytes().all(|b| b == b'-'))
    };
    let lines: Vec<_> = part.lines().collect();
    if lines.iter().any(|l| rule(l)) {
        for line in &lines {
            if rule(line) {
                ui.add_space(12.);
                let (r, _) = ui.allocate_exact_size(vec2(ui.available_width(), 1.), Sense::hover());
                ui.painter()
                    .hline(r.x_range(), r.top(), Stroke::new(1., tone_soft()));
                ui.add_space(12.);
            } else {
                doc_line(ui, line.trim(), true);
            }
        }
    } else if lines.len() > 1 && lines.iter().all(|l| l.len() - l.trim_start().len() >= 10) {
        let centered = lines
            .iter()
            .map(|l| l.trim())
            .collect::<Vec<_>>()
            .join("\n");
        ui.vertical_centered(|ui| doc_line(ui, &centered, false));
    } else {
        let structured = lines.iter().skip(1).any(|l| {
            ["  ", "Copyright", "- ", "* "]
                .iter()
                .any(|prefix| l.starts_with(prefix))
        }) || lines.iter().any(|l| l.trim_start().starts_with("https://"));
        if structured {
            doc_line(ui, part, false);
        } else {
            doc_line(
                ui,
                &lines.iter().map(|l| l.trim()).collect::<Vec<_>>().join(" "),
                false,
            );
        }
    }
}

struct LongDocument {
    blocks: Vec<NoticeBlock>,
    width: f32,
}

struct NoticeBlock {
    text: String,
    chars: usize,
    lines: usize,
    height: Option<f32>,
    starts_paragraph: bool,
}

impl LongDocument {
    fn new(value: &str) -> Self {
        let mut blocks = Vec::new();
        let value = value.replace("\r\n", "\n");
        for mut part in value.trim().split("\n\n") {
            let mut starts_paragraph = true;
            loop {
                let mut end = part.len().min(2048);
                if end < part.len() {
                    while !part.is_char_boundary(end) {
                        end -= 1;
                    }
                    if let Some((index, ch)) = part[..end]
                        .char_indices()
                        .rev()
                        .find(|(i, ch)| *i >= 1024 && ch.is_whitespace())
                    {
                        end = index + ch.len_utf8();
                    }
                }
                let (block, rest) = part.split_at(end);
                blocks.push(NoticeBlock {
                    text: block.into(),
                    chars: block.chars().count(),
                    lines: block.lines().count(),
                    height: None,
                    starts_paragraph,
                });
                if rest.is_empty() {
                    break;
                }
                part = rest;
                starts_paragraph = false;
            }
        }
        Self { blocks, width: 0. }
    }

    fn show(&mut self, ui: &mut Ui) {
        let width = ui.available_width();
        if self.width != width {
            self.width = width;
            for block in &mut self.blocks {
                block.height = None;
            }
        }
        let clip = ui.clip_rect();
        // Keep the whole scrollbar range without asking egui to shape off-screen text.
        let chars_per_line = (width / 7.5).floor().max(1.);
        let mut skipped = 0.;
        for (i, block) in self.blocks.iter_mut().enumerate() {
            let gap = if i != 0 && block.starts_paragraph {
                15.
            } else {
                0.
            };
            let height = block.height.unwrap_or_else(|| {
                ((block.chars as f32 / chars_per_line)
                    .ceil()
                    .max(block.lines as f32)
                    .max(1.))
                    * 23.25
            });
            let top = ui.next_widget_position().y + skipped + gap;
            if top + height >= clip.top() && top <= clip.bottom() {
                ui.add_space(skipped + gap);
                skipped = 0.;
                let before = ui.next_widget_position().y;
                ui.push_id(i, |ui| paragraph(ui, &block.text));
                let actual = ui.next_widget_position().y - before;
                if block.height.is_none() && actual != height {
                    ui.ctx().request_repaint();
                }
                block.height = Some(actual);
            } else {
                skipped += gap + height;
            }
        }
        ui.add_space(skipped);
    }
}

fn hints(ui: &Ui, rect: Rect, phone: bool, reading: bool) {
    let p = ui.painter();
    let size = if phone { 12. } else { 13. };
    let mut pieces = Vec::new();
    if !phone {
        pieces.push(("Controller", false, true, 14.));
    }
    pieces.extend([
        (
            if reading { "Right stick" } else { "D-pad" },
            true,
            true,
            5.,
        ),
        (
            if reading { "Scroll text" } else { "Move" },
            false,
            false,
            13.,
        ),
        ("A", true, true, 5.),
        ("Choose", false, false, 13.),
        ("B", true, true, 5.),
        ("Back", false, false, 0.),
    ]);
    if !phone {
        pieces.last_mut().unwrap().3 = 22.;
        pieces.extend([
            ("Keyboard", false, true, 13.),
            (if reading { "PgUp / PgDn" } else { "↑ ↓" }, true, true, 5.),
            (if reading { "Scroll" } else { "Move" }, false, false, 13.),
            ("Enter", true, true, 5.),
            ("Choose", false, false, 13.),
            ("Esc", true, true, 5.),
            ("Back", false, false, 0.),
        ]);
    }
    let galleys: Vec<_> = pieces
        .into_iter()
        .map(|(s, pill, strong, gap)| {
            let arrows = s == "↑ ↓";
            let color = if pill { tone_paper() } else { tone_mut() };
            let galley = p.layout_no_wrap(
                if arrows { "".into() } else { s.into() },
                if strong {
                    bold(size)
                } else {
                    FontId::proportional(size)
                },
                color,
            );
            let width = if pill {
                (galley.size().x + 11.).max(21.)
            } else {
                galley.size().x
            };
            (
                galley,
                pill,
                color,
                if arrows { 29. } else { width },
                gap,
                arrows,
            )
        })
        .collect();
    let left = rect.center().x - galleys.iter().map(|g| g.3 + g.4).sum::<f32>() / 2.;
    let mut x = left;
    for (galley, pill, color, width, gap, arrows) in galleys {
        let center = pos2(x + width / 2., rect.center().y);
        if pill {
            p.rect_filled(
                Rect::from_center_size(center, vec2(width, size + 7.)),
                12,
                tone_ink(),
            );
        }
        if arrows {
            for dir in [-1f32, 1.] {
                let c = center + vec2(dir * 4., 0.);
                let end = c + vec2(0., dir * 4.);
                p.line_segment([c - vec2(0., dir * 4.), end], Stroke::new(1.2, color));
                p.add(egui::Shape::line(
                    vec![end + vec2(-2., -dir * 2.), end, end + vec2(2., -dir * 2.)],
                    Stroke::new(1.2, color),
                ));
            }
        } else {
            p.galley(center - galley.size() / 2., galley, color);
        }
        x += width + gap;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn long_notice_only_lays_out_text_near_the_viewport() {
        let ctx = egui::Context::default();
        super::super::install_fonts_from(&ctx, super::super::system_heading_face());
        let notice = (0..1000)
            .map(|i| format!("Notice paragraph {i:04}: {}", "license terms ".repeat(24)))
            .collect::<Vec<_>>()
            .join("\n\n");
        let mut reader = Reader {
            entry: Entry::Component(2),
            pending: None,
            files: Some(Ok(vec![File {
                path: "LICENSE".into(),
                text: notice,
            }])),
            long_documents: Default::default(),
            wants_focus: true,
            scroll: None,
            omitted_by_limit: false,
        };
        let mut render = |events| {
            crate::test_frame(
                &ctx,
                egui::RawInput {
                    screen_rect: Some(Rect::from_min_size(pos2(0., 0.), vec2(390., 700.))),
                    events,
                    ..Default::default()
                },
                |ui| show_reader(ui, &mut reader, 0, true),
            )
        };
        render(vec![]);
        let layouts = ctx.fonts(|fonts| fonts.num_galleys_in_cache());
        assert!(
            layouts < 100,
            "laid out {layouts} galleys to show the first screen"
        );
        let end = render(vec![egui::Event::Key {
            key: Key::End,
            physical_key: None,
            pressed: true,
            repeat: false,
            modifiers: egui::Modifiers::NONE,
        }]);
        assert!(end.shapes.iter().any(|clipped| {
            matches!(&clipped.shape, egui::Shape::Text(text) if text.galley.text().contains("Notice paragraph 0999"))
        }), "End did not reach the last paragraph");
    }
}
