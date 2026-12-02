//! Kenney's fonts as relift reads them: every glyph relift maps an input to is there by name, and distinct.

use relift_prompts::art::{Family, Input};
use relift_prompts::kenney;
use relift_prompts::outline::Outline;

/// A single key's face at `px` pixels (the key's larger side): the pixels inside its keycap (the contour of
/// largest area) that the glyph leaves empty, sampled at each pixel's centre.
fn face(usage: u16, px: usize) -> Vec<bool> {
    let o = kenney::draw(Family::Keyboard, &[(Input::Key(usage), None)]).expect("key glyph");
    let cap = Outline {
        contours: vec![
            o.contours
                .iter()
                .max_by(|a, b| a.signed_area().abs().total_cmp(&b.signed_area().abs()))
                .expect("contour")
                .clone(),
        ],
    };
    let b = o.ink_bounds().expect("ink");
    let s = b.height().max(b.width()) / px as f32;
    let (cx, cy) = ((b.x0 + b.x1) / 2.0, (b.y0 + b.y1) / 2.0);
    let mut out = Vec::with_capacity(px * px);
    for y in 0..px {
        for x in 0..px {
            let fx = cx + (x as f32 + 0.5 - px as f32 / 2.0) * s;
            let fy = cy + (px as f32 / 2.0 - y as f32 - 0.5) * s;
            out.push(cap.filled_at(fx, fy) && !o.filled_at(fx, fy));
        }
    }
    out
}

/// The keys whose faces are symbols, not words: at the 32 pixels a game draws text at, each symbol covers at
/// least a tenth of its key, and any two share under half of the pixels either covers, so Enter, Backspace,
/// Tab and the rest read apart by their symbols alone.
#[test]
fn symbol_keys_read_apart_at_32_px() {
    let keys = [(40, "Enter"), (42, "Backspace"), (43, "Tab"), (44, "Space")];
    let faces: Vec<_> = keys.iter().map(|&(u, n)| (n, face(u, 32))).collect();
    for (n, f) in &faces {
        let ink = f.iter().filter(|&&p| p).count();
        assert!(
            ink * 10 >= f.len(),
            "{n}: its symbol covers {ink} of {} pixels",
            f.len()
        );
    }
    for i in 0..faces.len() {
        for j in 0..i {
            let (a, b) = (&faces[i].1, &faces[j].1);
            let both = a.iter().zip(b).filter(|(p, q)| **p && **q).count();
            let either = a.iter().zip(b).filter(|(p, q)| **p || **q).count();
            assert!(
                both * 2 < either,
                "{} and {} share {both} of {either} symbol pixels",
                faces[i].0,
                faces[j].0
            );
        }
    }
}

#[test]
fn the_mapped_glyphs_are_found_by_name_and_differ() {
    let names = [
        "mouse_left_outline",
        "mouse_right_outline",
        "mouse_scroll_outline",
        "mouse_side_back_outline",
        "mouse_side_forward_outline",
        "keyboard_arrows_up_outline",
        "keyboard_arrows_horizontal_outline",
        "keyboard_a",
        "keyboard_arrows_none",
    ];
    let got: Vec<_> = names
        .iter()
        .map(|n| kenney::glyph(Family::Keyboard, n).unwrap_or_else(|| panic!("{n} missing")))
        .collect();
    for i in 0..got.len() {
        for j in 0..i {
            assert!(
                got[i] != got[j],
                "{} and {} read as one glyph",
                names[i],
                names[j]
            );
        }
    }
    for (f, n) in [
        (Family::Xbox, "xbox_button_a"),
        (Family::PlayStation4, "playstation_button_cross"),
        (Family::Steam, "steamdeck_button_a"),
    ] {
        assert!(kenney::glyph(f, n).is_some(), "{n} missing");
    }
}
