use super::{CENTER, capture, catalog_inputs};

#[test]
fn sampled_exact_predicate_or() {
    for (id, a, b) in [(771, 128, 242), (772, 242, 242), (773, 242, 128)] {
        let code = [
            &CENTER[..5],
            &[0x7e04_0280, 0x7e06_0280, 0xf09c_0f08],
            &CENTER[13..15],
            &[
                0xd401_0018,
                0x0002_0800 | a,
                0x7c02_0800 | b,
                0x88ea_186a,
                0x0208_0f04,
            ],
            &CENTER[16..],
        ]
        .concat();
        let c = catalog_inputs(&code, 4, [0x320, 0x320, 2, 0xc0000, 0, 0])
            .expect("exact LZ sampled predicate OR");
        let (key, (_, spv)) = c.entries.first_key_value().unwrap();
        assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
        let mut text = String::new();
        c.emit(&mut text).unwrap();
        c.emit_indirect(&mut text).unwrap();
        capture(id, spv, &text);
    }
}
