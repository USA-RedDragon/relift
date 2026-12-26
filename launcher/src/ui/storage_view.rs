//! Browser storage, as web-1 draws it: what this site keeps, and the three things the
//! user can do about it. Reached from Manage… on Settings and on a finished build.

use super::navigation::Navigate as _;
use crate::platform::{Files, Saver, Site};
use egui::{RichText, Ui};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::sync::{mpsc, Arc};

/// The footer every web step draws: a secondary button on the left, a primary one on the right.
/// Returns which was chosen.
/// Where the footer's two buttons sit.
pub(super) fn footer_rects(body: egui::Rect, phone_primary_width: f32) -> (egui::Rect, egui::Rect) {
    let phone = body.width() <= 730.;
    let margin = if phone { 15. } else { 25. };
    let primary = if phone { phone_primary_width } else { 100. };
    let y = (body.bottom() - 74.).max(body.top()) + 15.;
    (
        egui::Rect::from_min_size(
            egui::pos2(body.left() + margin, y),
            egui::vec2(if phone { 60. } else { 100. }, 44.),
        ),
        egui::Rect::from_min_size(
            egui::pos2(body.right() - margin - primary, y),
            egui::vec2(primary, 44.),
        ),
    )
}

pub(super) fn footer_buttons(
    ui: &mut Ui,
    body: egui::Rect,
    left: &str,
    right: &str,
    phone_primary_width: f32,
) -> (bool, bool) {
    let (back, primary) = footer_rects(body, phone_primary_width);
    ui.painter().hline(
        body.x_range(),
        back.top() - 15.,
        egui::Stroke::new(1., super::tone_line()),
    );
    let first = ui
        .put(
            back,
            egui::Button::new(RichText::new(left).font(super::typography::footer_back())),
        )
        .nav()
        .clicked();
    let second = ui
        .put(
            primary,
            egui::Button::new(
                RichText::new(right)
                    .font(super::bold(14.))
                    .color(super::tone_paper()),
            )
            .fill(super::tone_accent()),
        )
        .nav()
        .clicked();
    (first, second)
}

pub(super) struct StorageView {
    project: PathBuf,
    name: String,
    title: String,
    files: Arc<dyn Files>,
    saver: Arc<dyn Saver>,
    site: Arc<dyn Site>,
    originals: BTreeMap<String, PathBuf>,
    requested: bool,
    pending_export: Option<mpsc::Receiver<std::io::Result<()>>>,
    pub(super) message: Option<String>,
}

fn collect(files: &dyn Files, dir: &Path, out: &mut Vec<(String, Vec<u8>)>) {
    for name in files.list(dir).unwrap_or_default() {
        let path = dir.join(name);
        if files.is_dir(&path) {
            collect(files, &path, out);
        } else if let Ok(bytes) = files.read(&path) {
            out.push((path.to_string_lossy().into_owned(), bytes));
        }
    }
}

/// A plain tar of the project's files.
pub(super) fn tar_of(entries: &[(String, Vec<u8>)]) -> Vec<u8> {
    let mut builder = tar::Builder::new(Vec::new());
    for (name, bytes) in entries {
        let mut header = tar::Header::new_gnu();
        header.set_size(bytes.len() as u64);
        header.set_mode(0o644);
        header.set_cksum();
        let _ = builder.append_data(&mut header, name.trim_start_matches('/'), bytes.as_slice());
    }
    builder.into_inner().unwrap_or_default()
}

impl StorageView {
    pub(super) fn new(
        project: PathBuf,
        files: Arc<dyn Files>,
        saver: Arc<dyn Saver>,
        site: Arc<dyn Site>,
    ) -> Self {
        let name = project
            .file_name()
            .map_or_else(String::new, |n| n.to_string_lossy().into_owned());
        let title = crate::web_library::project_title(files.as_ref(), &project)
            .unwrap_or_else(|| name.clone());
        Self {
            project,
            name,
            title,
            files,
            saver,
            site,
            originals: BTreeMap::new(),
            requested: false,
            pending_export: None,
            message: None,
        }
    }

    pub(super) fn with_originals(mut self, originals: BTreeMap<String, PathBuf>) -> Self {
        self.originals = originals;
        self
    }

    pub(super) fn export(&mut self) {
        if self.pending_export.is_some() {
            return;
        }
        let mut backup =
            match crate::web_library::backup(self.files.as_ref(), &self.project, &self.originals) {
                Ok(backup) => backup,
                Err(error) => {
                    self.message = Some(error.to_string());
                    return;
                }
            };
        let name = format!("{}.tar", self.name);
        let Some(program) = backup.game else {
            let result = self.saver.save(&name, &tar_of(&backup.entries));
            self.message = result.err().map(|error| error.to_string());
            return;
        };
        let saver = self.saver.clone();
        let (sent, pending) = mpsc::channel();
        self.site.game_data(
            program,
            Box::new(move |data| {
                let result = data.and_then(|data| {
                    backup.entries.extend(data);
                    saver.save(&name, &tar_of(&backup.entries))
                });
                let _ = sent.send(result);
            }),
        );
        self.pending_export = Some(pending);
        self.message = None;
    }

    fn collect_export_result(&mut self, ctx: &egui::Context) {
        let Some(pending) = &self.pending_export else {
            return;
        };
        match pending.try_recv() {
            Err(mpsc::TryRecvError::Empty) => {
                ctx.request_repaint_after(std::time::Duration::from_millis(50));
                return;
            }
            Ok(result) => self.message = result.err().map(|error| error.to_string()),
            Err(error) => self.message = Some(error.to_string()),
        }
        self.pending_export = None;
    }

    pub(super) fn export_with_source(&mut self, source: Option<&std::path::Path>) {
        let mut entries = Vec::new();
        collect(self.files.as_ref(), &self.project, &mut entries);
        if let Some(source) = source.filter(|path| !path.starts_with(&self.project)) {
            match self.files.read(source) {
                Ok(bytes) => entries.push((source.to_string_lossy().into_owned(), bytes)),
                Err(error) => {
                    self.message = Some(format!("Cannot read the build source: {error}"));
                    return;
                }
            }
        }
        let result = self
            .saver
            .save(&format!("{}.tar", self.name), &tar_of(&entries));
        self.message = result.err().map(|e| e.to_string());
    }

    pub(super) fn clear_cache(&mut self) {
        self.site.clear_cache();
        self.message = None;
    }

    pub(super) fn request_persistence(&mut self) {
        self.site.persist();
        self.requested = true;
    }

    /// The footer web-1 draws under Browser storage: Back on the left, a primary Done on the
    /// right. Both return to whichever screen opened it; true when either is chosen.
    pub(super) fn footer(&self, ui: &mut Ui, body: egui::Rect) -> bool {
        let (back, done) = footer_buttons(ui, body, "Back", "Done", 64.);
        back || done
    }

    pub(super) fn show(&mut self, ui: &mut Ui, phone: bool) {
        ui.label(RichText::new("Browser storage").font(super::bold(if phone { 24. } else { 28. })));
        ui.label(
            RichText::new(
                "Private to this site and browser profile. Keep a copy of important projects and saves.",
            )
            .color(super::tone_mut()),
        );
        ui.add_space(12.);
        ui.visuals_mut().hyperlink_color = super::tone_accent();
        let mut action = None;
        for (title, help, button) in [
            ("Project and saves", self.title.clone(), "Export…"),
            (
                "Build cache",
                "Compiled files can be rebuilt.".into(),
                "Clear cache",
            ),
            (
                "Keep local data",
                if self.requested {
                    "Request sent. The browser decides.".into()
                } else {
                    "Ask the browser not to evict this site’s data.".into()
                },
                "Request",
            ),
        ] {
            ui.horizontal(|ui| {
                ui.vertical(|ui| {
                    ui.set_width((ui.available_width() - 136.).max(60.));
                    ui.spacing_mut().item_spacing.y = 4.;
                    ui.label(RichText::new(title).font(super::bold(15.)));
                    ui.add(
                        egui::Label::new(RichText::new(help).size(13.).color(super::tone_mut()))
                            .wrap_mode(egui::TextWrapMode::Wrap),
                    );
                });
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    if ui
                        .add_sized([120., 44.], egui::Button::new(button))
                        .nav()
                        .clicked()
                    {
                        action = Some(button);
                    }
                });
            });
            ui.separator();
        }
        match action {
            Some("Export…") => self.export(),
            Some("Clear cache") => self.clear_cache(),
            Some("Request") => self.request_persistence(),
            _ => {}
        }
        self.collect_export_result(ui.ctx());
        if let Some(message) = &self.message {
            ui.colored_label(super::source_view::tone_error(), message);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::platform::MemFiles;

    struct Saved(std::sync::Mutex<Vec<(String, usize)>>);

    impl Saver for Saved {
        fn save(&self, name: &str, bytes: &[u8]) -> std::io::Result<()> {
            self.0.lock().unwrap().push((name.into(), bytes.len()));
            Ok(())
        }
    }

    #[derive(Default)]
    struct Calls(std::sync::Mutex<Vec<&'static str>>);

    impl Site for Calls {
        fn persist(&self) {
            self.0.lock().unwrap().push("persist");
        }
        fn clear_cache(&self) {
            self.0.lock().unwrap().push("clear");
        }
    }

    fn view() -> (StorageView, Arc<Saved>, Arc<Calls>) {
        let files = MemFiles::default();
        files
            .write(
                std::path::Path::new("library/pad/relift.toml"),
                b"[game]\nguest='nds'\n",
            )
            .unwrap();
        files
            .write(std::path::Path::new("library/pad/build/pad.wasm"), b"\0asm")
            .unwrap();
        let saved = Arc::new(Saved(Default::default()));
        let calls = Arc::new(Calls::default());
        (
            StorageView::new(
                "library/pad".into(),
                Arc::new(files),
                saved.clone(),
                calls.clone(),
            ),
            saved,
            calls,
        )
    }

    #[test]
    fn the_screen_draws_web_1s_three_rows() {
        let (mut v, _, _) = view();
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        let text = crate::test_frame(&ctx, Default::default(), |ui| v.show(ui, false))
            .shapes
            .into_iter()
            .filter_map(|s| match s.shape {
                egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
                _ => None,
            })
            .collect::<Vec<_>>()
            .join("\n");
        assert!(
            !text.contains("Original source not included"),
            "export panel makes an unsupported claim: {text}"
        );
        assert!(
            text.lines().any(|line| line == "pad"),
            "missing project name: {text}"
        );
        for shown in [
            "Browser storage",
            "Private to this site and browser profile. Keep a copy of important projects and saves.",
            "Project and saves",
            "Export…",
            "Build cache",
            "Compiled files can be rebuilt.",
            "Clear cache",
            "Keep local data",
            "Ask the browser not to evict this site’s data.",
            "Request",
        ] {
            assert!(text.contains(shown), "missing {shown}: {text}");
        }
    }

    #[test]
    fn a_phone_wraps_each_description_to_the_space_left_of_its_button() {
        let (mut v, _, _) = view();
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        let raw = egui::RawInput {
            screen_rect: Some(egui::Rect::from_min_size(
                egui::Pos2::ZERO,
                egui::vec2(342., 800.),
            )),
            ..Default::default()
        };
        let out = crate::test_frame(&ctx, raw, |ui| v.show(ui, true));
        let help = out
            .shapes
            .iter()
            .find_map(|s| match &s.shape {
                egui::Shape::Text(t) if t.galley.text().starts_with("Ask the browser") => {
                    Some(t.visual_bounding_rect())
                }
                _ => None,
            })
            .expect("help text");
        let button = out
            .shapes
            .iter()
            .find_map(|s| match &s.shape {
                egui::Shape::Text(t) if t.galley.text() == "Request" => {
                    Some(t.visual_bounding_rect())
                }
                _ => None,
            })
            .expect("button");
        assert!(
            help.right() < button.left(),
            "{help:?} runs under {button:?}"
        );
        assert!(
            help.height() > 20.,
            "wrapped onto more than one line: {help:?}"
        );
    }

    #[test]
    fn the_footer_has_back_left_and_a_primary_done_right_and_both_leave() {
        let (v, _, _) = view();
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        let body = egui::Rect::from_min_size(egui::pos2(0., 0.), egui::vec2(700., 800.));
        let mut left = false;
        let out = crate::test_frame(&ctx, Default::default(), |ui| {
            left = v.footer(ui, body);
        });
        let find = |text: &str| {
            out.shapes.iter().find_map(|s| match &s.shape {
                egui::Shape::Text(t) if t.galley.text() == text => Some(t.visual_bounding_rect()),
                _ => None,
            })
        };
        let (back, done) = (find("Back").expect("Back"), find("Done").expect("Done"));
        assert!(
            back.center().x < done.center().x && (back.center().y - done.center().y).abs() < 2.
        );
        assert!(
            out.shapes.iter().any(|s| matches!(&s.shape,
            egui::Shape::Rect(r) if r.fill == super::super::tone_accent())),
            "Done is the primary button"
        );
        assert!(!left, "nothing clicked");
    }

    #[test]
    fn export_saves_a_tar_of_the_project_and_the_site_actions_reach_the_browser() {
        let (mut v, saved, calls) = view();
        v.export();
        let saved = saved.0.lock().unwrap();
        assert_eq!(saved[0].0, "pad.tar");
        assert!(saved[0].1 > 1024, "a tar of two files");
        v.clear_cache();
        v.request_persistence();
        assert_eq!(*calls.0.lock().unwrap(), ["clear", "persist"]);
        assert!(v.requested);
    }
}
