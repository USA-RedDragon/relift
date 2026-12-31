use super::super::{image_forms, scalar};
use super::{Graph, WaveSize};
use crate::Inst;
use crate::cfg::scalar_writes;
use std::collections::BTreeMap;

fn writes(i: &Inst, wave: WaveSize) -> u128 {
    if image_forms::sampled(i.name()) || i.name() == "EXP" {
        return 0;
    }
    scalar::decode(i).map_or_else(|| scalar_writes(i, wave), |data| data.writes)
}

/// Components in entry-to-exit order. A writer revisited on a back edge is
/// not a unique definition, even when it is the only writer in the loop.
fn components(graph: &Graph) -> Vec<Vec<usize>> {
    let mut pred = vec![Vec::new(); graph.nodes.len()];
    let mut seen = vec![false; graph.nodes.len()];
    let mut order = Vec::new();
    let mut stack = vec![(0, false)];
    while let Some((n, done)) = stack.pop() {
        if done {
            order.push(n);
        } else if !std::mem::replace(&mut seen[n], true) {
            stack.push((n, true));
            for next in graph.nodes[n].flow.successors() {
                pred[next].push(n);
                stack.push((next, false));
            }
        }
    }
    let mut groups = Vec::new();
    for root in order.into_iter().rev() {
        if !seen[root] {
            continue;
        }
        let mut group = Vec::new();
        let mut todo = vec![root];
        while let Some(n) = todo.pop() {
            if std::mem::take(&mut seen[n]) {
                group.push(n);
                todo.extend_from_slice(&pred[n]);
            }
        }
        groups.push(group);
    }
    groups
}

type State = [usize; 128];

fn merge(dst: &mut Option<State>, src: &State) {
    if let Some(old) = dst {
        for (a, b) in old.iter_mut().zip(src) {
            if *a != *b {
                *a = usize::MAX;
            }
        }
    } else {
        *dst = Some(*src);
    }
}

/// Stamp each possible write, conservatively losing provenance at joins
/// and for the complete union of registers written within a cycle.
fn origins(graph: &Graph, wave: WaveSize) -> Vec<Option<State>> {
    let mut states = vec![None; graph.nodes.len()];
    states[0] = Some([0; 128]);
    for group in components(graph) {
        let root = group[0];
        let cycle = group.len() > 1 || graph.nodes[root].flow.successors().any(|to| to == root);
        let mut incoming = None;
        let mut mask = 0;
        for &n in &group {
            if let Some(state) = &states[n] {
                merge(&mut incoming, state);
            }
            mask |= writes(&graph.nodes[n].inst, wave);
        }
        let mut state = incoming.unwrap_or([usize::MAX; 128]);
        while mask != 0 {
            state[mask.trailing_zeros() as usize] = if cycle { usize::MAX } else { root + 1 };
            mask &= mask - 1;
        }
        for n in group {
            if cycle {
                states[n] = Some(state);
            }
            for to in graph.nodes[n].flow.successors() {
                merge(&mut states[to], &state);
            }
        }
    }
    states
}

#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
struct Source<const N: usize> {
    base: usize,
    stamps: [usize; N],
    unique: Option<usize>,
}

fn source<const N: usize>(state: &State, base: usize, n: usize) -> Source<N> {
    let stamps = std::array::from_fn(|i| state.get(base + i).copied().unwrap_or(usize::MAX));
    Source {
        base,
        stamps,
        unique: (base + N > 106 || stamps.contains(&usize::MAX)).then_some(n),
    }
}

/// Static profile only. Bindings are numbered by first use; the directory
/// retains that first use's original one-based ID. Every later issue checks
/// all twelve words again. Sharing never authorizes another use or pair.
#[derive(Default)]
pub(super) struct Layout {
    pub(super) slots: Vec<u32>,
    pub(super) canonical: Vec<u32>,
}

pub(super) const MAX: u32 = 128;

pub(super) fn plan(graph: &Graph, wave: WaveSize) -> Layout {
    let states = origins(graph, wave);
    let mut layout = Layout::default();
    let mut keys = BTreeMap::new();
    for (n, node) in graph.nodes.iter().enumerate() {
        let i = &node.inst;
        if !image_forms::sampled(i.name()) {
            continue;
        }
        let state = states[n].as_ref().unwrap_or(&[usize::MAX; 128]);
        let z = i.raw[1] as usize;
        let image = source::<8>(state, (z >> 16 & 31) * 4, n);
        let sampler = (!image_forms::samplerless(i.name()))
            .then(|| source::<4>(state, (z >> 21 & 31) * 4, n));
        let class = super::images::class(i);
        let slot = keys.entry((image, sampler, class)).or_insert_with(|| {
            let slot = layout.canonical.len() as u32;
            layout.canonical.push(layout.slots.len() as u32 + 1);
            slot
        });
        layout.slots.push(*slot);
    }
    layout
}
