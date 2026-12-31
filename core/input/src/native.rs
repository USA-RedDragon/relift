use crate::cdecl::declarations_c;
use crate::error::Error;
use crate::model::{Control, ControlKind, Origin, Port, PortSet};

/// The controller layout of one Switch player.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SwitchLayout {
    /// A Pro Controller: every button and both sticks.
    Pro,
    /// Two Joy-Con held as one pad; the same controls as the Pro Controller.
    JoyConPair,
    /// A left Joy-Con held sideways: its stick, d-pad as four face buttons, minus, L and ZL.
    JoyConLeft,
    /// A right Joy-Con held sideways: its stick, face buttons, plus, R and ZR.
    JoyConRight,
}

impl SwitchLayout {
    fn kind(self) -> &'static str {
        match self {
            SwitchLayout::Pro => "Switch Pro Controller",
            SwitchLayout::JoyConPair => "Switch Joy-Con pair",
            SwitchLayout::JoyConLeft => "Switch Joy-Con (left)",
            SwitchLayout::JoyConRight => "Switch Joy-Con (right)",
        }
    }
}

type Row = (&'static str, ControlKind, &'static str, &'static str);

const B: ControlKind = ControlKind::Button;
const X: ControlKind = ControlKind::Axis;

const SWITCH_FACE: &[Row] = &[
    ("a", B, "A", "gamepad:east,key:l,key:space"),
    ("b", B, "B", "gamepad:south,key:k,key:escape"),
    ("x", B, "X", "gamepad:north,key:i"),
    ("y", B, "Y", "gamepad:west,key:j"),
];
const SWITCH_DPAD: &[Row] = &[
    ("dpad_up", B, "D-pad up", "gamepad:dpad_up,key:up"),
    (
        "dpad_right",
        B,
        "D-pad right",
        "gamepad:dpad_right,key:right",
    ),
    ("dpad_down", B, "D-pad down", "gamepad:dpad_down,key:down"),
    ("dpad_left", B, "D-pad left", "gamepad:dpad_left,key:left"),
];
const SWITCH_LEFT: &[Row] = &[
    ("l", B, "L", "gamepad:left_shoulder,key:q"),
    ("zl", B, "ZL", "gamepad:left_trigger,key:z"),
    ("minus", B, "Minus", "gamepad:back,key:backspace"),
    (
        "lstick",
        B,
        "Left stick press",
        "gamepad:left_stick,key:left_shift",
    ),
    (
        "lstick_x",
        X,
        "Left stick horizontal",
        "gamepad:left_x,key:d+,key:a-",
    ),
    (
        "lstick_y",
        X,
        "Left stick vertical",
        "gamepad:left_y,key:w+,key:s-",
    ),
];
/// The Home button: the console's, which a game never reads; relift's menu opens on it (bound by the menu), and a
/// prompt that names the menu button shows the glyph of its binding.
const SWITCH_SYSTEM: &[Row] = &[("home", B, "Home", "gamepad:guide,key:f1")];
const SWITCH_RIGHT: &[Row] = &[
    ("r", B, "R", "gamepad:right_shoulder,key:e"),
    ("zr", B, "ZR", "gamepad:right_trigger,key:c"),
    ("plus", B, "Plus", "gamepad:start,key:enter"),
    (
        "rstick",
        B,
        "Right stick press",
        "gamepad:right_stick,key:right_shift",
    ),
    (
        "rstick_x",
        X,
        "Right stick horizontal",
        "gamepad:right_x,mouse:look_x",
    ),
    (
        "rstick_y",
        X,
        "Right stick vertical",
        "gamepad:right_y,mouse:look_y",
    ),
];

fn controls(groups: &[&[Row]], keyboard: bool) -> Vec<Control> {
    groups
        .iter()
        .flat_map(|g| g.iter())
        .map(|(id, kind, label, default)| {
            let default = default
                .split(',')
                .filter(|b| keyboard || !(b.starts_with("key:") || b.starts_with("mouse:")))
                .collect::<Vec<_>>()
                .join(",");
            Control::new(id, *kind).labeled(label).bound(&default)
        })
        .collect()
}

/// One Switch player port, `p1` to `p8`.
pub fn switch_player(number: u8, layout: SwitchLayout) -> Port {
    let groups: Vec<&[Row]> = match layout {
        SwitchLayout::Pro | SwitchLayout::JoyConPair => {
            vec![
                SWITCH_FACE,
                SWITCH_DPAD,
                SWITCH_LEFT,
                SWITCH_RIGHT,
                SWITCH_SYSTEM,
            ]
        }
        SwitchLayout::JoyConLeft => vec![SWITCH_DPAD, SWITCH_LEFT],
        SwitchLayout::JoyConRight => vec![SWITCH_FACE, SWITCH_RIGHT, SWITCH_SYSTEM],
    };
    Port::new(
        &format!("p{number}"),
        layout.kind(),
        controls(&groups, number == 1),
    )
    .labeled(&format!("Player {number}"))
}

fn touch() -> Port {
    Port::new(
        "touch",
        "Touch screen",
        vec![
            Control::new("press", B)
                .labeled("Touch")
                .bound("mouse:left"),
            Control::new("x", ControlKind::Trigger).labeled("Touch horizontal"),
            Control::new("y", ControlKind::Trigger).labeled("Touch vertical"),
        ],
    )
    .labeled("Touch screen")
}

fn handheld_pad(
    kind: &str,
    face: &[(&str, &str, &str)],
    shoulders: bool,
    extra_face: &[(&str, &str, &str)],
) -> Port {
    let mut rows: Vec<(&str, &str, &str)> = face.to_vec();
    rows.extend_from_slice(extra_face);
    if shoulders {
        rows.push(("l", "L", "gamepad:left_shoulder,key:q"));
        rows.push(("r", "R", "gamepad:right_shoulder,key:w"));
    }
    rows.extend_from_slice(&[
        ("start", "Start", "gamepad:start,key:enter"),
        ("select", "Select", "gamepad:back,key:backspace"),
        ("up", "D-pad up", "gamepad:dpad_up,gamepad:left_y+,key:up"),
        (
            "down",
            "D-pad down",
            "gamepad:dpad_down,gamepad:left_y-,key:down",
        ),
        (
            "left",
            "D-pad left",
            "gamepad:dpad_left,gamepad:left_x-,key:left",
        ),
        (
            "right",
            "D-pad right",
            "gamepad:dpad_right,gamepad:left_x+,key:right",
        ),
    ]);
    Port::new(
        "p1",
        kind,
        rows.iter()
            .map(|(id, label, d)| Control::new(id, B).labeled(label).bound(d))
            .collect(),
    )
    .labeled("Player 1")
}

/// The pad of a Sega 8-bit console: the directions, buttons 1 and 2, and
/// `console` (the console's own buttons, such as Pause and Reset, or the
/// Game Gear's Start).
fn ngp_pad() -> Port {
    let rows: &[(&str, &str, &str)] = &[
        ("up", "Stick up", "gamepad:dpad_up,gamepad:left_y+,key:up"),
        (
            "down",
            "Stick down",
            "gamepad:dpad_down,gamepad:left_y-,key:down",
        ),
        (
            "left",
            "Stick left",
            "gamepad:dpad_left,gamepad:left_x-,key:left",
        ),
        (
            "right",
            "Stick right",
            "gamepad:dpad_right,gamepad:left_x+,key:right",
        ),
        ("a", "A", "gamepad:south,key:z"),
        ("b", "B", "gamepad:east,key:x"),
        ("option", "Option", "gamepad:start,key:enter"),
    ];
    let mut controls: Vec<Control> = rows
        .iter()
        .map(|(id, label, d)| Control::new(id, B).labeled(label).bound(d))
        .collect();
    controls.push(Control::new("power", B).labeled("Power"));
    Port::new("p1", "Neo Geo Pocket pad", controls).labeled("Player 1")
}

fn sega_pad(kind: &str, console: &[(&str, &str, &str)]) -> Port {
    let mut rows: Vec<(&str, &str, &str)> = vec![
        ("1", "Button 1", "gamepad:south,key:z"),
        ("2", "Button 2", "gamepad:east,key:x"),
    ];
    rows.extend_from_slice(console);
    rows.extend_from_slice(&[
        ("up", "D-pad up", "gamepad:dpad_up,gamepad:left_y+,key:up"),
        (
            "down",
            "D-pad down",
            "gamepad:dpad_down,gamepad:left_y-,key:down",
        ),
        (
            "left",
            "D-pad left",
            "gamepad:dpad_left,gamepad:left_x-,key:left",
        ),
        (
            "right",
            "D-pad right",
            "gamepad:dpad_right,gamepad:left_x+,key:right",
        ),
    ]);
    Port::new(
        "p1",
        kind,
        rows.iter()
            .map(|(id, label, d)| Control::new(id, B).labeled(label).bound(d))
            .collect(),
    )
    .labeled("Player 1")
}

/// Six-button pad in the bit order of MD_PAD_*.
fn genesis_pad(player: u8) -> Port {
    let rows: &[Row] = &[
        (
            "up",
            B,
            "D-pad up",
            "gamepad:dpad_up,gamepad:left_y+,key:up",
        ),
        (
            "down",
            B,
            "D-pad down",
            "gamepad:dpad_down,gamepad:left_y-,key:down",
        ),
        (
            "left",
            B,
            "D-pad left",
            "gamepad:dpad_left,gamepad:left_x-,key:left",
        ),
        (
            "right",
            B,
            "D-pad right",
            "gamepad:dpad_right,gamepad:left_x+,key:right",
        ),
        ("a", B, "A", "gamepad:west,key:z"),
        ("b", B, "B", "gamepad:south,key:x"),
        ("c", B, "C", "gamepad:east,key:c"),
        ("start", B, "Start", "gamepad:start,key:enter"),
        ("x", B, "X", "gamepad:left_shoulder,key:a"),
        ("y", B, "Y", "gamepad:north,key:s"),
        ("z", B, "Z", "gamepad:right_shoulder,key:d"),
        ("mode", B, "Mode", "gamepad:back,key:right_shift"),
    ];
    let buttons = rows
        .iter()
        .map(|(id, kind, label, defaults)| {
            let text = if player == 1 {
                (*defaults).to_owned()
            } else {
                defaults
                    .split(',')
                    .filter(|part| !part.starts_with("key:"))
                    .map(|part| part.replace("gamepad:", "gamepad2:"))
                    .collect::<Vec<_>>()
                    .join(",")
            };
            Control::new(id, *kind).labeled(label).bound(&text)
        })
        .collect();
    Port::new(&format!("p{player}"), "Genesis", buttons).labeled(&format!("Player {player}"))
}

/// The ColecoVision controller: the stick, both fire buttons and the twelve keypad keys. The keypad is on the
/// number keys, `-` is the star key and `=` the pound key; a gamepad reaches the keys games ask for most (1, 2, 3,
/// 4, star and pound) on Start, Back, the face buttons and the shoulders.
fn cv_pad() -> Port {
    let rows: [(&str, &str, &str); 18] = [
        ("fire", "Left fire button", "gamepad:south,key:z"),
        ("fire2", "Right fire button", "gamepad:east,key:x"),
        ("up", "Stick up", "gamepad:dpad_up,gamepad:left_y+,key:up"),
        (
            "down",
            "Stick down",
            "gamepad:dpad_down,gamepad:left_y-,key:down",
        ),
        (
            "left",
            "Stick left",
            "gamepad:dpad_left,gamepad:left_x-,key:left",
        ),
        (
            "right",
            "Stick right",
            "gamepad:dpad_right,gamepad:left_x+,key:right",
        ),
        ("k1", "Keypad 1", "gamepad:start,key:1"),
        ("k2", "Keypad 2", "gamepad:back,key:2"),
        ("k3", "Keypad 3", "gamepad:west,key:3"),
        ("k4", "Keypad 4", "gamepad:north,key:4"),
        ("k5", "Keypad 5", "key:5"),
        ("k6", "Keypad 6", "key:6"),
        ("k7", "Keypad 7", "key:7"),
        ("k8", "Keypad 8", "key:8"),
        ("k9", "Keypad 9", "key:9"),
        ("kstar", "Keypad *", "gamepad:left_shoulder,key:minus"),
        ("k0", "Keypad 0", "key:0"),
        ("kpound", "Keypad #", "gamepad:right_shoulder,key:equals"),
    ];
    Port::new(
        "p1",
        "ColecoVision controller",
        rows.iter()
            .map(|(id, label, d)| Control::new(id, B).labeled(label).bound(d))
            .collect(),
    )
    .labeled("Player 1")
}

/// The MSX keyboard in matrix order: control id, label and default binding of the key at row `i / 8`, column
/// `i % 8` of the international layout (MSX Technical Handbook, keyboard matrix). Each key is on the host key
/// with the same label (F1 to F5, Home, Ins, Del, BS, Tab, Esc, Return, Caps, the cursor keys); the menu opens with
/// F12 (`rl_menu_full_keyboard`). Select, which a PC lacks, is on End beside Home, and Stop on Pause/Break. A
/// gamepad's Start is Space and its Back is Esc, as the pad of the Master System reaches its Pause and Reset.
const MSX_KEYS: [(&str, &str, &str); 88] = [
    ("0", "0", "key:0"),
    ("1", "1", "key:1"),
    ("2", "2", "key:2"),
    ("3", "3", "key:3"),
    ("4", "4", "key:4"),
    ("5", "5", "key:5"),
    ("6", "6", "key:6"),
    ("7", "7", "key:7"),
    ("8", "8", "key:8"),
    ("9", "9", "key:9"),
    ("minus", "-", "key:minus"),
    ("equals", "=", "key:equals"),
    ("backslash", "\\", "key:backslash"),
    ("lbracket", "[", "key:left_bracket"),
    ("rbracket", "]", "key:right_bracket"),
    ("semicolon", ";", "key:semicolon"),
    ("apostrophe", "'", "key:apostrophe"),
    ("grave", "`", "key:grave"),
    ("comma", ",", "key:comma"),
    ("period", ".", "key:period"),
    ("slash", "/", "key:slash"),
    ("dead", "Dead key", ""),
    ("a", "A", "key:a"),
    ("b", "B", "key:b"),
    ("c", "C", "key:c"),
    ("d", "D", "key:d"),
    ("e", "E", "key:e"),
    ("f", "F", "key:f"),
    ("g", "G", "key:g"),
    ("h", "H", "key:h"),
    ("i", "I", "key:i"),
    ("j", "J", "key:j"),
    ("k", "K", "key:k"),
    ("l", "L", "key:l"),
    ("m", "M", "key:m"),
    ("n", "N", "key:n"),
    ("o", "O", "key:o"),
    ("p", "P", "key:p"),
    ("q", "Q", "key:q"),
    ("r", "R", "key:r"),
    ("s", "S", "key:s"),
    ("t", "T", "key:t"),
    ("u", "U", "key:u"),
    ("v", "V", "key:v"),
    ("w", "W", "key:w"),
    ("x", "X", "key:x"),
    ("y", "Y", "key:y"),
    ("z", "Z", "key:z"),
    ("shift", "Shift", "key:left_shift,key:right_shift"),
    ("ctrl", "Ctrl", "key:left_ctrl,key:right_ctrl"),
    ("graph", "Graph", "key:left_alt"),
    ("caps", "Caps", "key:caps_lock"),
    ("code", "Code", "key:right_alt"),
    ("f1", "F1", "key:f1"),
    ("f2", "F2", "key:f2"),
    ("f3", "F3", "key:f3"),
    ("f4", "F4", "key:f4"),
    ("f5", "F5", "key:f5"),
    ("esc", "Esc", "gamepad1:back,key:escape"),
    ("tab", "Tab", "key:tab"),
    ("stop", "Stop", "key:pause"),
    ("bs", "BS", "key:backspace"),
    ("select", "Select", "key:end"),
    ("return", "Return", "key:enter"),
    ("space", "Space", "gamepad1:start,key:space"),
    ("home", "Home", "key:home"),
    ("ins", "Ins", "key:insert"),
    ("del", "Del", "key:delete"),
    ("left", "Cursor left", "key:left"),
    ("up", "Cursor up", "key:up"),
    ("down", "Cursor down", "key:down"),
    ("right", "Cursor right", "key:right"),
    ("kp_multiply", "Keypad *", "key:kp_multiply"),
    ("kp_plus", "Keypad +", "key:kp_plus"),
    ("kp_divide", "Keypad /", "key:kp_divide"),
    ("kp_0", "Keypad 0", "key:kp_0"),
    ("kp_1", "Keypad 1", "key:kp_1"),
    ("kp_2", "Keypad 2", "key:kp_2"),
    ("kp_3", "Keypad 3", "key:kp_3"),
    ("kp_4", "Keypad 4", "key:kp_4"),
    ("kp_5", "Keypad 5", "key:kp_5"),
    ("kp_6", "Keypad 6", "key:kp_6"),
    ("kp_7", "Keypad 7", "key:kp_7"),
    ("kp_8", "Keypad 8", "key:kp_8"),
    ("kp_9", "Keypad 9", "key:kp_9"),
    ("kp_minus", "Keypad -", "key:kp_minus"),
    ("kp_comma", "Keypad ,", "key:kp_enter"),
    ("kp_period", "Keypad .", "key:kp_period"),
];

fn msx_joystick(id: &str, kind: &str, label: &str, bindings: [&str; 6]) -> Port {
    let rows: [(&str, &str); 6] = [
        ("up", "Stick up"),
        ("down", "Stick down"),
        ("left", "Stick left"),
        ("right", "Stick right"),
        ("a", "Trigger A"),
        ("b", "Trigger B"),
    ];
    Port::new(
        id,
        kind,
        rows.iter()
            .zip(bindings)
            .map(|((id, label), d)| Control::new(id, B).labeled(label).bound(d))
            .collect(),
    )
    .labeled(label)
}

/// The MSX1's two joystick ports and its keyboard. Joystick 1 is the first gamepad's d-pad and left stick, with
/// the cursor keys as well, and its two triggers are the face buttons; joystick 2 is the second gamepad. The
/// keyboard port has the 88 keys of the matrix (see `MSX_KEYS`).
fn msx1_ports() -> Vec<Port> {
    let keys = MSX_KEYS
        .iter()
        .map(|(id, label, d)| Control::new(id, B).labeled(label).bound(d))
        .collect();
    vec![
        msx_joystick(
            "p1",
            "MSX joystick",
            "Joystick 1",
            [
                "gamepad:dpad_up,gamepad:left_y+,key:up",
                "gamepad:dpad_down,gamepad:left_y-,key:down",
                "gamepad:dpad_left,gamepad:left_x-,key:left",
                "gamepad:dpad_right,gamepad:left_x+,key:right",
                "gamepad:south,key:z",
                "gamepad:east,key:x",
            ],
        ),
        msx_joystick(
            "p2",
            "MSX joystick",
            "Joystick 2",
            [
                "gamepad:dpad_up,gamepad:left_y+",
                "gamepad:dpad_down,gamepad:left_y-",
                "gamepad:dpad_left,gamepad:left_x-",
                "gamepad:dpad_right,gamepad:left_x+",
                "gamepad:south",
                "gamepad:east",
            ],
        ),
        Port::new("keyboard", "MSX keyboard", keys).labeled("Keyboard"),
    ]
}

const AB: &[(&str, &str, &str)] = &[
    ("a", "A", "gamepad:east,key:x"),
    ("b", "B", "gamepad:south,key:z"),
];
const XY: &[(&str, &str, &str)] = &[
    ("x", "X", "gamepad:north,key:s"),
    ("y", "Y", "gamepad:west,key:a"),
];
const SWAP: &[(&str, &str, &str)] = &[
    ("swap", "Swap screens", "gamepad:right_stick,key:tab"),
    (
        "layout",
        "Cycle screen layout",
        "gamepad:left_stick,key:grave",
    ),
];

const N64_PAD: &[Row] = &[
    ("a", B, "A", "gamepad:south,key:x"),
    ("b", B, "B", "gamepad:west,key:z"),
    ("z", B, "Z", "gamepad:left_trigger,key:c"),
    ("start", B, "Start", "gamepad:start,key:enter"),
    ("l", B, "L", "gamepad:left_shoulder,key:q"),
    ("r", B, "R", "gamepad:right_shoulder,key:e"),
    ("up", B, "D-pad up", "gamepad:dpad_up,key:w"),
    ("down", B, "D-pad down", "gamepad:dpad_down,key:s"),
    ("left", B, "D-pad left", "gamepad:dpad_left,key:a"),
    ("right", B, "D-pad right", "gamepad:dpad_right,key:d"),
    ("c_up", B, "C up", "gamepad:right_y+,key:i"),
    ("c_down", B, "C down", "gamepad:right_y-,key:k"),
    ("c_left", B, "C left", "gamepad:right_x-,key:j"),
    ("c_right", B, "C right", "gamepad:right_x+,key:l"),
    (
        "stick_x",
        X,
        "Stick horizontal",
        "gamepad:left_x,key:right+,key:left-",
    ),
    (
        "stick_y",
        X,
        "Stick vertical",
        "gamepad:left_y,key:up+,key:down-",
    ),
];

const CTR_PAD: &[Row] = &[
    ("a", B, "A", "gamepad:east,key:x"),
    ("b", B, "B", "gamepad:south,key:z"),
    ("x", B, "X", "gamepad:north,key:s"),
    ("y", B, "Y", "gamepad:west,key:a"),
    ("l", B, "L", "gamepad:left_shoulder,key:q"),
    ("r", B, "R", "gamepad:right_shoulder,key:w"),
    ("zl", B, "ZL", "gamepad:left_trigger,key:1"),
    ("zr", B, "ZR", "gamepad:right_trigger,key:2"),
    ("start", B, "Start", "gamepad:start,key:enter"),
    ("select", B, "Select", "gamepad:back,key:backspace"),
    ("up", B, "D-pad up", "gamepad:dpad_up,key:up"),
    ("down", B, "D-pad down", "gamepad:dpad_down,key:down"),
    ("left", B, "D-pad left", "gamepad:dpad_left,key:left"),
    ("right", B, "D-pad right", "gamepad:dpad_right,key:right"),
    (
        "circle_x",
        X,
        "Circle Pad horizontal",
        "gamepad:left_x,key:l+,key:j-",
    ),
    (
        "circle_y",
        X,
        "Circle Pad vertical",
        "gamepad:left_y,key:i+,key:k-",
    ),
    ("cstick_x", X, "C-stick horizontal", "gamepad:right_x"),
    ("cstick_y", X, "C-stick vertical", "gamepad:right_y"),
];

const T: ControlKind = ControlKind::Trigger;

const PLAYSTATION_BUTTONS: &[Row] = &[
    ("cross", B, "Cross", "gamepad:south,key:k"),
    ("circle", B, "Circle", "gamepad:east,key:l"),
    ("square", B, "Square", "gamepad:west,key:j"),
    ("triangle", B, "Triangle", "gamepad:north,key:i"),
    ("l1", B, "L1", "gamepad:left_shoulder,key:q"),
    ("r1", B, "R1", "gamepad:right_shoulder,key:e"),
    ("l2", T, "L2", "gamepad:left_trigger,key:z"),
    ("r2", T, "R2", "gamepad:right_trigger,key:c"),
    ("l3", B, "L3", "gamepad:left_stick,key:left_shift"),
    ("r3", B, "R3", "gamepad:right_stick,key:right_shift"),
];

const DS3_PAD: &[Row] = &[
    ("start", B, "Start", "gamepad:start,key:enter"),
    ("select", B, "Select", "gamepad:back,key:backspace"),
    ("up", B, "D-pad up", "gamepad:dpad_up,key:up"),
    ("down", B, "D-pad down", "gamepad:dpad_down,key:down"),
    ("left", B, "D-pad left", "gamepad:dpad_left,key:left"),
    ("right", B, "D-pad right", "gamepad:dpad_right,key:right"),
    (
        "lstick_x",
        X,
        "Left stick horizontal",
        "gamepad:left_x,key:d+,key:a-",
    ),
    (
        "lstick_y",
        X,
        "Left stick vertical",
        "gamepad:left_y,key:w+,key:s-",
    ),
    (
        "rstick_x",
        X,
        "Right stick horizontal",
        "gamepad:right_x,mouse:look_x",
    ),
    (
        "rstick_y",
        X,
        "Right stick vertical",
        "gamepad:right_y,mouse:look_y",
    ),
];

const ORBIS_OPTIONS: &[Row] = &[("options", B, "Options", "gamepad:start,key:enter")];
const ORBIS_STICKS_AND_PAD: &[Row] = &[
    (
        "left_x",
        X,
        "Left stick horizontal",
        "gamepad:left_x,key:d+,key:a-",
    ),
    (
        "left_y",
        X,
        "Left stick vertical",
        "gamepad:left_y,key:w+,key:s-",
    ),
    (
        "right_x",
        X,
        "Right stick horizontal",
        "gamepad:right_x,mouse:look_x",
    ),
    (
        "right_y",
        X,
        "Right stick vertical",
        "gamepad:right_y,mouse:look_y",
    ),
    ("touchpad", B, "Touchpad", "gamepad:touchpad,key:backspace"),
];

const PSP_PAD: &[Row] = &[
    ("cross", B, "Cross", "gamepad:south,key:z"),
    ("circle", B, "Circle", "gamepad:east,key:x"),
    ("square", B, "Square", "gamepad:west,key:a"),
    ("triangle", B, "Triangle", "gamepad:north,key:s"),
    ("l", B, "L", "gamepad:left_shoulder,key:q"),
    ("r", B, "R", "gamepad:right_shoulder,key:w"),
    ("start", B, "Start", "gamepad:start,key:enter"),
    ("select", B, "Select", "gamepad:back,key:backspace"),
    ("up", B, "D-pad up", "gamepad:dpad_up,key:up"),
    ("down", B, "D-pad down", "gamepad:dpad_down,key:down"),
    ("left", B, "D-pad left", "gamepad:dpad_left,key:left"),
    ("right", B, "D-pad right", "gamepad:dpad_right,key:right"),
    (
        "stick_x",
        X,
        "Analog stick horizontal",
        "gamepad:left_x,key:l+,key:j-",
    ),
    (
        "stick_y",
        X,
        "Analog stick vertical",
        "gamepad:left_y,key:i+,key:k-",
    ),
];

const VITA_PAD: &[Row] = &[
    ("cross", B, "Cross", "gamepad:south,key:z"),
    ("circle", B, "Circle", "gamepad:east,key:x"),
    ("square", B, "Square", "gamepad:west,key:a"),
    ("triangle", B, "Triangle", "gamepad:north,key:s"),
    ("l", B, "L", "gamepad:left_shoulder,key:q"),
    ("r", B, "R", "gamepad:right_shoulder,key:w"),
    ("start", B, "Start", "gamepad:start,key:enter"),
    ("select", B, "Select", "gamepad:back,key:backspace"),
    ("up", B, "D-pad up", "gamepad:dpad_up,key:up"),
    ("down", B, "D-pad down", "gamepad:dpad_down,key:down"),
    ("left", B, "D-pad left", "gamepad:dpad_left,key:left"),
    ("right", B, "D-pad right", "gamepad:dpad_right,key:right"),
    (
        "lstick_x",
        X,
        "Left stick horizontal",
        "gamepad:left_x,key:l+,key:j-",
    ),
    (
        "lstick_y",
        X,
        "Left stick vertical",
        "gamepad:left_y,key:i+,key:k-",
    ),
    ("rstick_x", X, "Right stick horizontal", "gamepad:right_x"),
    ("rstick_y", X, "Right stick vertical", "gamepad:right_y"),
];

const PAD_RIGHT: Row = (
    "right",
    B,
    "D-pad right",
    "gamepad:dpad_right,gamepad:left_x+,key:right",
);
const PAD_LEFT: Row = (
    "left",
    B,
    "D-pad left",
    "gamepad:dpad_left,gamepad:left_x-,key:left",
);
const PAD_DOWN: Row = (
    "down",
    B,
    "D-pad down",
    "gamepad:dpad_down,gamepad:left_y-,key:down",
);
const PAD_UP: Row = (
    "up",
    B,
    "D-pad up",
    "gamepad:dpad_up,gamepad:left_y+,key:up",
);
const PAD_SELECT: Row = ("select", B, "Select", "gamepad:back,key:right_shift");

const SUPERVISION_PAD: &[Row] = &[
    PAD_RIGHT,
    PAD_LEFT,
    PAD_DOWN,
    PAD_UP,
    ("b", B, "B", "gamepad:south,key:z"),
    ("a", B, "A", "gamepad:east,key:x"),
    PAD_SELECT,
    ("start", B, "Start", "gamepad:start,key:enter"),
];

const PC_ENGINE_PAD: &[Row] = &[
    ("i", B, "I", "gamepad:east,key:x"),
    ("ii", B, "II", "gamepad:south,key:z"),
    PAD_SELECT,
    ("run", B, "Run", "gamepad:start,key:enter"),
    PAD_UP,
    PAD_RIGHT,
    PAD_DOWN,
    PAD_LEFT,
];

/// The platform's native ports. Platforms: `switch` (eight players, each a
/// Pro Controller, plus touch), `gb`, `gbc`, `gba` (one pad), `nds` (one
/// pad plus touch), `3ds` (one pad with the Circle Pad, the C-stick and ZL
/// and ZR of the New 3DS, plus touch), `n64` (one controller), `ps3` (seven DualShock 3 ports, the keyboard and mouse on the first), `psp` (one pad with the analog stick), `vita` (one pad with two sticks, plus the front touch panel), and `sms`, `gg`, `sg1000`, `cv` and `msx1`
/// (one pad with the console's own buttons: Pause and Reset on a Master
/// System, Start on a Game Gear, Pause on an SG-1000; the ColecoVision
/// controller has a stick, two fire buttons and a twelve-key keypad), and
/// `ngp` (one pad: the D-pad, A, B, Option and an unbound Power).
pub fn native_ports(platform: &str) -> Result<PortSet, Error> {
    let ports = match platform {
        "switch" => {
            let mut v: Vec<Port> = (1..=8)
                .map(|n| switch_player(n, SwitchLayout::Pro))
                .collect();
            v.push(touch());
            v
        }
        "gb" => vec![handheld_pad("Game Boy pad", AB, false, &[])],
        "gbc" => vec![handheld_pad("Game Boy Color pad", AB, false, &[])],
        "gba" => vec![handheld_pad("Game Boy Advance pad", AB, true, &[])],
        "nds" => vec![
            handheld_pad("Nintendo DS pad", AB, true, &[XY, SWAP].concat()),
            touch(),
        ],
        "3ds" => vec![
            Port::new("p1", "Nintendo 3DS pad", controls(&[CTR_PAD], true)).labeled("Player 1"),
            touch(),
        ],
        "genesis" => vec![genesis_pad(1), genesis_pad(2)],
        "sms" => vec![sega_pad(
            "Master System pad",
            &[
                ("pause", "Pause", "gamepad:start,key:enter"),
                ("reset", "Reset", "gamepad:back,key:backspace"),
            ],
        )],
        "gg" => vec![sega_pad(
            "Game Gear pad",
            &[("start", "Start", "gamepad:start,key:enter")],
        )],
        "sg1000" => vec![
            sega_pad(
                "SG-1000 pad",
                &[("pause", "Pause", "gamepad:start,key:enter")],
            ),
            Port::new(
                "p2",
                "SG-1000 pad",
                [
                    ("1", "Button 1", "gamepad:south"),
                    ("2", "Button 2", "gamepad:east"),
                    ("up", "D-pad up", "gamepad:dpad_up,gamepad:left_y+"),
                    ("down", "D-pad down", "gamepad:dpad_down,gamepad:left_y-"),
                    ("left", "D-pad left", "gamepad:dpad_left,gamepad:left_x-"),
                    ("right", "D-pad right", "gamepad:dpad_right,gamepad:left_x+"),
                ]
                .iter()
                .map(|(id, label, binding)| Control::new(id, B).labeled(label).bound(binding))
                .collect(),
            )
            .labeled("Player 2"),
        ],
        "cv" => vec![cv_pad()],
        "msx1" => msx1_ports(),
        "ngp" => vec![ngp_pad()],
        "supervision" => vec![
            Port::new(
                "pad",
                "Supervision joypad",
                controls(&[SUPERVISION_PAD], true),
            )
            .labeled("Player 1"),
        ],
        "pce" => vec![
            Port::new("pad", "PC Engine joypad", controls(&[PC_ENGINE_PAD], true))
                .labeled("Player 1"),
        ],
        "orbis" | "ps5" => {
            let name = if platform == "ps5" {
                "DualSense"
            } else {
                "DualShock 4"
            };
            let groups = [
                PLAYSTATION_BUTTONS,
                ORBIS_OPTIONS,
                SWITCH_DPAD,
                ORBIS_STICKS_AND_PAD,
            ];
            vec![Port::new("p1", name, controls(&groups, true)).labeled(name)]
        }
        "java" => Vec::new(),
        "psp" => vec![
            Port::new("p1", "PlayStation Portable", controls(&[PSP_PAD], true)).labeled("Player 1"),
        ],
        "vita" => vec![
            Port::new("p1", "PlayStation Vita", controls(&[VITA_PAD], true)).labeled("Player 1"),
            touch(),
        ],
        "n64" => vec![
            Port::new("p1", "Nintendo 64 controller", controls(&[N64_PAD], true))
                .labeled("Player 1"),
        ],
        "ps3" => (1..=7u8)
            .map(|n| {
                Port::new(
                    &format!("p{n}"),
                    "DualShock 3",
                    controls(&[PLAYSTATION_BUTTONS, DS3_PAD], n == 1),
                )
                .labeled(&format!("Player {n}"))
            })
            .collect(),
        other => {
            return Err(Error::BadDeclaration {
                source: "native ports".to_string(),
                why: format!("`{other}` is not a platform with ports"),
            });
        }
    };
    PortSet::native(ports)
}

/// The id of the on-screen controller's port.
pub const TOUCHPAD_PORT: &str = "touchpad";

const TOUCHPAD_CONTROLS: &str =
    include_str!("../../../runtime/core/include/relift/touchpad_controls.h");

fn touch_slot(id: &str) -> Option<&'static str> {
    TOUCHPAD_CONTROLS.lines().find_map(|line| {
        let mut fields = line.trim().strip_prefix("ROW(")?.split('"');
        (fields.nth(1)? == id).then(|| fields.nth(1)).flatten()
    })
}

/// Mirror the first pad using the same shape vocabulary as the runtime.
/// Keypads and other incomplete matches get no overlay, not a subset of keys.
pub fn touchpad_port(platform: &str) -> Option<Port> {
    let set = native_ports(platform).ok()?;
    let pad = set.ports().first()?;
    let mut controls = Vec::new();
    let mut slots = std::collections::HashSet::new();
    for c in &pad.controls {
        if matches!(c.id.as_str(), "home" | "power" | "reset") {
            continue;
        }
        let slot = touch_slot(&c.id)?;
        if !slots.insert(slot) {
            return None;
        }
        let mut t = Control::new(&c.id, c.kind).bound(&format!("touch:{slot}"));
        t.label.clone_from(&c.label);
        t.origin = Origin::Host;
        controls.push(t);
    }
    if !["a", "b"].iter().all(|id| slots.contains(id))
        || !["", "dpad_"].iter().any(|prefix| {
            ["up", "down", "left", "right"]
                .iter()
                .all(|id| slots.contains(format!("{prefix}{id}").as_str()))
        })
    {
        return None;
    }
    let mut port =
        Port::new(TOUCHPAD_PORT, "On-screen controller", controls).labeled("On-screen controller");
    port.origin = Origin::Host;
    Some(port)
}

/// The text of a generated C file declaring a platform's native ports as
/// `<symbol>` and `<symbol>_count`, and for a platform with a touch layout
/// its on-screen controller's port as `<symbol>_touchpad` and
/// `<symbol>_touchpad_count`.
pub fn native_c_file(platform: &str, symbol: &str) -> Result<String, Error> {
    let set = native_ports(platform)?;
    let mut text = format!(
        "/**\n * @file\n * @brief Generated by relift-input (`native_c_file`): the native ports of\n * the `{platform}` platform. Do not edit; `RELIFT_BLESS=1 cargo test -p relift-input`\n * rewrites it.\n */\n#include <relift/ports.h>\n\n{}",
        declarations_c(symbol, set.ports())
    );
    if let Some(t) = touchpad_port(platform) {
        text.push('\n');
        text.push_str(&declarations_c(&format!("{symbol}_touchpad"), &[t]));
    }
    Ok(text)
}
