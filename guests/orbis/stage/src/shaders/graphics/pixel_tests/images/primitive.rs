use super::{CENTER, capture, catalog_inputs};

#[test]
fn sampled_predicate_replaces_primitive() {
    let mut code = [
        &CENTER[..5],
        &CENTER[6..8],
        &[0x7e04_0280, 0x7e06_0280],
        &CENTER[12..15],
        &[0xd401_0002, 0x0002_0f04, 0xd501_0004, 0x000a_0f04],
        &CENTER[15..],
    ]
    .concat();
    let launch = |p: &[u32]| catalog_inputs(p, 4, [0x320, 0x320, 2, 0xc0000, 0, 0]);
    let c = launch(&code).expect("sampled compare retires primitive input");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    capture(731, spv, &text);
    code.insert(16, 0xbefc_0302);
    assert!(launch(&code).is_err());
}
