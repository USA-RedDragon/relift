use super::{PREFIX, TAIL, eval_wave, sample_wave};

#[test]
fn sampled_predicate_primitive_join_and_latch() {
    use super::super::facts;
    use crate::{Isa, cfg::Graph, regions};

    for users in [2, 3] {
        let mut options = super::options();
        options.user_sgprs = users;
        let copy = 0xbefc_0300 | users;
        let run = |body: &[u32]| {
            let words = [
                &[0x7e00_0280, 0x7e02_0280][..],
                body,
                &[0xf800_1c0f, 0x0100, 0xbf81_0000],
            ]
            .concat();
            let graph = Graph::decode(Isa::Ps5, &words).unwrap();
            let plan = regions::build(&graph).unwrap();
            facts::prove(&graph, &plan, &options, true, false, None).map_err(|e| e.to_string())
        };
        for dst in [2, 4] {
            let cmp = 0xd401_0000 | dst;
            let src = 0x0002_0300;
            let cases: &[&[u32]] = &[
                &[cmp, src, copy],
                &[0xbf06_8000, 0xbf85_0002, cmp, src, copy],
                &[
                    0xbe86_0385,
                    copy,
                    cmp,
                    src,
                    0x8086_8106,
                    0xbf07_8206,
                    0xbf85_fffa,
                ],
            ];
            for body in cases {
                let result = run(body);
                if dst == 2 {
                    assert!(
                        result
                            .unwrap_err()
                            .contains("primitive scalar overwrite before M0 copy")
                    );
                } else {
                    result.expect("disjoint mask keeps launch valid");
                }
            }
        }
    }
}

#[test]
fn sampled_predicate_ends_launch_word_only() {
    let mut narrow = PREFIX;
    narrow[5] = 0xbe9f_037e;
    narrow[6] = 0xbefe_091f;
    let mut tail = TAIL;
    tail[3] = 0xbefe_031f;
    for (wide, start, end) in [(false, narrow, tail), (true, PREFIX, TAIL)] {
        let cmp = [0xd401_0002, 0x20702];
        let select = [0xd501_0002, 0x000a_0702];
        let body = [cmp, select].concat();
        let copy = [0xbefc_0302];
        let run = |before: &[u32], after: &[u32]| {
            sample_wave(&[&start, before, &body, after, &end], wide)
        };
        run(&[], &[]).expect("predicate replaces dead primitive word");
        run(&copy, &[0xc808_0000, 0xc809_0001]).expect("M0 survives mask destination");
        for after in [&copy[..], &[0x7e04_0202], &[0xc808_0000, 0xc809_0001]] {
            assert!(run(&[], after).is_err());
        }
        assert!(run(&copy, &copy).is_err());
        if wide {
            for r in [2, 3] {
                let init = [0xbe80_0380 | r << 16];
                let alias = [cmp[0], 0x20600 | r];
                assert!(
                    sample_wave(&[&start, &init, &alias, &select, &end], wide)
                        .is_err_and(|e| e.contains("predicate aliases scalar input"))
                );
                assert!(run(&init, &[0x7e04_0200 | r]).is_err());
            }
        }
        let early = [0xd401_0008, 0x0001_0080];
        assert!(sample_wave(&[&start[..4], &early, &start[4..], &end], wide).is_err());
        for (a, b) in [(0x3f00_0000, 0x3f80_0000), (0x3f80_0000, 0x3f00_0000)] {
            assert_eq!(eval_wave(&body, a, b, wide, 1), 0x3f80_0000);
        }
    }
}
