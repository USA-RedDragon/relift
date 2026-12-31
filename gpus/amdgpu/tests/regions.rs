use relift_gpu_amdgpu::Isa;
use relift_gpu_amdgpu::cfg::{Flow, Graph, Shape};
use relift_gpu_amdgpu::regions::{Body, Edge, Plan, Step, Stop, Tail, build};

fn graph(flow: &[Flow]) -> Graph {
    let mut graph = Graph::decode(Isa::Ps5, &[0xbf810000]).unwrap();
    let mut node = graph.nodes[0];
    graph.nodes = flow
        .iter()
        .enumerate()
        .map(|(word, &flow)| {
            node.word = word;
            node.flow = flow;
            node
        })
        .collect();
    graph
}

fn branch(taken: usize, fallthrough: usize) -> Flow {
    Flow::Branch { taken, fallthrough }
}

#[derive(Default, Debug, PartialEq, Eq)]
struct Trace {
    nodes: Vec<usize>,
    ended: bool,
}

struct Choices {
    bits: usize,
    left: usize,
}

impl Choices {
    fn take<T>(&mut self, yes: T, no: T) -> Option<T> {
        self.left = self.left.checked_sub(1)?;
        let result = if self.bits & 1 != 0 { yes } else { no };
        self.bits >>= 1;
        Some(result)
    }
}

fn direct(graph: &Graph, mut choices: Choices) -> Trace {
    let mut trace = Trace::default();
    let mut n = 0;
    while trace.nodes.len() < 64 {
        trace.nodes.push(n);
        n = match graph.nodes[n].flow {
            Flow::Next(to) | Flow::Jump(to) => to,
            Flow::Branch { taken, fallthrough } => match choices.take(taken, fallthrough) {
                Some(to) => to,
                None => break,
            },
            Flow::End => {
                trace.ended = true;
                break;
            }
            _ => unreachable!(),
        };
    }
    trace
}

fn execute(plan: &Plan, steps: &[Step], trace: &mut Trace, choices: &mut Choices) -> Option<usize> {
    'iteration: loop {
        let mut enabled = None;
        for step in steps {
            if step.guard != enabled {
                continue;
            }
            let tag = match &step.body {
                Body::Nodes(nodes) => {
                    for &n in nodes {
                        if trace.nodes.len() == 64 {
                            return None;
                        }
                        trace.nodes.push(n);
                    }
                    None
                }
                Body::Loop(h) => Some(execute(plan, &plan.loops[h].body, trace, choices)?),
            };
            let edge = match &step.tail {
                Tail::End => {
                    trace.ended = true;
                    return None;
                }
                Tail::Go(edge) => *edge,
                Tail::Select { taken, fallthrough } => choices.take(*taken, *fallthrough)?,
                Tail::Exits(cases) => cases.iter().find(|(k, _)| Some(*k) == tag).unwrap().1,
            };
            match edge {
                Edge::Enable(to) => enabled = Some(to),
                Edge::Continue => continue 'iteration,
                Edge::Break(tag) => return Some(tag),
            }
        }
        panic!("no transfer for {enabled:?}");
    }
}

fn equivalent(graph: &Graph, plan: &Plan) -> bool {
    let mut nodes = Vec::new();
    for step in plan
        .root
        .iter()
        .chain(plan.loops.values().flat_map(|l| &l.body))
    {
        if let Body::Nodes(ids) = &step.body {
            nodes.extend_from_slice(ids);
        }
    }
    nodes.sort_unstable();
    assert_eq!(nodes, (0..graph.nodes.len()).collect::<Vec<_>>());
    for left in 0..=6 {
        for bits in 0..1 << left {
            let mut trace = Trace::default();
            execute(plan, &plan.root, &mut trace, &mut Choices { bits, left });
            if trace != direct(graph, Choices { bits, left }) {
                return false;
            }
        }
    }
    true
}

fn checked(flow: &[Flow]) -> Plan {
    let g = graph(flow);
    let plan = build(&g).unwrap();
    assert!(equivalent(&g, &plan));
    plan
}

#[test]
fn several_latches_and_selection_with_empty_else() {
    let p = checked(&[branch(1, 2), branch(0, 2), branch(0, 3), Flow::End]);
    assert_eq!(p.loops.len(), 1);
    let l = &p.loops[&0];
    assert_eq!(l.members, [0, 1, 2]);
    assert_eq!(l.exits, [3]);
    assert_eq!(
        l.body
            .iter()
            .filter(|s| matches!(
                s.tail,
                Tail::Select {
                    taken: Edge::Continue,
                    ..
                }
            ))
            .count(),
        2
    );
    checked(&[branch(1, 2), Flow::Next(2), branch(0, 3), Flow::End]);
}

#[test]
fn three_merges_and_a_direct_exit() {
    let p = checked(&[
        Flow::Next(1),
        Flow::Next(2),
        branch(6, 3),
        branch(2, 4),
        branch(1, 5),
        branch(0, 6),
        Flow::End,
    ]);
    assert_eq!(p.loops.len(), 3);
    for (h, next) in [(0, 1), (1, 2)] {
        let child = p.loops[&h]
            .body
            .iter()
            .find(|s| matches!(s.body, Body::Loop(k) if k == next))
            .unwrap();
        assert!(matches!(&child.tail, Tail::Exits(cases) if cases.contains(&(6, Edge::Break(6)))));
    }
    assert_eq!(p.loops[&2].exits, [4, 6]);
}

#[test]
fn consecutive_loops_and_wrong_merge_control() {
    let mut p = checked(&[branch(0, 1), branch(1, 2), Flow::End]);
    assert_eq!(
        p.root
            .iter()
            .filter(|s| matches!(s.body, Body::Loop(_)))
            .count(),
        2
    );
    let g = graph(&[branch(0, 1), branch(1, 2), Flow::End]);
    p.root[0].tail = Tail::Exits(vec![(1, Edge::Enable(2))]);
    assert!(!equivalent(&g, &p));
}

#[test]
fn rejects_incomplete_and_irreducible_control() {
    for f in [Flow::SetPc, Flow::SwapPc, Flow::Jump(1)] {
        assert_eq!(build(&graph(&[f])).unwrap_err(), Stop::Unresolved);
    }
    assert_eq!(
        build(&graph(&[
            branch(1, 2),
            Flow::Jump(2),
            branch(1, 3),
            Flow::End
        ]))
        .unwrap_err(),
        Stop::Irreducible
    );
    assert_eq!(
        build(&graph(&[Flow::End, Flow::End])).unwrap_err(),
        Stop::Unreachable
    );
}

#[test]
fn random_reducible_traces() {
    let mut seed = 0x2879_15a1_u32;
    let mut random = || {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        seed as usize
    };
    let mut cyclic = 0;
    for _ in 0..512 {
        let n = random() % 12 + 2;
        let mut words = Vec::new();
        for i in 0..n - 1 {
            let offset = (random() % n).wrapping_sub(i + 1) as u16;
            let opcode = match random() % 8 {
                0 => 0xbf820000,
                1 => 0xbf800000,
                _ => 0xbf840000,
            };
            words.push(opcode | u32::from(offset));
        }
        words.push(0xbf810000);
        let g = Graph::decode(Isa::Ps5, &words).unwrap();
        if g.shape != Shape::Irreducible {
            cyclic += usize::from(g.shape == Shape::ReducibleLoop);
            assert!(equivalent(&g, &build(&g).unwrap()), "{words:x?}");
        } else {
            assert_eq!(build(&g).unwrap_err(), Stop::Irreducible);
        }
    }
    assert!(cyclic > 50);
}

#[test]
fn forward_edges_keep_guards_without_loop_analysis() {
    let plan = checked(&[branch(2, 1), Flow::Next(2), Flow::End]);
    assert!(plan.loops.is_empty());
    assert_eq!(plan.root.len(), 3);
    assert_eq!(plan.root[0].guard, None);
    assert_eq!(plan.root[1].guard, Some(1));
    assert_eq!(plan.root[2].guard, Some(2));
    assert_eq!(plan.root[1].tail, Tail::Go(Edge::Enable(2)));
    assert_eq!(plan.root[2].tail, Tail::End);
}

#[test]
fn equal_target_needs_loop_analysis_despite_cached_shape() {
    let g = graph(&[Flow::Next(1), branch(1, 2), Flow::End]);
    assert_eq!(g.shape, Shape::Acyclic);
    let plan = build(&g).unwrap();
    assert_eq!(plan.loops[&1].members, [1]);
    assert_eq!(plan.loops[&1].exits, [2]);
    assert!(equivalent(&g, &plan));
}
