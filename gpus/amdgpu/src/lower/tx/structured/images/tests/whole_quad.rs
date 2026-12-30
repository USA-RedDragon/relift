use super::{PREFIX, SAMPLE, TAIL, check};

const ZERO: [u32; 2] = [0xf09c0f08, SAMPLE[1]];

#[test]
fn exact_lod_preserves_the_entire_module() {
    let exact = [&PREFIX[..5], &PREFIX[7..], &ZERO, &TAIL[..1], &TAIL[2..]].concat();
    let whole = [&PREFIX[..], &ZERO, &TAIL].concat();
    let expected = check(&whole, &[[0, 8]]).unwrap();
    assert_eq!(
        check(&exact, &[[0, 8]]).expect("exact explicit LOD"),
        expected
    );
    let implicit = [&PREFIX[..5], &PREFIX[7..], &SAMPLE, &TAIL[..1], &TAIL[2..]].concat();
    assert!(
        check(&implicit, &[[0, 8]]).is_err_and(|e| e.to_string().contains("undefined helpers"))
    );
}

#[test]
fn helper_coordinates_must_reach_every_derivative() {
    let reference = check(&[&PREFIX[..], &SAMPLE, &TAIL].concat(), &[[0, 8]]).unwrap();
    for expand in [PREFIX[6], 0xbefe0a1e] {
        let body = [&PREFIX[..], &TAIL[1..2], &[expand], &SAMPLE, &TAIL].concat();
        assert_eq!(check(&body, &[[0, 8]]).unwrap(), reference);
        let stale = [
            &PREFIX[..],
            &TAIL[1..2],
            &PREFIX[7..8],
            &[expand],
            &SAMPLE,
            &TAIL,
        ]
        .concat();
        assert!(
            check(&stale, &[[0, 8]]).is_err_and(|e| e.to_string().contains("undefined helpers"))
        );
    }
    let delayed = [&PREFIX[..5], &[0x7e120280], &PREFIX[5..], &SAMPLE, &TAIL].concat();
    check(&delayed, &[[0, 8]]).unwrap();
    let clobbered = [
        &PREFIX[..],
        &TAIL[1..2],
        &[0xbe9f0380, 0xbefe0a1e],
        &SAMPLE,
        &TAIL,
    ]
    .concat();
    assert!(check(&clobbered, &[[0, 8]]).is_err());
}

#[test]
fn exact_image_modes_and_missing_helpers() {
    for code in [0u32, 1, 14, 32, 34, 35, 36, 37, 39, 64, 96] {
        let fetch = matches!(code, 0 | 1 | 14);
        let binding = [[0, if fetch { u32::MAX } else { 8 }]];
        let mut body: Vec<_> = (4..20).map(|r| 0x7e000280 | r << 17).collect();
        let mask = match code {
            14 | 96 => 3,
            64 => 1,
            _ => 15,
        };
        if matches!(code, 1 | 14) {
            body.push(if code == 1 { 0x7e1c0280 } else { 0x7e180280 });
        }
        body.extend([
            0xf0000008 | code << 18 | mask << 8,
            if fetch { 0x0002040c } else { 0x0082040c },
        ]);
        let whole = [&PREFIX[..7], &body, &TAIL].concat();
        let exact = [&PREFIX[..5], &body, &TAIL[..1], &TAIL[2..]].concat();
        let module = check(&whole, &binding).unwrap_or_else(|e| panic!("mode {code}: {e}"));
        let lowered = check(&exact, &binding);
        if matches!(code, 32 | 37 | 64 | 96) {
            assert!(
                lowered.is_err_and(|e| e.to_string().contains("undefined helpers")),
                "{code}"
            );
        } else {
            assert_eq!(lowered.unwrap(), module, "{code}");
        }
    }
}

#[test]
fn exact_cohort_loop_keeps_explicit_lod() {
    let counted = [
        0xbe860385, ZERO[0], ZERO[1], 0xbf8c0000, 0x80868106, 0xbf078206, 0xbf85fffa,
    ];
    let mut exact = [&PREFIX[..5], &PREFIX[7..], &counted, &TAIL[2..]].concat();
    check(&exact, &[[0, 8]]).expect("uniform explicit loop without helper expansion");
    let mut late = exact.clone();
    late.splice(11..11, [0xf4000500, 0xfa000030, 0xbf8cc07f]);
    *late.iter_mut().find(|w| **w == 0xbf85fffa).unwrap() = 0xbf85fff7;
    assert!(
        check(&late, &[[0, 8]]).is_err_and(|e| e.to_string().contains("cohorts: ")
            && e.to_string().matches("image loop scalar read").count() == 2)
    );
    exact[8] = SAMPLE[0];
    assert!(check(&exact, &[[0, 8]]).is_err_and(|e| e.to_string().contains("undefined helpers")));
}

#[test]
fn exact_cohort_meet_rejects_one_arm_stale_coordinates() {
    let branch = [0xbf068000, 0xbf850003, 0x87fe1e7e, 0x7e120280, 0xbefe0a1e];
    let mut code = [&PREFIX[..], &branch, &SAMPLE, &TAIL].concat();
    check(&code, &[[0, 8]]).expect("uniform cohort meet");
    code[PREFIX.len() + 3] = PREFIX[7];
    assert!(check(&code, &[[0, 8]]).is_err_and(|e| e.to_string().contains("undefined helpers")));
    code[PREFIX.len() + 4] = 0xbf800000;
    assert!(check(&code, &[[0, 8]]).is_err_and(|e| e.to_string().contains("ambiguous cohort")));
}

#[test]
fn exact_cohort_and_saveexec_preserves_whole_alias() {
    let switches = [0xbe9c241e, 0xbefe041c];
    let code = [&PREFIX[..], &switches, &SAMPLE, &TAIL].concat();
    let reference = [&PREFIX[..], &SAMPLE, &TAIL].concat();
    assert_eq!(
        check(&code, &[[0, 8]]).unwrap(),
        check(&reference, &[[0, 8]]).unwrap()
    );
}

#[test]
fn exact_gather_lz_requires_no_neighbor_coordinates() {
    for opcode in [71u32, 79, 87, 95] {
        let mut body: Vec<_> = (3..8).map(|r| 0x7e00_0280 | r << 17).collect();
        if opcode & 16 != 0 {
            body.extend([0x7e04_02ff, 0x0000_0101]);
        } else {
            body.push(0x7e04_0280);
        }
        body.extend([0xf000_0108 | opcode << 18, SAMPLE[1]]);
        let whole = [&PREFIX[..7], &body, &TAIL].concat();
        let exact = [&PREFIX[..5], &body, &TAIL[..1], &TAIL[2..]].concat();
        let reference = check(&whole, &[[0, 8]]).unwrap();
        let module = check(&exact, &[[0, 8]]).expect("exact level-zero gather");
        assert_eq!(module, reference);
        for mode in [0, 1, 4, 5, 6] {
            let mut bad = exact.clone();
            let index = 5 + body.len() - 2;
            bad[index] = (bad[index] & !(7 << 18)) | mode << 18;
            let error = check(&bad, &[[0, 8]]).unwrap_err();
            assert!(
                error
                    .to_string()
                    .contains("implicit derivatives with undefined helpers"),
                "{opcode} mode {mode}: {error}"
            );
        }
    }
}

#[test]
fn exact_gather_lz_does_not_define_neighbors() {
    let gather = [0xf11c_0108, SAMPLE[1], TAIL[0]];
    let permute = [0x7e08_02fa, 0xff08_b104];
    let whole = [&PREFIX[..], &gather, &permute, &TAIL].concat();
    check(&whole, &[[0, 8]]).unwrap();
    let exact = [
        &PREFIX[..],
        &TAIL[1..2],
        &gather,
        &PREFIX[6..7],
        &permute,
        &TAIL,
    ]
    .concat();
    assert!(
        check(&exact, &[[0, 8]]).is_err_and(|e| e.to_string().contains("DPP undefined helpers"))
    );
}
