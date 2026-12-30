use super::{PREFIX, TAIL, eval, sample};

#[test]
fn sampled_negated_mac_clamp() {
    for (neg, middle, limit) in [(1, 0.25f32, 0), (2, 0.25, 0), (3, 0.75, 0x3f800000)] {
        let src = (neg << 29) | 0x20702;
        let op = [0xd51f8002, src];
        sample(&[&PREFIX, &op, &TAIL]).expect("negated MAC helper with clamp");
        let scalar = [op[0], src & !511];
        sample(&[&PREFIX, &scalar, &TAIL]).expect("uniform multiplicand");
        assert_eq!(eval(&op, 0x3f000000, 0x3f000000), middle.to_bits());
        assert_eq!(eval(&op, 0x40000000, 0x40800000), limit);
        for bad in [
            [op[0] | 256, src],
            [op[0] | 2048, src],
            [op[0], src | (1 << 18)],
            [op[0], src | (1 << 31)],
            [op[0], src | (1 << 27)],
            [op[0], src | (2 << 27)],
            [op[0], src | (3 << 27)],
            [op[0] | 4, src],
            [0xd52b8002, src],
        ] {
            assert!(sample(&[&PREFIX, &bad, &TAIL]).is_err(), "{bad:x?}");
        }
    }
}
