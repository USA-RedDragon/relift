//! Isolated producer-stage operation. This is not a launch or control-flow proof.

use super::{Tx, decode_form, op, result_words};
use crate::Isa;
use crate::cfg::{Flow, Graph, Shape, WaveSize, scalar_writes};
use crate::lower::{KAT_VGPR, KAT_WORDS, LowerError, Options};

/// Immutable owner data. Node numbers refer to the original decoded graph.
#[derive(Debug)]
pub struct Site {
    pub producer: usize,
    pub node: usize,
    pub base: u32,
    pub op: u32,
    pub module: Vec<u32>,
}

/// The buffer owner proves this exact S_BUFFER_LOAD_DWORDX8, including
/// outstanding writers, byte bounds and lifetime. The path contains executed
/// nodes from entry through the MIMG, not all reachable instructions.
pub struct Witness<'a> {
    pub path: &'a [usize],
    pub producer: usize,
}

fn stop(reason: &str) -> LowerError {
    LowerError::Unsupported(format!("FAST image {reason}"))
}

fn origin(graph: &Graph, proof: &Witness<'_>, base: u32) -> Result<(), LowerError> {
    let Some((_, prefix)) = proof.path.split_last() else {
        return Err(stop("empty path"));
    };
    if graph.shape != Shape::Acyclic || proof.path.first() != Some(&0) || base > 96 {
        return Err(stop("path or register span"));
    }
    let mut seen = false;
    let mut waited = false;
    for (&n, &next) in prefix.iter().zip(&proof.path[1..]) {
        let at = graph.nodes.get(n).ok_or_else(|| stop("node"))?;
        if !at.flow.successors().any(|to| to == next) || at.inst.isa != Isa::Ps5 {
            return Err(stop("edge"));
        }
        let i = &at.inst;
        if n == proof.producer {
            if i.name() != "S_BUFFER_LOAD_DWORDX8" || i.field("SDATA") != Some(base) {
                return Err(stop("producer or destination"));
            }
            seen = true;
        } else if seen {
            if scalar_writes(i, WaveSize::Wave64) & (255u128 << base) != 0 {
                return Err(stop("descriptor clobber"));
            }
            waited |= i.name() == "S_WAITCNT" && i.raw[0] & 0x3f80 == 0;
        }
    }
    if !seen || !waited {
        return Err(stop("missing producer or LGKM wait"));
    }
    Ok(())
}

/// Lower only the reached operation, with ready VGPRs and no outstanding
/// destination writes. One invocation, set 0 binding 0: KAT_WORDS scratch
/// with EXEC at 126:127 and VGPRs at KAT_VGPR + 64 * reg + lane. No KAT
/// memory or exports. Set 1 binding 3: the authorized combined view. Only
/// the MIMG destinations change. The owner must join the same path, module,
/// lane mask and frozen buffer witness through the fence before consumption.
pub fn lower(graph: &Graph, proof: Witness<'_>) -> Result<Site, LowerError> {
    const { assert!(KAT_VGPR + 256 * 64 <= KAT_WORDS) };
    let (&site, prefix) = proof.path.split_last().ok_or_else(|| stop("empty path"))?;
    let n = graph.nodes.get(site).ok_or_else(|| stop("site"))?;
    let i = &n.inst;
    let [w, z, ..] = i.raw;
    let query = i.name() == "IMAGE_GET_RESINFO";
    let dim = w >> 3 & 7;
    let mask = w >> 8 & 15;
    if i.isa != Isa::Ps5
        || !(query || i.name() == "IMAGE_LOAD")
        || dim > 1
        || z >> 30 != 0
        || (dim == 0 && query && mask != 1)
        || w & 0x1000 != 0
    {
        return Err(stop("requires full-word LOAD or axis query"));
    }
    let base = (z >> 16 & 31) * 4;
    origin(graph, &proof, base)?;
    let Flow::Next(next) = n.flow else {
        return Err(stop("VM wait"));
    };
    if graph
        .nodes
        .get(next)
        .is_none_or(|n| n.inst.raw[0] != 0xbf8c_0000)
    {
        return Err(stop("VM wait"));
    }
    let form = decode_form(i, true).map_err(|_| stop("operands"))?;
    if (z >> 8 & 255) + result_words(i) > 256 {
        return Err(stop("destination"));
    }
    let previous = if query {
        let mov = prefix
            .iter()
            .rev()
            .map(|&n| &graph.nodes[n].inst)
            .find(|i| !matches!(i.name(), "S_WAITCNT" | "S_BUFFER_LOAD_DWORDX8" | "S_NOP"));
        if mov.is_none_or(|m| m.raw[0] != (0x7e00_0280 | (z & 255) << 17)) {
            return Err(stop("query level zero"));
        }
        mov
    } else {
        None
    };
    let mut t = Tx::new(&Options::known_answer_compute());
    t.wave64 = true;
    t.kat_stride = 64;
    let void = t.m.t_void();
    let ty = t.m.t_fn(void);
    let main = t.m.id();
    let entry = t.m.id();
    t.m.emit_void(op::FUNCTION, &[void, main, 0, ty]);
    t.m.emit_void(op::LABEL, &[entry]);
    let splice = t.m.body.len();
    let exec = t.sreg(126);
    t.lanes(exec, |t, lane| {
        let float = t.m.t_f32();
        let (image, resource) = form.resource(t, float);
        form.fetch(t, i, previous, image, resource, lane)
    })?;
    t.m.emit_void(op::RETURN, &[]);
    t.m.emit_void(op::FUNCTION_END, &[]);
    Ok(Site {
        producer: proof.producer,
        node: site,
        base,
        op: 0x10000 | (u32::from(i.op().opcode) << 7) | (dim << 4) | mask,
        module: t.finish(main, splice, true),
    })
}
