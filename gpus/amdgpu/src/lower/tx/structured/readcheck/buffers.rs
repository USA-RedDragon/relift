use super::super::Flow;
use super::{Graph, Options, Proof, Res, Tx, View, check, coverage, fault, op, stop};
use crate::Inst;

/// Directory slot = position in the returned list, up to 16 slots. Each
/// entry is [base in dwords, byte extent, stride, records]. ABI memory base
/// must be zero. The caller must validate descriptor controls and freeze
/// the complete ordered, readable, non-aliased range before execution.
/// Source is (checked site, first payload word), or None for launch SGPRs.
/// Kind 0: raw OOB3 stride zero, or OOB0/1 indexed when end is nonzero.
/// Kind 2: descriptor format; 3: instruction format. Both require OOB0/1.
/// Strided ranges require aligned stride covering the entire field (end in
/// bytes, or the rounded descriptor element size). No swizzle or ADD_TID.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct CheckedBuffer {
    pub site: usize,
    pub descriptor: u32,
    pub source: Option<(u32, u32)>,
    pub kind: u32,
    pub end: u32,
}

pub(in super::super) struct Load {
    pub dst: u32,
    pub words: u32,
    pub root: u32,
    pub scalar: u32,
    pub address: std::ops::Range<u32>,
}

pub(in super::super) fn vector(i: &Inst) -> bool {
    matches!(i.encoding().name, "ENC_MUBUF" | "ENC_MTBUF")
}

pub(in super::super) fn decode(i: &Inst) -> Res<Load> {
    let (_, words) = if i.encoding().name == "ENC_MTBUF" {
        crate::cfg::ngg::typed_end(i)
            .ok_or_else(|| stop("pixel buffer typed format or address"))?;
        (4, u32::from(i.op().opcode) + 1)
    } else if i.encoding().name == "ENC_MUBUF" && i.name().starts_with("BUFFER_LOAD_FORMAT_") {
        if i.op().opcode > 3
            || i.field("OFFEN") != Some(0)
            || i.field("OFFSET") != Some(0)
            || i.field("SOFFSET") != Some(128)
        {
            return Err(stop("pixel buffer formatted address or D16"));
        }
        (4, u32::from(i.op().opcode) + 1)
    } else if i.encoding().name == "ENC_MUBUF" && i.name().starts_with("BUFFER_LOAD_") {
        crate::lower::vmem::raw_load(i)?
    } else {
        return Err(stop("pixel buffer visible effect"));
    };
    let field = |key| i.field(key).ok_or_else(|| stop("pixel buffer field"));
    let dst = field("VDATA")?;
    let root = field("SRSRC")? * 4;
    let scalar = field("SOFFSET")?;
    let first = field("VADDR")?;
    let end = first + field("IDXEN")? + field("OFFEN")?;
    if dst + words > 256 || root + 4 > 108 || end > 256 || !matches!(scalar, 0..=107 | 128..=192) {
        return Err(stop("pixel buffer register span"));
    }
    if i.encoding().name == "ENC_MUBUF"
        && (i.raw[0] & 0x0003_c000 != 0 || i.raw[1] & 0x00e0_0000 != 0)
    {
        return Err(stop("pixel buffer cache, LDS or TFE controls"));
    }
    Ok(Load {
        dst,
        words,
        root,
        scalar,
        address: first..end,
    })
}

impl Proof {
    pub(super) fn record_buffer(
        &mut self,
        graph: &Graph,
        site: usize,
        options: &Options,
    ) -> Res<()> {
        let i = &graph.nodes[site].inst;
        let descriptor = decode(i)?.root;
        if self.buffers.len() == 16 {
            return Err(stop("checked buffer slot limit"));
        }
        if self.cutoff.is_some()
            || graph.nodes[..site]
                .iter()
                .any(|n| !matches!(n.flow, Flow::Next(_)))
        {
            return Err(stop("checked buffer after control"));
        }
        if self.buffers.is_empty()
            && graph
                .nodes
                .iter()
                .enumerate()
                .any(|(k, n)| n.flow.successors().any(|j| j <= k))
        {
            return Err(stop("checked buffer cyclic descriptor"));
        }
        let source = self.source(graph, site, descriptor, options)?;
        let (kind, end) = crate::lower::vmem::pixel_buffer_layout(i);
        self.buffers.push(CheckedBuffer {
            site,
            descriptor,
            source,
            kind,
            end,
        });
        Ok(())
    }

    fn source(
        &self,
        graph: &Graph,
        site: usize,
        root: u32,
        options: &Options,
    ) -> Res<Option<(u32, u32)>> {
        let mask = 15u128 << root;
        let mut waited = false;
        for (k, node) in graph.nodes[..site].iter().enumerate().rev() {
            let i = &node.inst;
            if let Some((index, dst)) = self.reads[k] {
                let end = dst + self.sites[index as usize].words;
                if root < end && dst < root + 4 {
                    if dst > root || end < root + 4 {
                        return Err(stop("checked buffer split descriptor"));
                    }
                    if !waited {
                        return Err(stop("checked buffer pending descriptor"));
                    }
                    return Ok(Some((index, root - dst)));
                }
                continue;
            }
            if i.name() == "S_WAITCNT" && i.raw[0] & 0x3f00 == 0 {
                waited = true;
            }
            let writes = if let Some(effect) = coverage::effect(i) {
                coverage::writes(i, effect, options.wave64)?
            } else if let Some(data) = super::super::scalar::decode(i) {
                data.writes
            } else if i.name().contains("READLANE")
                || i.name().contains("READFIRSTLANE")
                || i.field("SDST").is_some_and(|r| r < 106)
            {
                return Err(stop("checked buffer descriptor writer"));
            } else {
                0
            };
            if writes & mask != 0 {
                return Err(stop("checked buffer modified descriptor"));
            }
        }
        if root + 4 > options.user_sgprs {
            return Err(stop("checked buffer unavailable descriptor"));
        }
        Ok(None)
    }
}

impl View<'_> {
    pub(in super::super) fn load_buffer(&self, t: &mut Tx, i: &Inst, site: usize) -> Res<bool> {
        if !vector(i) {
            return Ok(false);
        }
        let slot = self
            .proof
            .buffers
            .iter()
            .position(|b| b.site == site)
            .ok_or_else(|| stop("checked buffer missing recipe"))? as u32;
        let len = t.window_words();
        let valid = t.testk(op::U_GREATER_THAN_EQUAL, len, 64);
        if self.proof.on_demand {
            self.authorize_buffer(t, slot, valid);
        } else {
            check(t, valid, fault::RESOURCE);
        }
        let directory = entry(t, slot);
        t.buffer_access(i, Some(directory))?;
        Ok(true)
    }
}

pub(super) fn entry(t: &mut Tx, slot: u32) -> [u32; 4] {
    std::array::from_fn(|column| {
        let index = t.cu(4 * slot + column as u32);
        let ptr = t.window_ptr(index);
        t.m.emit(op::LOAD, t.u32t, &[ptr])
    })
}
