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
