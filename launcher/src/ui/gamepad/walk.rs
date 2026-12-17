//! Exercise real egui responses. The queue can finish on cue and never runs a game.
use super::{inject, Buttons, Family};
use crate::{
    BuildQueue, BuildRequest, Entry, Job, JobId, Launcher, LibrarySource, LibraryView, QueueEvent,
    QueueSink,
};
use egui::{Context, FullOutput, RawInput, Rect, Vec2};
use gilrs::{
    Button::{self, *},
    EventType,
};
use std::time::Duration;

struct Library;
impl LibrarySource for Library {
    fn entries(&self) -> Vec<Entry> {
        (1..=12)
            .map(|n| Entry {
                id: n.to_string(),
                // A wider third title must not steal Down from the first row.
                title: if n == 3 {
                    "Project 3 with a much longer title".into()
                } else {
                    format!("Project {n}")
                },
                detail: "Game Boy".to_owned(),
            })
            .collect()
    }
}
#[derive(Default)]
struct Jobs(BuildQueue, Vec<QueueEvent>);
impl QueueSink for Jobs {
    fn send(&mut self, event: QueueEvent) {
        self.1.push(event);
    }
    fn submit(&mut self, r: &BuildRequest) -> Result<JobId, String> {
        let id = self
            .0
            .enqueue(&r.title, "", r.commands.last().unwrap(), &[]);
        assert_eq!(self.0.start_next(), Some(id));
        Ok(id)
    }
    fn job(&self, id: JobId) -> Option<Job> {
        self.0.job(id).cloned()
    }
    fn jobs(&self) -> Vec<Job> {
        self.0.jobs().to_vec()
    }
    fn cancel_job(&mut self, _: JobId) {
        panic!("Cancel must require confirmation")
    }
}

struct Walk {
    ctx: Context,
    app: Launcher,
    pad: Buttons,
    jobs: Jobs,
    size: Vec2,
    frame: FullOutput,
}
impl Walk {
    fn new(width: u16) -> Self {
        let mut w = Self {
            ctx: Context::default(),
            app: Launcher::default(),
            pad: Buttons::default(),
            jobs: Jobs::default(),
            size: Vec2::new(width.into(), if width == 390 { 844. } else { 800. }),
            frame: Default::default(),
        };
        w.draw(Default::default());
        w
    }
    fn draw(&mut self, mut input: RawInput) {
        input.screen_rect = Some(Rect::from_min_size(Default::default(), self.size));
        self.frame = self
            .ctx
            .run_ui(input, |ui| self.app.show(ui, &Library, &mut self.jobs));
    }
    fn press(&mut self, button: Button) {
        let mut raw = RawInput::default();
        let code = button.to_nec().unwrap();
        let key = self
            .pad
            .event(EventType::ButtonPressed(button, code), Duration::ZERO)
            .unwrap();
        self.pad
            .event(EventType::ButtonReleased(button, code), Duration::ZERO);
        inject(&self.ctx, &mut raw, self.pad.family, key);
        self.draw(raw);
        self.settle();
    }
    fn key(&mut self, key: egui::Key) {
        let mut raw = RawInput::default();
        for pressed in [true, false] {
            raw.events.push(egui::Event::Key {
                key,
                physical_key: None,
                pressed,
                repeat: false,
                modifiers: Default::default(),
            });
        }
        self.draw(raw);
        self.settle();
    }
    fn settle(&mut self) {
        for _ in 0..3 {
            self.draw(Default::default());
        }
    }
    fn focus(&self) -> Rect {
        let id = self.ctx.memory(|m| m.focused()).expect("focused widget");
        self.ctx
            .read_response(id)
            .expect("widget on displayed screen")
            .rect
    }
    fn text(&self, area: Rect) -> String {
        self.frame
            .shapes
            .iter()
            .filter_map(|s| match &s.shape {
                egui::Shape::Text(t) if area.contains(t.visual_bounding_rect().center()) => {
                    Some(t.galley.text())
                }
                _ => None,
            })
            .collect::<Vec<_>>()
            .join(" | ")
    }
    fn check(&self, name: &str, label: &str) {
        let r = self.focus();
        let text = self.text(r);
        assert!(
            text.contains(label),
            "{name}: expected {label:?} at {r:?}, found {text:?}; {}",
            self.text(Rect::EVERYTHING)
        );
        assert!(
            Rect::from_min_size(Default::default(), self.size).contains_rect(r),
            "{name}: {r:?}"
        );
        assert!(self.frame.shapes.iter().any(|s|matches!(&s.shape,egui::Shape::Rect(ring) if ring.stroke.width>=3. && ring.stroke.color==crate::ui::tone_accent() && ring.rect.contains_rect(r))),"{name}: missing ring");
        eprintln!("{} {name}: {text} {r:?}", self.size.x);
    }
}

#[test]
fn release_offer_is_controller_ready_without_missing_glyphs() {
    for width in [1280, 390] {
        let mut w = Walk::new(width);
        w.app.upgrade.offer = Some(crate::releases::Offer {
            version: "1.2.1".into(),
            hash: "f".repeat(64),
            size: 128,
            url: String::new(),
            note: "A release note".into(),
        });
        w.app.upgrade.prompt = true;
        w.settle();
        assert!(w.shown("1.2.1"));
        assert!(
            !w.shown("→"),
            "The launcher typeface has no arrow glyph; use a vector."
        );
        w.press(DPadDown);
        w.check("automatic", "Check automatically");
        w.press(DPadDown);
        w.check("accept", "Update");
        w.press(DPadRight);
        w.check("defer", "Not now");
        w.press(DPadRight);
        w.check("skip", "Skip this version");
        w.press(DPadLeft);
        w.press(South);
        assert!(!w.app.preferences_open);
        assert!(w.app.components.views().is_empty());
    }
}

#[test]
fn library_activity_and_preferences() {
    for width in [1280, 390] {
        let mut w = Walk::new(width);
        let (fixture, index) = crate::manager::tests::release("pad-walk");
        w.app.components = crate::Manager::new(
            None,
            Some(&index),
            std::sync::Arc::new(crate::FileTransport),
        );
        w.app.components.set_host("linux-x64");
        std::fs::remove_dir_all(fixture).unwrap();
        assert!(w.app.components.catalog().is_ok());
        w.press(DPadRight);
        w.check("grid", "Project 2");
        w.press(West);
        w.check("game-settings-menu", "Program settings");
        w.press(South);
        w.check("game-settings-no-profile", "Done");
        assert_eq!(w.jobs.1.pop(), Some(QueueEvent::GameSettings("2".into())));
        w.press(East);
        w.check("game-settings-return", "Project 2");
        w.press(West);
        w.press(DPadRight);
        w.check("menu", "Mods");
        w.press(DPadRight);
        w.check("menu-next", "Build settings");
        w.press(East);
        w.check("return", "Project 2");
        w.press(DPadUp);
        w.check("search", "Search library");
        w.press(South);
        w.check("keyboard", "A");
        w.press(East);
        w.check("search-return", "Search library");
        w.press(DPadRight);
        w.press(South);
        assert_eq!(w.app.view, LibraryView::List);
        w.press(DPadDown);
        w.check("list", "Project 1");
        w.press(DPadDown);
        w.check("list-next", "Project 2");
        w.press(South);
        assert_eq!(w.jobs.1, [QueueEvent::Launch("2".into())]);
        w.press(DPadUp);
        w.press(DPadUp);
        w.press(DPadRight);
        w.press(DPadRight);
        w.press(South);
        assert_eq!(w.app.view, LibraryView::Details);
        w.press(DPadDown);
        w.check("details", "Project 1");
        w.press(DPadDown);
        w.pad.family = Family::Playstation;
        w.press(RightTrigger);
        w.check("queue", "New build");
        w.press(RightTrigger);
        w.check("get", "Get components");
        w.press(DPadDown);
        w.check("releases", "Get launcher releases");
        w.press(DPadDown);
        w.check("cli", "relift CLI");
        if width == 390 {
            w.press(DPadDown);
            w.check("cli-only", "Install relift CLI only");
        }
        w.press(DPadDown);
        w.check("toggle", if width == 390 { "All" } else { "Game Boy" });
        w.press(RightTrigger);
        w.check("installed", "Installed");
        w.press(DPadDown);
        w.check("installed-next", "Add more");
        w.press(LeftTrigger);
        w.check("previous", "Get components");
        w.pad.family = Family::Nintendo;
        w.press(Start);
        w.check("preferences", "Updates");
        w.press(East);
        w.check("updates", "Check now");
        w.press(DPadDown);
        w.check("automatic", "Check automatically");
        w.press(South);
        w.check("return to settings", "Updates");
        w.press(DPadDown);
        w.check("extras", "Upscalers and add-ons");
        w.press(East);
        w.check("addons", "Choose folder");
        assert!(!w.text(Rect::EVERYTHING).contains("XeSS"));
        w.press(South);
        w.check("return", "Upscalers and add-ons");
        w.press(DPadDown);
        w.check("offline", "Offline components");
        w.press(DPadDown);
        w.check("preferences-next", "Installed components");
        w.press(DPadDown);
        w.check("limit", "3");
        w.press(East);
        w.check("choices", "1");
        w.press(DPadDown);
        w.check("choices-next", "2");
        w.press(South);
        w.check("choices-return", "3");
        w.press(DPadDown);
        w.check("default view", "Details");
        w.press(DPadDown);
        assert_eq!(
            crate::ui::navigation::focused_role(&w.ctx),
            Some(crate::ui::Role::Slider)
        );
        w.press(DPadRight);
        assert!(w.shown("25 GiB"));
        w.press(DPadDown);
        w.check("cpu", "Use available CPUs");
        w.press(DPadDown);
        w.check("build type", "Release");
        w.press(DPadDown);
        w.check("targets", "Default targets");
        w.press(East);
        w.press(DPadDown);
        w.check("target", "This device");
        w.press(South);
        w.check("library-return", "Project 2");
    }
}

impl Walk {
    fn shown(&self, text: &str) -> bool {
        self.text(Rect::EVERYTHING).contains(text)
    }
}

/// The options screen with only a controller: D-pad through the choice buttons, left and right on the
/// slider, each option's reset, Reset all, Done, and B returning to the Options control it came from.
#[test]
fn mod_options_with_the_controller() {
    for width in [1280, 390] {
        let dir = tempfile::tempdir().unwrap();
        let mut w = Walk::new(width);
        w.app.source = Some(crate::ui::source_view::SourceView::with_test_mods(
            dir.path(),
        ));
        w.settle();
        w.press(DPadDown);
        w.seek("Shadows");
        w.check("list", "Shadows");
        w.press(DPadRight);
        w.check("options-button", if width == 390 { "" } else { "Options" });
        w.press(South);
        assert!(w.shown("Shadows options"), "{}", w.text(Rect::EVERYTHING));
        w.seek("1 · 1024 px");
        w.check("choice", "1 · 1024 px");
        w.press(South);
        assert!(w.shown("1 changed from default"));
        w.press(DPadRight);
        w.check("choice-next", "2 · 2048 px");
        w.press(DPadLeft);
        w.check("choice-first", "1 · 1024 px");
        for _ in 0..3 {
            if crate::ui::navigation::focused_role(&w.ctx) == Some(crate::ui::Role::Slider) {
                break;
            }
            w.press(DPadDown);
        }
        assert_eq!(
            crate::ui::navigation::focused_role(&w.ctx),
            Some(crate::ui::Role::Slider)
        );
        assert!(w.shown("1.5×"), "Down onto the slider must not move it");
        w.press(DPadLeft);
        assert!(w.shown("1.4×"), "{}", w.text(Rect::EVERYTHING));
        w.press(DPadRight);
        w.press(DPadRight);
        assert!(w.shown("1.6×"));
        w.press(DPadUp);
        w.check("option-reset", "Reset to 2 · 2048 px");
        w.press(South);
        assert!(
            w.shown("1 changed from default"),
            "only the slider is still changed"
        );
        w.seek("Done");
        w.press(DPadLeft);
        w.check("reset-all", "Reset all");
        w.press(South);
        assert!(w.shown("1.5×") && !w.shown("1.6×"));
        assert!(!w.shown("changed from default"));
        w.seek("Done");
        w.check("done", "Done");
        w.press(South);
        assert!(!w.shown("Shadows options"));
        w.check("back-on-options", if width == 390 { "" } else { "Options" });
        w.press(South);
        assert!(w.shown("Shadows options"));
        w.press(East);
        assert!(!w.shown("Shadows options"));
        w.check(
            "b-back-on-options",
            if width == 390 { "" } else { "Options" },
        );
    }
}

#[test]
fn controller_preset_focuses_the_first_title_without_a_button_press() {
    for width in [1280, 390] {
        let mut w = Walk::new(width);
        crate::ui::navigation::gamepad(&w.ctx, Family::Xbox);
        w.settle();
        w.check("initial pad focus", "Project 1");
    }
}

#[test]
fn row_menus_do_not_require_the_missing_vertical_ellipsis_glyph() {
    for view in [LibraryView::List, LibraryView::Details] {
        let mut w = Walk::new(390);
        w.app.view = view;
        w.settle();
        assert!(!w.shown("⋮"));
    }
}

#[test]
fn keyboard_alone_reaches_the_same_stops() {
    for width in [1280, 390] {
        let mut w = Walk::new(width);
        w.key(egui::Key::ArrowRight);
        w.check("grid", "Project 2");
        w.key(egui::Key::ArrowUp);
        w.check("search", "Search library");
        w.key(egui::Key::ArrowRight);
        w.key(egui::Key::Enter);
        assert_eq!(w.app.view, LibraryView::List);
        w.key(egui::Key::ArrowDown);
        w.check("list", "Project 1");
        w.key(egui::Key::Enter);
        assert_eq!(w.jobs.1, [QueueEvent::Launch("1".into())]);
        w.key(egui::Key::PageDown);
        w.check("queue", "New build");
        w.key(egui::Key::Escape);
        w.check("library-return", "Project 1");
        w.key(egui::Key::F2);
        w.check("preferences", "Updates");
    }
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
#[ignore = "set RELIFT_BINARY and RELIFT_GBC for the real settings and resources probes"]
fn builder_steps_and_confirmation() {
    for width in [1280, 390] {
        let root = tempfile::tempdir().unwrap();
        let mut w = Walk::new(width);
        w.app.library_root = Some(root.path().to_owned());
        w.app.relift = Some(std::env::var_os("RELIFT_BINARY").unwrap().into());
        w.press(LeftTrigger);
        w.check("source", "Choose file");
        w.press(if width == 1280 { DPadRight } else { DPadDown });
        w.check("source-folder", "Choose folder");
        w.press(South);
        w.check("path", "Type a path");
        w.press(South);
        w.check("path-keys", "A");
        w.press(East);
        w.check("path-return", "Type a path");
        w.press(East);
        w.check("source-again", "Choose file");
        let file = egui::DroppedFile {
            path: Some(std::env::var_os("RELIFT_GBC").unwrap().into()),
            ..Default::default()
        };
        w.draw(RawInput {
            dropped_files: vec![file],
            ..Default::default()
        });
        w.settle();
        w.check("selected", "Change");
        w.advance("Continue");
        w.check("settings", "Choose folder");
        let manifest = std::fs::read_dir(root.path())
            .unwrap()
            .next()
            .unwrap()
            .unwrap()
            .path()
            .join("relift.toml");
        let saved = std::fs::read(&manifest).unwrap();
        crate::fixture_file(
            &manifest,
            b"[toolchain]\nninja = \"missing-ninja-fixture\"\n",
        )
        .unwrap();
        w.advance("Continue");
        w.advance("Continue");
        w.advance("Continue");
        w.check("review-missing-tool", "Edit");
        w.advance("Continue");
        w.check("download", "Open download page");
        crate::fixture_file(&manifest, saved).unwrap();
        w.advance("Check again");
        w.press(East);
        w.press(East);
        assert!(w.shown("Load order"));
        w.press(East);
        w.check("settings-return", "Choose folder");
        w.advance("Continue");
        assert!(w.shown("Load order"));
        w.advance("Continue");
        assert_eq!(
            crate::ui::navigation::focused_role(&w.ctx),
            Some(crate::ui::Role::Slider)
        );
        w.check("resources", "");
        w.press(DPadLeft);
        w.advance("Continue");
        w.check("review", "Edit");
        w.advance("Add to queue");
        w.check("build", "Library");
        w.seek("Cancel build");
        w.press(South);
        w.check("confirm", "Keep building");
        w.press(DPadRight);
        w.check("confirm-stop", "Cancel build");
        w.press(East);
        assert!(w.app.source.is_some());
        let id = w.jobs.0.active().unwrap().id();
        w.jobs.0.complete(id).unwrap();
        w.settle();
        w.check("result", "Library");
        w.press(East);
        w.check("builder-return", "Project 1");
    }
}
impl Walk {
    fn seek(&mut self, label: &str) {
        for _ in 0..32 {
            if self.text(self.focus()).contains(label) {
                return;
            }
            let id = self.ctx.memory(|m| m.focused());
            self.press(DPadDown);
            if self.ctx.memory(|m| m.focused()) == id {
                break;
            }
        }
        for _ in 0..3 {
            if self.text(self.focus()).contains(label) {
                return;
            }
            self.press(DPadRight);
        }
        self.check("seek", label);
    }
    fn advance(&mut self, label: &str) {
        self.seek(label);
        self.press(South);
    }
}
