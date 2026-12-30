use super::{PREFIX, TAIL, eval, sample};

#[test]
fn sampled_cube_axis_sign_and_ties() {
    let cases: [([f32; 3], [f32; 4]); 8] = [
        ([3., 2., 1.], [0., -1., -2., 6.]),
        ([-3., 2., 1.], [1., 1., -2., -6.]),
        ([2., 3., 1.], [2., 2., 1., 6.]),
        ([2., -3., 1.], [3., 2., -1., -6.]),
        ([1., 2., 3.], [4., 1., -2., 6.]),
        ([1., 2., -3.], [5., -1., -2., -6.]),
        ([-3., 3., 2.], [2., -3., 2., 6.]),
        ([-3., 3., -3.], [5., 3., -3., -6.]),
    ];
    for (input, expected) in cases {
        let [x, y, z] = input.map(f32::to_bits);
        for (opcode, result) in (324..=327).zip(expected) {
            let w = 0xd400_0002 | opcode << 16;
            let code = [0x7e08_02ff, z, w, 0x0412_0702];
            sample(&[&PREFIX, &code, &TAIL]).expect("cube coordinate helper writer");
            assert_eq!(eval(&code, x, y), result.to_bits(), "{opcode} {input:?}");
        }
    }
}

#[test]
fn sampled_cube_reads_every_component() {
    for opcode in 324..=327 {
        let w = 0xd400_0002 | opcode << 16;
        let missing = [w, 0x0412_0702];
        let error = sample(&[&PREFIX, &missing, &TAIL]).unwrap_err();
        assert!(error.contains("undefined helper input"), "{error}");
        for bad in [[w | 0x800, 0x040a_0702], [w, 0x0c0a_0702]] {
            assert!(sample(&[&PREFIX, &bad, &TAIL]).is_err());
        }
    }
}
