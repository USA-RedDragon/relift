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

#[test]
fn sampled_neq_vcc_read_before_write() {
    for (id, z) in [(771, 0x8686_0080), (772, 0x8686_eaf2)] {
        let code = [
            &CENTER[..5],
            &CENTER[6..8],
            &[0x7e04_0280, 0x7e06_0280],
            &CENTER[12..15],
            &[0xbeea_03f2, 0x7c1a_d4f9, z, 0x0208_0f04],
            &CENTER[15..],
        ]
        .concat();
        let launch = |mode| catalog_inputs(&code, 4, [0x320, 0x320, 2, mode, 0, 0]);
        let c = launch(0xc0000).expect("sampled SDWA NEQ must read old VCC_LO");
        let (key, (_, spv)) = c.entries.first_key_value().unwrap();
        assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
        let mut text = String::new();
        c.emit(&mut text).unwrap();
        c.emit_indirect(&mut text).unwrap();
        capture(id, spv, &text);
        assert!(launch(0xf0000).is_err());
        assert!(launch(0xc0000 | 1 << 23).is_err());
    }
}
