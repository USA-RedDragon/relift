use relift_gpu_amdgpu::lower::{NggMaskInput, NggMaskProof, ngg_wave64_masks};

fn run(
    code: &[u32],
    exec: u64,
    scc: Option<bool>,
    scalars: &[(u8, u32)],
    vectors: &[(u8, [u32; 64])],
) -> Result<NggMaskProof, &'static str> {
    let words = [code, &[0xbf810000]].concat();
    ngg_wave64_masks(
        &words,
        NggMaskInput {
            wave_index: 0,
            wave_count: 1,
            start: 0,
            end: code.len(),
            exec,
            scc,
            scalars,
            vectors,
            broadcast: None,
        },
    )
}

#[test]
fn scalar_reference_values_and_flags() {
    let hex = |s: &str| u64::from_str_radix(s, 16).unwrap();
    for line in include_str!("../src/lower/tx/structured/predicate_tests/scalar_vectors.tsv")
        .lines()
        .skip(1)
    {
        let fields: Vec<_> = line.split('\t').collect();
        let [_, raw, a, b, old, carry, result, flag] = fields[..] else {
            panic!("{line}")
        };
        let mut regs = Vec::new();
        for (base, x) in [(0, hex(a)), (2, hex(b)), (4, hex(old))] {
            regs.extend([(base, x as u32), (base + 1, (x >> 32) as u32)]);
        }
        let p = run(&[hex(raw) as u32], 0, Some(carry == "1"), &regs, &[])
            .unwrap_or_else(|e| panic!("{line}: {e}"));
        assert_eq!(p.scc(), Some(flag == "1"), "{line}");
        let expected = hex(if result == "-" { old } else { result });
        assert_eq!(p.scalar(4), Some(expected as u32), "{line}");
        assert_eq!(p.scalar(5), Some((expected >> 32) as u32), "{line}");
        assert_eq!(p.exec(), 0);
    }
}

#[test]
fn shifted_add_requires_agreement_on_carry() {
    for (op, x, y, word, scc) in [
        (0x97040200, 0x80000000, 0, 0, None),
        (0x97840200, 0x3fffffff, 4, 0, Some(true)),
        (0x98040200, 1, 2, 10, Some(false)),
        (0x98840200, 0xffffffff, 17, 1, Some(true)),
    ] {
        let regs = [(0, x), (2, y)];
        let p = run(&[op], 1, Some(true), &regs, &[]).unwrap();
        assert_eq!(p.scalar(4), Some(word));
        assert_eq!(p.scc(), scc, "shifted add carry disagreement");
        if scc.is_none() {
            let branch = run(&[op, 0xbf840000], 1, Some(true), &regs, &[]);
            assert_eq!(branch.err(), Some("NGG undefined SCC vote"));
        }
    }
}

#[test]
fn alias_shift_is_masked_before_writing_the_pair() {
    let p = run(&[0x8f80ff00, 97], 1, None, &[(0, 3), (1, 7)], &[]).unwrap();
    assert_eq!(p.scalar(0), Some(0));
    assert_eq!(p.scalar(1), Some(6), "shift count or aliased source lost");
    assert_eq!(p.scc(), Some(true));
    let p = run(
        &[0xbeea04ff, u32::MAX, 0xbefe046a, 0xbeff0381, 0xbe8003fc],
        0,
        None,
        &[],
        &[],
    )
    .unwrap();
    assert_eq!(p.vcc(), Some(0xffff_ffff));
    assert_eq!(p.exec(), 0x1_ffff_ffff);
    assert_eq!(p.scalar(0), Some(0));
}

#[test]
fn unknown_data_kills_stale_facts_but_only_decisions_stop() {
    let regs = [(0, 5), (1, 9)];
    let p = run(&[0x80000102, 0x85018081], 1, Some(true), &regs, &[]).unwrap();
    assert_eq!((p.scalar(0), p.scalar(1), p.scc()), (None, None, None));
    assert_eq!(
        run(&[0x80000102, 0xbf840000], 1, Some(true), &regs, &[]).err(),
        Some("NGG undefined SCC vote")
    );
    assert!(run(&[0xbefe0402], 1, None, &regs, &[]).is_err());
    assert!(run(&[0xbe810400], 1, None, &regs, &[]).is_err());
    let p = run(&[0x85000281], 1, Some(true), &regs, &[]).unwrap();
    assert_eq!(p.scalar(0), Some(1));
}

fn vop(op: u32, a: u32, b: u32, c: u32) -> [u32; 2] {
    [0xd4000000 | op << 16 | 2, a | b << 9 | c << 18]
}

#[test]
fn lane_arithmetic_snapshots_every_source_and_preserves_inactive_lanes() {
    let x = u32::MAX;
    for (op, a, b, c, want) in [
        (385, 5, 0, 0, 5),
        (439, 5, 0, 0, !5),
        (283, 6, 3, 0, 2),
        (284, 6, 3, 0, 7),
        (285, 6, 3, 0, 5),
        (278, 33, 8, 0, 4),
        (280, 33, x - 1, 0, x),
        (282, 33, 8, 0, 16),
        (293, x, 2, 0, 1),
        (294, 0, 1, 0, x),
        (295, 1, 0, 0, x),
        (895, x, 2, 0, 1),
        (886, 0, 1, 0, x),
        (361, x, 3, 0, x - 2),
        (362, x, 3, 0, 2),
        (364, x, 3, 0, x),
        (265, 0xffffff, 3, 0, x - 2),
        (266, 0xffffff, 3, 0, x),
        (267, x, 3, 0, 0x2fffffd),
        (268, x, 3, 0, 0),
        (376, 6, 3, 1, 4),
        (882, 6, 3, 8, 15),
        (881, 6, 3, 8, 10),
        (877, x, 3, 4, 6),
        (838, 3, 33, 5, 11),
        (839, 3, 5, 33, 16),
        (879, 3, 33, 5, 7),
        (328, 0x38, 35, 3, 7),
        (329, 0x38, 35, 3, x),
        (867, 3, 33, 0, 14),
        (330, 6, 3, 8, 10),
        (868, 7, x, 0, 2),
        (273, x, 1, 0, x),
        (274, x, 1, 0, 1),
        (275, x, 1, 0, 1),
        (276, x, 1, 0, x),
        (338, x, 1, 2, x),
        (339, x, 1, 2, 1),
        (341, x, 1, 2, 2),
        (342, x, 1, 2, x),
        (344, x, 1, 2, 1),
        (345, x, 1, 2, 2),
    ] {
        let unary = matches!(op, 385 | 439);
        let third = matches!(
            op,
            376 | 882 | 881 | 877 | 838 | 839 | 879 | 328..=330 | 338 | 339 | 341 | 342 | 344 | 345
        );
        let code = vop(
            op,
            258,
            if unary { 0 } else { 259 },
            if third { 260 } else { 0 },
        );
        let p = run(
            &code,
            1 << 63,
            Some(false),
            &[],
            &[(2, [a; 64]), (3, [b; 64]), (4, [c; 64])],
        )
        .unwrap_or_else(|e| panic!("{op}: {e}"));
        assert_eq!(p.vector(2, 63), Some(want), "{op}");
        assert_eq!(p.vector(2, 0), Some(a));
        assert_eq!(p.scc(), Some(false));
        assert_eq!(p.vcc(), None);
    }
}

#[test]
fn carry_reads_old_mask_and_replaces_both_halves() {
    let regs = [(106, 0), (107, 1 << 31)];
    let lanes = [(2, [u32::MAX; 64]), (3, [0; 64])];
    let exec = 1 | (1 << 63);
    for (op, a, b) in [(40, 258, 3), (41, 259, 3), (42, 259, 3)] {
        let code = [op << 25 | 2 << 17 | b << 9 | a];
        let p = run(&code, exec, None, &regs, &lanes).unwrap();
        assert_eq!(p.vcc(), Some(1 << 63));
        assert_eq!(p.vector(2, 63), Some(if op == 40 { 0 } else { u32::MAX }));
        assert_eq!(p.vector(2, 0), Some(if op == 40 { u32::MAX } else { 0 }));
        assert_eq!(p.vector(2, 1), Some(u32::MAX));
        let p = run(&code, 0, None, &[], &[]).unwrap();
        assert_eq!(p.vcc(), Some(0));
        assert_eq!(p.vector(2, 0), None);
    }
    for (op, a, b) in [(783, 258, 129), (784, 259, 129), (793, 129, 259)] {
        let mut code = vop(op, a, b, 0);
        code[0] |= 4 << 8;
        let p = run(&code, exec, None, &regs, &lanes).unwrap();
        assert_eq!((p.scalar(4), p.scalar(5)), (Some(1), Some(1 << 31)));
        assert_eq!(p.vcc(), Some(1 << 63));
        assert_eq!(p.vector(2, 0), Some(if op == 783 { 0 } else { u32::MAX }));
    }
}

#[test]
fn literal_and_mask_select_allow_an_unknown_unselected_word() {
    let code = [0x7e0402ff, 23, 0x02040503];
    let p = run(&code, 3, None, &[(106, 1), (107, 0)], &[]).unwrap();
    assert_eq!(p.vector(2, 0), Some(23));
    assert_eq!(p.vector(2, 1), None);
    let p = run(
        &vop(257, 258, 129, 4),
        1 << 63,
        None,
        &[(4, 0), (5, 1 << 31)],
        &[],
    )
    .unwrap();
    assert_eq!(p.vector(2, 63), Some(1));
    let [w, z] = vop(877, 255, 258, 255);
    let p = run(&[w, z, 9], 1, None, &[], &[(2, [7; 64])]).unwrap();
    assert_eq!(p.vector(2, 0), Some(25));
}

#[test]
fn controls_are_refused_even_when_no_lane_runs() {
    let [w, z] = vop(877, 258, 259, 260);
    for code in [
        [w | 256, z],
        [w | 0x8000, z],
        [w, z | 1 << 27],
        [w, z | 1 << 31],
    ] {
        assert_eq!(
            run(&code, 0, None, &[], &[]).err(),
            Some("NGG integer modifiers")
        );
    }
    for (src, why) in [(249, "NGG integer SDWA"), (250, "NGG integer DPP")] {
        assert_eq!(
            run(&[0x36040600 | src, 0x00070000], 0, None, &[], &[]).err(),
            Some(why)
        );
    }
    assert!(run(&vop(257, 258, 129, 5), 1, None, &[], &[]).is_err());
}
#[test]
fn paired_shifts_snapshot_overlapping_vgprs() {
    for (op, lo, hi) in [
        (767, 0, 2),
        (768, 0x40000000, 0),
        (769, 0xc0000000, u32::MAX),
    ] {
        let p = run(
            &vop(op, 255, 257, 0)
                .into_iter()
                .chain([97])
                .collect::<Vec<_>>(),
            2,
            None,
            &[],
            &[(1, [1; 64]), (2, [0x80000000; 64])],
        )
        .unwrap();
        assert_eq!((p.vector(2, 1), p.vector(3, 1)), (Some(lo), Some(hi)));
        assert_eq!((p.vector(2, 0), p.vector(3, 0)), (Some(0x80000000), None));
    }
    assert!(run(&vop(767, 129, 511, 0), 1, None, &[], &[]).is_err());
}

#[test]
fn logic_saves_old_exec_or_writes_the_new_mask() {
    for (op, want) in [
        (36, 2),
        (37, 7),
        (38, 5),
        (39, 4),
        (40, !1u64),
        (41, !2),
        (42, !7),
        (43, !5),
        (55, 1),
        (56, !4),
        (57, 1),
        (58, 4),
    ] {
        let p = run(&[0xbe840004 | op << 8], 3, None, &[(4, 6), (5, 0)], &[]).unwrap();
        let saved = if op >= 57 { want } else { 3 };
        assert_eq!(
            (p.scalar(4), p.scalar(5)),
            (Some(saved as u32), Some((saved >> 32) as u32))
        );
        assert_eq!(p.exec(), want);
        assert_eq!(p.scc(), Some(true));
    }
}

#[test]
fn explicit_carry_can_reuse_the_input_pair_but_not_an_unmeasured_word() {
    let regs = [(4, 1), (5, 0)];
    let mut code = vop(296, 258, 128, 4);
    code[0] |= 4 << 8;
    let p = run(&code, 3, None, &regs, &[(2, [u32::MAX; 64])]).unwrap();
    assert_eq!(p.scalar(4), Some(1));
    assert_eq!((p.vector(2, 0), p.vector(2, 1)), (Some(0), Some(u32::MAX)));
    let mut bad = vop(784, 4, 258, 0);
    bad[0] |= 4 << 8;
    assert_eq!(
        run(&bad, 3, None, &regs, &[]).err(),
        Some("NGG unpredictable mask overlap")
    );
    let mut allowed = vop(783, 4, 258, 0);
    allowed[0] |= 4 << 8;
    let p = run(&allowed, 1 << 63, None, &regs, &[(2, [u32::MAX; 64])]).unwrap();
    assert_eq!((p.scalar(4), p.scalar(5)), (Some(0), Some(1 << 31)));
}

#[test]
fn aliases_and_unknown_arithmetic_do_not_hide_pending_reads() {
    use relift_gpu_amdgpu::lower::ngg_smem::{Frozen, Reply, prove};
    for (dst, op) in [
        (8, 0x80000c08),
        (8, 0x8000080c),
        (8, 0x4a040408),
        (106, 0xbe8003fb),
    ] {
        let code = [
            0xf4040000 | dst << 6,
            0xfa000000,
            op,
            0xbf8cc07f,
            0xbf810000,
        ];
        let wave = NggMaskInput {
            wave_index: 0,
            wave_count: 1,
            start: 0,
            end: 4,
            exec: 1,
            scc: None,
            vectors: &[],
            scalars: &[(0, 0x400), (1, 0)],
            broadcast: None,
        };
        let answer = prove(
            &code,
            &[wave],
            Frozen {
                epoch: 1,
                version: 1,
            },
            |q| Reply::Exact(q.clone(), vec![3, 0]),
        );
        assert_eq!(answer.err(), Some("NGG SMEM unwaited"));
    }
}

#[test]
fn lane_access_uses_six_index_bits_and_special_destinations_need_bits() {
    let code = [vop(865, 129, 4, 0), vop(864, 258, 4, 0)].concat();
    let p = run(&code, 0, None, &[(4, 127)], &[]).unwrap();
    assert_eq!(p.vector(2, 63), Some(1));
    assert_eq!(p.vector(2, 31), None);
    assert_eq!(p.scalar(2), Some(1));
    assert!(run(&vop(864, 258, 2, 0), 0, None, &[(2, 0)], &[]).is_err());
    let p = run(
        &[0x7ed40502, 0x7ef80502],
        1 << 63,
        None,
        &[(107, 0)],
        &[(2, [9; 64])],
    )
    .unwrap();
    assert_eq!((p.vcc(), p.scalar(124)), (Some(9), Some(9)));
}

#[test]
fn literal_forms_cover_every_operand_and_high_condition_bits() {
    let p = run(
        &[0x360404ff, 0x7f, 0x7d8404ff, 5],
        1 << 63,
        None,
        &[],
        &[(2, [0x85; 64])],
    )
    .unwrap();
    assert_eq!(p.vector(2, 63), Some(5));
    assert_eq!(p.vcc(), Some(1 << 63));
    let p = run(&[0x91_84_81_ff, 0x80000000], 0, None, &[], &[]).unwrap();
    assert_eq!(
        (p.scalar(4), p.scalar(5)),
        (Some(0xc0000000), Some(u32::MAX))
    );
    let [w, z] = vop(877, 258, 255, 258);
    let p = run(&[w, z, 1], 1, None, &[], &[(2, [3; 64])]).unwrap();
    assert_eq!(p.vector(2, 0), Some(7));
}
#[test]
fn subwords_extend_before_sign_controls_and_merge_after_the_alu() {
    let vectors = [(1, [0x807f_fedc; 64]), (2, [0xaabb_ccdd; 64])];
    for (bits, want) in [
        (0x00000601, 0xdc),
        (0x00010601, 0xfe),
        (0x00020601, 0x7f),
        (0x00030601, 0x80),
        (0x00040601, 0xfedc),
        (0x00050601, 0x807f),
        (0x000b0601, 0xffffff80),
        (0x003b0601, 0xffffff80),
        (0x00260601, 0x007ffedc),
        (0x00160601, 0x007ffedc),
        (0x00060101, 0xdc00),
        (0x00060901, 0xffffdc00),
        (0x00061101, 0xaabbdcdd),
        (0x00061501, 0xfedcccdd),
        (0x00041401, 0xaabbfedc),
        (0x00860604, 17),
    ] {
        let p = run(&[0x7e0402f9, bits], 1 << 63, None, &[(4, 17)], &vectors).unwrap();
        assert_eq!(p.vector(2, 63), Some(want), "{bits:x}");
        assert_eq!(p.vector(2, 0), Some(0xaabbccdd));
    }
    for bits in [0x00060701, 0x00061e01, 0x00062601, 0x00460601] {
        assert!(run(&[0x7e0402f9, bits], 1, None, &[], &vectors).is_err());
    }
}

#[test]
fn sdwa_votes_shifts_and_selects_use_both_halves() {
    let regs = [(106, 0), (107, 0)];
    let vectors = [(1, [2; 64]), (7, [0x10001; 64])];
    let p = run(
        &[
            0x7d880ef9, 0x04068401, 0x34040ef9, 0x04060601, 0x02060ef9, 0x16060601,
        ],
        1 << 63,
        None,
        &regs,
        &vectors,
    )
    .unwrap();
    assert_eq!((p.scalar(4), p.scalar(5)), (Some(0), Some(1 << 31)));
    assert_eq!(p.vcc(), Some(0));
    assert_eq!(p.vector(2, 63), Some(4));
    assert_eq!(p.vector(3, 63), Some(2));
    let p = run(
        &[0x7d880ef9, 0x04060001, 0x02060ef9, 0x16060601],
        1 << 63,
        None,
        &regs,
        &vectors,
    )
    .unwrap();
    assert_eq!(p.vcc(), Some(1 << 63));
    assert_eq!(p.vector(3, 63), Some(0x80010001));
    let p = run(&[0x7da20ef9, 0x06040001], 1 << 63, None, &regs, &vectors).unwrap();
    assert_eq!(p.exec(), 1 << 63);
    let p = run(
        &[0x50040ef9, 0x06060601],
        1,
        None,
        &[(106, 1), (107, 0)],
        &[(1, [u32::MAX; 64]), (7, [0; 64])],
    )
    .unwrap();
    assert_eq!((p.vector(2, 0), p.vcc()), (Some(0), Some(1)));
    assert!(run(&[0x50040ef9, 0x06068401], 1, None, &regs, &vectors).is_err());
}

#[test]
fn negated_select_and_unavailable_lanes_do_not_leak_old_words() {
    let [w, z] = vop(257, 258, 259, 4);
    let p = run(
        &[w, z | 2 << 29],
        3,
        None,
        &[(4, 1), (5, 0)],
        &[(2, [9; 64]), (3, [1; 64])],
    )
    .unwrap();
    assert_eq!(
        (p.vector(2, 0), p.vector(2, 1)),
        (Some(0x80000001), Some(9))
    );
    let p = run(&[0x7e0402f9, 0x00061101], 1, None, &[], &[(1, [3; 64])]).unwrap();
    assert_eq!(p.vector(2, 0), None);
    let p = run(&[0x7e0402f9, 0x00060601], 1, None, &[], &[(2, [7; 64])]).unwrap();
    assert_eq!((p.vector(2, 0), p.vector(2, 1)), (None, Some(7)));
}

#[test]
fn float_writes_invalidate_only_their_outputs_and_cannot_steer() {
    let vectors = [(2, [7; 64]), (7, [1; 64])];
    let regs = [(106, 5), (107, 7), (4, 1), (5, 2)];
    for code in [
        &[0xd5410002, 0x04020502][..],
        &[0x10040f02],
        &[0xcc220002, 0x04180902],
        &[0x10040ef9, 0x06060602],
    ] {
        let p = run(code, 1, Some(true), &regs, &vectors).unwrap();
        assert_eq!((p.vector(2, 0), p.vector(2, 1)), (None, Some(7)));
        assert_eq!((p.scc(), p.vcc()), (Some(true), Some(0x700000005)));
    }
    let p = run(&[0x7c0c0ef9, 0x06068402], 1, None, &regs, &vectors).unwrap();
    assert_eq!((p.scalar(4), p.scalar(5)), (None, Some(0)));
    assert_eq!(p.vcc(), Some(0x700000005));
    let cmp = 0x7c060f02;
    assert_eq!(
        run(&[cmp, 0xbf860000], 1, None, &regs, &vectors).err(),
        Some("NGG undefined VCC vote")
    );
    assert_eq!(
        run(&[cmp, 0x02040f02], 1, None, &regs, &vectors).err(),
        Some("NGG undefined vector condition")
    );
    assert_eq!(
        run(&[0x7c3a0f02], 1, None, &regs, &vectors).err(),
        Some("NGG unknown float EXEC")
    );
    assert_eq!(
        run(&[0x7c3a0f02], 0, None, &regs, &vectors).unwrap().exec(),
        0
    );
}
#[test]
fn vector_pending_is_not_unknown_even_with_an_unknown_sibling_operand() {
    use relift_gpu_amdgpu::lower::{
        ngg_offen::{Reply, prove},
        ngg_smem::Frozen,
    };
    let wave = NggMaskInput {
        wave_index: 0,
        wave_count: 1,
        start: 0,
        end: 4,
        exec: 1,
        scc: None,
        vectors: &[(1, [4; 64])],
        scalars: &[(8, 0x100), (9, 0x10001), (10, 24), (11, 0x30000000)],
        broadcast: None,
    };
    let check = |code: &[u32]| {
        prove(
            code,
            &[wave],
            Frozen {
                epoch: 2,
                version: 9,
            },
            |_| panic!(),
            |q| Reply::Exact(q.clone(), 7),
        )
    };
    for op in [0x36040903, 0x36040881, 0x10040903] {
        assert_eq!(
            check(&[0xe0301000, 0x80020401, op, 0xbf8c3f70, 0xbf810000]).err(),
            Some("NGG OFFEN unwaited")
        );
    }
    let p = check(&[0xe0301000, 0x80020401, 0xbf8c3f70, 0x36040881, 0xbf810000]).unwrap();
    assert_eq!(p[0].vector(2, 0), Some(1));
}
