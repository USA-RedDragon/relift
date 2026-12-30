use super::super::lanes;
use super::{CheckedSite, Graph, Res, Tx, stop};
use crate::Inst;
use crate::cfg::Flow;
use std::collections::BTreeMap;

pub(in super::super) const ZERO_M0: u32 = 0xbefc_0380;

pub(in super::super) fn addtid(i: &Inst) -> bool {
    matches!(i.name(), "DS_READ_ADDTID_B32" | "DS_WRITE_ADDTID_B32")
}

/// Only whole, exact invocations access a slot. Require disjoint wave spans,
/// a fixed base and a drained LGKM counter before any subsequent operation.
/// The caller must reserve the addressed LDS bytes for this wave alone.
pub(super) fn prove(graph: &Graph, wide: bool) -> Res<bool> {
    if !graph.nodes.iter().any(|node| addtid(&node.inst)) {
        return Ok(false);
    }
    let span = if wide { 256 } else { 128 };
    let mut keys = BTreeMap::new();
    let mut accesses = vec![None; graph.nodes.len()];
    let mut edges = Vec::with_capacity(graph.nodes.len());
    for (n, node) in graph.nodes.iter().enumerate() {
        let mut successors = node.flow.successors();
        edges.push([successors.next(), successors.next()]);
        let i = &node.inst;
        let [w, z, ..] = i.raw;
        if !addtid(i) {
            if i.name().starts_with("DS_") {
                return Err(stop("checked ADDTID shared LDS"));
            }
            if i.field("SDST") == Some(124) && w != ZERO_M0 {
                return Err(stop("checked ADDTID changing M0"));
            }
            continue;
        }
        let write = i.name() == "DS_WRITE_ADDTID_B32";
        let unused = if write { !0xff00 } else { 0x00ff_ffff };
        let offset = w & 65535;
        if w & 0x30003 != 0 || z & unused != 0 || offset + span > 65536 {
            return Err(stop("checked ADDTID controls or range"));
        }
        let Flow::Next(next) = node.flow else {
            return Err(stop("checked ADDTID flow"));
        };
        let wait = &graph.nodes[next].inst;
        if wait.name() != "S_WAITCNT" || wait.raw[0] & 0x3f80 != 0 {
            return Err(stop("checked ADDTID needs LGKM drain"));
        }
        let index = keys.len();
        accesses[n] = Some((*keys.entry(offset).or_insert(index), write));
    }
    if keys
        .keys()
        .zip(keys.keys().skip(1))
        .any(|(a, b)| b - a < span)
    {
        return Err(stop("checked ADDTID cross-lane alias"));
    }
    lanes::prove_slots(&edges, 1, |n| {
        let i = &graph.nodes[n].inst;
        let zero = i.raw[0] == ZERO_M0;
        (zero || addtid(i)).then_some((0, zero))
    })
    .map_err(|_| stop("checked ADDTID undefined M0"))?;
    lanes::prove_slots(&edges, keys.len(), |n| accesses[n])
        .map_err(|_| stop("checked ADDTID undefined slot"))?;
    Ok(true)
}

/// Function-local register storage is initialized afresh per invocation.
/// Keys above the architectural VGPR file cannot alias any guest operand.
pub(super) fn emit(t: &mut Tx, i: &Inst) -> bool {
    if !addtid(i) {
        return i.raw[0] == ZERO_M0;
    }
    let [w, z, ..] = i.raw;
    let slot = t.reg_var(false, 256 + (w & 65535) / 4);
    let lane = t.cu(0);
    if i.name() == "DS_WRITE_ADDTID_B32" {
        let value = t.vreg(z >> 8 & 255, lane);
        t.st(slot, value);
    } else {
        let value = t.ld(slot);
        t.set_vreg(z >> 24, lane, value);
    }
    true
}

pub(in super::super) fn width(i: &Inst) -> Option<u32> {
    match i.name() {
        "GLOBAL_LOAD_DWORD" => Some(1),
        "GLOBAL_LOAD_DWORDX2" => Some(2),
        "GLOBAL_LOAD_DWORDX3" => Some(3),
        "GLOBAL_LOAD_DWORDX4" => Some(4),
        _ => None,
    }
}

/// A contiguous copy is a proof only if no edge enters part way through it.
fn source(graph: &Graph, n: usize, reg: u32) -> Res<u32> {
    let error = || stop("checked GLOBAL varying or indirect address");
    let prev = n.checked_sub(1).ok_or_else(error)?;
    let p = &graph.nodes[prev];
    if p.flow != Flow::Next(n)
        || graph.nodes.iter().any(|node| match node.flow {
            Flow::Jump(to) | Flow::Branch { taken: to, .. } => to == n,
            _ => false,
        })
        || p.inst.raw[0] & !511 != 0x7e00_0200 | reg << 17
    {
        return Err(error());
    }
    Ok(p.inst.raw[0] & 511)
}

pub(super) fn global(graph: &Graph, n: usize, words: u32, users: u32) -> Res<CheckedSite> {
    let [w, z, ..] = graph.nodes[n].inst.raw;
    if w & 0x0003_7800 != 0 || z & 0x0080_ff00 != 0 || (z >> 24) + words > 256 {
        return Err(stop("checked GLOBAL controls or range"));
    }
    let addr = z & 255;
    let mut root = z >> 16 & 127;
    let mut offset = w & 0x7ff;
    if matches!(root, 125 | 127) {
        if addr == 255 {
            return Err(stop("checked GLOBAL address span"));
        }
        let upper = source(graph, n, addr + 1)?;
        root = source(graph, n - 1, addr)?;
        if upper != root + 1 {
            return Err(stop("checked GLOBAL split pointer"));
        }
    } else {
        let delta = match source(graph, n, addr)? {
            c @ 128..=192 => c - 128,
            255 => graph.nodes[n - 1].inst.raw[1],
            _ => return Err(stop("checked GLOBAL dynamic index")),
        };
        offset = offset
            .checked_add(delta)
            .ok_or_else(|| stop("checked GLOBAL offset wrap"))?;
    }
    if root + 2 > users.min(32) || root & 1 != 0 {
        return Err(stop("checked GLOBAL late or unaligned root"));
    }
    if offset & 3 != 0 || offset > 0xfffff - 8 * u32::from(words == 3) {
        return Err(stop("checked GLOBAL offset range"));
    }
    Ok(CheckedSite {
        root,
        offset,
        words,
    })
}
