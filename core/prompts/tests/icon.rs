//! Button icons drawn the way a game draws its own: the sizes measured from the game's icon textures, the label
//! letters from a font at the game's letter height and stroke weight.

use std::collections::BTreeMap;

use relift_prompts::art::{Family, Input, button};
use relift_prompts::font::FontOutlines;
use relift_prompts::icon::{self, Label, Style, Symbol, Tab};
use relift_prompts::outline::{Outline, pt};

fn rect(x0: f32, y0: f32, x1: f32, y1: f32) -> Outline {
    Outline::polygon(&[pt(x0, y0), pt(x1, y0), pt(x1, y1), pt(x0, y1)])
}

/// Block capitals 700 units high, every stem 100 wide.
fn letters() -> FontOutlines {
    let shapes: [(char, Vec<Outline>); 11] = [
        (
            'H',
            vec![
                rect(0.0, 0.0, 100.0, 700.0),
                rect(400.0, 0.0, 500.0, 700.0),
                rect(100.0, 300.0, 400.0, 400.0),
            ],
        ),
        (
            'L',
            vec![rect(0.0, 0.0, 100.0, 700.0), rect(100.0, 0.0, 400.0, 100.0)],
        ),
        (
            'A',
            vec![
                rect(0.0, 0.0, 100.0, 700.0),
                rect(400.0, 0.0, 500.0, 700.0),
                rect(100.0, 600.0, 400.0, 700.0),
                rect(100.0, 300.0, 400.0, 400.0),
            ],
        ),
        (
            'B',
            vec![
                rect(0.0, 0.0, 100.0, 700.0),
                rect(100.0, 0.0, 450.0, 100.0),
                rect(100.0, 600.0, 450.0, 700.0),
            ],
        ),
        (
            'X',
            vec![
                rect(0.0, 300.0, 500.0, 400.0),
                rect(200.0, 0.0, 300.0, 700.0),
            ],
        ),
        (
            'Y',
            vec![
                rect(200.0, 0.0, 300.0, 700.0),
                rect(0.0, 600.0, 500.0, 700.0),
            ],
        ),
        (
            'R',
            vec![
                rect(0.0, 0.0, 100.0, 700.0),
                rect(100.0, 600.0, 450.0, 700.0),
            ],
        ),
        (
            'T',
            vec![
                rect(200.0, 0.0, 300.0, 700.0),
                rect(0.0, 600.0, 500.0, 700.0),
            ],
        ),
        ('1', vec![rect(150.0, 0.0, 250.0, 700.0)]),
        (
            '2',
            vec![
                rect(0.0, 0.0, 400.0, 100.0),
                rect(300.0, 100.0, 400.0, 700.0),
            ],
        ),
        (
            'S',
            vec![rect(0.0, 0.0, 400.0, 100.0), rect(0.0, 600.0, 400.0, 700.0)],
        ),
    ];
    let mut glyphs = vec![(".notdef".to_string(), Outline::new(), 500.0)];
    let mut cmap = BTreeMap::new();
    for (i, (ch, parts)) in shapes.into_iter().enumerate() {
        let mut o = Outline::new();
        for p in parts {
            o.add(p);
        }
        glyphs.push((format!("{ch}"), o, 560.0));
        cmap.insert(u32::from(ch), (i + 1) as u16);
    }
    FontOutlines {
        units_per_em: 1000,
        glyphs,
        cmap,
    }
}

/// A 52 x 70 two-channel key icon's measurements.
fn style() -> Style {
    Style {
        width: 52.0,
        height: 70.0,
        disc: 50.0,
        letter: Label {
            cap: 25.25,
            stem: 6.0,
            most: 30.0,
        },
        pair: Label {
            cap: 23.3,
            stem: 4.56,
            most: 34.0,
        },
        symbol: Symbol {
            span: 23.5,
            stroke: 5.62,
        },
        bumper: Tab {
            width: 49.1,
            height: 42.9,
            outer: 14.5,
            inner: 0.0,
        },
        trigger: Tab {
            width: 47.9,
            height: 42.9,
            outer: 21.75,
            inner: 11.75,
        },
    }
}

fn near(a: f32, b: f32, tol: f32) -> bool {
    (a - b).abs() <= tol
}

#[test]
fn a_fonts_stem_is_its_h_stroke() {
    assert_eq!(icon::stem_of(&letters()), Some(100.0));
}

#[test]
fn a_label_takes_the_cap_height_and_stem_it_is_given() {
    let want = Label {
        cap: 25.25,
        stem: 6.0,
        most: 40.0,
    };
    let l = icon::label(&letters(), "L", &want, 26.0, 35.0).expect("label");
    let b = l.ink_bounds().expect("bounds");
    assert!(near(b.height(), 25.25, 0.01), "height {}", b.height());
    assert!(near((b.y0 + b.y1) / 2.0, 35.0, 0.01), "centre {b:?}");
    assert!(near((b.x0 + b.x1) / 2.0, 26.0, 0.01), "centre {b:?}");
    let runs = l.runs_at(35.0);
    assert_eq!(runs.len(), 1, "{runs:?}");
    assert!(near(runs[0].1 - runs[0].0, 6.0, 0.01), "stem {runs:?}");
}

#[test]
fn a_label_too_wide_shrinks_whole() {
    let want = Label {
        cap: 25.25,
        stem: 6.0,
        most: 20.0,
    };
    let l = icon::label(&letters(), "HH", &want, 26.0, 35.0).expect("label");
    let b = l.ink_bounds().expect("bounds");
    assert!(near(b.width(), 20.0, 0.01), "width {}", b.width());
    let k = 20.0 / b.width() * b.height() / 25.25;
    let runs = l.runs_at(35.0 - b.height() / 4.0);
    assert!(
        near(runs[0].1 - runs[0].0, 6.0 * k, 0.02),
        "stem {runs:?} k {k}"
    );
}

#[test]
fn a_missing_letter_draws_nothing() {
    let want = style().letter;
    assert!(icon::label(&letters(), "Q", &want, 26.0, 35.0).is_none());
}

#[test]
fn face_buttons_are_discs_with_the_letter_cut_out() {
    let s = style();
    let a = icon::draw(Family::Xbox, Input::Button(button::SOUTH), &letters(), &s).expect("a");
    let b = a.silhouette().ink_bounds().expect("bounds");
    assert!(
        near(b.width(), 50.0, 0.01) && near(b.height(), 50.0, 0.01),
        "{b:?}"
    );
    assert!(near((b.x0 + b.x1) / 2.0, 26.0, 0.01) && near((b.y0 + b.y1) / 2.0, 35.0, 0.01));
    let hole = a.runs_at(35.0 + 25.25 / 2.0 - 1.0);
    assert!(
        hole.len() >= 2,
        "the A's top bar is a hole in the disc: {hole:?}"
    );
    assert!(!a.filled_at(26.0 - 9.0, 35.0));
    assert!(a.filled_at(26.0, 35.0 + 20.0));
}

#[test]
fn bumpers_are_tabs_rounded_at_their_outer_top_corner() {
    let s = style();
    for (b, left) in [
        (button::LEFT_SHOULDER, true),
        (button::RIGHT_SHOULDER, false),
    ] {
        let o = icon::draw(Family::Xbox, Input::Button(b), &letters(), &s).expect("bumper");
        let sil = o.silhouette();
        let bb = sil.ink_bounds().expect("bounds");
        assert!(
            near(bb.width(), 49.1, 0.01) && near(bb.height(), 42.9, 0.01),
            "{bb:?}"
        );
        assert!(near((bb.y0 + bb.y1) / 2.0, 35.0, 0.01));
        let (outer_x, inner_x) = if left {
            (bb.x0 + 1.0, bb.x1 - 0.2)
        } else {
            (bb.x1 - 1.0, bb.x0 + 0.2)
        };
        assert!(
            !sil.filled_at(outer_x, bb.y1 - 1.0),
            "outer top corner rounded"
        );
        assert!(
            sil.filled_at(inner_x, bb.y1 - 0.2),
            "inner top corner square"
        );
        assert!(sil.filled_at(bb.x0 + 0.2, bb.y0 + 0.2) && sil.filled_at(bb.x1 - 0.2, bb.y0 + 0.2));
    }
}

#[test]
fn triggers_round_the_outer_top_corner_more_than_the_inner() {
    let s = style();
    let o = icon::draw(
        Family::PlayStation4,
        Input::Button(button::LEFT_TRIGGER),
        &letters(),
        &s,
    )
    .expect("trigger")
    .silhouette();
    let bb = o.ink_bounds().expect("bounds");
    assert!(near(bb.width(), 47.9, 0.01), "{bb:?}");
    assert!(
        !o.filled_at(bb.x1 - 1.0, bb.y1 - 1.0),
        "inner corner rounded"
    );
    assert!(o.filled_at(bb.x1 - 11.75, bb.y1 - 1.0), "by its own radius");
    assert!(
        !o.filled_at(bb.x0 + 11.75, bb.y1 - 1.0),
        "outer corner rounded more"
    );
}

#[test]
fn every_family_but_the_switch_draws_each_game_control() {
    use button::*;
    let s = style();
    let ten = [
        SOUTH,
        EAST,
        WEST,
        NORTH,
        LEFT_SHOULDER,
        RIGHT_SHOULDER,
        LEFT_TRIGGER,
        RIGHT_TRIGGER,
        START,
        BACK,
    ];
    for f in [
        Family::Xbox,
        Family::PlayStation4,
        Family::PlayStation5,
        Family::Steam,
    ] {
        for b in ten {
            assert!(
                icon::draw(f, Input::Button(b), &letters(), &s).is_some(),
                "{f:?} button {b}"
            );
        }
    }
    assert!(icon::draw(Family::Switch, Input::Button(SOUTH), &letters(), &s).is_none());
}

#[test]
fn playstation_back_is_share_on_the_ps4_and_create_on_the_ps5() {
    let s = style();
    let back = |f| {
        icon::draw(f, Input::Button(button::BACK), &letters(), &s)
            .expect("back")
            .coverage(52, 70)
    };
    let (ps4, ps5) = (back(Family::PlayStation4), back(Family::PlayStation5));
    assert_ne!(ps4, ps5);
    let disc = Outline::circle(26.0, 35.0, 25.0).coverage(52, 70);
    assert_ne!(ps4, disc, "a symbol is cut out");
}

#[test]
fn playstation_circle_is_a_ring_of_the_symbol_stroke() {
    let s = style();
    let o = icon::draw(
        Family::PlayStation4,
        Input::Button(button::EAST),
        &letters(),
        &s,
    )
    .expect("circle");
    let runs = o.runs_at(35.0);
    assert_eq!(runs.len(), 3, "disc, ring hole, disc: {runs:?}");
    let ring = runs[1].0 - runs[0].1;
    assert!(near(ring, 5.62, 0.05), "{runs:?}");
    assert!(near(runs[2].0 - runs[0].1, 23.5, 0.05), "span {runs:?}");
}
