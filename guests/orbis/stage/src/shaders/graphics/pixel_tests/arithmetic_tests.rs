use super::catalog_inputs;

const P1: u32 = 0xc800_0000;
const P2: u32 = P1 | 0x1_0001;
const MUL: u32 = 0x1000_0000;
const MAC: u32 = 0x3e00_0000;
const PACK: u32 = 0x5e00_0000;
const MAC_CLAMP: u32 = 0xd51f_8000;

const fn interp(op: u32, dst: u32, attr: u32, chan: u32) -> u32 {
    op | dst << 18 | attr << 10 | chan << 8
}

const fn vop2(op: u32, dst: u32, a: u32, b: u32) -> u32 {
    op | dst << 17 | b << 9 | 256 | a
}

const PROGRAM: [u32; 18] = [
    0xbefc_0304,
    interp(P1, 2, 0, 0),
    interp(P1, 3, 1, 1),
    interp(P1, 4, 2, 2),
    interp(P1, 0, 3, 3),
    interp(P2, 2, 0, 0),
    interp(P2, 4, 2, 2),
    interp(P2, 0, 3, 3),
    interp(P2, 3, 1, 1),
    vop2(MAC, 3, 2, 0),
    vop2(MUL, 1, 2, 0),
    MAC_CLAMP | 1,
    0x2_0903,
    vop2(PACK, 6, 1, 0),
    vop2(PACK, 7, 2, 4),
    0xf800_1c0f,
    0x0706,
    0xbf81_0000,
];

#[test]
fn scheduled_arithmetic_uses_exact_parameter_locations_and_clamp_keys() {
    for wave in [0, 0x8000] {
        for clamp in [0, 1 << 21] {
            let words = PROGRAM;
            let c =
                catalog_inputs(&words, 4, [2, 2, 4, 0xc0000 | clamp, 1 << 24, wave | 4]).unwrap();
            let (key, (_, spv)) = c.entries.first_key_value().unwrap();
            assert_eq!(key.mode, 0xc0000 | clamp);
            assert_eq!(
                key.requirements,
                (1 << 30) | 256 | 8192 | 0x20000 | (4 << 19) | (3 << 24)
            );
            for location in 0..4 {
                assert!(
                    spv.windows(4)
                        .any(|w| w[0] == 0x40047 && w[2..] == [30, location])
                );
            }
        }
    }
}

#[test]
fn structured_sdwa_keys_clamp_and_checks_masks() {
    let mut words = [
        0xbefc_0304,
        interp(P1, 2, 0, 0),
        interp(P2, 2, 0, 0),
        0x1006_04f9,
        0x0686_2600,
        0x7c08_04f9,
        0x0606_0003,
        0x0208_06f9,
        0x2606_0602,
        vop2(PACK, 5, 3, 4),
        0xf800_1c0f,
        0x0505,
        0xbf81_0000,
    ];
    for wave in [0, 0x8000] {
        for clamp in [0, 1 << 21] {
            let c = catalog_inputs(&words, 4, [2, 2, 4, 0xc0000 | clamp, 0, wave | 1]).unwrap();
            let (key, _) = c.entries.first_key_value().unwrap();
            assert_eq!(key.mode, 0xc0000 | clamp);
            assert_eq!(key.requirements, (1 << 30) | 256 | 8192 | (1 << 19));
        }
    }
    for (at, bad, reason) in [
        (4, 0x0686_2604, "undefined or wave-dependent operand"),
        (6, 0x0606_8803, "SDWA compare mask"),
        (8, 0x2606_0607, "undefined or wave-dependent operand"),
    ] {
        let old = std::mem::replace(&mut words[at], bad);
        let err = catalog_inputs(&words, 4, [2, 2, 4, 0xc0000, 0, 1])
            .err()
            .unwrap();
        assert!(err.contains(reason), "{err}");
        words[at] = old;
    }
    for (at, dst, reason) in [(2, 2, "unmatched interpolation"), (10, 5, "defined PKRTZ")] {
        let mut changed = words.to_vec();
        changed.splice(at..at, [0x7e00_02f9 | dst << 17, 0x0086_0600]);
        let err = catalog_inputs(&changed, 4, [2, 2, 4, 0xc0000, 0, 1])
            .err()
            .unwrap();
        assert!(err.contains(reason), "{err}");
    }
}

#[test]
fn structured_sdwa_reuses_only_dead_center_inputs() {
    let words = [
        0xbefc_0304,
        interp(P1, 0, 0, 0),
        interp(P2, 0, 0, 0),
        0xbe80_03f2,
        0x1002_00f9,
        0x0686_2600,
        vop2(PACK, 0, 0, 1),
        0xf800_1c0f,
        0,
        0xbf81_0000,
    ];
    let build = |w: &[u32]| catalog_inputs(w, 4, [2, 2, 4, 0xc0000, 0, 1]);
    build(&words).expect("reused center inputs");
    for (at, extra) in [
        (2, vec![interp(P1, 3, 0, 1)]),
        (2, vec![0x7e02_02f2]),
        (3, vec![0xbe84_03f2]),
        (1, vec![0xbf06_8080, 0xbf85_0001, 0x7e00_02f2]),
    ] {
        let mut changed = words.to_vec();
        changed.splice(at..at, extra);
        assert!(build(&changed).is_err());
    }
}

#[test]
fn launch_unused_slots_keep_the_same_arithmetic() {
    let base = catalog_inputs(&PROGRAM, 4, [2, 2, 4, 0xc0000, 0, 4]).unwrap();
    for addr in [0x302, 0x1002, 0x2b02, 0x2702, 0x2302, 0x22] {
        for ena in [2, addr] {
            let row = catalog_inputs(&PROGRAM, 4, [ena, addr, 4, 0xc0000, 1 << 24, 4]).unwrap();
            assert!(base.entries.values().eq(row.entries.values()));
        }
    }
}

#[test]
fn arithmetic_launch_rejects_other_inputs_modes_formats_and_counts() {
    let words = PROGRAM;
    for (format, fields) in [
        (9, [2, 2, 4, 0xc0000, 0, 4]),
        (4, [2, 3, 4, 0xc0000, 0, 4]),
        (4, [0x302, 0x102, 4, 0xc0000, 0, 4]),
        (4, [2, 2, 4, 0xc1000, 0, 4]),
        (4, [2, 2, 4, 0xc0000, 1 << 23, 4]),
        (4, [2, 2, 4, 0xc0000, 0, 3]),
        (4, [2, 2, 4, 0xc0000, 0, 32]),
    ] {
        assert!(
            catalog_inputs(&words, format, fields).is_err(),
            "{fields:x?}"
        );
    }
    assert!(catalog_inputs(&words, 4, [2, 2, 4, 0xc0000, 0, 31]).is_ok());
    let mut high_attr = words;
    for attr in [30, 31] {
        high_attr[4] = interp(P1, 0, attr, 3);
        high_attr[7] = interp(P2, 0, attr, 3);
        let build = catalog_inputs(&high_attr, 4, [2, 2, 4, 0xc0000, 0, 31]);
        if attr == 30 {
            let c = build.unwrap();
            assert_eq!(
                (c.entries.first_key_value().unwrap().0.requirements >> 24) & 31,
                30
            );
        } else {
            assert!(build.err().unwrap().contains("arithmetic pixel parameter"));
        }
    }
}

#[test]
fn arithmetic_needs_no_clamp_key_when_no_mac_saturates() {
    for declared in [1, 2] {
        let mut words = PROGRAM;
        words[11] &= !(1 << 15);
        for (first, second, dst, attr, chan) in
            [(2, 8, 3, declared - 1, 1), (3, 6, 4, 0, 2), (4, 7, 0, 0, 3)]
        {
            words[first] = interp(P1, dst, attr, chan);
            words[second] = interp(P2, dst, attr, chan);
        }
        let build = |clamp| {
            catalog_inputs(&words, 4, [2, 2, 4, 0xc0000 | clamp, 1 << 24, declared]).unwrap()
        };
        let off = build(0u32);
        let on = build(1 << 21);
        let (key, (_, spv)) = off.entries.first_key_value().unwrap();
        assert_eq!(key.mode, 0xc0000);
        assert_eq!(key.requirements & 8192, 0);
        assert_eq!(key.requirements & 0x20000 != 0, declared == 2);
        assert_eq!(on.entries.first_key_value().unwrap().1.1, *spv);
    }
}

#[test]
fn arithmetic_checks_live_barycentrics_and_interpolation_pairs() {
    let build = |words: &[u32]| catalog_inputs(words, 4, [2, 2, 4, 0xc0000, 0, 4]);
    let words = PROGRAM;
    for (at, bad, diagnostic) in [
        (1, interp(P1, 0, 0, 0), "center I/J"),
        (1, interp(P1, 1, 0, 0), "overwrites J"),
        (5, interp(P2, 2, 0, 1), "matching P1"),
        (5, interp(P2, 8, 0, 0), "matching P1"),
        (5, interp(P2, 2, 0, 0) ^ 1, "center I/J"),
    ] {
        let mut bad_words = words;
        bad_words[at] = bad;
        assert!(build(&bad_words).err().unwrap().contains(diagnostic));
    }
    let mut last_j = words;
    last_j[2] = interp(P1, 1, 1, 1);
    last_j[8] = interp(P2, 1, 1, 1);
    assert!(build(&last_j).is_err());
}

#[test]
fn arithmetic_proves_operands_modifiers_and_terminal_packing() {
    let words = PROGRAM;
    for (at, bad, diagnostic) in [
        (9, vop2(MAC, 31, 2, 0), "undefined VGPR"),
        (10, vop2(MUL, 5, 2, 0) ^ 256, "undefined VGPR"),
        (10, vop2(MUL, 5, 31, 0), "undefined VGPR"),
        (10, 0xbf82_0000, "unsupported S_BRANCH"),
        (11, MAC_CLAMP | 1 | (1 << 8), "modifiers"),
        (12, 0x2_0903 | (1 << 29), "modifiers"),
        (12, 0x2_0903 ^ 256, "scalar source"),
        (13, vop2(PACK, 6, 31, 0), "undefined VGPR"),
        (14, vop2(PACK, 7, 6, 4), "undefined VGPR"),
        (15, 0xf800_140f, "packed MRT0"),
        (15, 0xf800_0c0f, "packed MRT0"),
        (15, 0xf800_1c1f, "packed MRT0"),
        (16, 0x0106, "PKRTZ pairs"),
    ] {
        let mut candidate = words;
        candidate[at] = bad;
        let err = catalog_inputs(&candidate, 4, [2, 2, 4, 0xc0000, 0, 4])
            .err()
            .unwrap();
        assert!(err.contains(diagnostic), "{at}: {err}");
    }
}
