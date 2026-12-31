//! A static schedule, not a dispatcher. In each scope the loop-free graph
//! runs once in topological order. Forward edges set one-shot predicates;
//! the selected path alone reaches each guarded body. Reset the predicates
//! at scope entry (each iteration), not at a join. No guest node is cloned.
//! This proves control shape only, not convergence, progress or live values.

use crate::cfg::{Flow, Graph};
use relift_gpu_nv::control::{Headers, natural_loops};
use std::collections::{BTreeMap, BTreeSet};

#[derive(Debug, PartialEq, Eq)]
pub enum Stop {
    Unresolved,
    Irreducible,
    Unreachable,
}

#[derive(Debug)]
pub struct Plan {
    pub root: Vec<Step>,
    pub loops: BTreeMap<usize, Loop>,
}

/// Keyed by the original header. Give this construct a fresh loop header,
/// one continue block branching back to it, and one merge. An exit tag is
/// the original destination, unchanged when forwarded through outer merges.
#[derive(Debug)]
pub struct Loop {
    pub members: Vec<usize>,
    pub exits: Vec<usize>,
    pub body: Vec<Step>,
}

/// A guard opens a selection with empty else and a fresh merge just after
/// the tail. The entry step of each scope is unconditional.
#[derive(Debug)]
pub struct Step {
    pub guard: Option<usize>,
    pub body: Body,
    pub tail: Tail,
}

#[derive(Debug)]
pub enum Body {
    Nodes(Vec<usize>),
    Loop(usize),
}

/// Select uses the original condition and a fresh selection merge. Exits
/// runs after the child loop merge and matches that loop's exit tag. An
/// empty exit list denotes an unreachable merge. End terminates in place.
#[derive(Debug, PartialEq, Eq)]
pub enum Tail {
    End,
    Go(Edge),
    Select { taken: Edge, fallthrough: Edge },
    Exits(Vec<(usize, Edge)>),
}

/// Enable sets a forward predicate and rejoins the selection. Continue
/// and Break branch to the innermost loop's continue and merge respectively;
/// Break first writes the tag. All indices are dense Graph node indices.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Edge {
    Enable(usize),
    Continue,
    Break(usize),
}

pub fn build(graph: &Graph) -> Result<Plan, Stop> {
    let n = graph.nodes.len();
    let mut succ = Vec::with_capacity(n);
    for node in &graph.nodes {
        if matches!(node.flow, Flow::SetPc | Flow::SwapPc) || node.flow.successors().any(|v| v >= n)
        {
            return Err(Stop::Unresolved);
        }
        succ.push(node.flow.successors().collect::<Vec<_>>());
    }
    if n == 0 {
        return Err(Stop::Unresolved);
    }
    let mut reached = vec![false; n];
    let mut work = vec![0];
    while let Some(u) = work.pop() {
        if !std::mem::replace(&mut reached[u], true) {
            work.extend_from_slice(&succ[u]);
        }
    }
    if reached.contains(&false) {
        return Err(Stop::Unreachable);
    }
    let forward = succ
        .iter()
        .enumerate()
        .all(|(u, edges)| edges.iter().all(|&v| u < v));
    let headers = if forward {
        Headers::new()
    } else {
        natural_loops(&succ).ok_or(Stop::Irreducible)?
    };
    let mut loops = BTreeMap::new();
    for (&h, (mask, targets)) in &headers {
        let members = (0..n).filter(|&u| mask[u]).collect::<Vec<_>>();
        let mut exits = targets.clone();
        exits.sort_unstable();
        loops.insert(
            h,
            Loop {
                members,
                exits,
                body: Vec::new(),
            },
        );
    }
    let mut scopes = BTreeMap::<Option<usize>, Vec<usize>>::new();
    for (u, _) in graph.nodes.iter().enumerate() {
        let owner = loops
            .iter()
            .filter(|&(&h, _)| h != u && headers[&h].0[u])
            .min_by_key(|(_, l)| l.members.len())
            .map(|(&h, _)| h);
        scopes.entry(owner).or_default().push(u);
        if loops.contains_key(&u) {
            scopes.entry(Some(u)).or_default().push(u);
        }
    }
    let mut root = Vec::new();
    for (scope, entries) in scopes {
        let steps = schedule(graph, &headers, scope, &entries)?;
        if let Some(h) = scope {
            loops.get_mut(&h).ok_or(Stop::Irreducible)?.body = steps;
        } else {
            root = steps;
        }
    }
    Ok(Plan { root, loops })
}

fn schedule(
    graph: &Graph,
    headers: &Headers,
    scope: Option<usize>,
    entries: &[usize],
) -> Result<Vec<Step>, Stop> {
    let mut pending = BTreeMap::new();
    let mut incoming: BTreeMap<_, usize> = entries.iter().map(|&u| (u, 0)).collect();
    for &u in entries {
        let mut forward = Vec::new();
        let mut edge = |v| {
            if Some(v) == scope {
                Edge::Continue
            } else if scope.is_some_and(|h| !headers[&h].0[v]) {
                Edge::Break(v)
            } else {
                forward.push(v);
                Edge::Enable(v)
            }
        };
        let (body, tail) = if let Some((_, exits)) = headers.get(&u).filter(|_| Some(u) != scope) {
            let cases = exits.iter().map(|&v| (v, edge(v))).collect();
            (Body::Loop(u), Tail::Exits(cases))
        } else {
            let tail = match graph.nodes[u].flow {
                Flow::Next(v) | Flow::Jump(v) => Tail::Go(edge(v)),
                Flow::Branch { taken, fallthrough } => Tail::Select {
                    taken: edge(taken),
                    fallthrough: edge(fallthrough),
                },
                Flow::End => Tail::End,
                Flow::SetPc | Flow::SwapPc => return Err(Stop::Unresolved),
            };
            (Body::Nodes(vec![u]), tail)
        };
        for v in &forward {
            *incoming.get_mut(v).ok_or(Stop::Irreducible)? += 1;
        }
        pending.insert(u, (body, tail, forward));
    }
    let joins: BTreeSet<_> = incoming
        .iter()
        .filter_map(|(&u, &n)| (n > 1).then_some(u))
        .collect();
    let entry = scope.unwrap_or(0);
    let mut ready = BTreeSet::from([entry]);
    let mut steps: Vec<Step> = Vec::new();
    while let Some(u) = ready.pop_first() {
        let (body, tail, forward) = pending.remove(&u).ok_or(Stop::Irreducible)?;
        for v in forward {
            let count = incoming.get_mut(&v).ok_or(Stop::Irreducible)?;
            *count -= 1;
            if *count == 0 {
                ready.insert(v);
            }
        }
        if let Some(prev) = steps.last_mut()
            && prev.tail == Tail::Go(Edge::Enable(u))
            && let (Body::Nodes(ids), Body::Nodes(_)) = (&mut prev.body, &body)
            && !joins.contains(&u)
        {
            ids.push(u);
            prev.tail = tail;
        } else {
            steps.push(Step {
                guard: (u != entry).then_some(u),
                body,
                tail,
            });
        }
    }
    if !pending.is_empty() {
        return Err(Stop::Irreducible);
    }
    Ok(steps)
}
