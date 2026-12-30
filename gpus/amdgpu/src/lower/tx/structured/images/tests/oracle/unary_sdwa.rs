use super::{PREFIX, SAMPLE, TAIL, check, coefficients, evaluate};

#[test]
fn sampled_unary_sdwa_signs() {
    let table = coefficients();
    for (op, ctrl, input, expected) in [
        (42, 0x36, 0xffc0_1234, 0xffc0_1234),
        (42, 0x26, 0xffc0_1234, 0x7fc0_1234),
        (42, 0x06, 0x8000_0000, 0xff80_0000),
        (42, 0x26, 0x8000_0000, 0x7f80_0000),
        (42, 0x16, 1, 0xff80_0000),
        (42, 0x36, 0xc000_0000, 0xbf00_0000),
        (34, 0x16, 0x3e80_0000, 0x8000_0000),
        (11, 0x35, 0x8000_3c00, 0x8000_0000),
        (11, 0x25, 0x8001_3c00, 0x3380_0000),
        (11, 0x34, 0x3c00_fc01, 0xff80_2000),
    ] {
        let code = [0x7e04_00f9 | op << 9, 0x0603 | ctrl << 16];
        assert_eq!(evaluate(&code, 0, input, &table), expected, "{code:x?}");
    }
}

#[test]
fn sampled_unary_sdwa_words() {
    let table = coefficients();
    let lower = |code: &[u32]| check(&[&PREFIX[..], code, &SAMPLE, &TAIL].concat(), &[[0, 8]]);
    for (op, sel, input, expected) in [
        (11, 4, 0x4000_bc00, 0x3f80_0000),
        (11, 5, 0xc000_3c00, 0x4000_0000),
        (32, 6, 0xbfa0_0000, 0x3e80_0000),
        (33, 6, 0xbfa0_0000, 0x3f80_0000),
        (34, 6, 0xbfa0_0000, 0x4000_0000),
        (35, 6, 0xbfc0_0000, 0x4000_0000),
        (36, 6, 0xbfa0_0000, 0x3f80_0000),
        (37, 6, 0xbf80_0000, 0x4000_0000),
        (39, 6, 0xc000_0000, 0x3f80_0000),
        (42, 6, 0xc000_0000, 0x3f00_0000),
        (46, 6, 0xc080_0000, 0x3f00_0000),
        (51, 6, 0xc080_0000, 0x4000_0000),
    ] {
        let word = 0x7e04_00f9 | op << 9;
        let control = 0x0020_0603 | sel << 16;
        let code = [word, control];
        lower(&code).expect("sampled unary SDWA");
        assert_eq!(evaluate(&code, 0, input, &table), expected, "{op}");
        for (bits, reason) in [
            (control | 1 << 19, "SEXT"),
            (control & !0x70000, "byte"),
            (control ^ 0x200, "partial"),
            (control | 0x2000, "CLAMP"),
            (control | 0x4000, "OMOD"),
            (control | 1 << 22, "reserved"),
        ] {
            let e = lower(&[word, bits]).unwrap_err().to_string();
            assert!(e.contains(reason), "{op} {reason} {e}");
        }
        assert!(lower(&[word, control ^ 7]).is_err());
        let wrong = if op == 11 { 6 } else { 5 };
        assert!(lower(&[word, 0x0603 | wrong << 16]).is_err());
        for modifier in [0, 16, 32, 48] {
            let code = [word, 0x0603 | (sel | modifier) << 16];
            lower(&code).expect("all unary sign combinations");
        }
    }
}
