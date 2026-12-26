//! Normalize gilrs events before driving the same egui controls as the keyboard.
use egui::Key;
use gilrs::{Axis, Button, EventType};
use std::time::Duration;

use web_time::Instant;

#[derive(Clone, Copy, Default, Debug, PartialEq, Eq)]
pub(super) enum Family {
    #[default]
    Xbox,
    Playstation,
    Nintendo,
}
impl Family {
    fn detect(vendor: Option<u16>, name: &str) -> Self {
        let name = name.to_lowercase();
        if vendor == Some(0x057e)
            || name.contains("nintendo")
            || name.contains("joy-con")
            || name.contains("switch pro")
        {
            Self::Nintendo
        } else if vendor == Some(0x054c)
            || ["playstation", "dualshock", "dualsense", "sony"]
                .iter()
                .any(|s| name.contains(s))
        {
            Self::Playstation
        } else {
            Self::Xbox
        }
    }
    fn parse(name: &str) -> Option<Self> {
        Some(match name.to_lowercase().as_str() {
            "xbox" => Self::Xbox,
            "playstation" | "ps" => Self::Playstation,
            "nintendo" | "switch" => Self::Nintendo,
            _ => return None,
        })
    }
    fn key(self, b: Button) -> Option<Key> {
        Some(match b {
            Button::DPadUp => Key::ArrowUp,
            Button::DPadDown => Key::ArrowDown,
            Button::DPadLeft => Key::ArrowLeft,
            Button::DPadRight => Key::ArrowRight,
            Button::South if self == Self::Nintendo => Key::Escape,
            Button::East if self == Self::Nintendo => Key::Enter,
            Button::South => Key::Enter,
            Button::East => Key::Escape,
            Button::West => Key::X,
            Button::North => Key::Y,
            Button::LeftTrigger => Key::PageUp,
            Button::RightTrigger => Key::PageDown,
            Button::Start => Key::F2,
            _ => return None,
        })
    }
}

/// Whether the window system reports focus: a page's canvas that holds focus from the start never
/// sends the event, so there `raw.focused` stays false, and the browser itself hides unfocused pages' pads.
const WINDOW_FOCUS_REPORTED: bool = cfg!(not(target_arch = "wasm32"));

fn listens(focus_reported: bool, focused: bool) -> bool {
    focused || !focus_reported
}

/// Keep the cadence in sync with runtime/core/menu_input.h.
const REPEAT_DELAY: Duration = Duration::from_millis(385);
const REPEAT_INTERVAL: Duration = Duration::from_millis(75);

#[derive(Default)]
struct Buttons {
    family: Family,
    held: Option<(Button, Duration)>,
    stick: [f32; 2],
    direction: Option<Button>,
}
impl Buttons {
    fn event(&mut self, event: EventType, now: Duration) -> Option<Key> {
        match event {
            EventType::ButtonPressed(button, _) => self.press(button, now),
            EventType::ButtonReleased(button, _) => {
                self.release(button);
                None
            }
            EventType::AxisChanged(axis @ (Axis::LeftStickX | Axis::LeftStickY), value, _) => {
                self.stick[usize::from(axis == Axis::LeftStickY)] = value;
                let [x, y] = self.stick;
                let next = if x.abs().max(y.abs()) < 0.62 {
                    None
                } else if x.abs() > y.abs() {
                    Some(if x > 0. {
                        Button::DPadRight
                    } else {
                        Button::DPadLeft
                    })
                } else {
                    Some(if y > 0. {
                        Button::DPadUp
                    } else {
                        Button::DPadDown
                    })
                };
                if self.direction == next {
                    return None;
                }
                if let Some(old) = self.direction.take() {
                    self.release(old);
                }
                self.direction = next;
                self.press(next?, now)
            }
            _ => None,
        }
    }
    fn release(&mut self, b: Button) {
        if self.held.is_some_and(|(held, _)| b == held) {
            self.held = None;
        }
    }
    fn press(&mut self, b: Button, now: Duration) -> Option<Key> {
        let key = self.family.key(b)?;
        self.held = b.is_dpad().then_some((b, now + REPEAT_DELAY));
        Some(key)
    }
    fn repeat(&mut self, now: Duration) -> Option<Key> {
        let (b, at) = self.held?;
        if now < at {
            return None;
        }
        self.held = Some((b, now + REPEAT_INTERVAL));
        self.family.key(b)
    }
}

pub struct Gamepads {
    source: gilrs::Gilrs,
    since: Instant,
    pads: std::collections::HashMap<gilrs::GamepadId, Buttons>,
    preset: Option<Family>,
    #[cfg(debug_assertions)]
    replay: Option<(Buttons, std::sync::mpsc::Receiver<Button>)>,
}

impl Gamepads {
    pub fn open() -> Option<Self> {
        let source = gilrs::Gilrs::new()
            .map_err(|e| eprintln!("Gamepad input unavailable: {e}"))
            .ok()?;
        Some(Self {
            source,
            since: Instant::now(),
            pads: Default::default(),
            preset: None,
            #[cfg(debug_assertions)]
            replay: None,
        })
    }
    /// Start in controller mode with this family's prompts, as if its first button was pressed.
    /// For `--pad` captures and handhelds that report no event until the first press.
    /// Returns `None` for an unknown family name.
    pub fn with_family(mut self, name: &str) -> Option<Self> {
        #[cfg(debug_assertions)]
        if let Some(name) = name.strip_suffix(":stdin") {
            let family = Family::parse(name)?;
            self.preset = Some(family);
            let (tx, rx) = std::sync::mpsc::sync_channel(16);
            self.replay = Some((
                Buttons {
                    family,
                    ..Default::default()
                },
                rx,
            ));
            crate::platform::tasks::threaded(move || {
                for line in std::io::stdin().lines().map_while(Result::ok) {
                    let button = match line.trim() {
                        "up" => Button::DPadUp,
                        "down" => Button::DPadDown,
                        "left" => Button::DPadLeft,
                        "right" => Button::DPadRight,
                        "south" => Button::South,
                        "east" => Button::East,
                        "west" => Button::West,
                        "north" => Button::North,
                        "lb" => Button::LeftTrigger,
                        "rb" => Button::RightTrigger,
                        "start" => Button::Start,
                        _ => {
                            eprintln!("Unknown controller button: {line}");
                            break;
                        }
                    };
                    if tx.send(button).is_err() {
                        break;
                    }
                }
            });
            return Some(self);
        }
        self.preset = Some(Family::parse(name)?);
        Some(self)
    }
    /// One action per frame so a fast direction + accept lands on the new control.
    pub fn poll(&mut self, ctx: &egui::Context, raw: &mut egui::RawInput, captured: bool) {
        let now = self.since.elapsed();
        ctx.data_mut(|d| d.insert_temp(egui::Id::unique("launcher-right-stick-y"), 0f32));
        if let Some(family) = self.preset.take() {
            super::navigation::gamepad(ctx, family);
        }
        if captured || !listens(WINDOW_FOCUS_REPORTED, raw.focused) {
            self.pads.clear();
            while self.source.next_event().is_some() {}
            return;
        }
        #[cfg(debug_assertions)]
        if let Some((pad, rx)) = &mut self.replay {
            if let Ok(button) = rx.try_recv() {
                let code = button.to_nec().expect("mapped controller button");
                if let Some(key) = pad.event(EventType::ButtonPressed(button, code), now) {
                    inject(ctx, raw, pad.family, key);
                }
                pad.event(EventType::ButtonReleased(button, code), now);
            }
            return;
        }
        let mut injected = false;
        while let Some(e) = self.source.next_event() {
            if e.event == EventType::Disconnected {
                self.pads.remove(&e.id);
                continue;
            }
            let pad = self.pads.entry(e.id).or_insert_with(|| {
                let p = self.source.gamepad(e.id);
                Buttons {
                    family: Family::detect(p.vendor_id(), p.name()),
                    ..Default::default()
                }
            });
            if let Some(key) = pad.event(e.event, now) {
                inject(ctx, raw, pad.family, key);
                injected = true;
                break;
            }
        }
        let right_y = self
            .source
            .gamepads()
            .map(|(_, pad)| pad.value(Axis::RightStickY))
            .max_by(|a, b| a.abs().total_cmp(&b.abs()))
            .unwrap_or_default();
        ctx.data_mut(|d| d.insert_temp(egui::Id::unique("launcher-right-stick-y"), right_y));
        if injected {
            return;
        }
        if let Some((family, key)) = self
            .pads
            .values_mut()
            .find_map(|p| Some((p.family, p.repeat(now)?)))
        {
            inject(ctx, raw, family, key);
        }
    }
}

#[cfg(any(test, target_os = "android"))]
pub(crate) fn android_key(key: winit::keyboard::PhysicalKey) -> Option<Key> {
    use winit::keyboard::{KeyCode, NativeKeyCode, PhysicalKey};
    Some(match key {
        PhysicalKey::Code(KeyCode::ArrowUp) => Key::ArrowUp,
        PhysicalKey::Code(KeyCode::ArrowDown) => Key::ArrowDown,
        PhysicalKey::Code(KeyCode::ArrowLeft) => Key::ArrowLeft,
        PhysicalKey::Code(KeyCode::ArrowRight) => Key::ArrowRight,
        PhysicalKey::Unidentified(NativeKeyCode::Android(key)) => match key {
            19 => Key::ArrowUp,
            20 => Key::ArrowDown,
            21 => Key::ArrowLeft,
            22 => Key::ArrowRight,
            96 => Key::Enter,
            4 | 97 => Key::Escape,
            99 => Key::X,
            100 => Key::Y,
            102 => Key::PageUp,
            103 => Key::PageDown,
            108 => Key::F2,
            _ => return None,
        },
        _ => return None,
    })
}
#[cfg(target_os = "android")]
pub(crate) fn android_input(ctx: &egui::Context, raw: &mut egui::RawInput, native: Option<Key>) {
    use winit::keyboard::{NativeKeyCode, PhysicalKey};
    if let Some(key) = native.or_else(|| {
        android_key(PhysicalKey::Unidentified(NativeKeyCode::Android(
            crate::android::button() as u32,
        )))
    }) {
        inject(ctx, raw, Family::Xbox, key);
    }
}
pub(super) fn right_scroll(ctx: &egui::Context) -> f32 {
    if ctx.current_pass_index() != 0 {
        return 0.;
    }
    let axis = ctx
        .data(|d| d.get_temp::<f32>(egui::Id::unique("launcher-right-stick-y")))
        .unwrap_or_default();
    let magnitude = ((axis.abs() - 0.19) / 0.81).clamp(0., 1.);
    if magnitude <= 0. {
        return 0.;
    }
    ctx.request_repaint();
    let dt = ctx.input(|i| i.stable_dt.min(0.055));
    -axis.signum() * (95. + 670. * magnitude.powf(1.6)) * dt
}

fn inject(ctx: &egui::Context, raw: &mut egui::RawInput, family: Family, key: Key) {
    super::navigation::gamepad(ctx, family);
    for pressed in [true, false] {
        raw.events.push(egui::Event::Key {
            key,
            physical_key: None,
            pressed,
            repeat: false,
            modifiers: Default::default(),
        });
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn a_pad_is_read_unfocused_only_where_focus_is_not_reported() {
        assert!(listens(true, true));
        assert!(!listens(true, false));
        assert!(listens(false, false));
    }
    #[test]
    fn family_names_for_the_pad_flag() {
        assert_eq!(Family::parse("PlayStation"), Some(Family::Playstation));
        assert_eq!(Family::parse("switch"), Some(Family::Nintendo));
        assert_eq!(Family::parse("xbox"), Some(Family::Xbox));
        assert_eq!(Family::parse("atari"), None);
    }
    #[cfg(all(target_os = "linux", debug_assertions))]
    #[test]
    fn debug_capture_accepts_controller_input_without_a_virtual_device() {
        let pad = Gamepads::open().expect("gamepad listener");
        assert!(pad.with_family("xbox:stdin").is_some());
    }
    #[test]
    fn android_native_buttons_use_controller_hints() {
        use winit::keyboard::{KeyCode, NativeKeyCode, PhysicalKey};
        assert_eq!(
            android_key(PhysicalKey::Code(KeyCode::ArrowDown)),
            Some(Key::ArrowDown)
        );
        let native = |key| android_key(PhysicalKey::Unidentified(NativeKeyCode::Android(key)));
        assert_eq!(native(96), Some(Key::Enter));
        assert_eq!(native(97), Some(Key::Escape));
        assert_eq!(native(700), None);
    }
    #[test]
    fn pad_focus_does_not_summon_the_platform_keyboard() {
        let ctx = egui::Context::default();
        let mut launcher = crate::Launcher::default();
        for key in [
            None,
            Some(Key::ArrowDown),
            Some(Key::Enter),
            None,
            Some(Key::Escape),
            None,
            None,
        ] {
            let mut raw = egui::RawInput::default();
            if let Some(key) = key {
                inject(&ctx, &mut raw, Family::Xbox, key);
            }
            let out = crate::test_frame(&ctx, raw, |ui| {
                launcher.show(ui, &(), &mut crate::Recorder::default())
            });
            assert!(out.platform_output.ime.is_none(), "{key:?}");
        }
    }
    #[test]
    fn prompts_follow_the_last_pad_and_focused_action() {
        struct Library;
        impl crate::LibrarySource for Library {
            fn entries(&self) -> Vec<crate::Entry> {
                vec![crate::Entry {
                    id: "first".into(),
                    title: "Example".into(),
                    detail: String::new(),
                }]
            }
        }
        let ctx = egui::Context::default();
        let mut launcher = crate::Launcher::default();
        let mut draw = |raw| {
            crate::test_frame(&ctx, raw, |ui| {
                launcher.show(ui, &Library, &mut crate::Recorder::default())
            })
        };
        draw(Default::default());
        for (family, button, want) in [
            (
                Family::Xbox,
                Button::DPadLeft,
                vec!["Launch", "Manage", "LB", "RB", "X"],
            ),
            (
                Family::Nintendo,
                Button::DPadRight,
                vec!["Launch", "Manage", "L", "R", "Y"],
            ),
            (
                Family::Playstation,
                Button::DPadUp,
                vec!["Edit", "L1", "R1"],
            ),
        ] {
            let mut raw = egui::RawInput::default();
            let mut pad = Buttons {
                family,
                ..Default::default()
            };
            let key = pad
                .event(
                    EventType::ButtonPressed(button, button.to_nec().unwrap()),
                    Duration::ZERO,
                )
                .unwrap();
            inject(&ctx, &mut raw, family, key);
            draw(raw);
            let labels = draw(Default::default())
                .shapes
                .into_iter()
                .filter_map(|s| match s.shape {
                    egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
                    _ => None,
                })
                .collect::<Vec<_>>();
            for label in want {
                assert!(
                    labels.iter().any(|s| s == label),
                    "missing {label}: {labels:?}"
                );
            }
        }
    }
    #[test]
    fn edit_a_source_path_with_only_a_pad_and_cancel_an_edit() {
        use Button::*;
        let ctx = egui::Context::default();
        let mut launcher = crate::Launcher::default();
        let mut pad = Buttons::default();
        let mut draw = |raw| {
            crate::test_frame(&ctx, raw, |ui| {
                launcher.show(ui, &(), &mut crate::Recorder::default())
            })
        };
        draw(Default::default());
        let mut press = |button: Button| {
            let mut raw = egui::RawInput::default();
            let key = pad
                .event(
                    EventType::ButtonPressed(button, button.to_nec().unwrap()),
                    Duration::ZERO,
                )
                .unwrap();
            inject(&ctx, &mut raw, pad.family, key);
            draw(raw);
            draw(Default::default());
            draw(Default::default())
                .shapes
                .into_iter()
                .filter_map(|s| match s.shape {
                    egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
                    _ => None,
                })
                .collect::<Vec<_>>()
        };
        press(LeftTrigger);
        assert!(press(South).contains(&"File path".to_string()));
        let keys = press(South);
        assert!(keys.contains(&"Space".to_string()), "{keys:?}");
        press(South);
        press(DPadRight);
        press(North);
        assert!(press(South).contains(&"Ab".to_string()));
        assert!(press(West).contains(&"A".to_string()));
        let cancel = press(East);
        assert!(!cancel.contains(&"Space".to_string()));
        assert!(
            cancel.contains(&"Type a path or drop a file or folder".to_string()),
            "{cancel:?}"
        );
        press(South);
        press(South);
        press(DPadRight);
        press(North);
        press(South);
        for _ in 0..7 {
            press(DPadDown);
        }
        press(DPadRight);
        press(DPadRight);
        let accepted = press(South);
        assert!(!accepted.contains(&"Space".to_string()), "{accepted:?}");
        assert!(accepted.contains(&"Ab".to_string()), "{accepted:?}");
    }
    #[test]
    fn repeat_only_directions_and_cancel_on_release() {
        let mut buttons = Buttons::default();
        let press = |b: Button| EventType::ButtonPressed(b, b.to_nec().unwrap());
        let axis =
            |v| EventType::AxisChanged(Axis::LeftStickY, v, Button::DPadUp.to_nec().unwrap());
        let ms = Duration::from_millis;
        assert_eq!(buttons.event(press(Button::South), ms(0)), Some(Key::Enter));
        assert_eq!(buttons.repeat(ms(400)), None);
        assert_eq!(
            buttons.event(press(Button::DPadDown), ms(410)),
            Some(Key::ArrowDown)
        );
        assert_eq!(buttons.repeat(ms(790)), None);
        assert_eq!(buttons.repeat(ms(795)), Some(Key::ArrowDown));
        assert_eq!(buttons.repeat(ms(869)), None);
        assert_eq!(buttons.repeat(ms(870)), Some(Key::ArrowDown));
        buttons.event(
            EventType::ButtonReleased(Button::DPadDown, Button::DPadDown.to_nec().unwrap()),
            ms(930),
        );
        assert_eq!(buttons.repeat(ms(1300)), None);
        assert_eq!(buttons.event(axis(0.3), ms(1400)), None);
        assert_eq!(buttons.event(axis(0.75), ms(1450)), Some(Key::ArrowUp));
        assert_eq!(buttons.event(axis(0.65), ms(1470)), None);
        assert_eq!(buttons.event(axis(-0.9), ms(1500)), Some(Key::ArrowDown));
        buttons.event(axis(0.), ms(1600));
        assert_eq!(buttons.repeat(ms(2200)), None);
    }
}
#[cfg(test)]
mod walk;
