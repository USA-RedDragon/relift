//! Kenney's fonts as relift reads them: every glyph relift maps an input to is there by name, and distinct.

use relift_prompts::art::Family;
use relift_prompts::kenney;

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
