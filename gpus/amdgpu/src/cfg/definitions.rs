use super::{Graph, Shape, is_branch};
use crate::Inst;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Slot {
    Scalar(u8),
    Scc,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Definition {
    Entry,
    Write { node: usize, word: u8 },
    Ambiguous,
    Unknown,
}

use Definition::{Ambiguous, Entry, Unknown, Write};

const SCC: usize = 128;
type State = [Definition; SCC + 1];

pub struct Definitions {
    predecessors: Vec<Vec<usize>>,
    incoming: Vec<State>,
}

impl Definitions {
    pub fn analyze(graph: &Graph) -> Option<Self> {
        let n = graph.nodes.len();
        if n == 0 || graph.shape != Shape::Acyclic {
            return None;
        }
        let mut predecessors = vec![Vec::new(); n];
        for (from, node) in graph.nodes.iter().enumerate() {
            for to in node.flow.successors() {
                let list = predecessors.get_mut(to)?;
                if list.last() != Some(&from) {
                    list.push(from);
                }
            }
        }
        if !predecessors[0].is_empty() {
            return None;
        }
        let mut pending: Vec<_> = predecessors.iter().map(Vec::len).collect();
        let mut incoming = vec![[Entry; SCC + 1]; n];
        let mut ready = vec![0];
        let mut visited = 0;
        while let Some(from) = ready.pop() {
            visited += 1;
            let node = &graph.nodes[from];
            let mut out = incoming[from];
            transfer(&mut out, from, &node.inst);
            let mut previous = None;
            for to in node.flow.successors() {
                if previous == Some(to) {
                    continue;
                }
                previous = Some(to);
                if pending[to] == predecessors[to].len() {
                    incoming[to] = out;
                } else {
                    for (dst, src) in incoming[to].iter_mut().zip(out) {
                        if *dst != src {
                            *dst = if *dst == Unknown || src == Unknown {
                                Unknown
                            } else {
                                Ambiguous
                            };
                        }
                    }
                }
                pending[to] -= 1;
                if pending[to] == 0 {
                    ready.push(to);
                }
            }
        }
        (visited == n).then_some(Self {
            predecessors,
            incoming,
        })
    }

    pub fn predecessors(&self, node: usize) -> &[usize] {
        self.predecessors.get(node).map_or(&[], Vec::as_slice)
    }

    pub fn before(&self, node: usize, slot: Slot) -> Definition {
        let index = match slot {
            Slot::Scalar(r @ (0..=107 | 126..=127)) => usize::from(r),
            Slot::Scalar(_) => return Unknown,
            Slot::Scc => SCC,
        };
        self.incoming.get(node).map_or(Unknown, |s| s[index])
    }
}

fn transfer(state: &mut State, node: usize, i: &Inst) {
    let name = i.name();
    let write = Write { node, word: 0 };
    match name {
        "S_ENDPGM"
        | "S_NOP"
        | "S_WAITCNT"
        | "V_CNDMASK_B32"
        | "V_MOV_B32"
        | "BUFFER_LOAD_FORMAT_X"
        | "BUFFER_LOAD_FORMAT_XY"
        | "BUFFER_LOAD_FORMAT_XYZ"
        | "BUFFER_LOAD_FORMAT_XYZW" => return,
        _ if is_branch(name) => return,
        "S_CMP_EQ_U32" | "S_CMP_LG_U32" | "S_CMP_EQ_I32" | "S_CMP_LG_I32" => {
            state[SCC] = write;
            return;
        }
        "S_MOV_B32" | "S_MOV_B64" | "S_CMOV_B32" | "S_CMOV_B64" | "S_CSELECT_B32"
        | "S_CSELECT_B64" | "S_LOAD_DWORD" | "S_LOAD_DWORDX2" | "S_LOAD_DWORDX4"
        | "S_LOAD_DWORDX8" | "S_LOAD_DWORDX16" => {}
        "S_AND_B32" | "S_AND_B64" | "S_OR_B32" | "S_OR_B64" | "S_XOR_B32" | "S_XOR_B64"
        | "S_LSHL_B32" | "S_LSHL_B64" | "S_LSHR_B32" | "S_LSHR_B64" | "S_BFE_U32" | "S_BFE_U64"
        | "S_ADD_U32" | "S_SUB_U32" | "S_ADD_I32" | "S_SUB_I32" | "S_LSHL1_ADD_U32"
        | "S_LSHL2_ADD_U32" | "S_LSHL3_ADD_U32" | "S_LSHL4_ADD_U32" => state[SCC] = write,
        _ => return state.fill(Unknown),
    }
    let Some(dst) = i
        .op()
        .operands
        .iter()
        .find(|o| o.output && matches!(o.field, Some("SDST" | "SDATA")))
    else {
        return state.fill(Unknown);
    };
    let Some(base) = dst.field.and_then(|f| i.field(f)) else {
        return state.fill(Unknown);
    };
    let words = usize::from(dst.bits) / 32;
    let start = base as usize;
    let end = start + words;
    if words == 0 || end > SCC || !start.is_multiple_of(words.min(4)) {
        return state.fill(Unknown);
    }
    for (word, d) in state[start..end].iter_mut().enumerate() {
        *d = if name.starts_with("S_CMOV_") {
            Unknown
        } else {
            Write {
                node,
                word: word as u8,
            }
        };
    }
}
