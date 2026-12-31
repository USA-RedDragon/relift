use super::super::{dpp, facts, image_forms, scalar};
use super::{
    CheckedSite, Graph, Options, Proof, Res, Tx, batch, build, coverage, fault, op, pointer, stop,
};
use crate::Inst;
use crate::cfg::{WaveSize, scalar_writes};

pub(in super::super) mod math;

/// Frozen v2 recipe. Each source tuple is (producer site plus one, first
/// payload word), in rl_ps_source order. None selects the launch pair or V# at
/// site.root or the launch word at offset_register. No register means zero.
/// site.offset is the immediate, not the resolved request displacement.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct CheckedRead {
    pub site: CheckedSite,
    pub buffer: bool,
    pub source: Option<(u32, u32)>,
    pub offset_register: Option<u32>,
    pub delta: Option<(u32, u32)>,
}

impl CheckedSite {
    /// Same private draw and v2 layout as lower_batch_v2. Freeze one common
    /// version and extent ceiling, retain the per-site bounds on the host,
    /// and decode against original answers with rl_ps_batch_roots. Restart
    /// from launch on a version change, discarding every resident answer.
    pub fn lower_roots(words: &[u32], options: &Options) -> Res<(Vec<u32>, Vec<CheckedRead>)> {
        let mut reads = Vec::new();
        let (module, _, _) = build(
            words,
            options,
            super::Directory::Absent,
            true,
            Some(&mut reads),
            None,
        )?;
        Ok((module, reads))
    }
}

pub(in super::super) fn decode(i: &Inst) -> Res<(u32, CheckedSite)> {
    if i.raw[1] & (1 << 20) != 0 {
        return Err(stop("checked negative immediate"));
    }
    match i.raw[1] >> 25 {
        0..=107 | 125 => (),
        124 => return Err(stop("checked offset M0")),
        _ => return Err(stop("checked offset special register")),
    }
    if i.name().starts_with("S_BUFFER_") {
        return super::scalarbuffer::decode(i);
    }
    let mut immediate = *i;
    immediate.raw[1] = (125 << 25) | (i.raw[1] & 0x01ff_ffff);
    pointer(&immediate)
}

struct Origins<'a> {
    wide: bool,
    users: u32,
    incoming: Vec<Vec<usize>>,
    writes: Vec<u128>,
    proof: &'a Proof,
}

impl Origins<'_> {
    /// Follow every incoming edge, including latches, until a definition
    /// covers the range. A partial write cannot preserve a pair's authority.
    fn source(&self, n: usize, reg: u32, words: u32, role: &str) -> Res<Option<(u32, u32)>> {
        let fail = |why: &str| stop(&format!("checked {role} {why}"));
        if reg + words > 108 {
            return Err(fail("range"));
        }
        let mask = ((1u128 << words) - 1) << reg;
        let mut seen = vec![false; self.incoming.len()];
        let mut stack = vec![n];
        let mut unique: Option<Option<(u32, u32)>> = None;
        while let Some(k) = stack.pop() {
            if std::mem::replace(&mut seen[k], true) {
                continue;
            }
            if k == 0 {
                if reg + words > self.users {
                    return Err(fail("unavailable"));
                }
                if unique.replace(None).flatten().is_some() {
                    return Err(fail("join"));
                }
            }
            for &p in &self.incoming[k] {
                if self.writes[p] & mask == 0 {
                    stack.push(p);
                    continue;
                }
                let Some((site, dst)) = self.proof.reads[p] else {
                    return Err(fail("computed or split"));
                };
                if p >= n || dst > reg || dst + self.proof.sites[site as usize].words < reg + words
                {
                    return Err(fail("computed or split"));
                }
                let from = Some((site + 1, reg - dst));
                if unique.replace(from).is_some_and(|old| old != from) {
                    return Err(fail("join"));
                }
            }
        }
        unique.ok_or_else(|| fail("unreachable"))
    }
}

pub(in super::super) fn prove(
    graph: &Graph,
    options: &Options,
    proof: &mut Proof,
    math: Option<&mut math::Plan>,
) -> Res<()> {
    if proof.sites.is_empty() {
        return Err(stop("checked no reads"));
    }
    let wave = if options.wave64 {
        WaveSize::Wave64
    } else {
        WaveSize::Wave32
    };
    let mut incoming = vec![Vec::new(); graph.nodes.len()];
    let mut writes = Vec::with_capacity(graph.nodes.len());
    for (n, node) in graph.nodes.iter().enumerate() {
        for next in node.flow.successors() {
            incoming[next].push(n);
        }
        let i = &node.inst;
        let (mask, scalar_data) = if i.encoding().name == "ENC_SMEM" {
            let (dst, width) = Tx::pixel_snapshot_span(i)?;
            (((1u128 << width) - 1) << dst, true)
        } else if coverage::effect(i).is_some() || i.name() == facts::firstlane::NAME {
            (coverage::mask_writes(i).0, false)
        } else if image_forms::sampled(i.name()) || dpp::present(i) {
            (0, false)
        } else if let Some(alu) = scalar::decode(i) {
            (alu.writes, true)
        } else {
            (scalar_writes(i, wave), false)
        };
        let pair = 3u128 << 106;
        let exact = math.is_some() && scalar_data;
        writes.push(if options.wave64 && !exact && mask & pair != 0 {
            mask | pair
        } else {
            mask
        });
    }
    let origins = Origins {
        wide: options.wave64,
        users: options.user_sgprs,
        incoming,
        writes,
        proof,
    };
    if let Some(plan) = math {
        let (recipes, dependencies) = math::prove(graph, &origins, plan)?;
        proof.math = true;
        proof.recipes = recipes;
        proof.runs = Some(batch::runs(graph, proof, &dependencies)?);
        return Ok(());
    }
    let mut reads = Vec::with_capacity(proof.sites.len());
    for (n, &read) in proof.reads.iter().enumerate() {
        let Some((index, _)) = read else { continue };
        let i = &graph.nodes[n].inst;
        let site = proof.sites[index as usize];
        let buffer = i.name().starts_with("S_BUFFER_");
        let source = origins.source(n, site.root, if buffer { 4 } else { 2 }, "base")?;
        let reg = i.raw[1] >> 25;
        let offset_register = (reg != 125).then_some(reg);
        let delta = match offset_register {
            Some(r) => origins.source(n, r, 1, "offset")?,
            None => None,
        };
        reads.push(CheckedRead {
            site,
            buffer,
            source,
            offset_register,
            delta,
        });
    }
    proof.recipes = reads;
    proof.runs = Some(batch::runs(graph, proof, &[])?);
    Ok(())
}

pub(super) fn address(
    t: &mut Tx,
    read: CheckedRead,
    base: u32,
    extent: u32,
    checks: &mut Vec<(u32, u32)>,
) -> (u32, u32) {
    let s = read.site;
    let delta = match read.offset_register {
        Some(r) => t.sreg(r),
        None => t.cu(0),
    };
    let fits = t.testk(op::U_LESS_THAN_EQUAL, delta, i32::MAX as u32 - s.offset);
    checks.push((fits, fault::OUTSIDE));
    let offset = t.opk(op::I_ADD, delta, s.offset);
    let end = t.opk(op::I_ADD, offset, 4 * s.words);
    let within = t.test(op::U_GREATER_THAN_EQUAL, extent, end);
    checks.push((within, fault::OUTSIDE));
    let base = if read.buffer {
        super::scalarbuffer::address(t, base, s.root, end, checks)
    } else {
        base
    };
    let lo = t.lo(base);
    let bits = t.op(op::BITWISE_OR, lo, delta);
    let low = t.opk(op::BITWISE_AND, bits, 3);
    let aligned = t.testk(op::I_EQUAL, low, 0);
    checks.push((aligned, fault::MISALIGNED));
    let nonzero = t.nz64(base);
    let fits = t.testk64(op::U_LESS_THAN, base, 1 << 48);
    let valid = t.and_b(nonzero, fits);
    checks.push((valid, fault::WRAP));
    let displacement = t.zext(offset);
    let va = t.op64(op::I_ADD, base, displacement);
    let fits = t.testk64(
        op::U_LESS_THAN_EQUAL,
        va,
        (1 << 48) - u64::from(4 * s.words),
    );
    checks.push((fits, fault::WRAP));
    (offset, va)
}
