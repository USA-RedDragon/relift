//! The generic path end to end, with no guest: a made-up game font with two button glyphs, a made-up label font,
//! ports of a made-up controller, then the prompt font and its overlay, read back with skrifa as a game's renderer
//! would after the runtime wrote a variant's runs.

use std::collections::BTreeMap;

use read_fonts::FontRef;
use read_fonts::types::GlyphId;
use relift_input::{Bindings, Control, ControlKind, Port, PortSet};
use relift_prompts::art::{self, Family, Input, button};
use relift_prompts::build::{self, prompt_of};
use relift_prompts::font::{FontOutlines, NewGlyph, new_font};
use relift_prompts::outline::Outline;
use relift_prompts::overlay::{self, File, Variant};
use relift_prompts::table::Table;
use skrifa::MetadataProvider;

fn glyph(name: &str, outline: Outline, advance: u16) -> NewGlyph {
    NewGlyph {
        name: name.into(),
        outline,
        advance,
    }
}

/// Letters that are plain bars of their own widths: enough to see a label cut out of a drawing.
fn letters() -> FontOutlines {
    let mut glyphs = Vec::new();
    let mut codes = BTreeMap::new();
    for (i, ch) in "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-=[]\\;'`,./"
        .chars()
        .enumerate()
    {
        glyphs.push(glyph(
            &ch.to_string(),
            Outline::rounded_rect(50.0, 0.0, 150.0 + 30.0 * i as f32, 700.0, 0.0),
            600,
        ));
        codes.insert(u32::from(ch), (i + 1) as u16);
    }
    FontOutlines::read(&new_font(1000, 800, -200, &glyphs, &codes).expect("letters")).expect("read")
}

fn game_font() -> Vec<u8> {
    let glyphs = [
        glyph("button", Outline::circle(320.0, 300.0, 300.0), 640),
        glyph("stick", Outline::circle(380.0, 300.0, 340.0), 760),
    ];
    let codes = BTreeMap::from([(0xE040, 1), (0xE05E, 2)]);
    new_font(1000, 800, -200, &glyphs, &codes).expect("game font")
}

fn ports() -> PortSet {
    PortSet::native(vec![Port::new(
        "p1",
        "pad",
        vec![
            Control::new("a", ControlKind::Button).bound("gamepad:east,key:e"),
            Control::new("lstick_x", ControlKind::Axis).bound("gamepad:left_x,key:d+,key:a-"),
            Control::new("lstick_y", ControlKind::Axis).bound("gamepad:left_y,key:w+,key:s-"),
        ],
    )])
    .expect("ports")
}

fn table() -> Table {
    let doc: toml::Table = toml::from_str(
        r#"
        [[prompts.font]]
        file = "Font/Icons.otf"
        [prompts.font.codes]
        E040 = "a"
        E05E = "lstick_y+ lstick_x- lstick_y- lstick_x+"
        "#,
    )
    .expect("toml");
    Table::from_manifest(&doc).expect("table").expect("some")
}

fn glyph_of(font: &[u8], code: u32) -> u32 {
    let f = FontRef::new(font).expect("font");
    f.charmap().map(code).expect("mapped").to_u32()
}

fn outline_of(font: &[u8], gid: u32) -> Outline {
    let f = FontOutlines::read(font).expect("read");
    f.glyphs[gid as usize].1.clone()
}

fn apply(font: &[u8], v: &Variant) -> Vec<u8> {
    let mut out = font.to_vec();
    for r in &v.runs {
        let at = r.offset as usize;
        out[at..at + r.bytes.len()].copy_from_slice(&r.bytes);
    }
    out
}

#[test]
fn the_bound_inputs_drawing_takes_each_button_code() {
    let source = game_font();
    let letters = letters();
    let bindings = Bindings::defaults(&ports());
    let t = table();
    let made = build::build_font(
        &source,
        &t.fonts[0].codes,
        &letters,
        &bindings,
        &build::DRAWN,
    )
    .expect("build");
    assert!(made.added > 0);

    let font = &made.font.bytes;
    assert_eq!(
        glyph_of(font, 0xE040),
        1,
        "as made, the codes keep the game's own glyphs"
    );
    let f = FontRef::new(font.as_slice()).expect("font");
    assert!(
        f.outline_glyphs()
            .get(GlyphId::new(made.font.first_new.into()))
            .is_some()
    );

    let a = &made.slots[0];
    let xbox_east = a
        .variants
        .iter()
        .find(|v| {
            v.family == Family::Xbox as u8 && v.inputs == vec![Input::Button(button::EAST).wire()]
        })
        .expect("an Xbox variant for the east button");
    let served = apply(font, xbox_east);
    let gid = glyph_of(&served, 0xE040);
    assert!(
        gid >= u32::from(made.font.first_new),
        "the variant points the code at an added glyph"
    );
    let drawn = outline_of(&served, gid);
    let b = drawn.bounds().expect("drawn");
    let (cx, cy) = ((b.x0 + b.x1) / 2.0, (b.y0 + b.y1) / 2.0);
    assert!(!drawn.filled_at(cx, cy), "the label is cut out of the disc");
    assert!(
        drawn.filled_at(b.x0 + b.width() * 0.08, cy),
        "the disc's rim is filled"
    );

    let own = a
        .variants
        .iter()
        .find(|v| v.family == Family::Keyboard as u8 && v.inputs.is_empty())
        .expect("the keyboard's own variant");
    assert_eq!(
        own.runs,
        a.variants
            .iter()
            .find(|v| v.inputs == vec![Input::Key(8).wire()])
            .expect("key e")
            .runs
    );

    let stick = &made.slots[1];
    let keys = stick
        .variants
        .iter()
        .find(|v| v.family == Family::Keyboard as u8 && v.inputs.is_empty())
        .expect("the keys that move, drawn together");
    let wire: Vec<(u8, i8, u16)> = [26, 4, 22, 7].map(|k| Input::Key(k).wire()).to_vec();
    assert!(
        stick
            .variants
            .iter()
            .any(|v| v.inputs == wire && v.runs == keys.runs)
    );
    let cluster = outline_of(&apply(font, keys), glyph_of(&apply(font, keys), 0xE05E));
    assert!(
        cluster.contours.len() >= 8,
        "four keycaps, each with its letter cut out"
    );
}

#[test]
fn a_prompt_is_the_first_binding_of_the_device_and_half() {
    let p = ports();
    let b = Bindings::defaults(&p);
    let x = b.get("p1", "lstick_x").expect("bound");
    assert_eq!(prompt_of(x, true, -1), Some(Input::Key(4)));
    assert_eq!(prompt_of(x, true, 1), Some(Input::Key(7)));
    assert_eq!(prompt_of(x, false, -1), Some(Input::Axis(0, 0)));
    let a = b.get("p1", "a").expect("bound");
    assert_eq!(prompt_of(a, false, 0), Some(Input::Button(button::EAST)));
}

#[test]
fn the_overlay_of_a_made_font_reads_back() {
    let made = build::build_font(
        &game_font(),
        &table().fonts[0].codes,
        &letters(),
        &Bindings::defaults(&ports()),
        &build::DRAWN,
    )
    .expect("build");
    let files = vec![File {
        path: "Font/Icons.otf".into(),
        made: "0".into(),
        size: made.font.bytes.len() as u64,
        slots: made.slots,
    }];
    assert_eq!(overlay::read(&overlay::write(&files)), Some(files));
}

#[test]
fn no_two_inputs_of_one_family_draw_the_same_glyph() {
    let letters = letters();
    for family in Family::ALL {
        let mut drawn: Vec<(Input, Outline)> = Vec::new();
        for moves in [false, true] {
            for i in build::inputs_of(family, moves) {
                if drawn.iter().any(|d| d.0 == i) {
                    continue;
                }
                if let Some(a) = art::draw(family, &[(i, None)], &letters) {
                    if let Some(same) = drawn.iter().find(|d| d.1 == a.outline) {
                        panic!(
                            "{}: {:?} and {:?} draw the same glyph",
                            family.name(),
                            same.0,
                            i
                        );
                    }
                    drawn.push((i, a.outline));
                }
            }
        }
        assert!(
            drawn.len() > 10,
            "{} draws {} inputs",
            family.name(),
            drawn.len()
        );
    }
}

/// A game font with button glyphs of the shapes and boxes a game's button font has: round face buttons, wide
/// shoulder buttons, tall sticks, a d-pad, at their own heights and baselines.
fn shaped_game_font() -> (
    Vec<u8>,
    BTreeMap<u32, Vec<relift_prompts::table::SlotControl>>,
) {
    let boxes: [(u32, &str, [f32; 4], u16); 9] = [
        (0xE040, "a", [38.0, 19.0, 602.0, 583.0], 640),
        (0xE044, "l", [65.0, 56.0, 675.0, 543.0], 720),
        (0xE046, "zl", [74.0, 37.0, 654.0, 591.0], 720),
        (0xE04B, "plus", [56.0, 56.0, 544.0, 544.0], 600),
        (0xE04A, "home", [65.0, 5.0, 655.0, 595.0], 720),
        (0xE056, "lstick", [23.0, -20.0, 676.0, 695.0], 700),
        (0xE060, "dpad_up", [73.0, 13.0, 647.0, 616.0], 720),
        (
            0xE054,
            "lstick_x- lstick_x+",
            [103.0, -3.0, 846.0, 619.0],
            860,
        ),
        (
            0xE05E,
            "lstick_y+ lstick_x- lstick_y- lstick_x+",
            [22.0, 19.0, 677.0, 619.0],
            700,
        ),
    ];
    let mut glyphs = Vec::new();
    let mut codes = BTreeMap::new();
    let mut toml = String::from("[[prompts.font]]\nfile = \"f\"\n[prompts.font.codes]\n");
    for (i, (code, controls, b, adv)) in boxes.iter().enumerate() {
        glyphs.push(glyph(
            &format!("g{i}"),
            Outline::rounded_rect(b[0], b[1], b[2], b[3], 0.0),
            *adv,
        ));
        codes.insert(*code, (i + 1) as u16);
        toml.push_str(&format!("{code:04X} = \"{controls}\"\n"));
    }
    let doc: toml::Table = toml::from_str(&toml).expect("toml");
    let table = Table::from_manifest(&doc).expect("table").expect("some");
    (
        new_font(1000, 800, -200, &glyphs, &codes).expect("font"),
        table.fonts[0].codes.clone(),
    )
}

fn pad_ports() -> PortSet {
    let b = |id: &str, bind: &str| Control::new(id, ControlKind::Button).bound(bind);
    PortSet::native(vec![Port::new(
        "p1",
        "pad",
        vec![
            b("a", "gamepad:east,key:e"),
            b("l", "gamepad:left_shoulder,key:left_shift"),
            b("zl", "gamepad:left_trigger,key:space"),
            b("plus", "gamepad:start,key:enter"),
            b("home", "gamepad:guide,key:f1"),
            b("lstick", "gamepad:left_stick,key:right_ctrl"),
            b("dpad_up", "gamepad:dpad_up,key:up"),
            Control::new("lstick_x", ControlKind::Axis).bound("gamepad:left_x,key:d+,key:a-"),
            Control::new("lstick_y", ControlKind::Axis).bound("gamepad:left_y,key:w+,key:s-"),
        ],
    )])
    .expect("ports")
}

/// Every drawing takes the ink line of the game glyph it replaces and stays inside its advance; each family's own
/// prompt (the default bindings) takes its height exactly, and an input bound anew whose drawing is wider than the
/// glyph's advance (a shoulder button bound to a stick press) may come out a little lower.
#[test]
fn every_drawing_takes_the_line_and_height_of_the_game_glyph() {
    let (source, codes) = shaped_game_font();
    let made = build::build_font(
        &source,
        &codes,
        &letters(),
        &Bindings::defaults(&pad_ports()),
        &[
            Family::Keyboard,
            Family::Xbox,
            Family::PlayStation4,
            Family::PlayStation5,
            Family::Switch,
            Family::Steam,
        ],
    )
    .expect("build");
    let game = FontOutlines::read(&source).expect("read");
    let font = FontOutlines::read(&made.font.bytes).expect("read made");
    let mut checked = 0;
    for (slot, (&code, _)) in made.slots.iter().zip(codes.iter()) {
        let want = game
            .glyph_of(code)
            .expect("game glyph")
            .1
            .ink_bounds()
            .expect("ink");
        for v in &slot.variants {
            let gid = u16::from_be_bytes([v.runs[0].bytes[0], v.runs[0].bytes[1]])
                .wrapping_add(code as u16);
            let (_, outline, adv) = &font.glyphs[usize::from(gid)];
            let got = outline.ink_bounds().expect("ink");
            let hr = got.height() / want.height();
            let what = format!(
                "U+{code:04X} family {} inputs {:?}: ink {:?} in the game's {:?}",
                v.family, v.inputs, got, want
            );
            let least = if v.inputs.is_empty() { 0.98 } else { 0.85 };
            assert!(
                (least..=1.01).contains(&hr),
                "{what}: not the game glyph's height ({hr:.3})"
            );
            let dy = (got.y0 + got.y1 - want.y0 - want.y1) / 2.0;
            assert!(dy.abs() < 4.0, "{what}: off the game glyph's line");
            assert!(
                got.x0 >= -1.0 && got.x1 <= *adv + 1.0,
                "{what}: wider than the advance {adv}"
            );
            assert_eq!(
                *adv,
                game.glyph_of(code).expect("game").2,
                "{what}: advance"
            );
            checked += 1;
        }
    }
    assert!(checked > 500, "only {checked} glyphs checked");
}
