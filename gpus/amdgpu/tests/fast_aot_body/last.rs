use super::*;

fn checked(name: &str, code: &[u32]) {
    let mut words = program(false);
    let at = words.iter().position(|&w| w == 0x887c0802).unwrap();
    for branch in &mut words[10..12] {
        *branch += code.len() as u32;
    }
    words.splice(at..at, code.iter().copied());
    let c = contract(&words);
    for waves in [1, 2] {
        let module = emit(&c, waves, &USERS, false).unwrap();
        Case::default().check(&format!("last_{name}{waves}"), &module);
    }
}

/// W must saturate to 1.0 from 2.0. Z must select the larger of the
/// negative input and the original depth, ignoring both unknown siblings.
#[test]
fn saturating_half() {
    checked(
        "max",
        &[
            0x7e20_02ff,
            2.0_f32.to_bits(),
            0x7e20_14f9,
            0x0006_0610,
            0x7e22_1506,
            0x7224_22f9,
            0x0606_2610,
            0x7e18_1712,
            0x7e20_14f3,
            0x7224_20f9,
            0x0606_2611,
            0x7e0c_1712,
        ],
    );
}

/// The upper half of s20 is 0.75. Subtract it from 1.0, preserving
/// the positive quarter in Z. MAX clamps 2.0 in W before publication.
#[test]
fn scalar_sdwa() {
    checked(
        "scalar",
        &[
            0xbe94_03ff,
            0x3a00_4000,
            0xbe95_03ff,
            0x3f80_3800,
            0x7e20_16f9,
            0x0085_0614,
            0x080c_20f9,
            0x0686_26f2,
            0x7222_2af9,
            0x8686_2614,
            0x7e18_1711,
        ],
    );
    checked(
        "abs",
        &[
            0xbe94_03ff,
            2.0_f32.to_bits(),
            0xbe95_03ff,
            0.5_f32.to_bits(),
            0x2018_2af9,
            0x8686_2614,
            0x7e20_02ff,
            (-0.25_f32).to_bits(),
            0x7e22_0280,
            0x7e22_14f9,
            0x0026_1410,
            0x7e0c_1711,
        ],
    );
}

/// RDNA 2 §12.10 op 33: split selector two reads low, three reads
/// high. A prior compact narrow provides no evidence for the latter.
#[test]
fn mix_half_selector() {
    let encode = |select: u32| {
        [
            0x7e20_1506,
            0x7e22_0280,
            0x7e24_0280,
            0xcc21_8012 | (select << 11),
            242 | (272 << 9) | (273 << 18) | (2 << 27),
            0x7e0c_1712,
        ]
    };
    checked("mix", &encode(0));
    let mut bad = program(false);
    bad.splice(10..10, encode(2));
    let error = Contract::check(graph(&bad), controls()).unwrap_err();
    assert!(error.ends_with("live high half at V_FMA_MIXLO_F16"));
}

#[test]
fn scalar_near_misses() {
    for (op, controls) in [
        (0x7e20_16f9, 0x0085_067c),
        (0x7e20_16f9, 0x0095_0614),
        (0x7e22_14f9, 0x0026_0410),
        (0x7222_2af9, 0x8686_267c),
        (0x2018_2af9, 0x8686_6614),
    ] {
        let words = [0xbe94_0380, 0xbe95_0380, 0x7e20_0280, op, controls, END];
        assert!(analyze(&graph(&words), 0).is_err());
    }
}

#[test]
fn sibling_is_still_unknown() {
    for (op, controls, name) in [
        (0x7224_22f9, 0x0606_2610, "V_MAX_F16"),
        (0x7e24_14f9, 0x0006_0610, "V_CVT_F16_F32"),
    ] {
        let init = [0x7e20_0280, 0x7e22_0280];
        let words = [
            init[0],
            init[1],
            op,
            controls,
            0x7e0c_16f9,
            0x0005_0612,
            END,
        ];
        let error = analyze(&graph(&words), 0).unwrap_err();
        assert_eq!(error, "observer", "{name}");
        let error = relift_gpu_amdgpu::lower::fast_aot::access(&graph(&words), 0).unwrap_err();
        assert!(error.contains(&format!("{name} live high half")), "{error}");
    }
}
