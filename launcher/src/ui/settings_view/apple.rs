//! The active developer directory, never a downloaded component. Probe only on
//! entering Settings and on explicit recheck, not while painting each frame.
use super::note;
use crate::ui::{bold, source_view, Navigate};
use egui::{Button, Frame, RichText, Ui};
use std::path::Path;

#[derive(Debug, Default)]
pub(super) struct Setup {
    installer: bool,
    store: bool,
    checked: bool,
    error: Option<&'static str>,
}

#[derive(Debug, Default, Clone, Copy, PartialEq, Eq)]
pub(super) enum Tools {
    #[default]
    OtherHost,
    Missing,
    MacOnly,
    Xcode,
}

fn sdk(name: &str) -> bool {
    let resolve = |args: &[&str]| {
        let output = relift_proc::command("/usr/bin/xcrun")
            .args(["--sdk", name])
            .args(args)
            .output()
            .ok()?;
        output
            .status
            .success()
            .then_some(String::from_utf8(output.stdout).ok()?)
    };
    resolve(&["--show-sdk-path"]).is_some_and(|s| Path::new(s.trim()).is_dir())
        && resolve(&["-f", "clang"]).is_some_and(|s| Path::new(s.trim()).is_file())
}

impl Tools {
    /// Names the state for `RELIFT_APPLE_TOOLS`, which screenshots and tests
    /// use to draw each state of the picker on any host.
    fn named(name: &str) -> Option<Self> {
        match name {
            "other" => Some(Self::OtherHost),
            "missing" => Some(Self::Missing),
            "clt" => Some(Self::MacOnly),
            "xcode" => Some(Self::Xcode),
            _ => None,
        }
    }

    pub(super) fn detect() -> Self {
        if let Some(named) = std::env::var("RELIFT_APPLE_TOOLS")
            .ok()
            .and_then(|v| Self::named(&v))
        {
            return named;
        }
        if !cfg!(target_os = "macos") {
            return Self::OtherHost;
        }
        // xcrun itself may open an install dialog if no tools are selected.
        if !relift_proc::command("/usr/bin/xcode-select")
            .arg("-p")
            .output()
            .is_ok_and(|o| o.status.success())
            || !sdk("macosx")
        {
            Self::Missing
        } else if sdk("iphoneos") && sdk("iphonesimulator") {
            Self::Xcode
        } else {
            Self::MacOnly
        }
    }

    pub(super) fn unavailable(self, os: &str) -> Option<&'static str> {
        match os {
            "macOS" if matches!(self, Self::Xcode | Self::MacOnly) => None,
            "iOS" | "iOS Simulator" if self == Self::Xcode => None,
            "macOS" | "iOS" | "iOS Simulator" => Some(if self == Self::OtherHost {
                if cfg!(target_os = "linux") {
                    "Provide a matching SDK with --apple-sdk."
                } else {
                    "Requires a Mac with Apple developer tools."
                }
            } else {
                "Apple developer tools required."
            }),
            _ => None,
        }
    }

    pub(super) fn show(&mut self, ui: &mut Ui, setup: &mut Setup) {
        note(ui, match self {
            Self::OtherHost if cfg!(target_os = "linux") => "Apple cross-builds are signed ad hoc. Installing on an iPhone requires a development signature and provisioning profile.",
            Self::OtherHost => "Apple targets require a Mac.",
            Self::Missing => "Install Command Line Tools for macOS or full Xcode for iOS. Apple targets are unavailable until then.",
            Self::MacOnly => "macOS SDK ready. Install full Xcode for iOS targets.",
            Self::Xcode => "macOS SDK, Xcode and iOS SDKs found. Signing checked before build.",
        });
        if !matches!(self, Self::Missing | Self::MacOnly) {
            return;
        }
        ui.add_space(10.);
        Frame::new()
            .fill(source_view::tone_bg())
            .inner_margin(16)
            .corner_radius(9)
            .show(ui, |ui| setup.guide(ui, self));
    }
}

impl Setup {
    fn guide(&mut self, ui: &mut Ui, tools: &mut Tools) {
        ui.set_min_width(ui.available_width());
        ui.label(RichText::new("Apple developer tools").font(bold(15.)));
        let missing = *tools == Tools::Missing;
        note(
            ui,
            if missing {
                "For macOS, confirm Install in the Apple dialog. For iOS, install Xcode instead."
            } else {
                "For iOS, install Xcode and open it once to finish setup."
            },
        );
        if self.checked {
            note(ui, "If Xcode is installed, select it in Xcode Settings → Locations → Command Line Tools.");
        }
        ui.add_space(10.);
        let phone = ui.available_width() < 480.;
        let mut again = false;
        ui.horizontal_wrapped(|ui| {
            ui.spacing_mut().interact_size.y = 44.;
            if missing {
                self.install_button(ui);
            }
            self.store_button(ui);
            if !phone {
                again = self.again_link(ui, missing);
            }
        });
        if phone {
            ui.horizontal(|ui| {
                ui.spacing_mut().interact_size.y = 44.;
                again = self.again_link(ui, missing);
            });
        }
        if again {
            *tools = Tools::detect();
            *self = Self {
                checked: true,
                ..Default::default()
            };
            ui.ctx().request_repaint();
        }
        if let Some(error) = self.error {
            ui.colored_label(source_view::tone_error(), error);
        }
    }

    fn again_link(&self, ui: &mut Ui, missing: bool) -> bool {
        let label = match (self.checked, missing) {
            (false, _) => "Check again",
            (true, true) => "Checked · SDK missing",
            (true, false) => "Checked · Xcode missing",
        };
        ui.link(label).nav().clicked()
    }

    fn install_button(&mut self, ui: &mut Ui) {
        let label = if self.installer {
            "Waiting for Apple installer…"
        } else {
            "Install Command Line Tools…"
        };
        if ui
            .add_enabled(!self.installer, Button::new(label))
            .nav()
            .clicked()
        {
            self.installer = launch("/usr/bin/xcode-select", "--install");
            self.error = (!self.installer)
                .then_some("Could not open the Apple installer. Check again or install Xcode.");
        }
    }

    fn store_button(&mut self, ui: &mut Ui) {
        let label = if self.store {
            "Waiting for Xcode…"
        } else {
            "Open Xcode in App Store…"
        };
        if ui
            .add_enabled(!self.store, Button::new(label))
            .nav()
            .clicked()
        {
            self.store = launch(
                "/usr/bin/open",
                "macappstore://apps.apple.com/app/id497799835",
            );
            self.error = (!self.store)
                .then_some("Could not open the App Store. Search for Xcode in the App Store.");
        }
    }
}

fn launch(program: &str, arg: &str) -> bool {
    cfg!(target_os = "macos")
        && relift_proc::command(program)
            .arg(arg)
            .output()
            .is_ok_and(|out| out.status.success())
}

#[test]
fn state_names_map_to_every_state_and_reject_others() {
    assert_eq!(Tools::named("other"), Some(Tools::OtherHost));
    assert_eq!(Tools::named("missing"), Some(Tools::Missing));
    assert_eq!(Tools::named("clt"), Some(Tools::MacOnly));
    assert_eq!(Tools::named("xcode"), Some(Tools::Xcode));
    assert_eq!(Tools::named("Xcode"), None);
}

#[test]
fn check_again_refreshes_the_picker_without_changing_the_selection() {
    let ctx = egui::Context::default();
    crate::ui::install_fonts(&ctx);
    let mut setup = Setup {
        installer: true,
        store: true,
        ..Default::default()
    };
    let mut tools = Tools::Missing;
    let mut frame = |events| {
        crate::test_frame(
            &ctx,
            egui::RawInput {
                events,
                ..Default::default()
            },
            |ui| tools.show(ui, &mut setup),
        )
    };
    let pos = frame(vec![])
        .shapes
        .iter()
        .find_map(|s| match &s.shape {
            egui::Shape::Text(t) if t.galley.text() == "Check again" => {
                Some(t.visual_bounding_rect().center())
            }
            _ => None,
        })
        .unwrap();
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
    assert!(setup.checked && !setup.installer && !setup.store);
    assert_eq!(tools, Tools::detect());
}

#[test]
fn check_again_sits_on_its_own_line_on_a_phone() {
    let ctx = egui::Context::default();
    crate::ui::install_fonts(&ctx);
    let mut tools = Tools::Missing;
    let mut setup = Setup::default();
    let positions = |width: f32, tools: &mut Tools, setup: &mut Setup| {
        let mut out = std::collections::HashMap::new();
        let result = crate::test_frame(
            &ctx,
            egui::RawInput {
                screen_rect: Some(egui::Rect::from_min_size(
                    egui::Pos2::ZERO,
                    egui::vec2(width, 900.),
                )),
                ..Default::default()
            },
            |ui| tools.show(ui, setup),
        );
        for s in &result.shapes {
            if let egui::Shape::Text(t) = &s.shape {
                out.insert(t.galley.text().to_owned(), t.visual_bounding_rect());
            }
        }
        out
    };
    let phone = positions(358., &mut tools, &mut setup);
    let (store, check) = (phone["Open Xcode in App Store…"], phone["Check again"]);
    assert!(check.min.y > store.max.y, "{check:?} {store:?}");
    let wide = positions(1000., &mut tools, &mut setup);
    assert!(wide["Check again"].min.y < wide["Open Xcode in App Store…"].max.y);
}
