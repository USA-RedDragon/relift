//! Exercise real egui responses. The queue can finish on cue and never runs a game.
use super::{inject, Buttons, Family};
#[cfg(not(target_arch = "wasm32"))]
mod capture;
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
    fn move_job_up(&mut self, id: JobId) -> bool {
        self.0.move_up(id).unwrap()
    }
    fn dismiss_job(&mut self, id: JobId) -> bool {
        self.0.dismiss(id).is_ok()
    }
    fn can_pause_job(&self, id: JobId) -> bool {
        self.0.job(id).is_some_and(Job::can_pause)
    }
    fn pause_job(&mut self, id: JobId, on: bool) {
        self.0.job_mut(id).unwrap().progress.pause = if on {
            crate::jobs::BuildPause::Held
        } else {
            crate::jobs::BuildPause::Running
        };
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
    textures: egui::TexturesDelta,
}
impl Drop for Walk {
    fn drop(&mut self) {
        self.textures.clear();
    }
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
            textures: Default::default(),
        };
        w.draw(Default::default());
        w
    }
    fn draw(&mut self, mut input: RawInput) {
        input.screen_rect = Some(Rect::from_min_size(Default::default(), self.size));
        self.frame = self
            .ctx
            .run_ui(input, |ui| self.app.show(ui, &Library, &mut self.jobs));
        self.textures
            .append(std::mem::take(&mut self.frame.textures_delta));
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

fn populate_queue(w: &mut Walk) -> [JobId; 4] {
    let push = |q: &mut BuildQueue, title: &str| {
        let id = q.enqueue(title, "", &[], &[]);
        q.job_mut(id).unwrap().request = Some(BuildRequest {
            cache_namespace: None,
            kind: crate::platform::BuildKind::Game,
            library: None,
            inputs: None,
            title: title.into(),
            project: title.into(),
            commands: vec![],
            target_ms: vec![],
            host_dir: None,
            targets: "Linux x86-64".into(),
            runtime: String::new(),
            source: None,
            originals: Default::default(),
            web_jobs: 0,
        });
        id
    };
    let q = &mut w.jobs.0;
    let done = push(q, "Finished build");
    assert_eq!(q.start_next(), Some(done));
    q.complete(done).unwrap();
    let active = push(q, "Program build");
    assert_eq!(q.start_next(), Some(active));
    assert!(q
        .job_mut(active)
        .unwrap()
        .progress
        .event(r#"{"row":"game","stage":"build","done":48,"total":100}"#));
    let a = push(q, "Library build");
    let b = push(q, "Game build");
    w.app.queue_open = true;
    w.settle();
    [active, a, b, done]
}

#[test]
fn controller_can_pause_resume_reorder_and_dismiss_queue_rows() {
    for width in [1280, 390] {
        let mut w = Walk::new(width);
        let [active, a, b, done] = populate_queue(&mut w);
        w.press(DPadDown);
        w.check("pause", "Pause");
        w.press(South);
        assert_eq!(
            w.jobs.0.job(active).unwrap().progress.pause,
            crate::jobs::BuildPause::Held
        );
        w.check("resume", "Resume");
        w.press(South);
        assert_eq!(
            w.jobs.0.job(active).unwrap().progress.pause,
            crate::jobs::BuildPause::Running
        );
        w.press(DPadDown);
        w.press(DPadDown);
        if !w.text(w.focus()).contains("Move up") {
            w.press(DPadLeft);
        }
        w.check("move up", "Move up");
        w.press(South);
        assert_eq!(w.jobs.0.waiting().map(Job::id).collect::<Vec<_>>(), [b, a]);
        w.check("focus follows the moved job", "Remove");
        w.press(DPadDown);
        w.press(DPadDown);
        if !w.text(w.focus()).contains("Dismiss") {
            w.press(DPadRight);
        }
        w.check("dismiss", "Dismiss");
        w.press(South);
        assert!(w.jobs.0.job(done).is_none());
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
        w.check("automatic", "Check for launcher updates automatically");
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
        w.check("cli-only", "Install relift CLI only");
        w.press(if width == 390 { DPadDown } else { DPadRight });
        w.check("releases", "Get launcher releases");
        if width != 390 {
            w.press(DPadLeft);
        }
        w.press(DPadDown);
        w.check("cli", "Also get the relift CLI");
        w.press(DPadDown);
        w.check("toggle", "Game Boy");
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
        w.check("automatic", "Check for launcher updates automatically");
        w.press(DPadUp);
        w.check("updates", "Check now");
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
        w.check("licenses settings tile", "Licenses");
        w.press(East);
        assert!(w.shown("Downloaded components"));
        if width == 1280 {
            for _ in 0..9 {
                w.press(DPadDown);
            }
            assert!(w.shown("Screen shaders"));
            assert!(w.text(w.focus()).contains("librashader"));
            for _ in 0..9 {
                w.press(DPadUp);
            }
        }
        assert!(w.text(w.focus()).contains("relift Launcher"));
        w.press(DPadDown);
        assert!(w.text(w.focus()).contains("relift command-line tool"));
        w.press(East);
        assert!(w.shown(crate::notices::MISSING));
        assert_eq!(
            crate::ui::navigation::focused_role(&w.ctx),
            Some(crate::ui::Role::LicenseReader)
        );
        w.press(South);
        assert!(w.text(w.focus()).contains("relift command-line tool"));
        w.press(South);
        w.check("licenses return", "Licenses");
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
fn source_hints_follow_the_builder_control_not_the_library_tile() {
    for width in [1280, 390] {
        let mut w = Walk::new(width);
        w.press(LeftTrigger);
        w.check("builder source", "Choose file");
        let footer = w.text(Rect::from_min_max(
            egui::pos2(0., w.size.y - 34.),
            egui::pos2(w.size.x, w.size.y),
        ));
        assert!(
            footer.contains("Select") && footer.contains("Back") && footer.contains("Queue"),
            "{footer}"
        );
        assert!(
            !footer.contains("Launch") && !footer.contains("Manage"),
            "stale Library hints: {footer}"
        );
    }
}

#[test]
fn source_control_labels_do_not_use_the_bold_heading_face() {
    let mut w = Walk::new(1280);
    w.press(LeftTrigger);
    let labels = [
        "Choose file…",
        "Choose folder…",
        "Source",
        "Queue",
        "Select",
        "Back",
    ];
    for label in labels {
        let faces: Vec<_> = w
            .frame
            .shapes
            .iter()
            .filter_map(|shape| match &shape.shape {
                egui::Shape::Text(text) if text.galley.text() == label => {
                    Some(text.galley.job.sections[0].format.font_id.family.clone())
                }
                _ => None,
            })
            .collect();
        assert!(!faces.is_empty(), "missing Source control {label}");
        assert!(
            faces
                .iter()
                .all(|face| *face == egui::FontFamily::Name("control".into())),
            "{label} uses {faces:?}"
        );
    }
}

#[test]
fn source_library_link_starts_after_the_mock_brand_gap() {
    for (width, x) in [(1006, 109.5), (351, 42.)] {
        let mut w = Walk::new(width);
        w.press(LeftTrigger);
        let pos = w
            .frame
            .shapes
            .iter()
            .find_map(|shape| match &shape.shape {
                egui::Shape::Text(text) if text.galley.text() == "‹ Library" => Some(text.pos.x),
                _ => None,
            })
            .expect("Library link");
        assert!(
            (pos - x).abs() <= 0.5,
            "Source Library starts at {pos}, expected {x} at width {width}"
        );
    }
}

#[test]
fn builder_pad_focus_has_the_approved_soft_spread_and_outline() {
    for width in [1006, 351] {
        let mut w = Walk::new(width);
        w.press(LeftTrigger);
        w.check("builder source", "Choose file");
        let focus = w.focus();
        assert!(w.frame.shapes.iter().any(|shape| matches!(&shape.shape,
            egui::Shape::Rect(ring) if ring.rect == focus && ring.stroke.width == 6. && ring.stroke.color == crate::ui::tone_soft()
        )), "pad focus needs the mockup's soft spread at {width}");
        assert!(w.frame.shapes.iter().any(|shape| matches!(&shape.shape,
            egui::Shape::Rect(ring) if ring.rect == focus.expand(2.) && ring.stroke.width == 3. && ring.stroke.color == crate::ui::tone_accent()
        )), "pad focus needs an offset outline at {width}");
    }
}

#[test]
fn pad_grid_shows_more_only_on_the_current_card() {
    for width in [1006, 351] {
        let mut w = Walk::new(width);
        let dots = |w: &Walk| {
            w.frame
                .shapes
                .iter()
                .filter_map(|shape| match &shape.shape {
                    egui::Shape::Circle(circle)
                        if circle.radius == 1.9 && circle.fill == egui::Color32::WHITE =>
                    {
                        Some(circle.center)
                    }
                    _ => None,
                })
                .collect::<Vec<_>>()
        };
        assert!(dots(&w).len() > 3, "mouse users retain their card actions");
        crate::ui::navigation::gamepad(&w.ctx, Family::Xbox);
        w.settle();
        let first = dots(&w);
        assert_eq!(
            first.len(),
            3,
            "one three-dot control in pad mode at width {width}"
        );
        assert!(first.iter().all(|point| w.focus().contains(*point)));
        w.press(DPadRight);
        let second = dots(&w);
        assert_eq!(second.len(), 3);
        assert!(second.iter().all(|point| w.focus().contains(*point)));
        assert_ne!(first, second, "the control follows pad focus");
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
        let file = crate::fixture_drop(std::env::var_os("RELIFT_GBC").unwrap().into());
        w.draw(RawInput {
            dropped_files: vec![file],
            ..Default::default()
        });
        w.settle();
        w.check("selected", "Change");
        w.advance("Continue");
        w.check("settings", "Choose folder");
        // Ninja alone controls this walk's Download step, not the user's loader cache.
        w.app.source.as_mut().unwrap().choose_executable_only();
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
        assert!(w.shown("Step 6 of 8") && w.shown("Ninja"));
        assert!(!w.shown("Add to queue") && w.jobs.0.jobs().is_empty());
        crate::fixture_file(&manifest, saved).unwrap();
        w.advance("Check again");
        assert!(w.shown("Step 5 of 7") && w.shown("Start build"));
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
        w.advance("Start build");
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
    #[cfg(all(target_os = "linux", target_arch = "x86_64"))]
    fn advance(&mut self, label: &str) {
        self.seek(label);
        self.press(South);
        let deadline = web_time::Instant::now() + Duration::from_secs(5);
        while self
            .app
            .source
            .as_ref()
            .is_some_and(crate::ui::source_view::SourceView::waiting)
        {
            assert!(
                web_time::Instant::now() < deadline,
                "preflight timed out after {label} at width {}",
                self.size.x
            );
            self.draw(Default::default());
        }
        self.settle();
    }
}
