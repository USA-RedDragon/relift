use super::{PREFIX, TAIL, eval, sample};

#[test]
fn sampled_expand_half_reads_the_selected_word() {
    for (code, input, expected) in [
        (&[0x7e04_1702][..], 0x4000_0001, 0x3380_0000),
        (&[0x7e04_16ff, 0x3c00_8000], 0, 0x8000_0000),
        (&[0x7e04_16f2], 0, 0x3f80_0000),
        (&[0xd58b_0802, 0x102], 0xbc00_0000, 0xbf80_0000),
    ] {
        sample(&[&PREFIX, code, &TAIL]).expect("expand binary16 including subnormal");
        assert_eq!(eval(code, input, 0), expected);
    }
    assert!(sample(&[&PREFIX, &[0x7e04_1704], &TAIL]).is_err());
}

#[test]
fn sampled_sdwa_output_modifiers_follow_float_inputs() {
    for (op, expected) in [
        (3, -1.0f32),
        (4, 3.0),
        (5, -3.0),
        (8, -4.0),
        (15, -2.0),
        (16, 1.0),
    ] {
        let code = [0x0004_06f9 | op << 25, 0x1626_c602];
        sample(&[&PREFIX, &code, &TAIL]).expect("typed SDWA scale after ABS and NEG");
        assert_eq!(
            eval(&code, (-2.0f32).to_bits(), 4.0f32.to_bits()),
            expected.to_bits()
        );
    }
    for (op, ctrl, expected) in [
        (4, 0x0606_2602, 0.25f32),
        (5, 0x0606_2602, 0.0),
        (8, 0x0606_4602, 0.25),
        (8, 0x0606_8602, 0.5),
        (3, 0x0606_6602, 1.0),
        (16, 0x0606_e602, 0.25),
    ] {
        let code = [0x0004_06f9 | op << 25, ctrl];
        sample(&[&PREFIX, &code, &TAIL]).unwrap();
        assert_eq!(
            eval(&code, 0.5f32.to_bits(), 0.25f32.to_bits()),
            expected.to_bits()
        );
    }
    for code in [
        [0x0804_06f9, 0x0606_c604],
        [0x0804_06f9, 0x060e_c602],
        [0x0804_06f9, 0x0646_c602],
        [0x0804_06f9, 0x0606_cd02],
        [0x0804_06f9, 0x0686_c6ff],
        [0x3404_06f9, 0x0616_0602],
        [0x3404_06f9, 0x2606_0602],
        [0x3404_06f9, 0x0606_2602],
    ] {
        assert!(sample(&[&PREFIX, &code, &TAIL]).is_err(), "{code:x?}");
    }
}
