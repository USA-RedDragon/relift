use super::{PREFIX, SELECT, TAIL, eval, options, sample};

#[test]
fn sampled_alias_reads_either_old_word() {
    for (opcode, expected) in [
        (193, 0xffff_fe00u32),
        (194, 0x100),
        (195, 0xffff_ff00),
        (196, 0xff),
        (197, 0xffff_feff),
        (198, 0x1ff),
        (131, 0xffff_ff00),
        (3, 0xffff_ff00),
        (13, 0xffff_feff),
    ] {
        let base = if opcode < 16 { 0x3f80_0020 } else { 32 };
        let scalar = base | 8;
        for half in [0, 1] {
            let s = 24 + half;
            let vcc = 106 + half;
            let init = |d: u32| 0xbe80_03ff | (d << 16);
            let vopc = 0x7c00_0600 | opcode << 17;
            let select = [0xd501_0002, 0x0062_0702];
            let cases: &[&[u32]] = &[
                &[init(vcc), scalar, vopc | vcc, SELECT],
                &[
                    init(s),
                    scalar,
                    0xd400_0018 | opcode << 16,
                    0x20600 | s,
                    select[0],
                    select[1],
                ],
                &[
                    init(s),
                    scalar,
                    vopc | 249,
                    0x0686_9800 | s,
                    select[0],
                    select[1],
                ],
            ];
            for code in cases {
                sample(&[&PREFIX, code, &TAIL]).expect("sampled old scalar word");
                let mut mask = 0;
                for lane in 0..32 {
                    let rhs = base | lane;
                    match eval(code, 0, rhs) {
                        0 => (),
                        x if x == rhs => mask |= 1u32 << lane,
                        x => panic!("unexpected select {x:x}"),
                    }
                }
                assert_eq!(mask, expected, "gfx1036 c34f5a55ae {code:x?}");
            }
        }
    }
}

#[test]
fn sampled_alias_requires_full_unmodified_scalar_first() {
    let init = 0xbe98_0380;
    assert!(sample(&[&PREFIX, &[init, 0xd403_8018, 0x20618], &TAIL]).is_err());
    for code in [
        &[0xd403_0118, 0x20618][..],
        &[0xd403_0018, 0x2002_0618],
        &[0xd403_0018, 0x3103],
        &[0xd403_0018, 0x10018],
        &[0xd403_0018, 24],
        &[0x7c06_06f9, 0x0685_9818],
        &[0x7c06_06f9, 0x0696_9818],
        &[0xbeea_0380, 0x7c06_06f9, 0x0686_006a],
        &[0xd402_0018, 0x20618],
        &[0xbeea_0380, 0xd403_006a, 0x2066a],
        &[0xbeea_0380, 0x7c1a_d4f9, 0x8686_0180],
    ] {
        let result = sample(&[&PREFIX, &[init], code, &TAIL]);
        assert!(
            result.is_err_and(|e| e.contains("predicate aliases scalar input")),
            "{code:x?}"
        );
    }
}

#[test]
fn sampled_alias_versions_and_waits() {
    use super::super::facts;
    use crate::{Isa, cfg::Graph, regions};

    let run = |body: &[u32]| {
        let code = [
            &[0x7e00_0280, 0x7e02_0280][..],
            body,
            &[0xf800_1c0f, 0x0100, 0xbf81_0000],
        ]
        .concat();
        let graph = Graph::decode(Isa::Ps5, &code).unwrap();
        let plan = regions::build(&graph).unwrap();
        facts::prove(&graph, &plan, &options(), true, false, None).map_err(|e| e.to_string())
    };
    let low = 0xbeea_0380;
    let high = 0xbeeb_0380;
    let cmp = 0x7c06_026a;
    let select = 0x0200_0300;
    run(&[low, cmp, select]).unwrap();
    run(&[low, cmp, low, cmp, select]).unwrap();
    for init in [low, high] {
        assert!(run(&[low, cmp, init, select]).is_err_and(|e| e.contains("undefined predicate")));
    }
    for read in [0x7e00_026a, 0x7e00_026b] {
        assert!(run(&[low, high, cmp, read]).is_err());
    }
    assert!(run(&[low, cmp, cmp]).is_err());
    assert!(run(&[0xbf06_8000, 0xbf85_0001, low, cmp]).is_err());
    run(&[low, 0xbf06_8000, 0xbf85_0001, low, cmp]).unwrap();
    let load_high = 0xf400_1ac0;
    let offset = 0xfa00_0000;
    assert!(run(&[low, load_high, offset, cmp]).is_err_and(|e| e.contains("overlaps pending")));
    run(&[low, load_high, offset, 0xbf8c_c07f, cmp]).unwrap();
}

#[test]
fn sampled_alias_narrow_keeps_the_adjacent_word() {
    let mut prefix = PREFIX;
    prefix[5] = 0xbe9e_037e;
    prefix[6] = 0xbefe_091e;
    let mut tail = TAIL;
    tail[3] = 0xbefe_031e;
    let run = |src| {
        let code = [
            0xbeea_0380,
            0xbeeb_0380,
            0x7c04_066a,
            SELECT,
            0x7e04_0200 | src,
        ];
        super::sample_wave(&[&prefix, &code, &tail], false)
    };
    run(107u32).expect("Wave32 compare writes only the low word");
    assert!(run(106).is_err());
}

/// gfx1036, 2026-12-30, capture sd{0,1}-{0..8}.raw (log ae4eaca4b6f5d7a5).
/// Each block records sixteen RHS words and ten alias masks. A set bit means
/// both words equalled EXEC rather than zero, full then split (55555555:aaaaaaaa).
#[test]
fn sampled_neq_captured_predicates() {
    let codes: Vec<_> = (128..=208).chain(240..=248).collect();
    let mut rows = include_str!("gfx1036-neq.txt").lines();
    for sd in [0, 0xea00] {
        for block in codes.as_chunks::<10>().0 {
            let row: Vec<_> = rows
                .next()
                .unwrap()
                .split_whitespace()
                .map(|word| u32::from_str_radix(word, 16).unwrap())
                .collect();
            assert_eq!(row.len(), 26);
            for (&src, &mask) in block.iter().zip(&row[16..]) {
                let cmp = [0x7c1a_d4f9, 0x8686_0000 | sd | src];
                sample(&[&PREFIX, &[0xbeea_0380], &cmp, &[SELECT], &TAIL]).unwrap();
                for (bit, &rhs) in row[..16].iter().enumerate() {
                    let code = [0xbeea_03ff, rhs, cmp[0], cmp[1], SELECT];
                    let got = eval(&code, 0, 1);
                    assert_eq!(got, mask >> bit & 1, "full {code:x?}");
                    assert_eq!(got, mask >> (bit + 16) & 1, "split {code:x?}");
                }
            }
        }
    }
    assert!(rows.next().is_none());
}

#[test]
fn sampled_neq_only_measured_aliases() {
    use crate::lower::valu::sampled_sdwa_alias;
    use crate::{Decode, Isa};

    let cmp = 0x7c1a_d4f9;
    let init = [0xbeea_0380, 0xbeeb_0380, 0xbe98_0380];
    for z in [0x8686_0080, 0x8686_ea80] {
        let i = Isa::Ps5.decode(&[cmp, z]).unwrap();
        assert_eq!(sampled_sdwa_alias(&i, 106, false), Err("Wave32"));
        let other = Isa::Gfx10_3.decode(&[cmp, z]).unwrap();
        assert_eq!(sampled_sdwa_alias(&other, 106, true), Err("encoding"));
        let other = Isa::Ps5.decode(&[0x7c1a_30f9, z]).unwrap();
        assert_eq!(sampled_sdwa_alias(&other, 106, true), Err("other SRC1"));
        let run = |body: &[u32]| sample(&[&PREFIX, &init, body, &TAIL]);
        run(&[cmp, z, SELECT]).unwrap();
        for read in [0x7e04_026a, 0x7e04_026b] {
            assert!(run(&[cmp, z, SELECT, read]).is_err());
        }
        assert!(run(&[cmp, z, cmp, z]).is_err());
        for (w, control, reason) in [
            (cmp, z ^ 0x98, "non-inline SRC0"),
            (cmp + 512, z, "VCC_HI"),
            (cmp ^ (1 << 17), z, "opcode"),
            (cmp, z ^ (3 << 16), "selectors"),
            (cmp, z ^ (3 << 24), "selectors"),
            (cmp, z | (1 << 20), "modifiers"),
            (cmp, z | (1 << 29), "modifiers"),
            (0x7c1a_30f9, 0x8686_9880, "destination"),
        ] {
            let error = run(&[w, control]).unwrap_err();
            assert!(error.contains(reason), "{w:x} {control:x}: {error}");
        }
    }
}
