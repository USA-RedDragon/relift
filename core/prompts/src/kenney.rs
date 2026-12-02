//! The glyphs of Kenney's Input Prompts (CC0, `third_party/kenney_input`, its NOTICE): the button art players know
//! from many games, for every family relift draws. Kenney's filled glyphs of one part of a thing (a mouse button,
//! an arm of the d-pad, some arrow keys) mark that part only in colour, so relift takes the `_outline` variants,
//! whose part is filled in the shape. Each input maps to one of Kenney's glyphs by name; the keys that
//! move something one way or another are Kenney's own arrow-key composites when they are the arrow keys, and the
//! same composite with the bound keys' own glyphs put in its places otherwise (Kenney has none for W A S D). A key on
//! both sides of the keyboard (Shift, Ctrl, Alt, the system key) gets Kenney's letter key L or R above its corner.

use std::sync::OnceLock;

use crate::art::{Family, Input, Way, button};
use crate::font::FontOutlines;
use crate::outline::{Bounds, Contour, Outline, pt};

const XBOX: &[u8] = include_bytes!("../third_party/kenney_input/kenney_input_xbox_series.otf");
const PLAYSTATION: &[u8] =
    include_bytes!("../third_party/kenney_input/kenney_input_playstation_series.otf");
const STEAM_DECK: &[u8] = include_bytes!("../third_party/kenney_input/kenney_input_steam_deck.otf");
const KEYBOARD: &[u8] =
    include_bytes!("../third_party/kenney_input/kenney_input_keyboard_mouse.otf");

fn font(family: Family) -> Option<&'static FontOutlines> {
    static FONTS: OnceLock<[Option<FontOutlines>; 4]> = OnceLock::new();
    let f = FONTS.get_or_init(|| {
        [XBOX, PLAYSTATION, STEAM_DECK, KEYBOARD].map(|b| FontOutlines::read(b).ok())
    });
    match family {
        Family::Xbox => f[0].as_ref(),
        Family::PlayStation4 | Family::PlayStation5 => f[1].as_ref(),
        Family::Steam => f[2].as_ref(),
        Family::Keyboard => f[3].as_ref(),
        Family::Switch => None,
    }
}

/// Kenney's glyph `name` of the family's font.
pub fn glyph(family: Family, name: &str) -> Option<Outline> {
    let f = font(family)?;
    f.glyphs
        .iter()
        .find(|g| g.0 == name)
        .map(|g| g.1.clone())
        .filter(|o| !o.contours.is_empty())
}

fn prefix(family: Family) -> &'static str {
    match family {
        Family::Xbox => "xbox_",
        Family::PlayStation4 | Family::PlayStation5 => "playstation_",
        Family::Steam => "steamdeck_",
        _ => "keyboard_",
    }
}

/// A pad button's glyph name after the family's prefix (a leading `/`: the whole name); None for the guide button,
/// whose glyphs are the makers' logos, and PlayStation's Options, Share and Create, whose glyphs are a word over a
/// small pill that does not read at text size (relift draws those).
fn pad_name(family: Family, b: u16) -> Option<&'static str> {
    use Family::*;
    use button::*;
    let ps = matches!(family, PlayStation4 | PlayStation5);
    Some(match b {
        SOUTH if ps => "button_cross",
        EAST if ps => "button_circle",
        WEST if ps => "button_square",
        NORTH if ps => "button_triangle",
        SOUTH => "button_a",
        EAST => "button_b",
        WEST => "button_x",
        NORTH => "button_y",
        LEFT_SHOULDER if ps => "trigger_l1",
        RIGHT_SHOULDER if ps => "trigger_r1",
        LEFT_TRIGGER if ps => "trigger_l2",
        RIGHT_TRIGGER if ps => "trigger_r2",
        LEFT_SHOULDER if family == Steam => "button_l1",
        RIGHT_SHOULDER if family == Steam => "button_r1",
        LEFT_TRIGGER if family == Steam => "button_l2",
        RIGHT_TRIGGER if family == Steam => "button_r2",
        LEFT_SHOULDER => "lb",
        RIGHT_SHOULDER => "rb",
        LEFT_TRIGGER => "lt",
        RIGHT_TRIGGER => "rt",
        LEFT_STICK => "stick_l_press",
        RIGHT_STICK => "stick_r_press",
        START | BACK if ps => return None,
        START if family == Steam => "button_options",
        START => "button_menu",
        BACK => "button_view",
        DPAD_UP => "dpad_up_outline",
        DPAD_DOWN => "dpad_down_outline",
        DPAD_LEFT => "dpad_left_outline",
        DPAD_RIGHT => "dpad_right_outline",
        MISC if family == PlayStation5 => "/playstation5_button_mute",
        MISC if family == Xbox => "button_share",
        MISC if family == Steam => "button_quickaccess",
        _ => return None,
    })
}

fn named(family: Family, name: &str) -> Option<Outline> {
    match name.strip_prefix('/') {
        Some(whole) => glyph(family, whole),
        None => glyph(family, &format!("{}{name}", prefix(family))),
    }
}

/// The name of a set of ways in Kenney's composites: `up`, `horizontal`, `all`, ...; None for none.
fn ways_name(ways: &[Way]) -> Option<&'static str> {
    let has = |w| ways.contains(&w);
    let (u, d, l, r) = (
        has(Way::Up),
        has(Way::Down),
        has(Way::Left),
        has(Way::Right),
    );
    Some(match (u, d, l, r) {
        (true, false, false, false) => "up",
        (false, true, false, false) => "down",
        (false, false, true, false) => "left",
        (false, false, false, true) => "right",
        (false, false, true, true) => "horizontal",
        (true, true, false, false) => "vertical",
        (false, false, false, false) => return None,
        _ => "all",
    })
}

/// Kenney's key name of a USB HID usage, and the side of a key both sides of the keyboard have.
fn key_name(usage: u16) -> Option<(String, Option<char>)> {
    let named = |n: &str| Some((n.to_string(), None));
    match usage {
        4..=29 => Some((char::from(b'a' + (usage - 4) as u8).to_string(), None)),
        30..=38 => Some((char::from(b'1' + (usage - 30) as u8).to_string(), None)),
        39 => named("0"),
        40 => named("return"),
        41 => named("escape"),
        42 => named("backspace_icon_alternative"),
        43 => named("tab_icon"),
        44 => named("space_icon"),
        45 => named("minus"),
        46 => named("equals"),
        47 => named("bracket_open"),
        48 => named("bracket_close"),
        49 => named("slash_back"),
        51 => named("semicolon"),
        52 => named("apostrophe"),
        53 => named("tilde"),
        54 => named("comma"),
        55 => named("period"),
        56 => named("slash_forward"),
        58..=69 => Some((format!("f{}", usage - 57), None)),
        79 => named("arrow_right"),
        80 => named("arrow_left"),
        81 => named("arrow_down"),
        82 => named("arrow_up"),
        224 | 228 => Some(("ctrl".into(), Some(if usage == 224 { 'l' } else { 'r' }))),
        225 | 229 => Some((
            "shift_icon".into(),
            Some(if usage == 225 { 'l' } else { 'r' }),
        )),
        226 | 230 => Some(("alt".into(), Some(if usage == 226 { 'l' } else { 'r' }))),
        227 | 231 => Some(("win".into(), Some(if usage == 227 { 'l' } else { 'r' }))),
        _ => None,
    }
}

/// The keys relift has a Kenney glyph for.
pub fn keys() -> Vec<u16> {
    (0..=255u16)
        .filter(|&u| {
            key_name(u)
                .is_some_and(|(n, _)| glyph(Family::Keyboard, &format!("keyboard_{n}")).is_some())
        })
        .collect()
}

/// `o` moved and scaled (the same both ways) to fill `to` (centred where its shape is narrower).
fn into(o: &Outline, to: Bounds) -> Option<Outline> {
    let b = o.ink_bounds()?;
    let s = (to.width() / b.width()).min(to.height() / b.height());
    let dx = (to.x0 + to.x1) / 2.0 - s * (b.x0 + b.x1) / 2.0;
    let dy = (to.y0 + to.y1) / 2.0 - s * (b.y0 + b.y1) / 2.0;
    Some(o.transformed(s, dx, dy))
}

/// Enter, Backspace and Space with symbols that read at text size: Kenney's keycap (its contour of largest area)
/// with a bold return arrow down its tall column and along its foot (Enter), a bold delete tag holding a cross
/// (Backspace) or a bold space bracket (Space), in place of Kenney's thin ones, which look alike at 32 pixels.
fn symbol_key(usage: u16, kenney_key: &Outline) -> Option<Outline> {
    let cap = kenney_key
        .contours
        .iter()
        .max_by(|a, b| a.signed_area().abs().total_cmp(&b.signed_area().abs()))?
        .clone();
    let mut o = Outline {
        contours: vec![cap],
    };
    if o.contours[0].signed_area() < 0.0 {
        o = o.reversed();
    }
    let b = o.ink_bounds()?;
    let at = |u: f32, v: f32| {
        pt(
            b.x0 + u * b.width() / 1000.0,
            b.y0 + v * b.height() / 1000.0,
        )
    };
    let poly = |p: &[(f32, f32)]| {
        let s = Outline::polygon(&p.iter().map(|&(u, v)| at(u, v)).collect::<Vec<_>>());
        if s.contours.iter().map(Contour::signed_area).sum::<f32>() < 0.0 {
            s.reversed()
        } else {
            s
        }
    };
    if usage == 40 {
        o.cut(&poly(&[
            (120.0, 261.0),
            (340.0, 72.0),
            (340.0, 200.0),
            (822.0, 200.0),
            (822.0, 830.0),
            (700.0, 830.0),
            (700.0, 322.0),
            (340.0, 322.0),
            (340.0, 450.0),
        ]));
    } else if usage == 44 {
        o.cut(&poly(&[
            (200.0, 280.0),
            (800.0, 280.0),
            (800.0, 620.0),
            (660.0, 620.0),
            (660.0, 420.0),
            (340.0, 420.0),
            (340.0, 620.0),
            (200.0, 620.0),
        ]));
    } else {
        o.cut(&poly(&[
            (110.0, 500.0),
            (340.0, 200.0),
            (890.0, 200.0),
            (890.0, 800.0),
            (340.0, 800.0),
        ]));
        let (cx, cy) = (615.0, 500.0);
        let bar = poly(&[
            (cx - 200.0, cy - 60.0),
            (cx + 200.0, cy - 60.0),
            (cx + 200.0, cy + 60.0),
            (cx - 200.0, cy + 60.0),
        ]);
        let c = at(cx, cy);
        o.add(bar.rotated(45.0, c.x, c.y));
        o.add(bar.rotated(-45.0, c.x, c.y));
    }
    Some(o)
}

/// A key's glyph: Kenney's key; a key both sides of the keyboard have (a wide, low key in Kenney's set) gets Kenney's
/// L or R key above it on that side, which also makes it about as high as wide as the other keys.
fn key(usage: u16) -> Option<Outline> {
    let (name, side) = key_name(usage)?;
    let mut o = glyph(Family::Keyboard, &format!("keyboard_{name}"))?;
    if matches!(usage, 40 | 42 | 44) {
        o = symbol_key(usage, &o)?;
    }
    if let Some(side) = side {
        let b = o.ink_bounds()?;
        let mark = glyph(Family::Keyboard, &format!("keyboard_{side}"))?;
        let s = b.height() * 0.5;
        let gap = b.height() * 0.06;
        let x0 = if side == 'l' { b.x0 } else { b.x1 - s };
        let y0 = b.y1 + gap;
        let at = Bounds {
            x0,
            y0,
            x1: x0 + s,
            y1: y0 + s,
        };
        o.add(into(&mark, at)?);
    }
    Some(o)
}

fn overlaps(c: &Contour, b: Bounds) -> bool {
    let o = Outline {
        contours: vec![c.clone()],
    };
    o.ink_bounds()
        .is_some_and(|k| k.x0 < b.x1 && k.x1 > b.x0 && k.y0 < b.y1 && k.y1 > b.y0)
}

/// The four places of Kenney's arrow-key composite (`keyboard_arrows_none`, every key outlined): up on top, left,
/// down and right below, as boxes, and the composite.
fn cluster() -> Option<(Outline, [(Way, Bounds); 4])> {
    let o = glyph(Family::Keyboard, "keyboard_arrows_none")?;
    let b = o.ink_bounds()?;
    let (w, mid) = (b.width() / 3.0, (b.y0 + b.y1) / 2.0);
    let col = |i: f32| (b.x0 + w * i, b.x0 + w * (i + 1.0));
    let place = |(x0, x1): (f32, f32), top: bool| Bounds {
        x0,
        y0: if top { mid } else { b.y0 },
        x1,
        y1: if top { b.y1 } else { mid },
    };
    Some((
        o,
        [
            (Way::Up, place(col(1.0), true)),
            (Way::Left, place(col(0.0), false)),
            (Way::Down, place(col(1.0), false)),
            (Way::Right, place(col(2.0), false)),
        ],
    ))
}

/// The composite `name` showing ways `set` with the others outlined: Kenney's `_outline` variant (its filled
/// variants differ only in colour), or the filled one for all ways.
fn outlined(name: &str, set: &str) -> String {
    if set == "all" {
        name.to_string()
    } else {
        format!("{name}_outline")
    }
}

/// Keys that move something, each with its way: the arrow keys as Kenney's composite of those ways; other keys as
/// that composite with each bound place holding the key's own glyph and the others outlined.
fn moving_keys(keys: &[(u16, Way)]) -> Option<Outline> {
    let ways: Vec<Way> = keys.iter().map(|k| k.1).collect();
    let arrow_of = |u: u16| match u {
        79 => Some(Way::Right),
        80 => Some(Way::Left),
        81 => Some(Way::Down),
        82 => Some(Way::Up),
        _ => None,
    };
    if keys.iter().all(|&(u, w)| arrow_of(u) == Some(w)) {
        let set = ways_name(&ways)?;
        return glyph(
            Family::Keyboard,
            &outlined(&format!("keyboard_arrows_{set}"), set),
        );
    }
    let (mut o, places) = cluster()?;
    for &(u, w) in keys {
        let (_, at) = places.iter().find(|p| p.0 == w)?;
        let pad = at.width().min(at.height()) * 0.04;
        let at = Bounds {
            x0: at.x0 + pad,
            y0: at.y0 + pad,
            x1: at.x1 - pad,
            y1: at.y1 - pad,
        };
        o.contours.retain(|c| !overlaps(c, at));
        let (name, _) = key_name(u)?;
        o.add(into(
            &glyph(Family::Keyboard, &format!("keyboard_{name}"))?,
            at,
        )?);
    }
    Some(o)
}

/// How much taller than the game glyph it replaces a drawing of `inputs` is fitted: the keyboard's keys that move
/// something are drawn in two rows (up on top; left, down and right below: a row of keys side by side reads as a
/// sequence), and at the game glyph's height each key would read at half the size of a single key, so the cluster
/// takes [`CLUSTER_TALL`] times the height, centred on the line, each key at 0.8 of a single key. 1 for the others.
pub fn tall(family: Family, inputs: &[(Input, Option<Way>)]) -> f32 {
    let keys = inputs.iter().all(|(i, _)| matches!(i, Input::Key(_)));
    let moving = inputs.iter().any(|(_, w)| w.is_some());
    if family == Family::Keyboard && keys && moving {
        CLUSTER_TALL
    } else {
        1.0
    }
}

/// The height of a key cluster over the game glyph's (see [`tall`]).
pub const CLUSTER_TALL: f32 = 1.6;

/// Kenney's glyph for a prompt of `family` showing `inputs` (each with the way its control moves something), or
/// None when Kenney has none (the guide button, an unmapped key, the Switch family).
pub fn draw(family: Family, inputs: &[(Input, Option<Way>)]) -> Option<Outline> {
    let mut ways: Vec<Way> = Vec::new();
    let push = |w: Way, ways: &mut Vec<Way>| {
        if !ways.contains(&w) {
            ways.push(w);
        }
    };
    let axis_ways = |a: u16, h: i8| -> Vec<Way> {
        match (a.is_multiple_of(2), h) {
            (true, 1) => vec![Way::Right],
            (true, -1) => vec![Way::Left],
            (true, _) => vec![Way::Left, Way::Right],
            (false, 1) => vec![Way::Up],
            (false, -1) => vec![Way::Down],
            (false, _) => vec![Way::Up, Way::Down],
        }
    };
    if family == Family::Keyboard {
        if inputs.iter().all(|(i, _)| matches!(i, Input::Look(_))) {
            for &(i, w) in inputs {
                let these = match (i, w) {
                    (_, Some(w)) => vec![w],
                    (Input::Look(0), None) => vec![Way::Left, Way::Right],
                    _ => vec![Way::Up, Way::Down],
                };
                for x in these {
                    push(x, &mut ways);
                }
            }
            let h = ways.iter().any(|w| matches!(w, Way::Left | Way::Right));
            let v = ways.iter().any(|w| matches!(w, Way::Up | Way::Down));
            return glyph(
                family,
                match (h, v) {
                    (true, false) => "mouse_horizontal",
                    (false, true) => "mouse_vertical",
                    _ => "mouse_move",
                },
            );
        }
        if let [(Input::Mouse(m), _)] = inputs {
            return glyph(
                family,
                [
                    "mouse_left_outline",
                    "mouse_right_outline",
                    "mouse_scroll_outline",
                    "mouse_side_back_outline",
                    "mouse_side_forward_outline",
                ]
                .get(usize::from(*m))?,
            );
        }
        let keys: Option<Vec<(u16, Option<Way>)>> = inputs
            .iter()
            .map(|&(i, w)| match i {
                Input::Key(k) => Some((k, w)),
                _ => None,
            })
            .collect();
        let keys = keys?;
        if let [(k, w)] = keys.as_slice() {
            return match w {
                Some(w) => moving_keys(&[(*k, *w)]),
                None => key(*k),
            };
        }
        let moving: Option<Vec<(u16, Way)>> =
            keys.iter().map(|&(k, w)| w.map(|w| (k, w))).collect();
        return match moving {
            Some(m) => moving_keys(&m),
            None => key(keys[0].0),
        };
    }
    font(family)?;
    if let [(Input::Button(b), _)] = inputs {
        return named(family, pad_name(family, *b)?);
    }
    let mut stick = None;
    let mut dpad = true;
    for &(i, w) in inputs {
        match i {
            Input::Axis(a, h) => {
                if stick.is_some_and(|s| s != a / 2) {
                    return None;
                }
                stick = Some(a / 2);
                dpad = false;
                for x in w.map_or_else(|| axis_ways(a, h), |w| vec![w]) {
                    push(x, &mut ways);
                }
            }
            Input::Button(
                b @ (button::DPAD_UP | button::DPAD_DOWN | button::DPAD_LEFT | button::DPAD_RIGHT),
            ) => {
                push(
                    match b {
                        button::DPAD_UP => Way::Up,
                        button::DPAD_DOWN => Way::Down,
                        button::DPAD_LEFT => Way::Left,
                        _ => Way::Right,
                    },
                    &mut ways,
                );
            }
            _ => return None,
        }
    }
    let set = ways_name(&ways)?;
    match (stick, dpad) {
        (Some(s), false) => {
            let side = if s == 0 { "l" } else { "r" };
            if set == "all" {
                named(family, &format!("stick_{side}"))
            } else {
                named(family, &format!("stick_{side}_{set}"))
            }
        }
        (None, true) => named(family, &outlined(&format!("dpad_{set}"), set)),
        _ => None,
    }
}
