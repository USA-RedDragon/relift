use crate::Inst;
use crate::cfg::{Flow, Graph, vmem_wait_count};
use crate::lower::salu::F32_INLINE;
use crate::lower::tx::VCC_LO;
use crate::table::Kind;

fn reads_vcc(i: &Inst, written: u128) -> bool {
    if written == 0 {
        return false;
    }
    if matches!(i.name(), "S_CBRANCH_VCCZ" | "S_CBRANCH_VCCNZ") {
        return true;
    }
    i.op().operands.iter().filter(|op| op.input).any(|op| {
        let base = match (op.field, op.kind, op.field.and_then(|f| i.field(f))) {
            (_, Kind::Vcc, _) => return true,
            (Some("SBASE"), _, Some(b)) => 2 * b,
            (Some("SSRC0" | "SSRC1" | "SRC0" | "SRC1" | "SRC2" | "SOFFSET"), _, Some(r)) => r,
            _ => return false,
        };
        base == 251
            || (base..base + u32::from(op.bits).div_ceil(32))
                .any(|r| r < 128 && written & (1 << r) != 0)
    })
}

/// A decoded DS access and its unique defining store, indexed by graph node
/// and wave lane. For stores the two sites coincide. Values are raw bits.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct NggLdsAccess {
    pub node: usize,
    pub lane: u32,
    pub byte: u32,
    pub writer: usize,
    pub writer_lane: u32,
    pub value: u32,
}

fn independent_vector(i: &Inst, pending: u8, load: u128) -> bool {
    let count = match i.name() {
        "V_MBCNT_LO_U32_B32" | "V_MBCNT_HI_U32_B32" => 2,
        "V_LSHL_ADD_U32" => 3,
        _ => return false,
    };
    i.encoding().name == "ENC_VOP3"
        && i.raw[0] & 0xff00 == 0
        && i.raw[0] as u8 != pending
        && i.raw[1] >> (9 * count) == 0
        && (0..count).all(|n| match i.raw[1] >> (9 * n) & 511 {
            r @ 0..=107 => load & (1 << r) == 0,
            128..=208 | 240..=248 => true,
            r @ 256..=511 => r != 256 + u32::from(pending),
            _ => false,
        })
}

fn integer(i: &Inst, src: u32) -> Option<u32> {
    match src {
        128..=192 => Some(src - 128),
        193..=208 => Some(192u32.wrapping_sub(src)),
        255 => i.field("LITERAL"),
        _ => None,
    }
}

type Registers = [Option<u32>; 256];

/// Plain, explicit word operands only. Missing operands are inline zero.
/// No condition input or scalar output is implicit in this set. In the
/// single-wave trace only proved wave words become inline zero (128).
#[derive(Clone, Copy)]
struct Address {
    dst: u8,
    sources: [u32; 3],
}

impl Address {
    fn decode(i: &Inst, known: u128) -> Option<Self> {
        if known == 0 || !crate::cfg::ngg::plain(i) {
            return None;
        }
        let count = match i.name() {
            "V_MOV_B32" => 1,
            "V_LSHLREV_B32" | "V_LSHRREV_B32" | "V_ADD_NC_U32" => 2,
            "V_LSHL_ADD_U32" | "V_ADD_LSHL_U32" | "V_LSHL_OR_B32" => 3,
            _ => return None,
        };
        let mut sources = [128; 3];
        sources[0] = i.field("SRC0")?;
        if count >= 2 {
            sources[1] = i
                .field("SRC1")
                .or_else(|| i.field("VSRC1").map(|v| v + 256))?;
        }
        if count == 3 {
            sources[2] = i.field("SRC2")?;
        }
        let mut found = false;
        for src in &mut sources {
            match *src {
                0..=107 if known & (1 << *src) != 0 => {
                    *src = 128;
                    found = true;
                }
                128..=208 | 240..=248 | 255..=511 => {}
                _ => return None,
            }
        }
        found.then_some(Self {
            dst: i.field("VDST")? as u8,
            sources,
        })
    }

    fn independent(self, pending: u8) -> bool {
        self.dst != pending && !self.sources.contains(&(256 + u32::from(pending)))
    }

    fn evaluate(self, i: &Inst, v: &mut Registers) -> Option<()> {
        let [a, b, c] = self.sources.map(|code| value(i, v, code));
        let (a, b, c) = (a?, b?, c?);
        v[self.dst as usize] = Some(match i.name() {
            "V_MOV_B32" => a,
            "V_LSHLREV_B32" => b.wrapping_shl(a),
            "V_LSHRREV_B32" => b.wrapping_shr(a),
            "V_ADD_NC_U32" => a.wrapping_add(b),
            "V_LSHL_ADD_U32" => a.wrapping_shl(b).wrapping_add(c),
            "V_ADD_LSHL_U32" => a.wrapping_add(b).wrapping_shl(c),
            "V_LSHL_OR_B32" => a.wrapping_shl(b) | c,
            _ => return None,
        });
        Some(())
    }
}

fn value(i: &Inst, v: &Registers, code: u32) -> Option<u32> {
    match code {
        256..=511 => v[(code - 256) as usize],
        240..=248 => Some(F32_INLINE[(code - 240) as usize]),
        _ => integer(i, code),
    }
}

fn vector(i: &Inst, lane: u32, v: &mut Registers) -> Option<()> {
    let word = i.raw[0];
    let src = |code| value(i, v, code);
    let dst = (word >> 17 & 255) as usize;
    match (i.name(), i.encoding().name) {
        ("V_MOV_B32", "ENC_VOP1" | "VOP1_INST_LITERAL") => v[dst] = Some(src(word & 511)?),
        ("V_MBCNT_LO_U32_B32", "ENC_VOP3") if word & 0xff00 == 0 && i.raw[1] >> 18 == 0 => {
            let mask = src(i.raw[1] & 511)?;
            let add = src(i.raw[1] >> 9 & 511)?;
            v[(word & 255) as usize] =
                Some(add.wrapping_add((mask & ((1 << lane) - 1)).count_ones()));
        }
        (name, "ENC_VOP2" | "VOP2_INST_LITERAL") => {
            let a = src(word & 511)?;
            let b = v[(word >> 9 & 255) as usize]?;
            v[dst] = Some(match name {
                "V_LSHLREV_B32" => b.wrapping_shl(a),
                "V_LSHRREV_B32" => b.wrapping_shr(a),
                "V_AND_B32" => a & b,
                "V_OR_B32" => a | b,
                "V_XOR_B32" => a ^ b,
                "V_ADD_NC_U32" => a.wrapping_add(b),
                _ => return None,
            });
        }
        _ => return None,
    }
    Some(())
}

/// Conditional on one Wave32 AUTO triangle list, a single 512-byte LDS
/// block, prefix EXEC and v5 = zero-based vertex ID. This does not establish
/// those launch facts or validate exports. The wave index in merged wave
/// info (s3 bits 24..27) is zero. Other entry inputs remain unknown.
pub fn ngg_lds_payload(graph: &Graph, vertices: u32) -> Option<Vec<NggLdsAccess>> {
    super::publication(graph)?;
    trace(graph, vertices, &mut false)
}

pub(super) fn trace(
    graph: &Graph,
    vertices: u32,
    vcc_read: &mut bool,
) -> Option<Vec<NggLdsAccess>> {
    simulate(graph, vertices, vcc_read, true, true)
}

/// AUTO and zero offsets define the vertex IDs, not an arbitrary lane ordering.
/// Discharge both assumptions by dropping those definitions and entry EXEC.
/// A single triangle cannot split across primitive groups.
pub(super) fn triangle_stop(graph: &Graph) -> &'static str {
    if trace(graph, 3, &mut false).is_none() {
        "NGG LDS single triangle payload unproved"
    } else if simulate(graph, 3, &mut false, false, true).is_none() {
        "NGG LDS entry EXEC unproved"
    } else if simulate(graph, 3, &mut false, false, false).is_none() {
        "NGG LDS v5 lane order unproved"
    } else {
        "NGG LDS draw witness required; cull predicate unproved"
    }
}

fn simulate(
    graph: &Graph,
    vertices: u32,
    vcc_read: &mut bool,
    prefix_known: bool,
    ordered: bool,
) -> Option<Vec<NggLdsAccess>> {
    let mut vcc = 0u128;
    let mut wave = 0u128;
    if !(3..=32).contains(&vertices) || !vertices.is_multiple_of(3) {
        return None;
    }
    let last = graph
        .nodes
        .iter()
        .rposition(|n| n.inst.encoding().name == "ENC_DS")?;
    let mut regs: Vec<Registers> = vec![[None; 256]; 32];
    for lane in 0..vertices {
        regs[lane as usize][5] = ordered.then_some(lane);
    }
    let prefix = u32::MAX >> (32 - vertices);
    let mut exec = prefix_known.then_some(prefix);
    let mut slots: [Option<NggLdsAccess>; 128] = [None; 128];
    let mut written = [false; 128];
    let mut events = Vec::new();
    let mut pending = None;
    let mut merged = true;
    let mut load = 0u128;
    let mut scc = None;
    let mut at = 0;
    while at <= last || pending.is_some() {
        let node = graph.nodes.get(at)?;
        let i = &node.inst;
        let word = i.raw[0];
        let name = i.name();
        let address = Address::decode(i, wave);
        if let Some(reg) = pending
            && !matches!(name, "S_WAITCNT" | "S_LSHR_B32" | "S_CMP_GT_U32")
            && (at <= last
                || !address.map_or_else(
                    || independent_vector(i, reg, load),
                    |op| op.independent(reg),
                ))
        {
            return None;
        }
        if reads_vcc(i, vcc) && address.is_none() {
            *vcc_read = true;
            return None;
        }
        let dst = word >> 16 & 127;
        match name {
            "S_WAITCNT" if vmem_wait_count(i).is_some() && word & 0x3f00 == 0 => {
                pending = None;
                load = 0;
            }
            "S_BARRIER" => written.fill(false),
            "S_MOV_B64" if dst == 126 => exec = Some(integer(i, word & 255)?),
            "S_MOV_B32" | "S_MOV_B64" if load == 0 => {
                let width = if name == "S_MOV_B64" { 2 } else { 1 };
                if dst + width > 106 || !dst.is_multiple_of(width) {
                    return None;
                }
                wave &= !(((1u128 << width) - 1) << dst);
                merged &= !(dst..dst + width).contains(&3);
            }
            "S_LOAD_DWORDX4" => {
                let base = i.field("SDATA")?;
                if base > 102 || !base.is_multiple_of(4) {
                    return None;
                }
                let dsts = 15u128 << base;
                let pointer = 3u128 << (2 * i.field("SBASE")?);
                let offset = 1u128 << i.field("SOFFSET")?;
                if load & (dsts | pointer | offset) != 0 {
                    return None;
                }
                wave &= !dsts;
                load |= dsts;
                merged &= load & (1 << 3) == 0;
            }
            "S_BITCMP1_B32" | "S_CMP_GT_U32" => {
                if [word & 255, word >> 8 & 255]
                    .into_iter()
                    .any(|r| r < 128 && load & (1 << r) != 0)
                {
                    return None;
                }
                scc = None;
            }
            "S_AND_B32" | "S_LSHR_B32" if dst <= VCC_LO + 1 => {
                if [dst, word & 255, word >> 8 & 255]
                    .into_iter()
                    .any(|r| r < 128 && load & (1 << r) != 0)
                {
                    return None;
                }
                if dst >= VCC_LO {
                    vcc |= 1 << dst;
                }
                wave &= !(1 << dst);
                merged &= dst != 3;
                scc = None;
            }
            "S_BFE_U32"
                if load == 0
                    && merged
                    && word & 255 == 3
                    && crate::cfg::ngg::wave_index(i, dst as usize) =>
            {
                wave |= 1 << dst;
                if dst >= VCC_LO {
                    vcc |= 1 << dst;
                }
                merged = dst != 3;
                scc = Some(false);
            }
            "S_BRANCH" | "S_CBRANCH_EXECZ" | "S_CBRANCH_EXECNZ" | "S_NOP" | "S_INST_PREFETCH"
            | "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" => {}
            "DS_WRITE_B32" | "DS_READ_B32" => {
                let [addr, data, extra, dst] = i.raw[1].to_le_bytes();
                let write = name == "DS_WRITE_B32";
                let exec = exec?;
                if (write && exec & !prefix != 0)
                    || extra != 0
                    || (write && dst != 0)
                    || (!write && data != 0)
                    || word & 0x10000 != 0
                {
                    return None;
                }
                for lane in 0..32 {
                    if exec & (1 << lane) == 0 {
                        continue;
                    }
                    let v = &mut regs[lane as usize];
                    let byte = v[addr as usize]?.checked_add(word & 65535)?;
                    if byte & 3 != 0 {
                        return None;
                    }
                    let index = (byte / 4) as usize;
                    let slot = slots.get_mut(index)?;
                    if write {
                        if written[index] {
                            return None;
                        }
                        written[index] = true;
                        *slot = Some(NggLdsAccess {
                            node: at,
                            lane,
                            byte,
                            writer: at,
                            writer_lane: lane,
                            value: v[data as usize]?,
                        });
                    }
                    let source = (*slot)?;
                    if !write {
                        v[dst as usize] = Some(source.value);
                    }
                    events.push(NggLdsAccess {
                        node: at,
                        lane,
                        ..source
                    });
                }
                pending = (!write).then_some(dst);
            }
            _ if pending.is_some() && name.starts_with("V_") => {}
            _ if name.starts_with("V_") && exec? != 0 => {
                let exec = exec?;
                for lane in 0..32 {
                    if exec & (1 << lane) != 0 {
                        let v = &mut regs[lane as usize];
                        if let Some(op) = address {
                            op.evaluate(i, v)?;
                        } else {
                            vector(i, lane, v)?;
                        }
                    }
                }
            }
            _ => return None,
        }
        at = match node.flow {
            Flow::Next(to) | Flow::Jump(to) => to,
            Flow::Branch { taken, fallthrough } => {
                let jump = match name {
                    "S_CBRANCH_EXECZ" => exec? == 0,
                    "S_CBRANCH_EXECNZ" => exec? != 0,
                    "S_CBRANCH_SCC0" => !scc?,
                    "S_CBRANCH_SCC1" => scc?,
                    _ => return None,
                };
                if jump { taken } else { fallthrough }
            }
            _ => return None,
        };
    }
    events.iter().any(|e| e.node != e.writer).then_some(events)
}
