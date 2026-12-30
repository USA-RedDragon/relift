use super::{CENTER, capture, catalog_inputs};

#[test]
fn sampled_retiring_scalar_compare() {
    for (id, init, src) in [(761, 0xbeea_0380, 106), (762, 0xbeeb_03f2, 107)] {
        let code = [
            &CENTER[..5],
            &CENTER[6..8],
            &[0x7e04_0280, 0x7e06_0280],
            &CENTER[12..15],
            &[init, 0x7c06_0800 | src, 0x0208_0f04],
            &CENTER[15..],
        ]
        .concat();
        let launch = |p: &[u32]| catalog_inputs(p, 4, [0x320, 0x320, 2, 0xc0000, 0, 0]);
        let c = launch(&code).expect("read old scalar before publishing the sampled predicate");
        let (key, (_, spv)) = c.entries.first_key_value().unwrap();
        assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
        let mut text = String::new();
        c.emit(&mut text).unwrap();
        c.emit_indirect(&mut text).unwrap();
        capture(id, spv, &text);
        let mut unsupported = code;
        unsupported[13] = 0x7c04_0800 | src;
        assert!(launch(&unsupported).is_err_and(|e| e.contains("Wave64 predicate aliases")));
    }
}
