//! The generic path end to end, with no guest: a made-up game font with two button glyphs, a made-up label font,
//! ports of a made-up controller, then the prompt font and its overlay, read back with skrifa as a game's renderer
//! would after the runtime wrote a variant's runs.

use std::collections::{BTreeMap, BTreeSet};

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

/// Letters that each are their own pattern of blocks on a 5 by 6 grid, at least 8 blocks apart from every other
/// letter's, so drawings whose labels differ look different at text size as real letters do.
fn letters() -> FontOutlines {
    let chars: Vec<char> =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-=[]\\;'`,./"
            .chars()
            .collect();
    let mut words: Vec<u32> = Vec::new();
    let mut seed = 0x2545_f491_u32;
    while words.len() < chars.len() {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        let w = seed & 0x3fff_ffff;
        if w.count_ones() >= 10 && words.iter().all(|&o| (o ^ w).count_ones() >= 8) {
            words.push(w);
        }
    }
    let mut glyphs = Vec::new();
    let mut codes = BTreeMap::new();
    for (i, (ch, w)) in chars.iter().zip(&words).enumerate() {
        let mut o = Outline::new();
        for cell in 0..30 {
            if w >> cell & 1 == 1 {
                let (cx, cy) = ((cell % 5) as f32, (cell / 5) as f32);
                o.add(Outline::rounded_rect(
                    50.0 + cx * 100.0,
                    cy * 700.0 / 6.0,
                    150.0 + cx * 100.0,
                    (cy + 1.0) * 700.0 / 6.0,
                    0.0,
                ));
            }
        }
        o.add(Outline::rounded_rect(50.0, 0.0, 550.0, 4.0, 0.0));
        o.add(Outline::rounded_rect(50.0, 696.0, 550.0, 700.0, 0.0));
        glyphs.push(glyph(&format!("l{i}"), o, 600));
        codes.insert(u32::from(*ch), (i + 1) as u16);
    }
    FontOutlines::read(&new_font(1000, 800, -200, &glyphs, &codes).expect("letters")).expect("read")
}

fn game_font() -> Vec<u8> {
    let glyphs = [
        glyph("button", Outline::circle(320.0, 300.0, 300.0), 640),
        glyph("stick", Outline::circle(380.0, 300.0, 340.0), 760),
    ];
    let codes = BTreeMap::from([(0xE040, 1), (0xE05E, 2), (0x10ABCD, 2)]);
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
fn rewriting_refuses_layout_that_cannot_be_preserved() {
    use relift_prompts::font::add_glyphs;

    let base = game_font();
    let font = read_fonts::FontRef::new(&base).unwrap();
    let mut builder = write_fonts::FontBuilder::new();
    for record in font.table_directory.table_records() {
        let tag = record.tag();
        builder.add_raw(tag, font.table_data(tag).unwrap().as_bytes().to_vec());
    }
    builder.add_raw(
        read_fonts::types::Tag::new(b"morx"),
        vec![0, 2, 0, 0, 0, 0, 0, 0],
    );
    let result = add_glyphs(&builder.build(), &[], &BTreeMap::new(), &BTreeSet::new());
    assert!(matches!(result, Err(ref err) if err.to_string().contains("morx")));
}

#[test]
fn the_bound_inputs_drawing_takes_each_button_code() {
    use read_fonts::types::Tag;
    let base = game_font();
    let face = FontRef::new(&base).expect("source");
    let mut builder = write_fonts::FontBuilder::new();
    for entry in face.table_directory().table_records() {
        let tag = entry.tag();
        builder.add_raw(
            tag,
            face.table_data(tag).expect("table").as_bytes().to_vec(),
        );
    }
    let layout = vec![0, 1, 0, 0, 0, 10, 0, 12, 0, 14, 0, 0, 0, 0, 0, 0];
    builder.add_raw(Tag::new(b"GSUB"), layout.clone());
    let source = builder.build();
    let letters = letters();
    let bindings = Bindings::defaults(&ports());
    let t = table();
    let made = build::build_font(
        &source,
        &t.fonts[0].codes,
        &t.fonts[0].families,
        &letters,
        &bindings,
        &build::DRAWN,
        None,
    )
    .expect("build");
    assert!(made.added > 0);
    let result = FontRef::new(&made.font.bytes).expect("result");
    assert_eq!(
        result
            .table_data(Tag::new(b"GSUB"))
            .expect("shaping")
            .as_bytes(),
        layout
    );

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
    assert_eq!(xbox_east.runs.len(), 2);
    assert_eq!(glyph_of(&served, 0x10ABCD), 2);
    let gid = glyph_of(&served, 0xE040);
    assert!(
        gid >= u32::from(made.font.first_new),
        "the variant points the code at an added glyph"
    );
    assert_eq!(
        glyph_of(font, xbox_east.code),
        gid,
        "the variant's own code shows its drawing in the font as made"
    );
    assert_eq!(
        glyph_of(font, a.own),
        1,
        "the slot's own code shows the game's glyph"
    );
    assert_eq!(a.code, 0xE040);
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
fn a_code_for_some_families_keeps_the_game_glyph_for_the_others() {
    let doc: toml::Table = toml::from_str(
        r#"
        [[prompts.font]]
        file = "Font/Icons.otf"
        [prompts.font.codes]
        E040 = "a"
        E05E = { controls = "lstick_y+ lstick_x- lstick_y- lstick_x+", families = ["keyboard"] }
        "#,
    )
    .expect("toml");
    let t = Table::from_manifest(&doc).expect("table").expect("some");
    let made = build::build_font(
        &game_font(),
        &t.fonts[0].codes,
        &t.fonts[0].families,
        &letters(),
        &Bindings::defaults(&ports()),
        &build::DRAWN,
        None,
    )
    .expect("build");
    let stick = made.slots.iter().find(|s| s.code == 0xE05E).expect("slot");
    assert!(
        stick
            .variants
            .iter()
            .all(|v| v.family == Family::Keyboard as u8),
        "pads show the game's own stick"
    );
    assert!(!stick.variants.is_empty(), "the keyboard draws its keys");
    let a = made.slots.iter().find(|s| s.code == 0xE040).expect("slot");
    assert!(a.variants.iter().any(|v| v.family == Family::Xbox as u8));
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
        &table().fonts[0].families,
        &letters(),
        &Bindings::defaults(&ports()),
        &build::DRAWN,
        None,
    )
    .expect("build");
    let files = vec![File {
        path: "Font/Icons.otf".into(),
        made: "0".into(),
        size: made.font.bytes.len() as u64,
        seek: false,
        base: true,
        anchors: Vec::new(),
        samples: Vec::new(),
        slots: made.slots,
    }];
    assert_eq!(overlay::read(&overlay::write(&files)), Some(files));
}

/// The glyph as a `px` by `px` picture: the outline scaled to `px` high (its own height) and centred, one bit per
/// pixel, sampled at each pixel's centre.
fn raster(o: &Outline, px: usize) -> Vec<bool> {
    let b = o.ink_bounds().expect("ink");
    let s = b.height().max(b.width()) / px as f32;
    let (cx, cy) = ((b.x0 + b.x1) / 2.0, (b.y0 + b.y1) / 2.0);
    let mut out = Vec::with_capacity(px * px);
    for y in 0..px {
        for x in 0..px {
            let fx = cx + (x as f32 + 0.5 - px as f32 / 2.0) * s;
            let fy = cy + (px as f32 / 2.0 - y as f32 - 0.5) * s;
            out.push(o.filled_at(fx, fy));
        }
    }
    out
}

/// A single key: two keys are one key shape with different faces, which is the key font's part (Kenney's).
fn kenneys(family: Family, i: Input) -> bool {
    relift_prompts::kenney::draw(family, &[(i, None)]).is_some()
}

fn text_key(i: Input) -> bool {
    matches!(i, Input::Key(_))
}

/// No two inputs of one family draw the same glyph, nor glyphs that look alike at the 32 pixels a game draws text
/// at: at least 4% of the pixels differ, about what two keys with different letters on them give. Two glyphs both
/// Kenney's own (Kenney's L and R stick presses differ by their letter) and two single keys are left to their
/// faces; relift's drawings are checked against everything.
#[test]
fn no_two_inputs_of_one_family_draw_glyphs_alike() {
    let letters = letters();
    for family in build::DRAWN {
        let mut drawn: Vec<(Input, Outline, Vec<bool>)> = Vec::new();
        for moves in [false, true] {
            for i in build::inputs_of(family, moves) {
                if drawn.iter().any(|d| d.0 == i) {
                    continue;
                }
                if let Some(a) = art::draw(family, &[(i, None)], &letters) {
                    let r = raster(&a.outline, 32);
                    for d in &drawn {
                        assert!(
                            d.1 != a.outline,
                            "{}: {:?} and {:?} draw the same glyph",
                            family.name(),
                            d.0,
                            i
                        );
                        if text_key(d.0) && text_key(i)
                            || kenneys(family, d.0) && kenneys(family, i)
                        {
                            continue;
                        }
                        let differ = d.2.iter().zip(&r).filter(|(p, q)| p != q).count();
                        assert!(
                            differ * 100 >= 4 * r.len(),
                            "{}: {:?} and {:?} look alike at 32 px ({differ} pixels differ)",
                            family.name(),
                            d.0,
                            i
                        );
                    }
                    drawn.push((i, a.outline, r));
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

/// Every drawing takes the ink height and line of the game glyph it replaces; one wider than the game glyph's
/// advance (Kenney's key composites) widens the advance by what it needs and keeps the game glyph's side bearings.
#[test]
fn every_drawing_takes_the_line_and_height_of_the_game_glyph() {
    let (source, codes) = shaped_game_font();
    let made = build::build_font(
        &source,
        &codes,
        &std::collections::BTreeMap::new(),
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
        None,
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
            // A keyboard cluster of moving keys is drawn taller (kenney::tall); everything else at the height.
            let cluster = v.family == Family::Keyboard as u8
                && codes[&code].iter().any(|c| c.way().is_some())
                && v.inputs.iter().all(|i| i.0 == 3)
                && (hr - relift_prompts::kenney::CLUSTER_TALL).abs() < 0.03;
            let tall = if cluster {
                relift_prompts::kenney::CLUSTER_TALL
            } else {
                1.0
            };
            assert!(
                (0.98 * tall..=1.01 * tall).contains(&hr),
                "{what}: not {tall} times the game glyph's height ({hr:.3})"
            );
            let dy = (got.y0 + got.y1 - want.y0 - want.y1) / 2.0;
            assert!(dy.abs() < 4.0, "{what}: off the game glyph's line");
            let game_adv = game.glyph_of(code).expect("game").2;
            assert!(
                *adv >= game_adv,
                "{what}: advance {adv} under the game's {game_adv}"
            );
            assert!(
                got.x0 >= -1.0 && got.x1 <= *adv + 1.0,
                "{what}: outside its advance {adv}"
            );
            if *adv > game_adv {
                let lsb = want.x0.max(want.height() / 8.0);
                assert!(
                    (got.x0 - lsb).abs() < 2.0
                        && (*adv - got.x1 - (game_adv - want.x1).max(0.0)).abs() < 2.0,
                    "{what}: a widened glyph keeps the game glyph's side bearings"
                );
            }
            checked += 1;
        }
    }
    assert!(checked > 500, "only {checked} glyphs checked");
    // A code in a text names one button: no two slots share a variant's code.
    let mut owner = std::collections::HashMap::new();
    for s in &made.slots {
        for v in &s.variants {
            let prev = owner.insert(v.code, s.code);
            assert!(
                prev.is_none() || prev == Some(s.code),
                "U+{:04X} names a drawing of U+{:04X} and of U+{:04X}",
                v.code,
                prev.unwrap_or(0),
                s.code
            );
        }
    }
}
