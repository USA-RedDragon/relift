//! A browser gamepad in the W3C standard layout, read through relift's own bindings for the
//! guest pad: the same `gamepad:` inputs the native host binds, turned into the pad mask.

use egui::Key;
use relift_input::{native_ports, Device, Half, HostInput};
use std::sync::OnceLock;

/// One reading of a controller in the W3C standard layout.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct PadState {
    /// Bit `i` set when standard button `i` is down.
    pub buttons: u32,
    /// Left x, left y, right x, right y as the browser reports them (down and right positive).
    pub axes: [f32; 4],
}

const BASE_BITS: &[&str] = &["a", "b", "select", "start", "right", "left", "up", "down"];
const EXTENDED_BITS: &[&str] = &["r", "l", "x", "y"];

const DEAD_ZONE: f32 = 0.5;

/// The W3C standard button index of a `gamepad:` button name from relift's input table.
fn button(name: &str) -> Option<u32> {
    Some(match name {
        "south" => 0,
        "east" => 1,
        "west" => 2,
        "north" => 3,
        "left_shoulder" => 4,
        "right_shoulder" => 5,
        "left_trigger" => 6,
        "right_trigger" => 7,
        "back" => 8,
        "start" => 9,
        "left_stick" => 10,
        "right_stick" => 11,
        "dpad_up" => 12,
        "dpad_down" => 13,
        "dpad_left" => 14,
        "dpad_right" => 15,
        "guide" => 16,
        _ => return None,
    })
}

/// A stick axis name as (index into [`PadState::axes`], sign): relift counts up as positive.
fn axis(name: &str) -> Option<(usize, f32)> {
    Some(match name {
        "left_x" => (0, 1.),
        "left_y" => (1, -1.),
        "right_x" => (2, 1.),
        "right_y" => (3, -1.),
        _ => return None,
    })
}

#[derive(Default)]
pub(super) struct PadMap {
    keyboard: Vec<(u32, Key)>,
    gamepad: Vec<(u32, HostInput)>,
}

impl PadMap {
    pub(super) fn for_guest(guest: Option<&str>) -> &'static Self {
        static LEGACY: OnceLock<PadMap> = OnceLock::new();
        static EXTENDED: OnceLock<PadMap> = OnceLock::new();
        static GENESIS: OnceLock<PadMap> = OnceLock::new();
        match guest {
            Some("genesis") => GENESIS.get_or_init(|| Self::build("genesis", &[], false)),
            Some("nds") => EXTENDED.get_or_init(|| Self::build("nds", EXTENDED_BITS, false)),
            _ => LEGACY.get_or_init(|| Self::build("gb", &[], true)),
        }
    }

    fn build(guest: &str, extra: &[&str], legacy_keyboard: bool) -> Self {
        let set = native_ports(guest).expect("native ports for the browser guest");
        let port = set.port("p1").expect("the browser pad port");
        let mut map = Self::default();
        let controls = if guest == "genesis" {
            port.controls.iter().collect::<Vec<_>>()
        } else {
            BASE_BITS
                .iter()
                .chain(extra)
                .map(|id| port.control(id).expect("a browser pad control"))
                .collect()
        };
        for (bit, control) in controls.into_iter().enumerate() {
            let id = control.id.as_str();
            let mask = 1 << bit;
            for input in &control.defaults {
                match input.device {
                    Device::Gamepad => map.gamepad.push((mask, input.clone())),
                    Device::Key => {
                        let key = match (legacy_keyboard, id) {
                            (true, "a") => Some(Key::Z),
                            (true, "b") => Some(Key::X),
                            (false, "mode") => Some(Key::Backspace),
                            _ => Key::ALL
                                .iter()
                                .copied()
                                .find(|key| key.name().eq_ignore_ascii_case(&input.name)),
                        };
                        if let Some(key) = key {
                            map.keyboard.push((mask, key));
                        }
                    }
                    _ => {}
                }
            }
        }
        map
    }

    pub(super) fn keyboard(&self, down: impl Fn(Key) -> bool) -> u32 {
        self.keyboard
            .iter()
            .filter(|(_, key)| down(*key))
            .fold(0, |mask, (bit, _)| mask | bit)
    }

    pub(super) fn gamepad(&self, state: &PadState) -> u32 {
        self.gamepad
            .iter()
            .filter(|(_, input)| state.active(input))
            .fold(0, |mask, (bit, _)| mask | bit)
    }
}

impl PadState {
    fn active(&self, input: &HostInput) -> bool {
        if let Some(index) = button(&input.name) {
            return self.buttons >> index & 1 == 1;
        }
        let Some((index, sign)) = axis(&input.name) else {
            return false;
        };
        let value = self.axes[index] * sign;
        match input.half {
            Half::Full => value.abs() > DEAD_ZONE,
            Half::Positive => value > DEAD_ZONE,
            Half::Negative => value < -DEAD_ZONE,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn genesis_uses_the_native_pad_bit_order() {
        let pad = PadMap::for_guest(Some("genesis"));
        assert_eq!(pad.gamepad(&down(&[12, 0, 1, 8])), 1 | 32 | 64 | 2048);
        assert_eq!(pad.keyboard(|k| k == Key::Z || k == Key::X), 16 | 32);
    }

    fn pad_mask(state: &PadState) -> u32 {
        PadMap::for_guest(None).gamepad(state)
    }

    fn down(buttons: &[u32]) -> PadState {
        PadState {
            buttons: buttons.iter().fold(0, |m, b| m | 1 << b),
            axes: [0.; 4],
        }
    }

    #[test]
    fn the_buttons_bound_by_relift_for_the_game_boy_drive_its_bits() {
        assert_eq!(pad_mask(&down(&[1])), 1, "east is A");
        assert_eq!(pad_mask(&down(&[0])), 2, "south is B");
        assert_eq!(pad_mask(&down(&[8])), 4, "back is Select");
        assert_eq!(pad_mask(&down(&[9])), 8, "start is Start");
        assert_eq!(pad_mask(&down(&[15])), 16, "d-pad right");
        assert_eq!(pad_mask(&down(&[14])), 32, "d-pad left");
        assert_eq!(pad_mask(&down(&[12])), 64, "d-pad up");
        assert_eq!(pad_mask(&down(&[13])), 128, "d-pad down");
        assert_eq!(pad_mask(&down(&[1, 9, 12])), 1 | 8 | 64);
        assert_eq!(
            pad_mask(&down(&[2, 3, 16])),
            0,
            "unbound buttons do nothing"
        );
    }

    #[test]
    fn the_left_stick_drives_the_d_pad_bits_past_its_dead_zone() {
        let stick = |x, y| PadState {
            buttons: 0,
            axes: [x, y, 0., 0.],
        };
        assert_eq!(pad_mask(&stick(0.9, 0.)), 16);
        assert_eq!(pad_mask(&stick(-0.9, 0.)), 32);
        assert_eq!(
            pad_mask(&stick(0., -0.9)),
            64,
            "the browser's up is negative"
        );
        assert_eq!(pad_mask(&stick(0., 0.9)), 128);
        assert_eq!(pad_mask(&stick(0.9, -0.9)), 16 | 64);
        assert_eq!(pad_mask(&stick(0.2, -0.3)), 0);
        let right = PadState {
            buttons: 0,
            axes: [0., 0., 0.9, 0.9],
        };
        assert_eq!(pad_mask(&right), 0, "the right stick is unbound");
    }
}
