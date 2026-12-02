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
    }
}

fn bumper(letters: &FontOutlines, text: &str) -> Option<Art> {
    let w = 1400.0;
    let mut o = Outline::rounded_rect4(0.0, 200.0, w, 800.0, [110.0, 110.0, 300.0, 300.0]);
    o.cut(&label(letters, text, 380.0, w - 360.0, w / 2.0, 490.0)?);
    Some(Art {
        outline: o,
        width: w,
    })
}

fn trigger(letters: &FontOutlines, text: &str) -> Option<Art> {
    let w = 1100.0;
    let mut o = Outline::rounded_rect4(0.0, 60.0, w, 940.0, [110.0, 110.0, 520.0, 520.0]);
    o.cut(&label(letters, text, 380.0, w - 300.0, w / 2.0, 430.0)?);
    Some(Art {
        outline: o,
        width: w,
    })
}

fn bars(o: &mut Outline, cx: f32, cy: f32, w: f32) {
    for i in -1..=1 {
        let y = cy + i as f32 * 120.0;
        o.cut(&Outline::rounded_rect(
            cx - w / 2.0,
            y - 32.0,
            cx + w / 2.0,
            y + 32.0,
            32.0,
        ));
    }
}

/// Xbox and Steam Menu: three bars on a disc.
fn menu() -> Art {
    let mut o = Outline::circle(MID, MID, 480.0);
    bars(&mut o, MID, MID, 420.0);
    Art {
        outline: o,
        width: H,
    }
}

/// Xbox and Steam View: two squares, the front one whole, the back one where the front does not cover it.
fn view() -> Art {
    let mut o = Outline::circle(MID, MID, 480.0);
    let back = [
        pt(300.0, 400.0),
        pt(400.0, 400.0),
        pt(400.0, 460.0),
        pt(360.0, 460.0),
        pt(360.0, 640.0),
        pt(540.0, 640.0),
        pt(540.0, 600.0),
        pt(600.0, 600.0),
        pt(600.0, 700.0),
        pt(300.0, 700.0),
    ];
    o.cut(&Outline::polygon(&back));
    cut_ring(
        &mut o,
        Outline::rounded_rect(400.0, 300.0, 700.0, 600.0, 30.0),
        Outline::rounded_rect(460.0, 360.0, 640.0, 540.0, 10.0),
    );
    Art {
        outline: o,
        width: H,
    }
}

fn pill(w: f32) -> Outline {
    Outline::rounded_rect(0.0, 220.0, w, 780.0, 280.0)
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

/// PlayStation Options (three bars), Share (an up arrow), PS5 Create (three rays) and a capture button (a ring) on
/// a pill.
fn ps_pill(kind: u8) -> Art {
    let w = 1300.0;
    let mut o = pill(w);
    match kind {
        0 => bars(&mut o, w / 2.0, MID, 380.0),
        1 => {
            o.cut(&Outline::polygon(&[
                pt(w / 2.0 - 40.0, 300.0),
                pt(w / 2.0 + 40.0, 300.0),
                pt(w / 2.0 + 40.0, 560.0),
                pt(w / 2.0 + 120.0, 560.0),
                pt(w / 2.0, 700.0),
                pt(w / 2.0 - 120.0, 560.0),
                pt(w / 2.0 - 40.0, 560.0),
            ]));
        }
        3 => cut_ring(
            &mut o,
            Outline::circle(w / 2.0, MID, 150.0),
            Outline::circle(w / 2.0, MID, 90.0),
        ),
        _ => {
            for deg in [-35.0f32, 0.0, 35.0] {
                let ray = Outline::rounded_rect(w / 2.0 - 34.0, 470.0, w / 2.0 + 34.0, 700.0, 34.0);
                o.cut(&ray.rotated(deg, w / 2.0, 330.0));
            }
        }
    }
    Art {
        outline: o,
        width: w,
    }
}

/// The drawing scaled to 1000 high from y 0 and moved to start at x 0, its width as wide as that makes it.
fn normalized(o: Outline) -> Art {
    let Some(b) = o.bounds() else {
        return Art {
            outline: o,
            width: H,
        };
    };
    let s = H / b.height();
    Art {
        outline: o.map(|p| pt((p.x - b.x0) * s, (p.y - b.y0) * s)),
        width: b.width() * s,
    }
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
/// down onto the cap. Pushed: an arrow outside it for each way.
fn stick(letters: &FontOutlines, text: &str, ways: &[Way]) -> Option<Art> {
    let (cx, cy, r) = (MID, 560.0, 260.0);
    let (by, bry) = (300.0, 125.0);
    let mut o = crescent(MID, by, 340.0, bry, cx, cy, r + 45.0);
    o.add(Outline::circle(cx, cy, r));
    o.cut(&label(letters, text, 230.0, 380.0, cx, cy)?);
    let a = 200.0;
    let h = a * 0.72;
    let gap = 35.0;
    if ways.is_empty() {
        o.add(arrow(Way::Down, cx, cy + r + gap, a));
    }
    for &w in ways {
        o.add(match w {
            Way::Up => arrow(w, cx, cy + r + gap + h, a),
            Way::Down => arrow(w, cx, by - bry - gap - h, a),
            Way::Left => arrow(w, cx - 340.0 - gap - h, by, a),
            Way::Right => arrow(w, cx + 340.0 + gap + h, by, a),
        });
    }
    let body = by - bry;
    let top = cy + r;
    Some(framed(o, body, top))
}

/// The drawing scaled so y0..y1 of it spans the 1000-unit height (what sticks out above or below, an arrow, goes
/// past the box as a glyph's accents do) and moved to start at x 0.
fn framed(o: Outline, y0: f32, y1: f32) -> Art {
    let Some(b) = o.bounds() else {
        return Art {
            outline: o,
            width: H,
        };
    };
    let s = H / (y1 - y0);
    Art {
        outline: o.map(|p| pt((p.x - b.x0) * s, (p.y - y0) * s)),
        width: b.width() * s,
    }
}

/// The d-pad: a cross outline with the arm of `way` filled and an arrow beyond it pointing that way, so the
/// direction reads at text size; every arm filled for None.
fn dpad(way: Option<Way>) -> Art {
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
    let Some(way) = way else {
        return Art {
            outline: o,
            width: H,
        };
    };
    o.cut(&cross(a + 60.0, b - 60.0, 60.0, 940.0));
    o.add(match way {
        Way::Up => Outline::polygon(&[pt(a, b), pt(b, b), pt(b, 1000.0), pt(a, 1000.0)]),
        Way::Down => Outline::polygon(&[pt(a, 0.0), pt(b, 0.0), pt(b, a), pt(a, a)]),
        Way::Left => Outline::polygon(&[pt(0.0, a), pt(a, a), pt(a, b), pt(0.0, b)]),
        Way::Right => Outline::polygon(&[pt(b, a), pt(1000.0, a), pt(1000.0, b), pt(b, b)]),
    });
    let (size, gap) = (300.0, 50.0);
    let h = size * 0.72;
    o.add(match way {
        Way::Up => arrow(way, MID, 1000.0 + gap + h, size),
        Way::Down => arrow(way, MID, -gap - h, size),
        Way::Left => arrow(way, -gap - h, MID, size),
        Way::Right => arrow(way, 1000.0 + gap + h, MID, size),
    });
    framed(o, 0.0, 1000.0)
}

/// The text on a key, by its USB HID usage; arrows are drawn, not written.
fn key_text(usage: u16) -> Option<&'static str> {
    const LETTERS: [&str; 26] = [
        "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M", "N", "O", "P", "Q", "R",
        "S", "T", "U", "V", "W", "X", "Y", "Z",
    ];
    const DIGITS: [&str; 10] = ["1", "2", "3", "4", "5", "6", "7", "8", "9", "0"];
    const F: [&str; 12] = [
        "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12",
    ];
    Some(match usage {
        4..=29 => LETTERS[usize::from(usage - 4)],
        30..=39 => DIGITS[usize::from(usage - 30)],
        40 => "Enter",
        41 => "Esc",
        42 => "Back",
        43 => "Tab",
        44 => "Space",
        45 => "-",
        46 => "=",
        47 => "[",
        48 => "]",
        49 => "\\",
        51 => ";",
        52 => "'",
        53 => "`",
        54 => ",",
        55 => ".",
        56 => "/",
        58..=69 => F[usize::from(usage - 58)],
        224 => "LCtrl",
        228 => "RCtrl",
        225 => "LShift",
        229 => "RShift",
        226 => "LAlt",
        230 => "RAlt",
        227 => "LMeta",
        231 => "RMeta",
        _ => return None,
    })
}

/// The arrow keys' ways.
fn key_way(usage: u16) -> Option<Way> {
    match usage {
        79 => Some(Way::Right),
        80 => Some(Way::Left),
        81 => Some(Way::Down),
        82 => Some(Way::Up),
        _ => None,
    }
}

/// The keys relift draws a keycap for: every usage the runtime names.
pub fn keys() -> Vec<u16> {
    (0..=255u16)
        .filter(|&u| key_text(u).is_some() || key_way(u).is_some())
        .collect()
}

/// A keycap at (x, y0), `h` high: a filled key with its label or arrow cut out. Returns the outline and the width.
fn keycap(letters: &FontOutlines, usage: u16, x: f32, y0: f32, h: f32) -> Option<(Outline, f32)> {
    let s = h / 880.0;
    if let Some(way) = key_way(usage) {
        let w = 880.0 * s;
        let mut o = Outline::rounded_rect(x, y0, x + w, y0 + h, 150.0 * s);
        let (cx, cy) = (x + w / 2.0, y0 + h / 2.0);
        let off = 150.0 * s;
        let tip = match way {
            Way::Up => pt(cx, cy + off * 1.4),
            Way::Down => pt(cx, cy - off * 1.4),
            Way::Left => pt(cx - off * 1.4, cy),
            Way::Right => pt(cx + off * 1.4, cy),
        };
        o.cut(&arrow(way, tip.x, tip.y, 420.0 * s));
        return Some((o, w));
    }
    let text = key_text(usage)?;
    let cap = if text.chars().count() == 1 {
        440.0
    } else {
        340.0
    } * s;
    let probe = label(letters, text, cap, f32::MAX, 0.0, 0.0)?.bounds()?;
    let w = (probe.width() + 300.0 * s).max(880.0 * s);
    let mut o = Outline::rounded_rect(x, y0, x + w, y0 + h, 150.0 * s);
    o.cut(&label(
        letters,
        text,
        cap,
        w - 200.0 * s,
        x + w / 2.0,
        y0 + h / 2.0,
    )?);
    Some((o, w))
}

/// A mouse: the body's outline, a line between the buttons, and button `filled` (0 left, 1 right, 2 the wheel, 3 the
/// back and 4 the forward side button) filled in; an arrow outside it for each way it is moved.
fn mouse(filled: Option<u16>, ways: &[Way]) -> Art {
    let (x0, x1) = (0.0, 620.0);
    let mut o = Outline::rounded_rect4(x0, 0.0, x1, 1000.0, [280.0, 280.0, 300.0, 300.0]);
    let t = 60.0;
    o.cut(&Outline::rounded_rect4(
        x0 + t,
        t,
        x1 - t,
        1000.0 - t,
        [220.0, 220.0, 240.0, 240.0],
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
        let mut b = Outline::rounded_rect(x0 - 110.0, y, x0 - 25.0, y + 150.0, 30.0);
        if !full {
            b.cut(&Outline::rounded_rect(
                x0 - 85.0,
                y + 25.0,
                x0 - 50.0,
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
            o.add(side(300.0, m == 3));
            o.add(side(480.0, m == 4));
        }
        None => {}
    }
    let (a, h) = (200.0, 144.0);
    for &w in ways {
        o.add(match w {
            Way::Left => arrow(w, x0 - 50.0 - h, MID, a),
            Way::Right => arrow(w, x1 + 50.0 + h, MID, a),
            Way::Up => arrow(w, cx, 1000.0 + 50.0 + h, a),
            Way::Down => arrow(w, cx, -50.0 - h, a),
        });
    }
    normalized(o)
}

/// Keys laid out as on a keyboard by the way each moves (up on top; left, down and right below; a pair that moves
/// one axis side by side), each with an arrow outside it for its way (an arrow key is its own), so keys that move
/// something read as one control and not as a sequence.
fn key_cluster(letters: &FontOutlines, keys: &[(u16, Option<Way>)]) -> Option<Art> {
    let h = if keys.len() == 1 { 880.0 } else { 470.0 };
    let pitch = h + 30.0;
    let slot = |w: Option<Way>| match w {
        Some(Way::Up) => (1.0, 1.0),
        Some(Way::Left) => (0.0, 0.0),
        Some(Way::Down) => (1.0, 0.0),
        Some(Way::Right) => (2.0, 0.0),
        None => (1.0, 0.0),
    };
    let ways: Vec<Way> = keys.iter().filter_map(|k| k.1).collect();
    let vertical = ways.iter().any(|w| matches!(w, Way::Up | Way::Down));
    let horizontal = ways.iter().any(|w| matches!(w, Way::Left | Way::Right));
    let row_keys = !(vertical && horizontal) || keys.iter().any(|(_, w)| w.is_none());
    let column = row_keys && vertical && !horizontal;
    let mut o = Outline::new();
    let mut at = 0.0f32;
    let (a, ah) = (h * 0.5, h * 0.5 * 0.72);
    for (i, &(k, way)) in keys.iter().enumerate() {
        let (x, y) = if column {
            let up = way == Some(Way::Up);
            (0.0, if up { pitch } else { 0.0 })
        } else if row_keys {
            (at + if i > 0 { 30.0 } else { 0.0 }, 0.0)
        } else {
            let (c, r) = slot(way);
            (c * pitch, r * pitch)
        };
        let (cap, w) = keycap(letters, k, x, y, h)?;
        at = x + w;
        o.add(cap);
        let (cx, cy) = (x + w / 2.0, y + h / 2.0);
        if let Some(way) = way.filter(|_| key_way(k).is_none()) {
            o.add(match way {
                Way::Up => arrow(way, cx, y + h + 25.0 + ah, a),
                Way::Down => arrow(way, cx, y - 25.0 - ah, a),
                Way::Left => arrow(way, x - 25.0 - ah, cy, a),
                Way::Right => arrow(way, x + w + 25.0 + ah, cy, a),
            });
        }
    }
    Some(normalized(o))
}

fn stick_way(axis: u16, half: i8) -> Vec<Way> {
    let x = axis % 2 == 0;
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
            _ if ps => ps_pill(0),
            Switch => plus_minus(true),
            _ => menu(),
        }),
        BACK => Some(match family {
            PlayStation4 => ps_pill(1),
            PlayStation5 => ps_pill(2),
            Switch => plus_minus(false),
            _ => view(),
        }),
        DPAD_UP => Some(dpad(Some(Way::Up))),
        DPAD_DOWN => Some(dpad(Some(Way::Down))),
        DPAD_LEFT => Some(dpad(Some(Way::Left))),
        DPAD_RIGHT => Some(dpad(Some(Way::Right))),
        GUIDE => {
            let mut o = Outline::circle(MID, MID, 480.0);
            cut_ring(
                &mut o,
                Outline::circle(MID, MID, 300.0),
                Outline::circle(MID, MID, 220.0),
            );
            Some(Art {
                outline: o,
                width: H,
            })
        }
        MISC => Some(ps_pill(3)),
        _ => None,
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
    Art {
        outline: o,
        width: H,
    }
}

/// The drawing for a prompt of `family` showing `inputs`, each with the way the control it stands for moves (for a
/// stick or keys that move something; None for a button). One input draws that input; several draw them together
/// (the keys that move, as on a keyboard; a stick's ways as arrows round it; mouse motion as a mouse). None when
/// relift has no drawing for it, or `letters` lacks a letter it needs: the game's own glyph stays.
pub fn draw(
    family: Family,
    inputs: &[(Input, Option<Way>)],
    letters: &FontOutlines,
) -> Option<Art> {
    if inputs.is_empty() {
        return None;
    }
    if inputs.iter().any(|(i, _)| matches!(i, Input::Look(_))) {
        let mut ways = Vec::new();
        for &(i, w) in inputs {
            let these = match (i, w) {
                (_, Some(w)) => vec![w],
                (Input::Look(0), None) => vec![Way::Left, Way::Right],
                (Input::Look(_), None) => vec![Way::Up, Way::Down],
                _ => Vec::new(),
            };
            for x in these {
                if !ways.contains(&x) {
                    ways.push(x);
                }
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
        return key_cluster(letters, &keys);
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
        let mut ways: Vec<Way> = Vec::new();
        for (a, h, w) in axes.iter().copied() {
            for x in w.map_or_else(|| stick_way(a, h), |w| vec![w]) {
                if !ways.contains(&x) {
                    ways.push(x);
                }
            }
        }
        return stick(letters, stick_name(family, axes[0].0), &ways);
    }
    let dpad_buttons = [
        button::DPAD_UP,
        button::DPAD_DOWN,
        button::DPAD_LEFT,
        button::DPAD_RIGHT,
    ];
    if inputs
        .iter()
        .all(|(i, _)| matches!(i, Input::Button(b) if dpad_buttons.contains(b)))
    {
        return Some(dpad(None));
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
