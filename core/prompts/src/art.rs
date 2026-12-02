//! relift's own button glyphs: one drawing per controller family and host
//! input, made of plain shapes with the button's label cut out. Nothing here
//! copies a console maker's art: the shapes are circles, rounded boxes,
//! arrows and keycaps, and the label letters come from a font the project
//! names (normally one of the game's own, read from the player's dump).
//!
//! Every drawing is in a box 1000 units high (y 0 to 1000) and as wide as it
//! needs from x 0; the font backend scales it into the box of the game glyph
//! it stands in for.

use crate::font::FontOutlines;
use crate::outline::{Outline, Point, pt};

/// A family of button faces, numbered as relift's runtime numbers them (`enum rl_input_family`).
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub enum Family {
    /// The keyboard and mouse.
    Keyboard = 0,
    /// Xbox (and any unrecognised standard gamepad).
    Xbox = 1,
    /// PlayStation 3 and 4.
    PlayStation4 = 2,
    /// PlayStation 5.
    PlayStation5 = 3,
    /// Nintendo Switch.
    Switch = 4,
    /// Steam Deck and Steam Controller.
    Steam = 5,
}

impl Family {
    /// Every family, in number order.
    pub const ALL: [Family; 6] = [
        Family::Keyboard,
        Family::Xbox,
        Family::PlayStation4,
        Family::PlayStation5,
        Family::Switch,
        Family::Steam,
    ];

    /// The runtime's name (`input.prompts` values).
    pub fn name(self) -> &'static str {
        match self {
            Family::Keyboard => "keyboard",
            Family::Xbox => "xbox",
            Family::PlayStation4 => "playstation4",
            Family::PlayStation5 => "playstation5",
            Family::Switch => "switch",
            Family::Steam => "steam",
        }
    }

    /// Whether this family is a gamepad's (its prompts are pad inputs, not keys).
    pub fn is_pad(self) -> bool {
        self != Family::Keyboard
    }
}

/// The host input a prompt shows, as relift's runtime reports it (`rl_prompt`: kind, half, value).
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub enum Input {
    /// A gamepad button (`enum rl_input_button`).
    Button(u16),
    /// A gamepad stick axis (0 left x, 1 left y, 2 right x, 3 right y) and its half (1, -1, or 0 for both).
    Axis(u16, i8),
    /// A key by its USB HID usage.
    Key(u16),
    /// A mouse button (`enum rl_input_pointer_button`).
    Mouse(u16),
    /// Mouse motion along an axis (0 x, 1 y).
    Look(u16),
}

impl Input {
    /// The runtime's `rl_prompt` triple (kind, half, value).
    pub fn wire(self) -> (u8, i8, u16) {
        match self {
            Input::Button(v) => (1, 0, v),
            Input::Axis(v, h) => (2, h, v),
            Input::Key(v) => (3, 0, v),
            Input::Mouse(v) => (4, 0, v),
            Input::Look(v) => (5, 0, v),
        }
    }
}

/// gamepad buttons, `enum rl_input_button`.
pub mod button {
    /// Bottom face button.
    pub const SOUTH: u16 = 0;
    /// Right face button.
    pub const EAST: u16 = 1;
    /// Left face button.
    pub const WEST: u16 = 2;
    /// Top face button.
    pub const NORTH: u16 = 3;
    /// Left stick press.
    pub const LEFT_STICK: u16 = 4;
    /// Right stick press.
    pub const RIGHT_STICK: u16 = 5;
    /// Left shoulder.
    pub const LEFT_SHOULDER: u16 = 6;
    /// Right shoulder.
    pub const RIGHT_SHOULDER: u16 = 7;
    /// Left trigger.
    pub const LEFT_TRIGGER: u16 = 8;
    /// Right trigger.
    pub const RIGHT_TRIGGER: u16 = 9;
    /// Start (Menu, Options, Plus).
    pub const START: u16 = 10;
    /// Back (View, Share, Create, Minus).
    pub const BACK: u16 = 11;
    /// D-pad up.
    pub const DPAD_UP: u16 = 12;
    /// D-pad right.
    pub const DPAD_RIGHT: u16 = 13;
    /// D-pad down.
    pub const DPAD_DOWN: u16 = 14;
    /// D-pad left.
    pub const DPAD_LEFT: u16 = 15;
    /// The guide button (Xbox, PS, Home, Steam).
    pub const GUIDE: u16 = 16;
    /// The extra button (Share, Capture, Mic).
    pub const MISC: u16 = 17;
    /// Number of buttons.
    pub const COUNT: u16 = 18;
}

/// A direction a stick or a key moves something.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub enum Way {
    /// Up.
    Up,
    /// Down.
    Down,
    /// Left.
    Left,
    /// Right.
    Right,
}

/// A drawing: its outline and its width (its height is 1000).
#[derive(Clone, Debug, PartialEq)]
pub struct Art {
    /// The shapes, nonzero filled.
    pub outline: Outline,
    /// The width of its box.
    pub width: f32,
    /// Its height over the game glyph's when fitted (kenney::tall).
    pub tall: f32,
}

const H: f32 = 1000.0;
const MID: f32 = 500.0;

/// The label `text` from `letters`, its capital height `cap` units, centred on (cx, cy) and no wider than `most`
/// (shrunk to fit). None when a character is missing from the font.
pub fn label(
    letters: &FontOutlines,
    text: &str,
    cap: f32,
    most: f32,
    cx: f32,
    cy: f32,
) -> Option<Outline> {
    let cap_of = letters
        .glyph_of(u32::from('H'))
        .and_then(|g| g.1.bounds())
        .map_or(f32::from(letters.units_per_em) * 0.7, |b| {
            b.y1 - b.y0.max(0.0)
        });
    let mut s = cap / cap_of;
    let mut x = 0.0f32;
    let mut out = Outline::new();
    for ch in text.chars() {
        let (_, o, adv) = letters.glyph_of(u32::from(ch))?;
        out.add(o.transformed(1.0, x, 0.0));
        x += adv;
    }
    let outer = out
        .contours
        .iter()
        .map(|c| c.signed_area())
        .fold(0.0f32, |a, v| if v.abs() > a.abs() { v } else { a });
    if outer < 0.0 {
        out = out.reversed();
    }
    let b = out.bounds()?;
    if b.width() * s > most {
        s = most / b.width();
    }
    let dx = cx - (b.x0 + b.x1) / 2.0 * s;
    let dy = cy - (b.y0.min(0.0) + cap_of) / 2.0 * s;
    Some(out.transformed(s, dx, dy))
}

/// A disc with `inner` cut out of it.
fn disc_with(inner: Option<Outline>, r: f32) -> Outline {
    let mut o = Outline::circle(MID, MID, r);
    if let Some(i) = inner {
        o.cut(&i);
    }
    o
}

/// The ring between radius `outer` and `inner`, as a hole in whatever it is drawn over: the outer edge cut, the inner
/// disc put back.
fn cut_ring(o: &mut Outline, ring_outer: Outline, ring_inner: Outline) {
    o.cut(&ring_outer);
    o.add(ring_inner);
}

fn face_letter(letters: &FontOutlines, text: &str) -> Option<Art> {
    let l = label(letters, text, 500.0, 620.0, MID, MID)?;
    Some(Art {
        outline: disc_with(Some(l), 480.0),
        width: H,
        tall: 1.0,
    })
}

/// A regular polygon of `n` corners round (cx, cy), the first at angle `start` degrees.
fn regular(n: usize, cx: f32, cy: f32, r: f32, start: f32) -> Vec<Point> {
    (0..n)
        .map(|i| {
            let a = (start + 360.0 * i as f32 / n as f32).to_radians();
            pt(cx + r * a.cos(), cy + r * a.sin())
        })
        .collect()
}

/// The PlayStation face symbols: 0 cross, 1 circle, 2 square, 3 triangle, cut out of a disc.
fn ps_face(symbol: u8) -> Art {
    let mut o = Outline::circle(MID, MID, 480.0);
    match symbol {
        0 => {
            let (t, l) = (52.0, 250.0);
            let plus = [
                pt(MID - t, MID - l),
                pt(MID + t, MID - l),
                pt(MID + t, MID - t),
                pt(MID + l, MID - t),
                pt(MID + l, MID + t),
                pt(MID + t, MID + t),
                pt(MID + t, MID + l),
                pt(MID - t, MID + l),
                pt(MID - t, MID + t),
                pt(MID - l, MID + t),
                pt(MID - l, MID - t),
                pt(MID - t, MID - t),
            ];
            o.cut(&Outline::polygon(&plus).rotated(45.0, MID, MID));
        }
        1 => cut_ring(
            &mut o,
            Outline::circle(MID, MID, 240.0),
            Outline::circle(MID, MID, 160.0),
        ),
        2 => cut_ring(
            &mut o,
            Outline::polygon(&regular(4, MID, MID, 300.0, 45.0)),
            Outline::polygon(&regular(4, MID, MID, 190.0, 45.0)),
        ),
        _ => cut_ring(
            &mut o,
            Outline::polygon(&regular(3, MID, MID - 30.0, 290.0, 90.0)),
            Outline::polygon(&regular(3, MID, MID - 30.0, 160.0, 90.0)),
        ),
    }
    Art {
        outline: o,
        width: H,
        tall: 1.0,
    }
}

/// A shoulder button: a box a little wider than high, its top corners rounded, the label cut out.
fn bumper(letters: &FontOutlines, text: &str) -> Option<Art> {
    let mut o = Outline::rounded_rect4(0.0, 50.0, 1000.0, 950.0, [90.0, 90.0, 280.0, 280.0]);
    o.cut(&label(letters, text, 400.0, 720.0, MID, 480.0)?);
    Some(art(o))
}

/// A trigger: a box about as wide as high, its top rounded deep, the label cut out.
fn trigger(letters: &FontOutlines, text: &str) -> Option<Art> {
    let mut o = Outline::rounded_rect4(0.0, 25.0, 1000.0, 975.0, [90.0, 90.0, 440.0, 440.0]);
    o.cut(&label(letters, text, 380.0, 700.0, MID, 430.0)?);
    Some(art(o))
}

/// An Art of a drawing, its width its ink's.
fn art(outline: Outline) -> Art {
    let width = outline.bounds().map_or(H, |b| b.x1.max(H));
    Art {
        outline,
        width,
        tall: 1.0,
    }
}

fn bars(o: &mut Outline, cx: f32, cy: f32, w: f32) {
    for i in -1..=1 {
        let y = cy + i as f32 * 130.0;
        o.cut(&Outline::rounded_rect(
            cx - w / 2.0,
            y - 36.0,
            cx + w / 2.0,
            y + 36.0,
            36.0,
        ));
    }
}

/// Xbox and Steam Menu: three bars on a disc.
fn menu() -> Art {
    let mut o = Outline::circle(MID, MID, 480.0);
    bars(&mut o, MID, MID, 440.0);
    art(o)
}

/// Xbox and Steam View: two squares, the front one whole, the back one where the front does not cover it.
fn view() -> Art {
    let mut o = Outline::circle(MID, MID, 480.0);
    let back = [
        pt(280.0, 380.0),
        pt(390.0, 380.0),
        pt(390.0, 450.0),
        pt(350.0, 450.0),
        pt(350.0, 650.0),
        pt(550.0, 650.0),
        pt(550.0, 610.0),
        pt(620.0, 610.0),
        pt(620.0, 720.0),
        pt(280.0, 720.0),
    ];
    o.cut(&Outline::polygon(&back));
    cut_ring(
        &mut o,
        Outline::rounded_rect(390.0, 280.0, 720.0, 610.0, 30.0),
        Outline::rounded_rect(460.0, 350.0, 650.0, 540.0, 10.0),
    );
    art(o)
}

/// An arrow head pointing `way`, its tip at (x, y).
fn arrow(way: Way, x: f32, y: f32, size: f32) -> Outline {
    let (w, h) = (size, size * 0.72);
    let pts = match way {
        Way::Up => [pt(x, y), pt(x - w / 2.0, y - h), pt(x + w / 2.0, y - h)],
        Way::Down => [pt(x, y), pt(x + w / 2.0, y + h), pt(x - w / 2.0, y + h)],
        Way::Left => [pt(x, y), pt(x + h, y - w / 2.0), pt(x + h, y + w / 2.0)],
        Way::Right => [pt(x, y), pt(x - h, y + w / 2.0), pt(x - h, y - w / 2.0)],
    };
    Outline::polygon(&pts)
}

/// PlayStation Options (three bars), Share (an up arrow), PS5 Create (three rays) and a capture button (a ring),
/// each on a rounded square, the size of the game's Plus and Minus.
fn ps_small(kind: u8) -> Art {
    let mut o = Outline::rounded_rect(20.0, 20.0, 980.0, 980.0, 260.0);
    match kind {
        0 => bars(&mut o, MID, MID, 480.0),
        1 => {
            o.cut(&Outline::polygon(&[
                pt(MID - 55.0, 220.0),
                pt(MID + 55.0, 220.0),
                pt(MID + 55.0, 560.0),
                pt(MID + 190.0, 560.0),
                pt(MID, 790.0),
                pt(MID - 190.0, 560.0),
                pt(MID - 55.0, 560.0),
            ]));
        }
        3 => cut_ring(
            &mut o,
            Outline::circle(MID, MID, 250.0),
            Outline::circle(MID, MID, 150.0),
        ),
        _ => {
            for deg in [-38.0f32, 0.0, 38.0] {
                let ray = Outline::rounded_rect(MID - 50.0, 420.0, MID + 50.0, 780.0, 50.0);
                o.cut(&ray.rotated(deg, MID, 230.0));
            }
        }
    }
    art(o)
}

/// The part of the ellipse (cx, cy, rx, ry) outside the circle (ccx, ccy, r), as one contour: the crescent of a
/// thumbstick's base below its cap. The whole ellipse when the circle does not cross it.
fn crescent(cx: f32, cy: f32, rx: f32, ry: f32, ccx: f32, ccy: f32, r: f32) -> Outline {
    let e = |t: f32| pt(cx + rx * t.cos(), cy + ry * t.sin());
    let out = |t: f32| {
        let p = e(t);
        (p.x - ccx).hypot(p.y - ccy) > r
    };
    let tau = std::f32::consts::TAU;
    let n = 96;
    let step = tau / n as f32;
    let Some(i) = (0..n).find(|&i| out(i as f32 * step) && !out((i as f32 - 1.0) * step)) else {
        return Outline::ellipse(cx, cy, rx, ry);
    };
    let edge = |mut lo: f32, mut hi: f32, lo_out: bool| {
        for _ in 0..30 {
            let m = (lo + hi) / 2.0;
            if out(m) == lo_out {
                lo = m;
            } else {
                hi = m;
            }
        }
        (lo + hi) / 2.0
    };
    let t0 = edge((i as f32 - 1.0) * step, i as f32 * step, false);
    let mut j = i;
    while out((j + 1) as f32 * step) && j < i + n {
        j += 1;
    }
    let t1 = edge(j as f32 * step, (j + 1) as f32 * step, true);
    let mut pts = vec![e(t0)];
    let mut t = t0 + step / 2.0;
    while t < t1 {
        pts.push(e(t));
        t += step / 2.0;
    }
    pts.push(e(t1));
    let ang = |p: Point| (p.y - ccy).atan2(p.x - ccx);
    let (a0, mut a1) = (ang(e(t1)), ang(e(t0)));
    while a1 > a0 {
        a1 -= tau;
    }
    let k = 24;
    for q in 1..k {
        let a = a0 + (a1 - a0) * q as f32 / k as f32;
        pts.push(pt(ccx + r * a.cos(), ccy + r * a.sin()));
    }
    Outline::polygon(&pts)
}

/// A thumbstick seen from the front: its cap with the label cut out over its base. Pressed: an arrow above pointing
/// down onto the cap. Pushed: an arrow beside it for each way, left and right at the cap, up above it, down below
/// the base.
fn stick(letters: &FontOutlines, text: &str, ways: &[Way]) -> Option<Art> {
    let (cx, cy, r) = (MID, 590.0, 240.0);
    let (by, brx, bry) = (240.0, 280.0, 110.0);
    let mut o = crescent(MID, by, brx, bry, cx, cy, r + 45.0);
    o.add(Outline::circle(cx, cy, r));
    o.cut(&label(letters, text, 230.0, 380.0, cx, cy)?);
    let a = 180.0;
    let h = a * 0.72;
    let gap = 25.0;
    if ways.is_empty() {
        o.add(arrow(Way::Down, cx, cy + r + gap, a));
    }
    for &w in ways {
        o.add(match w {
            Way::Up => arrow(w, cx, cy + r + gap + h, a),
            Way::Down => arrow(w, cx, by - bry - gap - h, a),
            Way::Left => arrow(w, cx - r - gap - h, cy, a),
            Way::Right => arrow(w, cx + r + gap + h, cy, a),
        });
    }
    Some(art(o))
}

/// The d-pad: a cross outline with the arms of `ways` filled and an arrow beyond each pointing its way, so the
/// direction reads at text size, the whole as wide as high; every arm filled for all four.
fn dpad(ways: &[Way]) -> Art {
    let (a, b) = (330.0, 670.0);
    let cross = |lo: f32, hi: f32, e0: f32, e1: f32| {
        Outline::polygon(&[
            pt(lo, e0),
            pt(hi, e0),
            pt(hi, lo),
            pt(e1, lo),
            pt(e1, hi),
            pt(hi, hi),
            pt(hi, e1),
            pt(lo, e1),
            pt(lo, hi),
            pt(e0, hi),
            pt(e0, lo),
            pt(lo, lo),
        ])
    };
    let mut o = cross(a, b, 0.0, 1000.0);
    if ways.len() >= 4 {
        return art(o);
    }
    o.cut(&cross(a + 70.0, b - 70.0, 70.0, 930.0));
    let (size, gap) = (240.0, 40.0);
    let h = size * 0.72;
    let reach = gap + h;
    for &way in ways {
        o.add(match way {
            Way::Up => Outline::polygon(&[pt(a, b), pt(b, b), pt(b, 1000.0), pt(a, 1000.0)]),
            Way::Down => Outline::polygon(&[pt(a, 0.0), pt(b, 0.0), pt(b, a), pt(a, a)]),
            Way::Left => Outline::polygon(&[pt(0.0, a), pt(a, a), pt(a, b), pt(0.0, b)]),
            Way::Right => Outline::polygon(&[pt(b, a), pt(1000.0, a), pt(1000.0, b), pt(b, b)]),
        });
        o.add(match way {
            Way::Up => arrow(way, MID, 1000.0 + gap + h, size),
            Way::Down => arrow(way, MID, -gap - h, size),
            Way::Left => arrow(way, -gap - h, MID, size),
            Way::Right => arrow(way, 1000.0 + gap + h, MID, size),
        });
    }
    let b = o.ink_bounds().unwrap_or(crate::outline::Bounds {
        x0: 0.0,
        y0: 0.0,
        x1: H,
        y1: H,
    });
    let (sx, sy) = (H / b.width().max(H), H / b.height().max(H));
    let _ = reach;
    art(o.map(|p| pt((p.x - b.x0) * sx, (p.y - b.y0) * sy)))
}

/// What a key shows: its name, or a symbol for the keys whose names are long words.
#[derive(Clone, Copy)]
enum Face {
    Text(&'static str),
    Arrow(Way),
    Shift,
    Enter,
    Backspace,
    Tab,
    Space,
}

/// A key's face and, for a key that is on both sides of the keyboard, its side ("L" or "R").
fn key_face(usage: u16) -> Option<(Face, Option<&'static str>)> {
    const LETTERS: [&str; 26] = [
        "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M", "N", "O", "P", "Q", "R",
        "S", "T", "U", "V", "W", "X", "Y", "Z",
    ];
    const DIGITS: [&str; 10] = ["1", "2", "3", "4", "5", "6", "7", "8", "9", "0"];
    const F: [&str; 12] = [
        "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12",
    ];
    let t = |s| (Face::Text(s), None);
    Some(match usage {
        4..=29 => t(LETTERS[usize::from(usage - 4)]),
        30..=39 => t(DIGITS[usize::from(usage - 30)]),
        40 => (Face::Enter, None),
        41 => t("Esc"),
        42 => (Face::Backspace, None),
        43 => (Face::Tab, None),
        44 => (Face::Space, None),
        45 => t("-"),
        46 => t("="),
        47 => t("["),
        48 => t("]"),
        49 => t("\\"),
        51 => t(";"),
        52 => t("'"),
        53 => t("`"),
        54 => t(","),
        55 => t("."),
        56 => t("/"),
        58..=69 => t(F[usize::from(usage - 58)]),
        79 => (Face::Arrow(Way::Right), None),
        80 => (Face::Arrow(Way::Left), None),
        81 => (Face::Arrow(Way::Down), None),
        82 => (Face::Arrow(Way::Up), None),
        224 => (Face::Text("Ctrl"), Some("L")),
        228 => (Face::Text("Ctrl"), Some("R")),
        225 => (Face::Shift, Some("L")),
        229 => (Face::Shift, Some("R")),
        226 => (Face::Text("Alt"), Some("L")),
        230 => (Face::Text("Alt"), Some("R")),
        227 => (Face::Text("Meta"), Some("L")),
        231 => (Face::Text("Meta"), Some("R")),
        _ => return None,
    })
}

/// The keys relift draws a keycap for: every usage the runtime names.
pub fn keys() -> Vec<u16> {
    (0..=255u16).filter(|&u| key_face(u).is_some()).collect()
}

/// A key's face as a shape `size` high centred on (cx, cy), no wider than `most`.
fn face_shape(
    letters: &FontOutlines,
    face: Face,
    cx: f32,
    cy: f32,
    size: f32,
    most: f32,
) -> Option<Outline> {
    let symbol = !matches!(face, Face::Text(_) | Face::Arrow(_));
    let s = size / 1000.0 * if symbol { 1.35 } else { 1.0 };
    let at = |x: f32, y: f32| pt(cx + (x - MID) * s, cy + (y - MID) * s);
    let poly = |p: &[(f32, f32)]| {
        let o = Outline::polygon(&p.iter().map(|&(x, y)| at(x, y)).collect::<Vec<_>>());
        if o.contours.iter().map(|c| c.signed_area()).sum::<f32>() < 0.0 {
            o.reversed()
        } else {
            o
        }
    };
    Some(match face {
        Face::Text(t) => {
            let cap = if t.chars().count() == 1 {
                size
            } else {
                size * 0.8
            };
            label(letters, t, cap, most, cx, cy)?
        }
        Face::Arrow(w) => {
            let a = size * 1.1;
            match w {
                Way::Up => arrow(w, cx, cy + a * 0.36, a),
                Way::Down => arrow(w, cx, cy - a * 0.36, a),
                Way::Left => arrow(w, cx - a * 0.36, cy, a),
                Way::Right => arrow(w, cx + a * 0.36, cy, a),
            }
        }
        Face::Shift => {
            let mut o = poly(&[
                (MID, 1000.0),
                (1000.0, 520.0),
                (740.0, 520.0),
                (740.0, 0.0),
                (260.0, 0.0),
                (260.0, 520.0),
                (0.0, 520.0),
            ]);
            o.cut(&poly(&[
                (MID, 830.0),
                (780.0, 590.0),
                (650.0, 590.0),
                (650.0, 90.0),
                (350.0, 90.0),
                (350.0, 590.0),
                (220.0, 590.0),
            ]));
            o
        }
        Face::Enter => poly(&[
            (1000.0, 1000.0),
            (1000.0, 380.0),
            (420.0, 380.0),
            (420.0, 620.0),
            (0.0, 260.0),
            (420.0, -100.0),
            (420.0, 140.0),
            (760.0, 140.0),
            (760.0, 1000.0),
        ]),
        Face::Backspace => {
            let mut o = poly(&[
                (0.0, MID),
                (300.0, 900.0),
                (1000.0, 900.0),
                (1000.0, 100.0),
                (300.0, 100.0),
            ]);
            let bar = poly(&[
                (560.0, 455.0),
                (860.0, 455.0),
                (860.0, 545.0),
                (560.0, 545.0),
            ]);
            o.cut(&bar.rotated(45.0, at(710.0, MID).x, at(710.0, MID).y));
            o.cut(&bar.rotated(-45.0, at(710.0, MID).x, at(710.0, MID).y));
            o
        }
        Face::Tab => {
            let mut o = poly(&[
                (860.0, MID),
                (460.0, 900.0),
                (460.0, 620.0),
                (0.0, 620.0),
                (0.0, 380.0),
                (460.0, 380.0),
                (460.0, 100.0),
            ]);
            o.add(poly(&[
                (900.0, 100.0),
                (1000.0, 100.0),
                (1000.0, 900.0),
                (900.0, 900.0),
            ]));
            o
        }
        Face::Space => poly(&[
            (0.0, 700.0),
            (0.0, 250.0),
            (1000.0, 250.0),
            (1000.0, 700.0),
            (880.0, 700.0),
            (880.0, 370.0),
            (120.0, 370.0),
            (120.0, 700.0),
        ]),
    })
}

/// A keycap 1000 high: the key filled, each `(usage, way)` key's face cut out of it where its way puts it (up on
/// top; left, down and right below; one key alone in the middle), each with a small arrow at the edge it moves
/// toward. A key on both sides of the keyboard shows its side letter large on that side of the cap, its name or
/// symbol on the other. Keys that move one way or
/// one axis sit side by side or one over the other, so the cap stays about as wide as high.
fn keycap(letters: &FontOutlines, keys: &[(u16, Option<Way>)]) -> Option<Art> {
    let faces: Vec<(Face, Option<&str>, Option<Way>)> = keys
        .iter()
        .map(|&(k, w)| key_face(k).map(|(f, side)| (f, side, w)))
        .collect::<Option<_>>()?;
    let ways: Vec<Way> = faces.iter().filter_map(|f| f.2).collect();
    let vertical = ways.iter().any(|w| matches!(w, Way::Up | Way::Down));
    let horizontal = ways.iter().any(|w| matches!(w, Way::Left | Way::Right));
    let w = if horizontal && !vertical && faces.len() > 1 {
        1250.0
    } else {
        1000.0
    };
    let mut o = Outline::rounded_rect(0.0, 0.0, w, H, 170.0);
    let small = ways.len() > 1 || faces.len() > 1;
    let arrow_size = 170.0;
    let place = |way: Option<Way>| -> (f32, f32) {
        match (way, vertical && horizontal) {
            (Some(Way::Up), true) => (w / 2.0, 690.0),
            (Some(Way::Left), true) => (w * 0.24, 330.0),
            (Some(Way::Down), true) => (w / 2.0, 330.0),
            (Some(Way::Right), true) => (w * 0.76, 330.0),
            (Some(Way::Up), false) => (w / 2.0, if faces.len() > 1 { 690.0 } else { 440.0 }),
            (Some(Way::Down), false) => (w / 2.0, if faces.len() > 1 { 310.0 } else { 560.0 }),
            (Some(Way::Left), false) => (if faces.len() > 1 { w * 0.3 } else { w * 0.58 }, MID),
            (Some(Way::Right), false) => (if faces.len() > 1 { w * 0.7 } else { w * 0.42 }, MID),
            (None, _) => (w / 2.0, MID),
        }
    };
    let size = if vertical && horizontal {
        250.0
    } else if small {
        300.0
    } else if ways.is_empty() {
        460.0
    } else {
        380.0
    };
    for &(face, side, way) in &faces {
        let (cx, cy) = place(way);
        let most = if small { w * 0.36 } else { w - 220.0 };
        match side.filter(|_| !small) {
            Some(sd) => {
                let left = sd == "L";
                let (lx, fx) = if left {
                    (w * 0.27, w * 0.66)
                } else {
                    (w * 0.73, w * 0.34)
                };
                o.cut(&label(letters, sd, 420.0, w * 0.34, lx, cy)?);
                o.cut(&face_shape(letters, face, fx, cy, size * 0.8, w * 0.5)?);
            }
            None => {
                o.cut(&face_shape(letters, face, cx, cy, size, most)?);
            }
        }
    }

    let edge_ways: Vec<Way> = faces
        .iter()
        .filter(|f| !matches!(f.0, Face::Arrow(_)))
        .filter_map(|f| f.2)
        .collect();
    for &way in &edge_ways {
        let e = 60.0;
        o.cut(&match way {
            Way::Up => arrow(way, w / 2.0, H - e, arrow_size),
            Way::Down => arrow(way, w / 2.0, e, arrow_size),
            Way::Left => arrow(way, e, MID, arrow_size),
            Way::Right => arrow(way, w - e, MID, arrow_size),
        });
    }
    Some(art(o))
}

/// A mouse: the body's outline, a line between the buttons, and button `filled` (0 left, 1 right, 2 the wheel, 3 the
/// back and 4 the forward side button) filled in; an arrow beside it for each way it is moved (left and right at
/// its sides, up and down on its right).
fn mouse(filled: Option<u16>, ways: &[Way]) -> Art {
    let (x0, x1) = (0.0, 780.0);
    let mut o = Outline::rounded_rect4(x0, 0.0, x1, 1000.0, [330.0, 330.0, 370.0, 370.0]);
    let t = 60.0;
    o.cut(&Outline::rounded_rect4(
        x0 + t,
        t,
        x1 - t,
        1000.0 - t,
        [270.0, 270.0, 310.0, 310.0],
    ));
    let cx = (x0 + x1) / 2.0;
    o.add(Outline::rounded_rect(
        cx - 25.0,
        600.0,
        cx + 25.0,
        1000.0 - t,
        10.0,
    ));
    o.add(Outline::rounded_rect(x0 + t, 575.0, x1 - t, 625.0, 10.0));
    let side = |y: f32, full: bool| {
        let mut b = Outline::rounded_rect(x0 + t + 20.0, y, x0 + t + 110.0, y + 150.0, 30.0);
        if !full {
            b.cut(&Outline::rounded_rect(
                x0 + t + 45.0,
                y + 25.0,
                x0 + t + 85.0,
                y + 125.0,
                10.0,
            ));
        }
        b
    };
    match filled {
        Some(0) => {
            o.add(Outline::rounded_rect4(
                x0 + t,
                600.0,
                cx,
                1000.0 - t,
                [0.0, 0.0, 0.0, 240.0],
            ));
        }
        Some(1) => {
            o.add(Outline::rounded_rect4(
                cx,
                600.0,
                x1 - t,
                1000.0 - t,
                [0.0, 0.0, 240.0, 0.0],
            ));
        }
        Some(2) => {
            o.add(Outline::rounded_rect(
                cx - 55.0,
                690.0,
                cx + 55.0,
                880.0,
                55.0,
            ));
        }
        Some(m) => {
            let back = m == 3;
            o.add(side(200.0, back));
            o.add(side(380.0, !back));
            let y = if back { 275.0 } else { 455.0 };
            o.add(if back {
                arrow(Way::Left, x0 - 230.0, y, 220.0)
            } else {
                arrow(Way::Right, x0 - 40.0, y, 220.0)
            });
        }
        None => {}
    }
    let (a, h) = (200.0, 144.0);
    for &w in ways {
        o.add(match w {
            Way::Left => arrow(w, x0 - 30.0 - h, 380.0, a),
            Way::Right => arrow(w, x1 + 30.0 + h, 380.0, a),
            Way::Up => arrow(w, x1 + 30.0 + a / 2.0, 1000.0, a),
            Way::Down => arrow(w, x1 + 30.0 + a / 2.0, 0.0, a),
        });
    }
    art(o)
}

fn stick_way(axis: u16, half: i8) -> Vec<Way> {
    let x = axis.is_multiple_of(2);
    match (x, half) {
        (true, 1) => vec![Way::Right],
        (true, -1) => vec![Way::Left],
        (true, _) => vec![Way::Left, Way::Right],
        (false, 1) => vec![Way::Up],
        (false, -1) => vec![Way::Down],
        (false, _) => vec![Way::Up, Way::Down],
    }
}

fn pad_button(family: Family, letters: &FontOutlines, b: u16) -> Option<Art> {
    use Family::*;
    use button::*;
    let ps = matches!(family, PlayStation4 | PlayStation5);
    match b {
        SOUTH | EAST | WEST | NORTH => {
            let i = usize::from(b);
            match family {
                PlayStation4 | PlayStation5 => Some(ps_face([0, 1, 2, 3][i])),
                Switch => face_letter(letters, ["B", "A", "Y", "X"][i]),
                _ => face_letter(letters, ["A", "B", "X", "Y"][i]),
            }
        }
        LEFT_SHOULDER | RIGHT_SHOULDER => {
            let r = usize::from(b == RIGHT_SHOULDER);
            let names = match family {
                Xbox | Keyboard => ["LB", "RB"],
                Switch => ["L", "R"],
                _ => ["L1", "R1"],
            };
            bumper(letters, names[r])
        }
        LEFT_TRIGGER | RIGHT_TRIGGER => {
            let r = usize::from(b == RIGHT_TRIGGER);
            let names = match family {
                Xbox | Keyboard => ["LT", "RT"],
                Switch => ["ZL", "ZR"],
                _ => ["L2", "R2"],
            };
            trigger(letters, names[r])
        }
        LEFT_STICK | RIGHT_STICK => {
            let r = usize::from(b == RIGHT_STICK);
            let names = match family {
                Xbox | Keyboard => ["LS", "RS"],
                Switch => ["L", "R"],
                _ => ["L3", "R3"],
            };
            stick(letters, names[r], &[])
        }
        START => Some(match family {
            _ if ps => ps_small(0),
            Switch => plus_minus(true),
            _ => menu(),
        }),
        BACK => Some(match family {
            PlayStation4 => ps_small(1),
            PlayStation5 => ps_small(2),
            Switch => plus_minus(false),
            _ => view(),
        }),
        DPAD_UP => Some(dpad(&[Way::Up])),
        DPAD_DOWN => Some(dpad(&[Way::Down])),
        DPAD_LEFT => Some(dpad(&[Way::Left])),
        DPAD_RIGHT => Some(dpad(&[Way::Right])),
        GUIDE => guide(family, letters),
        MISC => Some(ps_small(3)),
        _ => None,
    }
}

/// The guide button of each family, drawn as plain shapes and letters (no maker's logo): Home a house on a disc,
/// Xbox an X in a ring on a disc, PlayStation PS on a disc, Steam an S in a ring on a disc.
fn guide(family: Family, letters: &FontOutlines) -> Option<Art> {
    let ringed = |text: &str| -> Option<Art> {
        let mut o = Outline::circle(MID, MID, 480.0);
        cut_ring(
            &mut o,
            Outline::circle(MID, MID, 400.0),
            Outline::circle(MID, MID, 340.0),
        );
        o.cut(&label(letters, text, 380.0, 460.0, MID, MID)?);
        Some(art(o))
    };
    match family {
        Family::Switch => {
            let mut o = Outline::circle(MID, MID, 480.0);
            o.cut(&Outline::polygon(&[
                pt(250.0, 500.0),
                pt(MID, 750.0),
                pt(750.0, 500.0),
                pt(665.0, 500.0),
                pt(665.0, 250.0),
                pt(560.0, 250.0),
                pt(560.0, 410.0),
                pt(440.0, 410.0),
                pt(440.0, 250.0),
                pt(335.0, 250.0),
                pt(335.0, 500.0),
            ]));
            Some(art(o))
        }
        Family::PlayStation4 | Family::PlayStation5 => {
            let l = label(letters, "PS", 360.0, 620.0, MID, MID)?;
            Some(art(disc_with(Some(l), 480.0)))
        }
        Family::Steam => ringed("S"),
        Family::Xbox | Family::Keyboard => ringed("X"),
    }
}

/// Plus and Minus on a disc.
fn plus_minus(plus: bool) -> Art {
    let mut o = Outline::circle(MID, MID, 480.0);
    let (t, l) = (55.0, 250.0);
    if plus {
        o.cut(&Outline::polygon(&[
            pt(MID - t, MID - l),
            pt(MID + t, MID - l),
            pt(MID + t, MID - t),
            pt(MID + l, MID - t),
            pt(MID + l, MID + t),
            pt(MID + t, MID + t),
            pt(MID + t, MID + l),
            pt(MID - t, MID + l),
            pt(MID - t, MID + t),
            pt(MID - l, MID + t),
            pt(MID - l, MID - t),
            pt(MID - t, MID - t),
        ]));
    } else {
        o.cut(&Outline::rounded_rect(
            MID - l,
            MID - t,
            MID + l,
            MID + t,
            20.0,
        ));
    }
    art(o)
}

/// The drawing for a prompt of `family` showing `inputs`: Kenney's glyph (crate::kenney) where Kenney has one, else
/// relift's own drawing below (the guide buttons, whose Kenney glyphs are the makers' logos, and the Switch family); each with the way the control it stands for moves (for a
/// stick or keys that move something; None for a button). One input draws that input; several draw them together
/// (the keys that move, on one keycap; a stick's ways as arrows round it; the d-pad's arms; mouse motion as a
/// mouse). None when relift has no drawing for it, or `letters` lacks a letter it needs: the game's own glyph stays.
pub fn draw(
    family: Family,
    inputs: &[(Input, Option<Way>)],
    letters: &FontOutlines,
) -> Option<Art> {
    if inputs.is_empty() {
        return None;
    }
    if let Some(o) = crate::kenney::draw(family, inputs) {
        return Some(Art {
            tall: crate::kenney::tall(family, inputs),
            ..art(o)
        });
    }
    let mut ways: Vec<Way> = Vec::new();
    let push = |x: Way, ways: &mut Vec<Way>| {
        if !ways.contains(&x) {
            ways.push(x);
        }
    };
    if inputs.iter().any(|(i, _)| matches!(i, Input::Look(_))) {
        for &(i, w) in inputs {
            let these = match (i, w) {
                (_, Some(w)) => vec![w],
                (Input::Look(0), None) => vec![Way::Left, Way::Right],
                (Input::Look(_), None) => vec![Way::Up, Way::Down],
                _ => Vec::new(),
            };
            for x in these {
                push(x, &mut ways);
            }
        }
        return Some(mouse(None, &ways));
    }
    if inputs.iter().all(|(i, _)| matches!(i, Input::Key(_))) {
        let keys: Vec<(u16, Option<Way>)> = inputs
            .iter()
            .filter_map(|&(i, w)| match i {
                Input::Key(k) => Some((k, w)),
                _ => None,
            })
            .collect();
        let mut seen: Vec<(u16, Option<Way>)> = Vec::new();
        for k in keys {
            if !seen.iter().any(|s| s.0 == k.0) {
                seen.push(k);
            }
        }
        if seen.len() > 1 && seen.iter().any(|k| k.1.is_none()) {
            seen.truncate(1);
        }
        return keycap(letters, &seen);
    }
    if let [(i, way)] = inputs {
        return match *i {
            Input::Button(b) if family.is_pad() => pad_button(family, letters, b),
            Input::Button(b) => pad_button(Family::Xbox, letters, b),
            Input::Axis(a, h) => {
                let ways = way.map_or_else(|| stick_way(a, h), |w| vec![w]);
                stick(letters, stick_name(family, a), &ways)
            }
            Input::Mouse(m) => Some(mouse(Some(m), way.as_slice())),
            _ => None,
        };
    }
    let axes: Vec<(u16, i8, Option<Way>)> = inputs
        .iter()
        .filter_map(|&(i, w)| match i {
            Input::Axis(a, h) => Some((a, h, w)),
            _ => None,
        })
        .collect();
    if axes.len() == inputs.len() && axes.iter().all(|a| a.0 / 2 == axes[0].0 / 2) {
        for (a, h, w) in axes.iter().copied() {
            for x in w.map_or_else(|| stick_way(a, h), |w| vec![w]) {
                push(x, &mut ways);
            }
        }
        return stick(letters, stick_name(family, axes[0].0), &ways);
    }
    let dpad_way = |b: u16| match b {
        button::DPAD_UP => Some(Way::Up),
        button::DPAD_DOWN => Some(Way::Down),
        button::DPAD_LEFT => Some(Way::Left),
        button::DPAD_RIGHT => Some(Way::Right),
        _ => None,
    };
    let dways: Option<Vec<Way>> = inputs
        .iter()
        .map(|(i, _)| match i {
            Input::Button(b) => dpad_way(*b),
            _ => None,
        })
        .collect();
    if let Some(d) = dways {
        for x in d {
            push(x, &mut ways);
        }
        return Some(dpad(&ways));
    }
    let first = inputs[0];
    draw(family, &[first], letters)
}

fn stick_name(family: Family, axis: u16) -> &'static str {
    let r = axis >= 2;
    match family {
        Family::Xbox | Family::Keyboard => ["LS", "RS"][usize::from(r)],
        _ => ["L", "R"][usize::from(r)],
    }
}
