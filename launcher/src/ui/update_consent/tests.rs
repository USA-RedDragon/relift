use super::super::Launcher;
use crate::{upgrade::Updates, Recorder};
use egui::{pos2, Context, Event, FullOutput, Key, Modifiers, Rect, Shape};

const PROMPT: &str = "Check for launcher updates?";
const YES: &str = "Yes, check automatically";

struct App {
    dir: tempfile::TempDir,
    launcher: Launcher,
    queue: Recorder,
    ctx: Context,
    screen: Rect,
}

impl App {
    fn new(screen: Rect, dark: bool) -> Self {
        let dir = tempfile::tempdir().unwrap();
        let upgrade = Updates::new(dir.path().to_owned(), Some("missing-update-fixture"));
        Self {
            dir,
            launcher: Launcher {
                upgrade,
                check_updates: true,
                dark,
                ..Launcher::default()
            },
            queue: Recorder::default(),
            ctx: Context::default(),
            screen,
        }
    }

    fn frame(&mut self, events: Vec<egui::Event>) -> FullOutput {
        crate::test_frame(
            &self.ctx,
            egui::RawInput {
                events,
                screen_rect: Some(self.screen),
                ..Default::default()
            },
            |ui| self.launcher.show(ui, &(), &mut self.queue),
        )
    }

    fn open(&mut self) -> FullOutput {
        self.frame(vec![]);
        self.frame(vec![]);
        self.frame(vec![])
    }

    fn restart(&mut self) -> FullOutput {
        self.ctx = Context::default();
        self.launcher = Launcher {
            upgrade: Updates::new(self.dir.path().to_owned(), Some("missing-update-fixture")),
            check_updates: true,
            dark: self.launcher.dark,
            ..Launcher::default()
        };
        self.open()
    }

    fn press(&mut self, key: Key, keyboard: bool, modifiers: Modifiers) -> FullOutput {
        self.frame(
            [true, false]
                .map(|pressed| Event::Key {
                    key,
                    physical_key: keyboard.then_some(key),
                    pressed,
                    repeat: false,
                    modifiers,
                })
                .into(),
        )
    }

    fn pad(&mut self, code: u32) -> FullOutput {
        use super::super::gamepad::{android_key, Family};
        use winit::keyboard::{NativeKeyCode, PhysicalKey};
        let key = android_key(PhysicalKey::Unidentified(NativeKeyCode::Android(code))).unwrap();
        super::super::navigation::gamepad(&self.ctx, Family::Xbox);
        self.press(key, false, Modifiers::NONE)
    }

    fn focused(&self, out: &FullOutput, label: &str) -> bool {
        self.ctx
            .memory(|m| m.focused())
            .and_then(|id| self.ctx.read_response(id))
            .is_some_and(|response| texts(out, label).any(|r| response.rect.contains_rect(r)))
    }
}

fn text(out: &FullOutput, label: &str) -> Option<Rect> {
    texts(out, label).next()
}

fn texts<'a>(out: &'a FullOutput, label: &'a str) -> impl Iterator<Item = Rect> + 'a {
    out.shapes
        .iter()
        .filter_map(move |clipped| match &clipped.shape {
            Shape::Text(shape) if shape.galley.text() == label => {
                let rect = shape.visual_bounding_rect();
                assert!(
                    clipped.clip_rect.expand(1.).contains_rect(rect),
                    "{label} is clipped"
                );
                Some(rect)
            }
            _ => None,
        })
}

#[test]
fn update_consent_first_launch_defaults_to_no() {
    for (size, dark) in [(pos2(1280., 448.), false), (pos2(390., 410.), true)] {
        let mut app = App::new(Rect::from_min_max(pos2(0., 0.), size), dark);
        let out = app.open();
        for label in [
            "Your library is empty",
            PROMPT,
            "Allow relift to check GitHub for launcher updates automatically? This won’t download or install anything.",
            "You can change this in App settings → Updates.",
            YES,
            "Move",
            "Select",
        ] {
            assert!(text(&out, label).is_some(), "Missing: {label}");
        }
        let focused = app.ctx.memory(|m| m.focused()).unwrap();
        let focus_rect = app.ctx.read_response(focused).unwrap().rect;
        let no: Vec<_> = texts(&out, "No").collect();
        assert_eq!(no.len(), 2, "No button and B / No hint");
        assert!(
            no.iter().any(|rect| focus_rect.contains_rect(*rect)),
            "{size:?}: {focused:?} {focus_rect:?} does not match {no:?}"
        );
        assert!(!app
            .dir
            .path()
            .join("fixture-updates/preferences.json")
            .exists());
    }
}

#[test]
fn update_consent_dpad_down_then_a_saves_yes_across_restart() {
    let mut app = App::new(Rect::from_min_max(pos2(0., 0.), pos2(390., 410.)), true);
    app.open();
    let out = app.pad(20);
    assert!(app.focused(&out, YES), "D-pad Down did not focus Yes");
    app.pad(96);
    assert!(app.launcher.upgrade.auto());
    assert!(text(&app.frame(vec![]), PROMPT).is_none());
    assert!(text(&app.restart(), PROMPT).is_none());
    assert!(app.launcher.upgrade.auto());
}

#[test]
fn update_consent_escape_and_b_save_no_even_when_yes_is_focused() {
    for keyboard in [true, false] {
        let mut app = App::new(Rect::from_min_max(pos2(0., 0.), pos2(390., 410.)), true);
        app.open();
        if keyboard {
            app.press(Key::ArrowRight, true, Modifiers::NONE);
        } else {
            app.pad(22);
        }
        let out = app.frame(vec![]);
        assert!(app.focused(&out, YES));
        if keyboard {
            app.press(Key::Escape, true, Modifiers::NONE);
        } else {
            app.pad(97);
        }
        assert!(text(&app.frame(vec![]), PROMPT).is_none());
        assert_eq!(app.launcher.upgrade.status, "Not checked yet");
        assert!(text(&app.restart(), PROMPT).is_none());
        assert!(!app.launcher.upgrade.auto());
    }
}

#[test]
fn update_consent_help_paints_arrow_without_using_a_font_glyph() {
    let mut app = App::new(Rect::from_min_max(pos2(0., 0.), pos2(390., 410.)), true);
    let out = app.open();
    let help = out
        .shapes
        .iter()
        .find_map(|clipped| match &clipped.shape {
            Shape::Text(shape)
                if shape.galley.text() == "You can change this in App settings → Updates." =>
            {
                Some(shape)
            }
            _ => None,
        })
        .unwrap();
    let (row, glyph) = help
        .galley
        .rows
        .iter()
        .find_map(|row| {
            row.glyphs
                .iter()
                .find(|glyph| glyph.chr == '→')
                .map(|glyph| (row, glyph))
        })
        .unwrap();
    let origin = help.pos.to_vec2() + row.pos.to_vec2();
    let arrow_cell = glyph.logical_rect().translate(origin);
    assert!(
        out.shapes.iter().any(|clipped| match &clipped.shape {
            Shape::LineSegment { points, .. } => {
                points[0].y == points[1].y
                    && points[0].x < points[1].x
                    && points.iter().all(|point| arrow_cell.contains(*point))
            }
            _ => false,
        }),
        "No right-arrow shaft was painted in the help text"
    );
    let arrow_span = help.galley.job.text.find('→').unwrap();
    let format = &help
        .galley
        .job
        .sections
        .iter()
        .find(|section| {
            (section.byte_range.start.0..section.byte_range.end.0).contains(&arrow_span)
        })
        .unwrap()
        .format;
    assert_eq!(
        format.color,
        egui::Color32::TRANSPARENT,
        "The font glyph must not paint behind the arrow"
    );
}
