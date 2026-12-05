//! The resolver helpers of a `__resolver_help` section become discovery
//! roots, each found after the previous helper's indirect branch.

use relift_macos::image::resolver_helpers;

fn words(ws: &[u32]) -> Vec<u8> {
    ws.iter().flat_map(|w| w.to_le_bytes()).collect()
}

#[test]
fn each_helper_starts_after_the_last_ones_branch() {
    let pacibsp = 0xd503_237f;
    let bl = 0x9400_0000;
    let str_x0 = 0xf900_0200;
    let braaz = 0xd61f_0a1f;
    let br = 0xd61f_0200;
    let b = words(&[
        pacibsp, bl, str_x0, braaz, pacibsp, bl, braaz, bl, str_x0, br,
    ]);
    assert_eq!(
        resolver_helpers(0x1000, &b),
        vec![0x1000, 0x1000 + 16, 0x1000 + 28]
    );
}

#[test]
fn an_empty_section_has_no_helpers() {
    assert!(resolver_helpers(0x1000, &[]).is_empty());
}
