//! Opt-in T# source recipes for a reached PS5 compute image instruction.
//! This is not sampler, image layout, dispatch or synchronization approval.
use super::{Definitions, Graph, Origins, Refusal, Word};
use crate::Isa;
use crate::cfg::{Flow, WaveSize};

/// Word order is `T#[0..8]`. `Read` retains the complete scalar transaction
/// and its graph node, even for one half of a wider load. The owner must
/// pin the launch and every backing, validate the entire read and compare
/// all eight materialized words against the bound view before use.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Plan {
    pub words: [Word; 8],
}

/// `at` is a node index in `graph`, not a word offset. The proof concerns
/// only the T# sources and their LGKM readiness, not SSAMP, coordinate
/// readiness or the legality of the consuming opcode's other fields.
pub fn prove(graph: &Graph, users: u32, wave: WaveSize, at: usize) -> Result<Plan, Refusal> {
    if users > 16 {
        return Err(Refusal::Users);
    }
    let i = &graph.nodes.get(at).ok_or(Refusal::BadUse)?.inst;
    if !matches!(
        i.name(),
        "IMAGE_LOAD"
            | "IMAGE_STORE"
            | "IMAGE_LOAD_MIP"
            | "IMAGE_STORE_MIP"
            | "IMAGE_GET_RESINFO"
            | "IMAGE_SAMPLE"
            | "IMAGE_SAMPLE_L"
            | "IMAGE_SAMPLE_LZ"
            | "IMAGE_GATHER4_LZ"
            | "IMAGE_GATHER4_LZ_O"
    ) || i.field("R128") != Some(0)
    {
        return Err(Refusal::Consumer(i.name()));
    }
    if graph
        .nodes
        .iter()
        .any(|n| n.inst.isa != Isa::Ps5 || matches!(n.flow, Flow::SetPc | Flow::SwapPc))
    {
        return Err(Refusal::Control);
    }
    let base = 4 * i.field("SRSRC").ok_or(Refusal::Unknown)? as u8;
    if base + 7 >= 106 {
        return Err(Refusal::Alignment);
    }
    let origin = Origins {
        graph,
        users: users as u8,
        defs: Definitions::image_words(graph, wave).ok_or(Refusal::Control)?,
    };
    let mut words = [Word::User(0); 8];
    for (index, word) in words.iter_mut().enumerate() {
        *word = origin.trace(at, base + index as u8, true)?;
    }
    match words[0] {
        Word::User(start)
            if start.is_multiple_of(4)
                && words == std::array::from_fn(|n| Word::User(start + n as u8)) => {}
        Word::Read {
            words: 4,
            pair,
            offset,
            ..
        } => {
            check_span(&origin, at, &words[..4])?;
            if !matches!(words[4], Word::Read { pair: other, words: 4, offset: next, .. } if pair == other && next == offset+16)
            {
                return Err(Refusal::SplitPair);
            }
            check_span(&origin, at, &words[4..])?;
        }
        Word::Read { .. } => check_span(&origin, at, &words)?,
        _ => return Err(Refusal::SplitPair),
    }
    Ok(Plan { words })
}

fn check_span(origin: &Origins<'_>, at: usize, span: &[Word]) -> Result<(), Refusal> {
    let Word::Read {
        site,
        pair,
        offset,
        words,
        word: first,
    } = span[0]
    else {
        return Err(Refusal::SplitPair);
    };
    let load = &origin.graph.nodes[site].inst;
    if !pair.is_multiple_of(2)
        || !first.is_multiple_of(4)
        || first as usize + span.len() > words as usize
        || load
            .field("SDATA")
            .is_none_or(|r| !r.is_multiple_of(4) || r + u32::from(words) > 106)
    {
        return Err(Refusal::Alignment);
    }
    for (n, &word) in span.iter().enumerate() {
        let expected = Word::Read {
            site,
            pair,
            offset,
            words,
            word: first + n as u8,
        };
        if word != expected {
            return Err(Refusal::SplitPair);
        }
    }
    if !unconditional(origin.graph, site) {
        return Err(Refusal::Control);
    }
    origin.image_load_no_pending_overlap(site, None)?;
    origin
        .image_site_waits(at, site)
        .map_err(|_| Refusal::PendingOverlap)
}

/// A host cannot issue a speculative descriptor read for an untaken arm.
/// Removing the producer must disconnect every terminal from the entry.
fn unconditional(graph: &Graph, site: usize) -> bool {
    let mut todo = vec![0];
    let mut visited = vec![false; graph.nodes.len()];
    while let Some(n) = todo.pop() {
        if n == site || std::mem::replace(&mut visited[n], true) {
            continue;
        }
        let flow = graph.nodes[n].flow;
        if flow == Flow::End {
            return false;
        }
        todo.extend(flow.successors());
    }
    true
}
