//! A common, word-preserving input for ordinary FAST wave consumers.

mod loops;
pub(in crate::lower) use loops::{Guard, Limit};

use crate::cfg::{Flow, Graph};
use crate::{Decode, Inst, Isa};

/// `salu::Tx::salu` and `sopk` have no register effect for these hints.
/// Timing, profiling and cache state are not observed in the immutable
/// software wave. DEPCTR grants no memory readiness. Keep WAITCNT and
/// all split counter waits intact: the issue walk needs their effects.
const HINTS: &[(&str, &str)] = &[
    ("ENC_SOPP", "S_NOP"),
    ("ENC_SOPP", "S_SLEEP"),
    ("ENC_SOPP", "S_SETPRIO"),
    ("ENC_SOPP", "S_CLAUSE"),
    ("ENC_SOPP", "S_INST_PREFETCH"),
    ("ENC_SOPP", "S_WAITCNT_DEPCTR"),
    ("ENC_SOPP", "S_ICACHE_INV"),
    ("ENC_SOPP", "S_INCPERFLEVEL"),
    ("ENC_SOPP", "S_DECPERFLEVEL"),
    ("ENC_SOPK", "S_VERSION"),
];

/// A conditional equivalence proof, not a launch or instruction support
/// check. Use original words for identity and normalized words for every
/// PS5 re-decode, including the mask walk, exports and emission.
#[derive(Debug)]
pub struct OrdinaryGraph<'a> {
    original: &'a [u32],
    normalized: Vec<u32>,
    graph: Graph,
    map: Vec<usize>,
    pub(in crate::lower) store_capacity: Option<u32>,
    pub(in crate::lower) guards: Vec<Guard>,
}

/// A copy of a checked pretest, in dense graph indices before layout.
/// The turn ceiling is an emitter resource policy, not a guest bound.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct LoadedGuard {
    pub header: usize,
    pub exit: usize,
    pub latch: usize,
    pub root: u8,
    pub bound: u32,
    pub start: u32,
    pub turns: u32,
}

impl<'a> OrdinaryGraph<'a> {
    /// Same order and guard inputs as the conditional worker. Not a launch proof.
    /// Reject the whole list if any guard uses a per-lane limit.
    pub fn loop_guards(&self) -> Result<Vec<LoadedGuard>, &'static str> {
        self.guards
            .iter()
            .map(|guard| {
                let Limit::Snapshot { root, bound, start } = guard.limit else {
                    return Err("FAST non-snapshot guard");
                };
                Ok(LoadedGuard {
                    header: guard.header,
                    exit: guard.exit,
                    latch: guard.latch,
                    root,
                    bound,
                    start,
                    turns: Guard::TURNS,
                })
            })
            .collect()
    }

    /// Caller supplies the stage's ordinary graph after excluding PRIV,
    /// DEBUG_MODE and TRAP_PRESENT and assuming no system debugger. Raw
    /// PS5 decoding must agree at every reached start except CDBGSYS;
    /// following its impossible taken edge could enter an invalid suffix.
    pub fn compare(original: &'a [u32], ordinary: &Graph) -> Result<Self, &'static str> {
        Self::compare_in(original, ordinary, loops::Phase::AfterExchange)
    }

    pub(super) fn compare_turn_guarded(
        original: &'a [u32],
        ordinary: &Graph,
    ) -> Result<Self, &'static str> {
        Self::compare_in(original, ordinary, loops::Phase::Guarded)
    }

    pub(super) fn compare_unit(
        original: &'a [u32],
        ordinary: &Graph,
    ) -> Result<Self, &'static str> {
        Self::compare_in(original, ordinary, loops::Phase::Unit)
    }

    fn compare_in(
        original: &'a [u32],
        ordinary: &Graph,
        phase: loops::Phase,
    ) -> Result<Self, &'static str> {
        let ps5 = |words: &[u32]| Isa::Ps5.decode(words).map_err(|_| "FAST graph decode");
        let nop = ps5(&[0xbf800000])?;
        let mut normalized = original.to_vec();
        let mut map = Vec::with_capacity(ordinary.nodes.len());
        for node in &ordinary.nodes {
            let raw = ps5(original.get(node.word..).ok_or("FAST graph word")?)?;
            let system = raw.name() == "S_CBRANCH_CDBGSYS";
            let expected = if system { nop } else { raw };
            if node.inst != expected {
                return Err("FAST graph instruction");
            }
            if system || HINTS.contains(&(raw.encoding().name, raw.name())) {
                if raw.words() != 1 || !matches!(node.flow, Flow::Next(_)) {
                    return Err("FAST graph hint step");
                }
                normalized[node.word] = nop.raw[0];
            } else {
                control(raw)?;
            }
            map.push(node.word);
        }
        let graph = Graph::decode(Isa::Ps5, &normalized).map_err(|_| "FAST normalized graph")?;
        if ordinary.shape != graph.shape || ordinary.nodes.len() != graph.nodes.len() {
            return Err("FAST graph shape");
        }
        for (a, b) in ordinary.nodes.iter().zip(&graph.nodes) {
            if a.word != b.word || a.inst.words() != b.inst.words() || a.flow != b.flow {
                return Err("FAST graph endpoint");
            }
        }
        let guards = loops::check(&graph, phase)?;
        Ok(Self {
            guards,
            store_capacity: None,
            original,
            normalized,
            graph,
            map,
        })
    }

    /// Requires a checked, bounded conditional worker, never a legacy v1 row.
    pub fn cyclic(&self) -> bool {
        !self.guards.is_empty()
    }

    /// Each sweep consumes forward predecessors in order. Only latch outputs
    /// remain afterwards. Retain their meet until a sweep adds no obligations.
    pub(super) fn converge<T: Clone + Default + Eq, R>(
        &self,
        merge: fn(&mut T, &T),
        mut sweep: impl FnMut(&mut [Option<T>]) -> Result<R, super::fast_admit::Failure>,
    ) -> Result<R, super::fast_admit::Failure> {
        let mut pending = vec![None; self.graph.nodes.len()];
        let mut saved = vec![None::<T>; self.guards.len()];
        for _ in 0..32 {
            pending[0] = Some(T::default());
            let report = sweep(&mut pending)?;
            let mut stable = true;
            for (guard, old) in self.guards.iter().zip(&mut saved) {
                let next = pending[guard.header]
                    .as_mut()
                    .ok_or("FAST missing latch state")?;
                if let Some(prior) = old.as_ref() {
                    merge(next, prior);
                    if next == prior {
                        continue;
                    }
                }
                *old = Some(next.clone());
                stable = false;
            }
            if stable {
                return Ok(report);
            }
        }
        Err("FAST loop dataflow budget".into())
    }

    pub fn original(&self) -> &[u32] {
        self.original
    }

    pub fn normalized(&self) -> &[u32] {
        &self.normalized
    }

    pub fn graph(&self) -> &Graph {
        &self.graph
    }

    /// Dense graph index to word offset in the untouched key.
    pub fn map(&self) -> &[usize] {
        &self.map
    }
}

fn control(i: Inst) -> Result<(), &'static str> {
    match i.name() {
        "S_ENDPGM" | "S_BRANCH" | "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" | "S_CBRANCH_VCCZ"
        | "S_CBRANCH_VCCNZ" | "S_CBRANCH_EXECZ" | "S_CBRANCH_EXECNZ" | "S_BARRIER"
        | "S_SENDMSG" | "S_WAITCNT" => Ok(()),
        "S_GETREG_B32" | "S_SETREG_B32" | "S_SETREG_IMM32_B32" | "S_GETPC_B64" => {
            Err("FAST graph register control")
        }
        _ if i.encoding().name == "ENC_SOPP" => Err("FAST graph control"),
        _ => Ok(()),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const NOP: u32 = 0xbf800000;
    const END: u32 = 0xbf810000;

    #[test]
    fn scalar_hints_are_one_neutral_step() {
        for word in [
            0xbf800001, 0xbf8e0001, 0xbf8f0001, 0xbf930000, 0xbf940001, 0xbf950001, 0xbfa00001,
            0xbfa10001, 0xbfa3ffff, 0xb0800000,
        ] {
            let code = [word, END];
            let ordinary = Graph::decode(Isa::Ps5, &code).unwrap();
            let proof = OrdinaryGraph::compare(&code, &ordinary).unwrap();
            assert_eq!(proof.normalized(), [NOP, END], "neutral scalar hint");
            assert_eq!(proof.graph().nodes[0].flow, Flow::Next(1));
        }
    }

    #[test]
    fn counters_barriers_messages_and_register_writes_stay_visible() {
        for word in [
            0xbf8c0000, 0xbf8a0000, 0xbf900009, 0xb0000001, 0xbbfd0000, 0xbc7d0000, 0xbcfd0000,
            0xbd7d0000,
        ] {
            let code = [word, END];
            let ordinary = Graph::decode(Isa::Ps5, &code).unwrap();
            let proof = OrdinaryGraph::compare(&code, &ordinary).unwrap();
            assert_eq!(proof.normalized(), code);
        }
    }

    #[test]
    fn no_rewrite_in_a_literal_hole_or_tail() {
        let code = [
            0xbe8003ff, 0xbf970000, 0xbf820001, 0xbfa00001, END, 0xbf970000,
        ];
        let graph = Graph::decode(Isa::Ps5, &code).unwrap();
        let proof = OrdinaryGraph::compare(&code, &graph).unwrap();
        assert_eq!(proof.map(), [0, 2, 4]);
        assert_eq!(proof.normalized(), code);
        let mut other = code;
        other[1] = NOP;
        assert_eq!(
            OrdinaryGraph::compare(&other, &graph).unwrap_err(),
            "FAST graph instruction"
        );
    }
}
