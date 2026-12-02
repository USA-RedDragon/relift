//! Making a game's button font: every family's drawings added to the game's
//! own font, and the overlay slots that point each button code at the
//! drawing of the input bound to it.

use std::collections::{BTreeMap, BTreeSet, HashMap};

use relift_input::{Bindings, Device, Half, HostInput, host_names};

use crate::art::{self, Family, Input, Way};
use crate::font::{self, Built, FontOutlines, NewGlyph};
use crate::outline::Bounds;
use crate::overlay::{Run, Slot, Variant};
use crate::table::SlotControl;

/// The families relift draws; the Switch family keeps a Switch game's own glyphs and is drawn only when asked.
pub const DRAWN: [Family; 5] = [
    Family::Keyboard,
    Family::Xbox,
    Family::PlayStation4,
    Family::PlayStation5,
    Family::Steam,
];

/// How much wider than the game's glyph a drawing may be.
const WIDE: f32 = 1.6;
/// Codes whose first control is of one group (`lstick`, `lstick_x`, `lstick_y`; every `dpad_*`) are drawn at the
/// size of the largest of the group's game glyphs, so a stick's press and its ways read as one set.
///
/// The step game glyphs' boxes are rounded to, in font units per em of 1000, so codes of about the same size share
/// one drawing per input.
const QUANTUM: f32 = 150.0;

fn input_of(h: &HostInput) -> Option<Input> {
    let n = host_names()
        .iter()
        .find(|n| n.device == h.device && n.name == h.name)?;
    let half = match h.half {
        Half::Full => 0,
        Half::Positive => 1,
        Half::Negative => -1,
    };
    let v = u16::try_from(n.value).ok()?;
    Some(match h.device {
        Device::Gamepad if n.axis => Input::Axis(v, half),
        Device::Gamepad => Input::Button(v),
        Device::Key => Input::Key(v),
        Device::Mouse if h.name.starts_with("look_") => Input::Look(v),
        Device::Mouse => Input::Mouse(v),
        Device::Touch => return None,
    })
}

/// The input to show for a control bound to `list`, as the runtime picks it (`rl_ports_prompt_half`): on a gamepad
/// its first gamepad binding, on the keyboard its first key, else its first mouse input; a half of an axis control
/// takes the first binding of that half when it has one.
pub fn prompt_of(list: &[HostInput], keyboard: bool, half: i8) -> Option<Input> {
    let want = match half {
        1 => Some(Half::Positive),
        -1 => Some(Half::Negative),
        _ => None,
    };
    let pick = |pred: &dyn Fn(&HostInput) -> bool| {
        list.iter()
            .filter(|h| pred(h))
            .find(|h| want.is_none_or(|w| h.half == w))
            .or_else(|| list.iter().find(|h| pred(h)))
            .and_then(input_of)
    };
    if keyboard {
        pick(&|h| h.device == Device::Key).or_else(|| pick(&|h| h.device == Device::Mouse))
    } else {
        pick(&|h| h.device == Device::Gamepad && h.pad.is_none())
    }
}

/// Every single input a family's prompt can show for one control: on a pad a button control's buttons, a stick
/// half's axes and d-pad; on the keyboard every key and the mouse.
pub fn inputs_of(family: Family, moves: bool) -> Vec<Input> {
    if family.is_pad() && moves {
        let mut v: Vec<Input> = (art::button::DPAD_UP..=art::button::DPAD_LEFT)
            .map(Input::Button)
            .collect();
        for a in 0..4 {
            for h in [-1, 0, 1] {
                v.push(Input::Axis(a, h));
            }
        }
        v
    } else if family.is_pad() {
        (0..art::button::COUNT).map(Input::Button).collect()
    } else {
        let mut v: Vec<Input> = art::keys().into_iter().map(Input::Key).collect();
        v.extend((0..5).map(Input::Mouse));
        v.extend((0..2).map(Input::Look));
        v
    }
}

/// The game glyph's box and advance a drawing for `code` fills.
struct Target {
    bounds: Bounds,
    advance: f32,
}

fn fit(art: &art::Art, t: &Target) -> (crate::outline::Outline, u16) {
    let b = t.bounds;
    let side = b.width().max(b.height());
    let s = (side * WIDE / art.width).min(side / 1000.0);
    let over = (s * art.width - side).max(0.0);
    let dx = (b.x0 + b.x1 + over) / 2.0 - s * art.width / 2.0;
    let dy = (b.y0 + b.y1) / 2.0 - s * 500.0;
    let advance = (t.advance + over).round().clamp(0.0, 65535.0) as u16;
    (art.outline.transformed(s, dx, dy), advance)
}

/// What [`build_font`] made.
pub struct Made {
    /// The font (inner, before any container of the guest's).
    pub font: Built,
    /// The overlay's slots, runs at offsets of `font.bytes`.
    pub slots: Vec<Slot>,
    /// How many glyphs were added.
    pub added: usize,
}

/// A failure to make a prompt font.
#[derive(Debug)]
pub enum Error {
    /// The font backend failed.
    Font(font::Error),
    /// A code of the table has no glyph in the game's font.
    NoGlyph(u32),
}

impl std::fmt::Display for Error {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Error::Font(e) => e.fmt(f),
            Error::NoGlyph(c) => write!(f, "U+{c:04X} has no glyph in the font"),
        }
    }
}

impl std::error::Error for Error {}

/// The game's font `source` with relift's drawing of every input each family's prompt can show at each code of
/// `codes`, and the slots that point each code at the drawing of the input bound to its controls. `bindings` are
/// the defaults, which give each family's own variant (used when the bindings in force have no exact variant).
///
/// # Errors
///
/// The font cannot be read or written, or a code has no glyph in it.
pub fn build_font(
    source: &[u8],
    codes: &BTreeMap<u32, Vec<SlotControl>>,
    letters: &FontOutlines,
    bindings: &Bindings,
    families: &[Family],
) -> Result<Made, Error> {
    let src = FontOutlines::read(source).map_err(Error::Font)?;
    let first = src.glyphs.len();
    let mut extra: Vec<NewGlyph> = Vec::new();
    let mut pool: HashMap<(Family, Vec<(Input, Option<Way>)>, [i32; 4]), Option<u16>> =
        HashMap::new();
    let mut plans: Vec<(u32, Vec<(u8, Vec<(u8, i8, u16)>, u16)>)> = Vec::new();
    let group = |c: &[SlotControl]| c[0].control.split('_').next().unwrap_or("").to_string();
    let mut sides: HashMap<String, f32> = HashMap::new();
    for (&code, controls) in codes {
        let (_, outline, _) = src.glyph_of(code).ok_or(Error::NoGlyph(code))?;
        let b = outline.bounds().ok_or(Error::NoGlyph(code))?;
        let e = sides.entry(group(controls)).or_insert(0.0);
        *e = e.max(b.width().max(b.height()));
    }
    for (&code, controls) in codes {
        let (_, outline, adv) = src.glyph_of(code).ok_or(Error::NoGlyph(code))?;
        let bounds = outline.bounds().ok_or(Error::NoGlyph(code))?;
        let side = sides[&group(controls)];
        let key = [
            side,
            (bounds.x0 + bounds.x1) / 2.0,
            (bounds.y0 + bounds.y1) / 2.0,
            *adv,
        ]
        .map(|v| (v / QUANTUM).round() as i32);
        let target = Target {
            bounds: Bounds {
                x0: key[1] as f32 * QUANTUM - key[0] as f32 * QUANTUM / 2.0,
                y0: key[2] as f32 * QUANTUM - key[0] as f32 * QUANTUM / 2.0,
                x1: key[1] as f32 * QUANTUM + key[0] as f32 * QUANTUM / 2.0,
                y1: key[2] as f32 * QUANTUM + key[0] as f32 * QUANTUM / 2.0,
            },
            advance: key[3] as f32 * QUANTUM,
        };
        let mut variants = Vec::new();
        for &family in families {
            let keyboard = !family.is_pad();
            let mut tuples: Vec<Vec<Input>> = Vec::new();
            let default: Option<Vec<Input>> = controls
                .iter()
                .map(|c| {
                    bindings
                        .get(&c.port, &c.control)
                        .and_then(|l| prompt_of(l, keyboard, c.half))
                })
                .collect();
            if controls.len() == 1 {
                tuples.extend(
                    inputs_of(family, controls[0].way().is_some() && controls[0].half != 0)
                        .into_iter()
                        .map(|i| vec![i]),
                );
            } else if let Some(d) = &default {
                tuples.push(d.clone());
            }
            let mut glyph_of = |tuple: &[Input]| -> Option<u16> {
                let with_ways: Vec<(Input, Option<Way>)> = tuple
                    .iter()
                    .zip(controls)
                    .map(|(&i, c)| (i, c.way()))
                    .collect();
                *pool
                    .entry((family, with_ways.clone(), key))
                    .or_insert_with(|| {
                        let drawn = art::draw(family, &with_ways, letters)?;
                        let (outline, advance) = fit(&drawn, &target);
                        let gid = u16::try_from(first + extra.len()).ok()?;
                        extra.push(NewGlyph {
                            name: format!("prompt{}", extra.len()),
                            outline,
                            advance,
                        });
                        Some(gid)
                    })
            };
            for t in &tuples {
                if let Some(g) = glyph_of(t) {
                    variants.push((family as u8, t.iter().map(|i| i.wire()).collect(), g));
                }
            }
            if let Some(g) = default.as_deref().and_then(&mut glyph_of) {
                variants.push((family as u8, Vec::new(), g));
            }
        }
        plans.push((code, variants));
    }
    let singles: BTreeSet<u32> = codes.keys().copied().collect();
    let font = font::add_glyphs(source, &extra, &BTreeMap::new(), &singles).map_err(Error::Font)?;
    let slots = plans
        .into_iter()
        .map(|(code, variants)| {
            let controls = &codes[&code];
            let at = font.delta_at[&code] as u32;
            Slot {
                port: controls[0].port.clone(),
                controls: controls
                    .iter()
                    .map(|c| (c.control.clone(), c.half))
                    .collect(),
                variants: variants
                    .into_iter()
                    .map(|(family, inputs, gid)| Variant {
                        family,
                        inputs,
                        runs: vec![Run {
                            offset: at,
                            bytes: Built::delta(code, gid).to_vec(),
                        }],
                    })
                    .collect(),
            }
        })
        .collect();
    Ok(Made {
        added: extra.len(),
        font,
        slots,
    })
}
