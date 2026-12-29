mod compute;
mod vertex_tables;
use relift_gpu_amdgpu::{Decode, Isa, cfg::Layout};

#[test]
fn checked_targets_use_next_word_and_instruction_boundaries() {
    let program = Isa::Ps5
        .decode_all(&[0xbf820002, 0x7e0002ff, 0, 0xbf82fffc, 0xbf820000])
        .unwrap();
    let map = Layout::new(&program).unwrap();
    assert_eq!(map.target(0), Some(2));
    assert_eq!(map.target(2), Some(0));
    assert_eq!(map.target(3), Some(program.len()));
    assert_eq!(map.target(1), None);
    assert_eq!(map.target(program.len()), None);
    for displacement in [1, 5, 0xffff, 0xfffe, 0x8000, 0x7fff] {
        let mut p = program.clone();
        p[0] = Isa::Ps5.decode(&[0xbf820000 | displacement]).unwrap();
        let target = Layout::new(&p).unwrap().target(0);
        assert_eq!(target, (displacement == 0xffff).then_some(0));
    }
}
use relift_gpu_amdgpu::cfg::{Error, Flow, Graph, Shape};

const END: u32 = 0xbf810000;
const JUMP: u32 = 0xbf820000;
const COND: u32 = 0xbf840000;
const LITERAL: u32 = 0x7e0002ff;

#[test]
fn reachable_loop_has_two_real_nodes() {
    let g = Graph::decode(Isa::Ps5, &[COND | 0xffff, END]).unwrap();
    assert_eq!(g.nodes.len(), 2);
    assert_eq!(
        g.nodes[0].flow,
        Flow::Branch {
            taken: 0,
            fallthrough: 1
        }
    );
    assert_eq!(g.nodes[1].flow, Flow::End);
    assert_eq!(g.shape, Shape::ReducibleLoop);
}

#[test]
fn signed_edges_are_not_always_cycles() {
    let g = Graph::decode(Isa::Gfx10_3, &[JUMP | 3, END, LITERAL, 0, JUMP | 0xfffc]).unwrap();
    assert_eq!(g.shape, Shape::Acyclic);
    assert_eq!(
        g.nodes.iter().map(|n| n.word).collect::<Vec<_>>(),
        [0, 1, 4]
    );
    assert_eq!(g.nodes[0].flow, Flow::Jump(2));
    assert_eq!(g.nodes[2].flow, Flow::Jump(1));
    let g = Graph::decode(Isa::Ps5, &[LITERAL, 0, COND | 0xfffd, END]).unwrap();
    assert_eq!(g.nodes[0].flow, Flow::Next(1));
    assert_eq!(g.nodes[1].flow.successors().collect::<Vec<_>>(), [0, 2]);
    assert_eq!(g.shape, Shape::ReducibleLoop);
}

#[test]
fn multiple_entries_to_an_inner_cycle_are_irreducible() {
    for (program, shape) in [
        (
            [COND | 1, JUMP, COND | 0xfffe, COND | 0xfffc, END],
            Shape::Irreducible,
        ),
        (
            [JUMP, JUMP, COND | 0xfffe, COND | 0xfffc, END],
            Shape::ReducibleLoop,
        ),
    ] {
        assert_eq!(Graph::decode(Isa::Ps5, &program).unwrap().shape, shape);
    }
}

#[test]
fn bad_targets_are_refused_in_both_discovery_orders() {
    for words in [
        &[][..],
        &[JUMP],
        &[JUMP | 0xfffe],
        &[COND | 1, LITERAL, END],
        &[JUMP | 1, LITERAL, COND | 0xfffe, END],
        &[COND | 2, END],
    ] {
        assert_eq!(
            Graph::decode(Isa::Ps5, words).unwrap_err(),
            Error::BadTarget
        );
    }
    assert!(matches!(
        Graph::decode(Isa::Ps5, &[LITERAL]),
        Err(Error::Decode(_))
    ));
}

#[test]
fn fragments_distinguish_unresolved_transfers() {
    for (word, flow) in [(0xbe802008, Flow::SetPc), (0xbe902108, Flow::SwapPc)] {
        assert_eq!(
            Graph::decode(Isa::Ps5, &[word]).unwrap_err(),
            Error::Indirect
        );
        let g = Graph::decode_fragment(Isa::Ps5, &[word, END]).unwrap();
        assert_eq!(g.nodes.len(), 1);
        assert_eq!(g.nodes[0].flow, flow);
        assert_eq!(flow.successors().next(), None);
    }
}
#[test]
fn no_inferred_fallthrough_through_unmodelled_control() {
    for op in [0xbf8d0001, 0xbf910001, 0xbf920000, 0xbf9f0000] {
        assert_eq!(
            Graph::decode_fragment(Isa::Gfx10_3, &[op, END]).unwrap_err(),
            Error::UnsupportedControl
        );
    }
}
use relift_gpu_amdgpu::cfg::{
    Definition::{Ambiguous, Entry, Unknown, Write},
    Definitions,
    Slot::{Scalar, Scc},
};

#[test]
fn descriptor_overwrites_only_the_selected_word() {
    for offset in [106, 107] {
        let g = Graph::decode(
            Isa::Ps5,
            &[
                0xbeea0408,
                0xf4080400,
                offset << 25,
                0xbf8cc07f,
                0xbf060c08,
                0x8513ff13,
                0x12345678,
                0xe0080010,
                0x00040a14 | (offset << 24),
                END,
            ],
        )
        .unwrap();
        let d = Definitions::analyze(&g).unwrap();
        assert_eq!(
            d.before(1, Scalar(offset as u8)),
            Write {
                node: 0,
                word: (offset - 106) as u8
            }
        );
        assert_eq!(d.before(1, Scalar(0)), Entry);
        assert_eq!(
            d.before(5, Scalar(offset as u8)),
            d.before(1, Scalar(offset as u8))
        );
        assert_eq!(d.before(4, Scc), Write { node: 3, word: 0 });
        assert_eq!(d.before(4, Scalar(19)), Write { node: 1, word: 3 });
        for word in 0..3 {
            assert_eq!(d.before(5, Scalar(16 + word)), Write { node: 1, word });
        }
        assert_eq!(d.before(5, Scalar(19)), Write { node: 4, word: 0 });
        assert_eq!(d.before(6, Scc), d.before(4, Scc));
        assert_eq!(d.before(6, Scalar(16)), d.before(5, Scalar(16)));
    }
}

#[test]
fn joins_compare_each_word_and_ignore_source_order() {
    let g = Graph::decode(
        Isa::Ps5,
        &[0xbe900408, COND | 2, 0xbe910308, JUMP | 1, JUMP, END],
    )
    .unwrap();
    let d = Definitions::analyze(&g).unwrap();
    assert_eq!(d.predecessors(5), &[3, 4]);
    assert_eq!(d.before(5, Scalar(16)), Write { node: 0, word: 0 });
    assert_eq!(d.before(5, Scalar(17)), Ambiguous);
    assert_eq!(d.before(5, Scalar(18)), Entry);
    let g = Graph::decode(Isa::Ps5, &[JUMP | 1, END, 0xbe900308, JUMP | 0xfffd]).unwrap();
    let d = Definitions::analyze(&g).unwrap();
    assert_eq!(d.before(1, Scalar(16)), Write { node: 2, word: 0 });
    let g = Graph::decode(Isa::Ps5, &[COND, END]).unwrap();
    assert_eq!(Definitions::analyze(&g).unwrap().predecessors(1), &[0]);
    assert!(
        Definitions::analyze(&Graph::decode(Isa::Ps5, &[COND | 0xffff, END]).unwrap()).is_none()
    );
}

#[test]
fn scalar_writes_distinguish_scc_and_pair_overlap() {
    for (op, pair, scc) in [
        (0x85900c08, true, false),
        (0x94900c08, true, true),
        (0x90900c08, true, true),
        (0x81900c08, false, true),
        (0x98900c08, false, true),
        (0x87100c08, false, true),
        (0x93900c08, false, true),
    ] {
        let g = Graph::decode(Isa::Ps5, &[op, END]).unwrap();
        let d = Definitions::analyze(&g).unwrap();
        assert_eq!(d.before(1, Scalar(16)), Write { node: 0, word: 0 });
        assert_eq!(
            d.before(1, Scalar(17)),
            if pair {
                Write { node: 0, word: 1 }
            } else {
                Entry
            }
        );
        assert_eq!(
            d.before(1, Scc),
            if scc {
                Write { node: 0, word: 0 }
            } else {
                Entry
            }
        );
    }
}

#[test]
fn unsafe_writes_never_preserve_a_false_unique_definition() {
    let g = Graph::decode(
        Isa::Ps5,
        &[
            0xbe900408, 0xbe903008, 0xbe900308, 0x7c040f02, 0x7c240f02, END,
        ],
    )
    .unwrap();
    let d = Definitions::analyze(&g).unwrap();
    assert_eq!(d.before(2, Scalar(16)), Unknown);
    assert_eq!(d.before(3, Scalar(16)), Write { node: 2, word: 0 });
    assert_eq!(d.before(3, Scalar(17)), Unknown);
    for r in [106, 107] {
        assert_eq!(d.before(4, Scalar(r)), Unknown);
    }
    for r in [126, 127] {
        assert_eq!(d.before(5, Scalar(r)), Unknown);
    }
    assert_eq!(d.before(9, Scc), Unknown);
    assert_eq!(d.before(0, Scalar(125)), Unknown);
}
#[test]
fn exact_loaded_spans_survive_partial_and_uncertain_replacements() {
    let g = Graph::decode(
        Isa::Ps5,
        &[
            0xf40c0402, 0xfa000010, 0xf4080502, 0xfa000010, 0xbe950308, 0xf4040582, 0xfa000010,
            0xbe900608, END,
        ],
    )
    .unwrap();
    let d = Definitions::analyze(&g).unwrap();
    for word in 0..8 {
        assert_eq!(d.before(1, Scalar(16 + word)), Write { node: 0, word });
    }
    for r in [15, 24] {
        assert_eq!(d.before(5, Scalar(r)), Entry);
    }
    for r in [16, 17] {
        assert_eq!(d.before(5, Scalar(r)), Unknown);
    }
    assert_eq!(d.before(5, Scalar(20)), Write { node: 1, word: 0 });
    assert_eq!(d.before(5, Scalar(21)), Write { node: 2, word: 0 });
    for word in 0..2 {
        assert_eq!(d.before(5, Scalar(22 + word)), Write { node: 3, word });
    }
    for word in 2..4 {
        assert_eq!(d.before(5, Scalar(16 + word)), Write { node: 0, word });
    }
}

#[test]
fn unknown_destination_poisons_both_joined_files_until_redefined() {
    let g = Graph::decode(
        Isa::Ps5,
        &[0xbf060c08, COND | 1, 0xbe903008, 0xbeea0308, END],
    )
    .unwrap();
    let d = Definitions::analyze(&g).unwrap();
    for r in 0..128 {
        assert_eq!(d.before(3, Scalar(r)), Unknown);
    }
    assert_eq!(d.before(3, Scc), Unknown);
    assert_eq!(d.before(4, Scalar(106)), Write { node: 3, word: 0 });
    assert_eq!(d.before(4, Scalar(107)), Unknown);
}
#[test]
fn offset_aliases_are_queried_at_the_load_and_again_at_the_fetch() {
    let g = Graph::decode(
        Isa::Ps5,
        &[
            0x876a0c08,
            0x876b0c08,
            0xf4080400,
            106 << 25,
            0xf4080500,
            107 << 25,
            0x93ea0c08,
            0x93eb0c08,
            0xe0080010,
            0x6a040a14,
            0xe0080010,
            0x6b050a14,
            END,
        ],
    )
    .unwrap();
    let d = Definitions::analyze(&g).unwrap();
    for i in 0..2 {
        let s = Scalar(106 + i as u8);
        assert_eq!(d.before(2 + i, s), Write { node: i, word: 0 });
        assert_eq!(
            d.before(6 + i, s),
            Write {
                node: 4 + i,
                word: 0
            }
        );
    }
}
#[test]
fn vector_select_preserves_the_explicit_scalar_mask() {
    for pair in [0u8, 4] {
        let g = Graph::decode(
            Isa::Ps5,
            &[
                0xbf060c08,
                0x85800c08 | (u32::from(pair) << 16),
                0xd5010000,
                (u32::from(pair) << 18) | (261 << 9) | 264,
                END,
            ],
        )
        .unwrap();
        let d = Definitions::analyze(&g).unwrap();
        assert_eq!(g.nodes[2].inst.name(), "V_CNDMASK_B32");
        for word in 0..2 {
            for node in [2, 3] {
                assert_eq!(d.before(node, Scalar(pair + word)), Write { node: 1, word });
            }
        }
        assert_eq!(d.before(3, Scc), Write { node: 0, word: 0 });
    }
}
#[test]
fn explicit_exec_capture_distinguishes_unmodified_and_changed_participation() {
    let g = Graph::decode(
        Isa::Ps5,
        &[0x8580807e, 0xd5010000, (261 << 9) | 264, 0xbe902408, END],
    )
    .unwrap();
    let d = Definitions::analyze(&g).unwrap();
    for r in [126, 127] {
        assert_eq!(d.before(0, Scalar(r)), Entry);
        assert_eq!(d.before(1, Scalar(r)), Entry);
        assert_eq!(d.before(3, Scalar(r)), Unknown);
    }
}
use relift_gpu_amdgpu::cfg::{Slot::Vector, WaveSize};

#[test]
fn vector_index_requires_unchanged_exec_at_both_ends() {
    for pair in [0, 4] {
        let g = Graph::decode(
            Isa::Ps5,
            &[
                0x8580807e | (pair << 16),
                0xd5010000,
                (pair << 18) | (261 << 9) | 264,
                0xe0080010,
                0x80040a00,
                0xbe902408,
                0x7e140302,
                END,
            ],
        )
        .unwrap();
        let d = Definitions::analyze(&g).unwrap();
        for r in [5, 8] {
            assert_eq!(d.before(1, Vector(r)), Entry);
        }
        assert_eq!(d.before(2, Vector(0)), Write { node: 1, word: 0 });
        assert_eq!(d.before(3, Vector(0)), Write { node: 1, word: 0 });
        for word in 0..3 {
            assert_eq!(d.before(3, Vector(10 + word)), Write { node: 2, word });
        }
        assert_eq!(d.before(3, Vector(13)), Entry);
        assert_eq!(d.before(4, Vector(0)), Unknown);
        assert_eq!(d.before(5, Vector(10)), Unknown);
    }
}

#[test]
fn compare_masks_follow_wave_width_and_the_encoded_destination() {
    for (words, r) in [
        (&[0x7c040f02, END][..], 106),
        (&[0xd402000a, 0x00000902, END][..], 10),
    ] {
        let g = Graph::decode(Isa::Ps5, words).unwrap();
        for size in [WaveSize::Wave32, WaveSize::Wave64] {
            let d = Definitions::analyze_wave(&g, size).unwrap();
            assert_eq!(d.before(1, Scalar(r)), Write { node: 0, word: 0 });
            assert_eq!(
                d.before(1, Scalar(r + 1)),
                if size == WaveSize::Wave64 {
                    Write { node: 0, word: 1 }
                } else {
                    Unknown
                }
            );
            assert_eq!(d.before(1, Scalar(126)), Entry);
            assert_eq!(d.before(1, Scc), Entry);
            assert_eq!(d.before(1, Vector(10)), Entry);
            if r == 10 {
                assert_eq!(d.before(1, Scalar(106)), Entry);
            }
        }
    }
}

#[test]
fn vector_merges_and_exec_changes_never_infer_equality_from_unknowns() {
    let g = Graph::decode(
        Isa::Ps5,
        &[COND | 1, 0x7e140302, 0x7c240f02, 0x7e140302, END],
    )
    .unwrap();
    let d = Definitions::analyze_wave(&g, WaveSize::Wave32).unwrap();
    assert_eq!(d.before(2, Vector(10)), Ambiguous);
    assert_eq!(d.before(2, Vector(8)), Entry);
    assert_eq!(d.before(3, Vector(8)), Unknown);
    assert_eq!(d.before(4, Vector(10)), Unknown);
}
#[test]
fn stable_ngg_exec_and_launch_values_survive_an_explicit_mask_select() {
    let g = Graph::decode(
        Isa::Ps5,
        &[
            0xbfa00001,
            0xbf900009,
            0x90fe0cc1,
            0xf800000f,
            0x04030701,
            0x90fe0dc1,
            0xbf060c08,
            0xbf800000,
            0x8580807e,
            0xd5010000,
            (261 << 9) | 264,
            END,
        ],
    )
    .unwrap();
    let d = Definitions::analyze(&g).unwrap();
    for n in 7..=9 {
        for r in 8..12 {
            assert_eq!(d.before(n, Scalar(r)), Entry);
        }
        for r in [5, 8] {
            assert_eq!(d.before(n, Vector(r)), Entry);
        }
        assert_eq!(d.before(n, Scc), Write { node: 5, word: 0 });
        for word in 0..2 {
            assert_eq!(d.before(n, Scalar(126 + word)), Write { node: 4, word });
        }
    }
    assert_eq!(d.before(9, Vector(0)), Write { node: 8, word: 0 });
}
