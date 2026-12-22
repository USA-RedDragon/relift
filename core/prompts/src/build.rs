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
        let mut v: Vec<Input> = crate::kenney::keys().into_iter().map(Input::Key).collect();
        v.extend((0..5).map(Input::Mouse));
        v.extend((0..2).map(Input::Look));
        v
    }
}

/// The game glyph's ink box and advance a drawing for one code takes.
struct Target {
    bounds: Bounds,
    advance: f32,
}

/// The drawing scaled to `tall` times the height of the game glyph's ink and centred on it, so a family's glyphs sit
/// in a line of text as the game's own do, and the advance it takes: the game glyph's, or wider by what a drawing
/// wider than that advance needs (Kenney's key composites), with the game glyph's right side bearing and a left one
/// of at least an eighth of the game glyph's height, so it never touches the text before it.
pub fn fit(
    outline: &crate::outline::Outline,
    ink: Bounds,
    advance: f32,
    tall: f32,
) -> (crate::outline::Outline, f32) {
    let Some(a) = outline.ink_bounds() else {
        return (outline.clone(), advance);
    };
    let s = tall * ink.height() / a.height();
    let w = s * a.width();
    let (lsb, rsb) = (ink.x0.max(0.0), (advance - ink.x1).max(0.0));
    let (cx, advance) = if w <= advance - lsb - rsb || w <= ink.width() {
        (
            ((ink.x0 + ink.x1) / 2.0).clamp(w / 2.0, (advance - w / 2.0).max(w / 2.0)),
            advance,
        )
    } else {
        let lsb = lsb.max(ink.height() / 8.0);
        (lsb + w / 2.0, lsb + w + rsb)
    };
    let dx = cx - s * (a.x0 + a.x1) / 2.0;
    let dy = (ink.y0 + ink.y1) / 2.0 - s * (a.y0 + a.y1) / 2.0;
    (outline.transformed(s, dx, dy), advance)
}

/// The drawing scaled into the game glyph's ink box taken as a square of its larger side around its centre: as high
/// as the square, or up to `wide` times as wide as it (a pill on a round button), whichever is smaller; a drawing
/// wider than the square widens the advance by the excess and moves right by half of it.
pub fn fit_box(
    outline: &crate::outline::Outline,
    ink: Bounds,
    advance: f32,
    wide: f32,
) -> (crate::outline::Outline, f32) {
    let Some(a) = outline.ink_bounds() else {
        return (outline.clone(), advance);
    };
    let side = ink.width().max(ink.height());
    let s = (side * wide / a.width()).min(side / a.height());
    let over = (s * a.width() - side).max(0.0);
    let dx = (ink.x0 + ink.x1 + over) / 2.0 - s * (a.x0 + a.x1) / 2.0;
    let dy = (ink.y0 + ink.y1) / 2.0 - s * (a.y0 + a.y1) / 2.0;
    (outline.transformed(s, dx, dy), advance + over.round())
}

/// One drawing's identity: its family, inputs with their ways, and the game glyph box it is fitted to.
type DrawingKey = (Family, Vec<(Input, Option<Way>)>, [i32; 5]);
/// A variant planned for a code: its family, its inputs as the runtime reports them, and its glyph.
type Planned = (u8, Vec<(u8, i8, u16)>, u16);

/// A drawing's advance: its code, family, inputs as the runtime reports them, and advance in font units.
pub type Advance = (u32, u8, Vec<(u8, i8, u16)>, u16);

/// What [`build_font`] made.
pub struct Made {
    /// The font (inner, before any container of the guest's).
    pub font: Built,
    /// The overlay's slots, runs at offsets of `font.bytes`.
    pub slots: Vec<Slot>,
    /// How many glyphs were added.
    pub added: usize,
    /// Each variant's advance.
    pub advances: Vec<Advance>,
}

/// A failure to make a prompt font.
#[derive(Debug)]
pub enum Error {
    /// The font backend failed.
    Font(font::Error),
    /// A code of the table has no glyph in the game's font.
    NoGlyph(u32),
    /// The free private-use codes (U+E000 to U+F8FF less the font's own) are fewer than the drawings and slots
    /// that need one: (needed, free).
    OutOfCodes(usize, usize),
}

impl std::fmt::Display for Error {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Error::Font(e) => e.fmt(f),
            Error::NoGlyph(c) => write!(f, "U+{c:04X} has no glyph in the font"),
            Error::OutOfCodes(need, free) => write!(
                f,
                "the prompts need {need} codes of their own (one per drawing and one per button code) but the font \
                 leaves {free} private-use codes (U+E000 to U+F8FF) free: draw fewer families or button codes"
            ),
        }
    }
}

impl std::error::Error for Error {}

/// The codes of their own a made font maps, for texts changed while the game runs.
struct OwnCodes {
    /// Each one to its glyph, for the font's cmap.
    mapping: BTreeMap<u32, u16>,
    /// Each drawing's code, by the button code it shows at and its glyph.
    of_glyph: HashMap<(u32, u16), u32>,
    /// Each button code's code for the game's own glyph.
    own: BTreeMap<u32, u32>,
}

/// One private-use code (U+E000 to U+F8FF, three bytes in UTF-8 as the game's button codes) per button code's own
/// glyph and per drawing of each button code, from the codes the game's font and the table leave free. A drawing two
/// button codes share (Xbox B at A's and at B's) gets a code for each, so a code in a text always tells which button
/// it shows (`relift_prompts_code` maps it back to its slot). Given in glyph order so runs share cmap segments.
fn private_codes(
    cmap: &BTreeMap<u32, u16>,
    codes: &BTreeMap<u32, Vec<SlotControl>>,
    plans: &[(u32, Vec<Planned>)],
) -> Result<OwnCodes, Error> {
    let drawn: BTreeSet<(u32, u16)> = plans
        .iter()
        .flat_map(|(code, v)| v.iter().map(move |p| (*code, p.2)))
        .collect();
    let mut free = (0xE000u32..=0xF8FF).filter(|c| !cmap.contains_key(c) && !codes.contains_key(c));
    let available = free.clone().count();
    let needed = drawn.len() + plans.len();
    if needed > available {
        return Err(Error::OutOfCodes(needed, available));
    }
    let mut out = OwnCodes {
        mapping: BTreeMap::new(),
        of_glyph: HashMap::new(),
        own: BTreeMap::new(),
    };
    for (code, _) in plans {
        let c = free.next().ok_or(Error::OutOfCodes(needed, available))?;
        out.mapping.insert(c, cmap[code]);
        out.own.insert(*code, c);
    }
    for (code, g) in drawn {
        let c = free.next().ok_or(Error::OutOfCodes(needed, available))?;
        out.mapping.insert(c, g);
        out.of_glyph.insert((code, g), c);
    }
    Ok(out)
}

/// The game's font `source` with relift's drawing of every input each family's prompt can show at each code of
/// `codes`, and the slots that point each code at the drawing of the input bound to its controls. `bindings` are
/// the defaults, which give each family's own variant (used when the bindings in force have no exact variant).
/// A code in `only` is drawn for the families named there alone; the others keep the game's glyph at it. With
/// `box_fit`, a gamepad family's drawings take [`fit_box`] with that width limit instead of [`fit`].
///
/// # Errors
///
/// The font cannot be read or written, or a code has no glyph in it.
pub fn build_font(
    source: &[u8],
    codes: &BTreeMap<u32, Vec<SlotControl>>,
    only: &BTreeMap<u32, Vec<String>>,
    letters: &FontOutlines,
    bindings: &Bindings,
    families: &[Family],
    box_fit: Option<f32>,
) -> Result<Made, Error> {
    let src = FontOutlines::read(source).map_err(Error::Font)?;
    let first = src.glyphs.len();
    let mut extra: Vec<NewGlyph> = Vec::new();
    let mut pool: HashMap<DrawingKey, Option<u16>> = HashMap::new();
    let mut plans: Vec<(u32, Vec<Planned>)> = Vec::new();
    for (&code, controls) in codes {
        let (_, outline, adv) = src.glyph_of(code).ok_or(Error::NoGlyph(code))?;
        let bounds = outline.ink_bounds().ok_or(Error::NoGlyph(code))?;
        let key =
            [bounds.x0, bounds.y0, bounds.x1, bounds.y1, *adv].map(|v| (v / 4.0).round() as i32);
        let target = Target {
            bounds,
            advance: *adv,
        };
        let mut variants = Vec::new();
        for &family in families {
            if only
                .get(&code)
                .is_some_and(|o| !o.iter().any(|n| n == family.name()))
            {
                continue;
            }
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
                        let (outline, advance) = match box_fit {
                            Some(w) if family.is_pad() => {
                                fit_box(&drawn.outline, target.bounds, target.advance, w)
                            }
                            _ => fit(&drawn.outline, target.bounds, target.advance, drawn.tall),
                        };
                        let advance = advance.round().clamp(0.0, 65535.0) as u16;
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
    let advances = plans
        .iter()
        .flat_map(|(code, v)| {
            v.iter().map(|(family, inputs, gid)| {
                let adv = usize::from(*gid)
                    .checked_sub(first)
                    .and_then(|i| extra.get(i))
                    .map_or(0, |g| g.advance);
                (*code, *family, inputs.clone(), adv)
            })
        })
        .collect();
    let singles: BTreeSet<u32> = codes.keys().copied().collect();
    let own_codes = private_codes(&src.cmap, codes, &plans)?;
    let font =
        font::add_glyphs(source, &extra, &own_codes.mapping, &singles).map_err(Error::Font)?;
    let slots = plans
        .into_iter()
        .map(|(code, variants)| {
            let controls = &codes[&code];

            Slot {
                port: controls[0].port.clone(),
                controls: controls
                    .iter()
                    .map(|c| (c.control.clone(), c.half))
                    .collect(),
                code,
                own: own_codes.own[&code],
                add: false,
                variants: variants
                    .into_iter()
                    .map(|(family, inputs, gid)| Variant {
                        family,
                        inputs,
                        code: own_codes.of_glyph[&(code, gid)],
                        runs: {
                            let mut runs = Vec::new();
                            if let Some(&offset) = font.delta_at.get(&code) {
                                runs.push(Run {
                                    offset: offset as u32,
                                    bytes: Built::delta(code, gid).to_vec(),
                                });
                            }
                            if let Some(&offset) = font.full_at.get(&code) {
                                runs.push(Run {
                                    offset: offset as u32,
                                    bytes: u32::from(gid).to_be_bytes().to_vec(),
                                });
                            }
                            runs
                        },
                        live: Vec::new(),
                    })
                    .collect(),
            }
        })
        .collect();
    Ok(Made {
        added: extra.len(),
        advances,
        font,
        slots,
    })
}
#[cfg(test)]
mod tests {
    use super::*;

    /// A font mapping every private-use code but `free` of them, and one button code U+E040 at glyph 1.
    fn crowded(free: u32) -> BTreeMap<u32, u16> {
        (0xE000u32..=0xF8FF - free).map(|c| (c, 1)).collect()
    }

    #[test]
    fn each_drawing_and_button_code_gets_a_free_code_of_its_own() {
        let cmap = crowded(4);
        let plans = vec![(
            0xE040,
            vec![(1, Vec::new(), 7), (2, Vec::new(), 8), (3, Vec::new(), 7)],
        )];
        let own = private_codes(&cmap, &BTreeMap::new(), &plans).expect("3 of 4 free codes");
        assert_eq!(own.own[&0xE040], 0xF8FC);
        assert_eq!(
            own.mapping[&0xF8FC], 1,
            "the own code shows the game's glyph"
        );
        assert_eq!(own.of_glyph[&(0xE040, 7)], 0xF8FD);
        assert_eq!(own.of_glyph[&(0xE040, 8)], 0xF8FE);
        assert_eq!(
            own.mapping.len(),
            3,
            "a drawing shared by two variants takes one code"
        );
        assert!(own.mapping.keys().all(|c| !cmap.contains_key(c)));
    }

    #[test]
    fn a_drawing_two_button_codes_share_gets_a_code_for_each() {
        let plans = vec![
            (0xE040, vec![(1, Vec::new(), 7)]),
            (0xE041, vec![(1, Vec::new(), 7)]),
        ];
        let own = private_codes(&crowded(8), &BTreeMap::new(), &plans).expect("4 of 8");
        assert_ne!(own.of_glyph[&(0xE040, 7)], own.of_glyph[&(0xE041, 7)]);
        assert_eq!(own.mapping[&own.of_glyph[&(0xE041, 7)]], 7);
    }

    #[test]
    fn a_box_fit_pill_takes_up_to_the_width_limit_and_widens_the_advance() {
        use crate::outline::Outline;
        let ink = Bounds {
            x0: 10.0,
            y0: 0.0,
            x1: 110.0,
            y1: 100.0,
        };
        let pill = Outline::rounded_rect(0.0, 0.0, 200.0, 100.0, 0.0);
        let (o, adv) = fit_box(&pill, ink, 120.0, 1.6);
        let b = o.ink_bounds().expect("ink");
        assert!((b.width() - 160.0).abs() < 0.01 && (b.height() - 80.0).abs() < 0.01);
        assert_eq!(adv, 180.0);
        assert!(((b.x0 + b.x1) / 2.0 - 90.0).abs() < 0.01);
        let disc = Outline::circle(0.0, 0.0, 10.0);
        let (o, adv) = fit_box(&disc, ink, 120.0, 1.6);
        let b = o.ink_bounds().expect("ink");
        assert!((b.height() - 100.0).abs() < 0.5 && (b.width() - 100.0).abs() < 0.5);
        assert_eq!(adv, 120.0);
    }

    #[test]
    fn the_build_fails_when_the_free_codes_run_out() {
        let plans = vec![(
            0xE040,
            vec![(1, Vec::new(), 7), (2, Vec::new(), 8), (3, Vec::new(), 9)],
        )];
        let e = private_codes(&crowded(3), &BTreeMap::new(), &plans)
            .err()
            .expect("4 codes needed, 3 free");
        assert!(matches!(e, Error::OutOfCodes(4, 3)));
        assert!(e.to_string().contains("need 4 codes"));
    }
}
