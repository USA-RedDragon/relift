use super::{Flow, FrozenLoad, Graph, Res, stop};
use crate::cfg::{WaveSize, scalar_writes};

/// A loop recipe erases control. Only prefix values or independently proved
/// invariant SMEM reads may supply marked words across this boundary.
pub(super) fn loop_writes(graph: &Graph, wide: bool) -> u128 {
    let wave = if wide {
        WaveSize::Wave64
    } else {
        WaveSize::Wave32
    };
    let start = graph
        .nodes
        .iter()
        .enumerate()
        .filter_map(|(site, node)| match node.flow {
            Flow::Branch { taken, .. } | Flow::Jump(taken) => Some(site.min(taken)),
            _ => None,
        })
        .min()
        .unwrap_or(0);
    graph.nodes[start..].iter().fold(0, |writes, node| {
        let i = &node.inst;
        if i.encoding().name == "ENC_SMEM"
            || super::super::image_forms::sampled(i.name())
            || matches!(i.name(), "EXP" | "S_ENDPGM")
        {
            writes
        } else {
            writes
                | super::super::scalar::decode(i)
                    .map_or_else(|| scalar_writes(i, wave), |alu| alu.writes)
        }
    })
}

#[derive(Clone, Copy)]
pub(super) struct Descriptors([Option<FrozenLoad>; 128]);

impl Descriptors {
    pub(super) fn new() -> Self {
        Self([None; 128])
    }

    pub(super) fn load(&mut self, load: FrozenLoad) {
        self.0[load.dst as usize..(load.dst + load.words) as usize].fill(Some(load));
    }

    pub(super) fn meet(&mut self, other: Self) {
        for (word, old) in self.0.iter_mut().zip(other.0) {
            if *word != old {
                *word = None;
            }
        }
    }

    pub(super) fn slot(&self, base: u32, width: u32) -> Res<u32> {
        let span = self.0.get(base as usize..(base + width) as usize);
        if let Some(words) = span
            && let Some(load) = words[0]
            && words.iter().all(|word| *word == Some(load))
        {
            return Ok(load.offset + base - load.dst);
        }
        Err(stop(
            "image needs one frozen descriptor or sampler span on every path",
        ))
    }
}
