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

#[test]
fn sibling_is_still_unknown() {
    for (op, controls, name) in [
        (0x7224_22f9, 0x0606_2610, "V_MAX_F16"),
        (0x7e24_14f9, 0x0006_0610, "V_CVT_F16_F32"),
    ] {
        let init = [0x7e20_0280, 0x7e22_0280];
        let words = [init[0], init[1], op, controls, 0x7e0c_16f9, 0x0005_0612, END];
        let error = analyze(&graph(&words), 0).unwrap_err();
        assert_eq!(error, "observer", "{name}");
        let error = relift_gpu_amdgpu::lower::fast_aot::access(&graph(&words), 0).unwrap_err();
        assert!(error.contains(&format!("{name} live high half")), "{error}");
    }
}
