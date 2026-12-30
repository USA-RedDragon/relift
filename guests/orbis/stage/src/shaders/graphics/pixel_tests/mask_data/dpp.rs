use super::{CENTER, catalog_inputs, sample};

#[test]
fn sampled_dpp_quad_requires_device_support() {
    for wide in [false, true] {
        let (plain, ordinary) = sample(&[0x7e08_0304], wide).unwrap();
        assert_eq!(plain & 2048, 0);
        assert!(!ordinary.contains(&(0x60000 | 365)));
        for op in [
            [0x7e08_02fa, 0xff08_b104],
            [0x7e08_02e9, 0xde54_c104],
            [0x7e08_02ea, 0xde54_c104],
            [0x0808_0afa, 0xff3c_5504],
            [0x0808_0ae9, 0xde54_c104],
        ] {
            let (flags, spv) = sample(&op, wide).expect("sampled DPP quad after VM wait");
            assert_eq!(flags, plain | 2048);
            assert_eq!(spv.iter().filter(|&&w| w == 0x60000 | 365).count(), 12);
            for mode in [5088, 5089, 6023] {
                assert!(spv.windows(3).any(|w| w[0] == 0x30010 && w[2] == mode));
            }
        }
    }
}

#[test]
fn sampled_dpp_reentered_cohort_requires_all_helper_inputs() {
    let restore = 0xbefe_041e;
    let expand = 0xbefe_0a7e;
    let mov = 0x7e08_02fa;
    let map = 0xff08_b104;
    let expected = sample(&[mov, map], true).unwrap();
    let reentered =
        sample(&[restore, expand, mov, map], true).expect("DPP after full re-expansion");
    assert_eq!(reentered, expected);
    for (clobber, alu, control) in [
        (0x7e08_0280, mov, map),
        (0x7e0a_0280, 0x0808_0afa, map),
        (0x7e08_0280, 0x5608_0afa, 0xff08_b106),
    ] {
        let reason = sample(&[restore, clobber, expand, alu, control], true).unwrap_err();
        assert!(reason.contains("DPP undefined helpers"), "{reason}");
    }
    let reason = sample(&[restore, mov, map, expand], true).unwrap_err();
    assert!(reason.contains("DPP requires full WQM"), "{reason}");
}

#[test]
fn sampled_dpp_near_misses() {
    for (word, control, refusal) in [
        (0x7e08_02fa, 0xff09_0104, "row shift"),
        (0x7e08_02fa, 0xff09_2104, "row rotate"),
        (0x7e08_02fa, 0xff09_4004, "row mirror"),
        (0x7e08_02fa, 0xff09_5104, "row broadcast"),
        (0x7e08_02fa, 0xff09_6304, "row xmask"),
        (0x7e08_02fa, 0xff0a_b104, "reserved bit"),
        (0x7e08_02fa, 0x3f08_b104, "wave row mask"),
        (0x7e08_02fa, 0xf708_b104, "wave bank mask"),
        (0x7e08_02fa, 0xff18_b104, "modifier requires FP32"),
        (0x7e08_02fa, 0xff48_b104, "modifier requires FP32"),
        (0x4a08_0afa, 0xff18_b104, "modifier requires FP32"),
        (0x7e08_02e9, 0x4c14_c104, "cross-quad"),
        (0x7e08_02ea, 0xfac4_c104, "wave quad parity"),
    ] {
        let reason = sample(&[word, control], true).unwrap_err();
        assert!(reason.contains(refusal), "{reason} expected {refusal}");
    }
    sample(&[0x7e08_02fa, 0x3f08_b104], false).unwrap();
    for op in [
        [0x7e08_02fa, 0xff08_b10a],
        [0x0808_14fa, 0xff08_b104],
        [0x5614_0afa, 0xff08_b104],
        [0x0208_0afa, 0xff08_b104],
        [0x7e14_02fa, 0xf008_b104],
    ] {
        assert!(sample(&op, true).is_err());
    }
}

#[test]
fn sampled_dpp_reuses_position_and_refuses_narrow_exec() {
    let mut code = CENTER.to_vec();
    let op = [0x7e08_02fa, 0xff00_b104];
    code.splice(15..15, op);
    let c = catalog_inputs(&code, 4, [0x302, 0x302, 2, 0xc0000, 0, 1]).unwrap();
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_ne!(key.requirements & 2048, 0);
    assert_eq!(
        spv.windows(4)
            .filter(|w| w[0] == 0x40047 && w[2..] == [11, 15])
            .count(),
        1
    );
    for site in [7, 14, 16] {
        let mut code = CENTER.to_vec();
        code.splice(site..site, op);
        assert!(catalog_inputs(&code, 4, [2, 2, 2, 0xc0000, 0, 1]).is_err());
    }
}
