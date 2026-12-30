use crate::{Decode, Inst};
use std::collections::BTreeMap;

pub mod compute;
mod definitions;
pub mod first_key;
pub(crate) mod ngg;
pub mod progress;
pub mod vertex_tables;
pub use definitions::{Definition, Definitions, Slot, WaveSize};

pub(crate) fn scalar_writes(i: &Inst, wave: WaveSize) -> u128 {
    definitions::scalar_effects(i, wave).0
}

pub(crate) fn vmem_wait_count(i: &Inst) -> Option<usize> {
    let word = i.raw[0];
    (i.name() == "S_WAITCNT" && word & 0x80 == 0)
        .then_some((((word >> 10) & 0x30) | (word & 15)) as usize)
}

pub struct Layout<'a> {
    program: &'a [Inst],
    starts: Vec<usize>,
}

pub(crate) fn is_branch(name: &str) -> bool {
    name == "S_BRANCH" || name.starts_with("S_CBRANCH_")
}

fn destination(i: &Inst, next: usize) -> Option<usize> {
    if !is_branch(i.name()) {
        return None;
    }
    next.checked_add_signed(i.field("SIMM16")? as i16 as isize)
}

impl<'a> Layout<'a> {
    pub fn new(program: &'a [Inst]) -> Option<Self> {
        let mut starts = Vec::with_capacity(program.len().checked_add(1)?);
        let mut next = 0usize;
        starts.push(next);
        for i in program {
            next = next.checked_add(i.words())?;
            starts.push(next);
        }
        Some(Self { program, starts })
    }

    /// The one-past-end sentinel is valid for the compute dispatch loop.
    pub fn target(&self, index: usize) -> Option<usize> {
        let i = self.program.get(index)?;
        let word = destination(i, self.starts[index + 1])?;
        self.starts.binary_search(&word).ok()
    }
}
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Shape {
    Acyclic,
    ReducibleLoop,
    Irreducible,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Error {
    BadTarget,
    Decode(crate::Error),
    Indirect,
    UnsupportedControl,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Flow {
    End,
    SetPc,
    SwapPc,
    Next(usize),
    Jump(usize),
    Branch { taken: usize, fallthrough: usize },
}

impl Flow {
    /// Dense node indices, taken edge first even if both edges coincide.
    pub fn successors(self) -> impl Iterator<Item = usize> {
        match self {
            Self::End | Self::SetPc | Self::SwapPc => [None, None],
            Self::Next(n) | Self::Jump(n) => [Some(n), None],
            Self::Branch { taken, fallthrough } => [Some(taken), Some(fallthrough)],
        }
        .into_iter()
        .flatten()
    }

    fn decode(i: &Inst, next: usize, fragment: bool) -> Result<Self, Error> {
        Ok(match i.name() {
            "S_ENDPGM" => Self::End,
            "S_SETPC_B64" if fragment => Self::SetPc,
            "S_SWAPPC_B64" if fragment => Self::SwapPc,
            "S_SETPC_B64" | "S_SWAPPC_B64" | "S_RFE_B64" => return Err(Error::Indirect),
            "S_CALL_B64"
            | "S_SETHALT"
            | "S_SENDMSGHALT"
            | "S_TRAP"
            | "S_CODE_END"
            | "S_ENDPGM_SAVED"
            | "S_ENDPGM_ORDERED_PS_DONE"
            | "S_SUBVECTOR_LOOP_BEGIN"
            | "S_SUBVECTOR_LOOP_END" => return Err(Error::UnsupportedControl),
            name if is_branch(name) => {
                let taken = destination(i, next).ok_or(Error::BadTarget)?;
                if name == "S_BRANCH" {
                    Self::Jump(taken)
                } else {
                    Self::Branch {
                        taken,
                        fallthrough: next,
                    }
                }
            }
            _ => Self::Next(next),
        })
    }

    fn resolve(&mut self, index: &BTreeMap<usize, usize>) {
        match self {
            Self::Next(n) | Self::Jump(n) => *n = index[n],
            Self::Branch { taken, fallthrough } => {
                *taken = index[taken];
                *fallthrough = index[fallthrough];
            }
            Self::End | Self::SetPc | Self::SwapPc => (),
        }
    }
}

#[derive(Clone, Copy, Debug)]
pub struct Node {
    pub word: usize,
    pub inst: Inst,
    pub flow: Flow,
}

#[derive(Debug)]
pub struct Graph {
    pub nodes: Vec<Node>,
    pub shape: Shape,
}

impl Graph {
    /// Decode reachable instructions only. A shape is not a proof of termination.
    pub fn decode(isa: impl Decode, words: &[u32]) -> Result<Self, Error> {
        Self::walk(isa, words, false)
    }

    /// Indirect transfers end a fragment, not the shader. The caller must
    /// resolve every transfer and account for the SWAPPC return write.
    pub fn decode_fragment(isa: impl Decode, words: &[u32]) -> Result<Self, Error> {
        Self::walk(isa, words, true)
    }

    fn walk(isa: impl Decode, words: &[u32], fragment: bool) -> Result<Self, Error> {
        let mut code = BTreeMap::<usize, Node>::new();
        let mut pending = vec![0];
        while let Some(word) = pending.pop() {
            if code.contains_key(&word) {
                continue;
            }
            if word >= words.len()
                || code
                    .range(..word)
                    .next_back()
                    .is_some_and(|(&start, n)| word - start < n.inst.words())
            {
                return Err(Error::BadTarget);
            }
            let inst = isa.decode(&words[word..]).map_err(Error::Decode)?;
            let next = word.checked_add(inst.words()).ok_or(Error::BadTarget)?;
            if code.range(word..next).next().is_some() {
                return Err(Error::BadTarget);
            }
            let flow = Flow::decode(&inst, next, fragment)?;
            pending.extend(flow.successors());
            code.insert(word, Node { word, inst, flow });
        }
        let index = code
            .keys()
            .enumerate()
            .map(|(n, &word)| (word, n))
            .collect();
        let mut nodes: Vec<_> = code.into_values().collect();
        for node in &mut nodes {
            node.flow.resolve(&index);
        }
        Ok(Self {
            shape: classify(&nodes),
            nodes,
        })
    }
}

/// A reachable flow graph is reducible iff each DFS back edge goes to
/// a dominator. Walk backwards from all latches of each header together;
/// reaching entry without crossing that header disproves dominance.
fn classify(nodes: &[Node]) -> Shape {
    visit_loops(nodes, |_, _, _| {})
}

fn visit_loops(nodes: &[Node], mut visit: impl FnMut(usize, &[usize], &[Vec<usize>])) -> Shape {
    let mut state = vec![0; nodes.len()];
    let mut pred = vec![Vec::new(); nodes.len()];
    let mut latches = BTreeMap::<usize, Vec<usize>>::new();
    let mut stack = vec![(0, false)];
    while let Some((n, done)) = stack.pop() {
        if done {
            state[n] = 2;
            continue;
        }
        if state[n] != 0 {
            continue;
        }
        state[n] = 1;
        stack.push((n, true));
        for to in nodes[n].flow.successors() {
            pred[to].push(n);
            match state[to] {
                0 => stack.push((to, false)),
                1 => latches.entry(to).or_default().push(n),
                _ => (),
            }
        }
    }
    if latches.is_empty() {
        return Shape::Acyclic;
    }
    let mut seen = vec![usize::MAX; nodes.len()];
    for (header, mut todo) in latches {
        seen[header] = header;
        while let Some(n) = todo.pop() {
            if seen[n] == header {
                continue;
            }
            if n == 0 {
                return Shape::Irreducible;
            }
            seen[n] = header;
            todo.extend_from_slice(&pred[n]);
        }
        visit(header, &seen, &pred);
    }
    Shape::ReducibleLoop
}
