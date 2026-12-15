//! Button icons drawn as a game draws its own key icons, for games that show buttons as textures rather than font
//! glyphs: round buttons a disc, shoulder buttons and triggers a tab, each with its label or symbol cut out. The
//! sizes come from the game's own icons ([`Style`], measured in their pixels), the letters from a font the project
//! names (normally the game's own) at the game's letter height and stroke weight, so another family's labels sit in
//! the game's art as its own do. Nothing here copies a console maker's art.
//!
//! Drawings are in the texture's pixels, y up, the icon centred in the texture.

use crate::art::{Family, Input, button};
use crate::font::FontOutlines;
use crate::outline::{Outline, Point, pt};

/// How labels look: the height of a capital, the width of its stems, and the widest a label may be (a wider one
/// shrinks whole).
#[derive(Clone, Copy, Debug, PartialEq, serde::Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Label {
    /// Capital height.
    pub cap: f32,
    /// Stem width.
    pub stem: f32,
    /// Widest label.
    pub most: f32,
}

/// How symbols look: their height (the game's plus sign) and stroke.
#[derive(Clone, Copy, Debug, PartialEq, serde::Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Symbol {
    /// Height and width of a symbol.
    pub span: f32,
    /// Stroke width.
    pub stroke: f32,
}

/// A shoulder button or trigger tab: its size and the radii of its top corners, the outer one (on the controller's
/// edge: left for a left button) and the inner one; the bottom corners are square.
#[derive(Clone, Copy, Debug, PartialEq, serde::Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Tab {
    /// Width.
    pub width: f32,
    /// Height.
    pub height: f32,
    /// Outer top corner radius.
    pub outer: f32,
    /// Inner top corner radius.
    pub inner: f32,
}

/// A game's key icon measurements, in its texture's pixels.
#[derive(Clone, Copy, Debug, PartialEq, serde::Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Style {
    /// Texture width.
    pub width: f32,
    /// Texture height.
    pub height: f32,
    /// Diameter of a round button.
    pub disc: f32,
    /// One-letter labels.
    pub letter: Label,
    /// Longer labels (on tabs).
    pub pair: Label,
    /// Symbols.
    pub symbol: Symbol,
    /// Shoulder buttons.
    pub bumper: Tab,
    /// Triggers.
    pub trigger: Tab,
}

fn kenney_fit(family: Family, input: Input, (w, h): (usize, usize)) -> Option<Outline> {
    let o = crate::kenney::draw(family, &[(input, None)])?;
    let b = o.ink_bounds()?;
    let side = w.min(h) as f32 - 2.0;
    let s = side / b.width().max(b.height());
    let (cx, cy) = ((b.x0 + b.x1) / 2.0, (b.y0 + b.y1) / 2.0);
    Some(o.map(|p| {
        pt(
            (p.x - cx) * s + w as f32 / 2.0,
            (p.y - cy) * s + h as f32 / 2.0,
        )
    }))
}

fn raster(o: &Outline, (w, h): (usize, usize), ink: bool) -> Vec<u8> {
    let body = o.coverage(w, h);
    if ink {
        return body.iter().flat_map(|&v| [v, v, v, 255]).collect();
    }
    let shape = o.silhouette().coverage(w, h);
    body.iter()
        .zip(&shape)
        .flat_map(|(&k, &a)| {
            let v = 255 - a.saturating_sub(k);
            [v, v, v, a]
        })
        .collect()
}

/// Render a button texture at the requested size. Single-channel textures take the ink;
/// two-channel ones take value and silhouette, keeping the transparent border white.
/// Keys and other inputs outside the measured set use the standard input artwork.
pub fn pixels(
    family: Family,
    input: Input,
    game: Option<(&FontOutlines, &Style)>,
    size: (usize, usize),
    ink: bool,
) -> Option<Vec<u8>> {
    let glyph = game
        .and_then(|(font, style)| draw(family, input, font, style))
        .or_else(|| kenney_fit(family, input, size))?;
    Some(raster(&glyph, size, ink))
}

fn cap_of(letters: &FontOutlines) -> Option<f32> {
    let b = letters.glyph_of(u32::from('H'))?.1.ink_bounds()?;
    Some(b.y1 - b.y0.max(0.0))
}

/// The width of a font's stems: its H's first stem a quarter of the way up.
pub fn stem_of(letters: &FontOutlines) -> Option<f32> {
    let h = &letters.glyph_of(u32::from('H'))?.1;
    let b = h.ink_bounds()?;
    let runs = h.runs_at(b.y0 + b.height() / 4.0);
    runs.first().map(|r| r.1 - r.0)
}

/// `text` from `letters` with its capitals `want.cap` high and its stems `want.stem` wide (scaled and then
/// emboldened), shrunk whole to `want.most` wide if wider, its ink centred across on `cx` and its capitals' box
/// centred on `cy`. None when a character is missing.
pub fn label(
    letters: &FontOutlines,
    text: &str,
    want: &Label,
    cx: f32,
    cy: f32,
) -> Option<Outline> {
    let mut out = Outline::new();
    let mut x = 0.0f32;
    for ch in text.chars() {
        let (_, o, adv) = letters.glyph_of(u32::from(ch))?;
        out.add(o.transformed(1.0, x, 0.0));
        x += adv;
    }
    let cap0 = cap_of(letters).unwrap_or(f32::from(letters.units_per_em) * 0.7);
    let (s, d) = match stem_of(letters) {
        Some(stem0) if cap0 > stem0 => {
            let s = (want.cap - want.stem) / (cap0 - stem0);
            (s, (want.stem - stem0 * s) / 2.0)
        }
        _ => (want.cap / cap0, 0.0),
    };
    let mut o = out.transformed(s, 0.0, 0.0).emboldened(d);
    let b = o.ink_bounds()?;
    let k = if b.width() > want.most {
        want.most / b.width()
    } else {
        1.0
    };
    o = o.transformed(k, 0.0, 0.0);
    let dx = cx - (b.x0 + b.x1) / 2.0 * k;
    let dy = cy - cap0 * s * k / 2.0;
    Some(o.transformed(1.0, dx, dy))
}

fn rect(x0: f32, y0: f32, x1: f32, y1: f32) -> Outline {
    Outline::polygon(&[pt(x0, y0), pt(x1, y0), pt(x1, y1), pt(x0, y1)])
}

fn ring(o: &mut Outline, outer: Outline, inner: Outline) {
    o.cut(&outer);
    o.add(inner);
}

fn regular(n: usize, cx: f32, cy: f32, r: f32, start: f32) -> Vec<Point> {
    (0..n)
        .map(|i| {
            let a = (start + 360.0 * i as f32 / n as f32).to_radians();
            pt(cx + r * a.cos(), cy + r * a.sin())
        })
        .collect()
}

/// The PlayStation face symbols cut out of `o`: 0 cross, 1 circle, 2 square, 3 triangle.
fn ps_face(o: &mut Outline, symbol: u8, sy: &Symbol, cx: f32, cy: f32) {
    let (span, t) = (sy.span, sy.stroke);
    match symbol {
        0 => {
            let (h, l) = (t / 2.0, span / std::f32::consts::SQRT_2 - t / 2.0);
            let plus = [
                pt(cx - h, cy - l),
                pt(cx + h, cy - l),
                pt(cx + h, cy - h),
                pt(cx + l, cy - h),
                pt(cx + l, cy + h),
                pt(cx + h, cy + h),
                pt(cx + h, cy + l),
                pt(cx - h, cy + l),
                pt(cx - h, cy + h),
                pt(cx - l, cy + h),
                pt(cx - l, cy - h),
                pt(cx - h, cy - h),
            ];
            o.cut(&Outline::polygon(&plus).rotated(45.0, cx, cy));
        }
        1 => ring(
            o,
            Outline::circle(cx, cy, span / 2.0),
            Outline::circle(cx, cy, span / 2.0 - t),
        ),
        2 => {
            let a = span * 0.45;
            ring(
                o,
                rect(cx - a, cy - a, cx + a, cy + a),
                rect(cx - a + t, cy - a + t, cx + a - t, cy + a - t),
            );
        }
        _ => {
            let r = span / 1.5;
            let y = cy - r / 4.0;
            ring(
                o,
                Outline::polygon(&regular(3, cx, y, r, 90.0)),
                Outline::polygon(&regular(3, cx, y, r - 2.0 * t, 90.0)),
            );
        }
    }
}

/// Three bars (Menu, Options).
fn bars(o: &mut Outline, sy: &Symbol, cx: f32, cy: f32) {
    let (w, t) = (sy.span * 0.9, sy.stroke * 0.7);
    let gap = (sy.span * 0.8 - t) / 2.0;
    for i in -1..=1 {
        let y = cy + i as f32 * gap;
        o.cut(&rect(cx - w / 2.0, y - t / 2.0, cx + w / 2.0, y + t / 2.0));
    }
}

/// View: two squares, the front one lower right and whole, the back one where the front does not cover it.
fn view(o: &mut Outline, sy: &Symbol, cx: f32, cy: f32) {
    let (t, a) = (sy.stroke * 0.7, sy.span * 0.62);
    let off = sy.span - a;
    let gap = t * 0.6;
    let (bx, by) = (cx - sy.span / 2.0, cy + sy.span / 2.0 - a);
    let (fx, fy) = (bx + off, by - off);
    for piece in [
        rect(bx, by, bx + t, by + a),
        rect(bx + t, by + a - t, bx + a, by + a),
        rect(bx + a - t, fy + a + gap, bx + a, by + a - t),
        rect(bx + t, by, fx - gap, by + t),
    ] {
        o.cut(&piece);
    }
    ring(
        o,
        rect(fx, fy, fx + a, fy + a),
        rect(fx + t, fy + t, fx + a - t, fy + a - t),
    );
}

/// PS4 Share: an arrow pointing up.
fn share(o: &mut Outline, sy: &Symbol, cx: f32, cy: f32) {
    let (h, w, t) = (sy.span, sy.span * 0.72, sy.stroke * 0.8);
    let (y0, y1) = (cy - h / 2.0, cy + h / 2.0);
    let neck = y1 - w * 0.55;
    o.cut(&Outline::polygon(&[
        pt(cx - t / 2.0, y0),
        pt(cx + t / 2.0, y0),
        pt(cx + t / 2.0, neck),
        pt(cx + w / 2.0, neck),
        pt(cx, y1),
        pt(cx - w / 2.0, neck),
        pt(cx - t / 2.0, neck),
    ]));
}

/// PS5 Create: three rays from below.
fn create(o: &mut Outline, sy: &Symbol, cx: f32, cy: f32) {
    let t = sy.stroke * 0.8;
    let (py, r0, r1) = (cy - sy.span / 2.0, sy.span * 0.4, sy.span);
    for deg in [-38.0f32, 0.0, 38.0] {
        let ray = Outline::rounded_rect(cx - t / 2.0, py + r0, cx + t / 2.0, py + r1, t / 2.0);
        o.cut(&ray.rotated(deg, cx, py));
    }
}

fn tab(t: &Tab, left: bool, cx: f32, cy: f32) -> Outline {
    let radii = if left {
        [0.0, 0.0, t.inner, t.outer]
    } else {
        [0.0, 0.0, t.outer, t.inner]
    };
    Outline::rounded_rect4(
        cx - t.width / 2.0,
        cy - t.height / 2.0,
        cx + t.width / 2.0,
        cy + t.height / 2.0,
        radii,
    )
}

/// The icon of `input` for `family`, in `style`: a face button a disc with its letter (or a PlayStation symbol), a
/// shoulder button or trigger a tab with its name, Start and Back a disc with the family's symbol. None for the Switch
/// family (the game's own icons are the Switch's), for inputs other than those buttons, and when `letters` lacks a
/// letter the label needs.
pub fn draw(
    family: Family,
    input: Input,
    letters: &FontOutlines,
    style: &Style,
) -> Option<Outline> {
    use Family::*;
    use button::*;
    let Input::Button(b) = input else {
        return None;
    };
    if matches!(family, Switch | Keyboard) {
        return None;
    }
    let ps = matches!(family, PlayStation4 | PlayStation5);
    let (cx, cy) = (style.width / 2.0, style.height / 2.0);
    let disc = || Outline::circle(cx, cy, style.disc / 2.0);
    match b {
        SOUTH | EAST | WEST | NORTH => {
            let i = usize::from(b);
            let mut o = disc();
            if ps {
                ps_face(&mut o, [0, 1, 2, 3][i], &style.symbol, cx, cy);
            } else {
                let l = ["A", "B", "X", "Y"][i];
                o.cut(&label(letters, l, &style.letter, cx, cy)?);
            }
            Some(o)
        }
        LEFT_SHOULDER | RIGHT_SHOULDER | LEFT_TRIGGER | RIGHT_TRIGGER => {
            let left = matches!(b, LEFT_SHOULDER | LEFT_TRIGGER);
            let bumper = matches!(b, LEFT_SHOULDER | RIGHT_SHOULDER);
            let name = match (family, bumper, left) {
                (Xbox, true, true) => "LB",
                (Xbox, true, false) => "RB",
                (Xbox, false, true) => "LT",
                (Xbox, false, false) => "RT",
                (_, true, true) => "L1",
                (_, true, false) => "R1",
                (_, false, true) => "L2",
                (_, false, false) => "R2",
            };
            let shape = if bumper {
                &style.bumper
            } else {
                &style.trigger
            };
            let mut o = tab(shape, left, cx, cy);
            o.cut(&label(letters, name, &style.pair, cx, cy)?);
            Some(o)
        }
        START => {
            let mut o = disc();
            bars(&mut o, &style.symbol, cx, cy);
            Some(o)
        }
        BACK => {
            let mut o = disc();
            match family {
                PlayStation4 => share(&mut o, &style.symbol, cx, cy),
                PlayStation5 => create(&mut o, &style.symbol, cx, cy),
                _ => view(&mut o, &style.symbol, cx, cy),
            }
            Some(o)
        }
        _ => None,
    }
}
