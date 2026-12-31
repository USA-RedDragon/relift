//! A first-key round removes an entire equality class from the remaining
//! vertex mask. With only VGPR-relative copies in that class, its members
//! can be evaluated independently: the selected scalar equals each member's
//! own key. The draw freezes both scalar reads and bounds the vertex index.

use super::{Decode, Inst, Isa, LowerError, Options, RawWindow, Res, Stage, Value, Wave, tx};
use crate::cfg::{Flow, Graph, WaveSize, progress};

fn stop(reason: &str) -> LowerError {
    LowerError::Unsupported(reason.into())
}

fn instruction(word: u32) -> Res<Inst> {
    Isa::Ps5
        .decode(&[word])
        .map_err(|_| stop("projected instruction encoding"))
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Scalar {
    Unknown,
    Root(u32),
    Pointer,
    Data(u32),
    Mask,
    Pending,
}

struct Projection {
    sgpr: [Scalar; 128],
    pending: Option<(usize, usize)>,
    defined: [bool; 256],
    known: [Option<[u32; 3]>; 256],
    recipe: [u32; 7],
    reads: usize,
    vertex: Vec<Inst>,
}

impl Projection {
    fn new(users: u32) -> Res<Self> {
        let mut sgpr = [Scalar::Unknown; 128];
        for index in 0..users {
            sgpr[8 + index as usize] = Scalar::Root(index);
        }
        let mut defined = [false; 256];
        defined[5] = true;
        let mut known = [None; 256];
        known[5] = Some([0, 1, 2]);
        Ok(Self {
            sgpr,
            pending: None,
            defined,
            known,
            recipe: [u32::MAX, 0, 0, 0, 3, 0, 0],
            reads: 0,
            vertex: vec![instruction(0x7e0a_0300)?],
        })
    }

    fn load(&mut self, i: &Inst) -> Res<()> {
        let base = (2 * (i.raw[0] & 63)) as usize;
        let dst = (i.raw[0] >> 6 & 127) as usize;
        if i.raw[0] & 0x1e000 != 0 || i.raw[1] & 0xfff00003 != 0xfa000000 || self.pending.is_some()
        {
            return Err(stop("indirect constant controls or dependency"));
        }
        let width = match (self.reads, i.name(), self.sgpr[base], self.sgpr[base + 1]) {
            (0, "S_LOAD_DWORDX2", Scalar::Root(lo), Scalar::Root(hi))
                if lo.is_multiple_of(2) && hi == lo + 1 =>
            {
                self.recipe[1] = lo + 1;
                2
            }
            (1, "S_LOAD_DWORDX8", Scalar::Pointer, Scalar::Pointer) => 8,
            _ => return Err(stop("expected waited user pair to X8")),
        };
        let vcc_pointer = width == 2 && dst == 106;
        if (dst + width > 106 && !vcc_pointer) || !dst.is_multiple_of(width.min(4)) {
            return Err(stop("scalar destination"));
        }
        self.recipe[2 + self.reads] = i.raw[1] & 0xfffff;
        self.sgpr[dst..dst + width].fill(Scalar::Pending);
        self.pending = Some((dst, width));
        self.reads += 1;
        Ok(())
    }

    fn wait(&mut self, i: &Inst) -> Res<()> {
        if i.raw[0] & 128 != 0 {
            return Err(stop("reserved wait"));
        }
        if i.raw[0] & 0x3f00 == 0
            && let Some((dst, width)) = self.pending.take()
        {
            for n in 0..width {
                self.sgpr[dst + n] = if width == 2 {
                    Scalar::Pointer
                } else {
                    Scalar::Data(24 + n as u32)
                };
            }
        }
        Ok(())
    }

    fn copy(&mut self, i: &Inst) -> Res<()> {
        let dst = i.field("SDST").ok_or_else(|| stop("mask destination"))? as usize;
        let src = i.field("SSRC0").ok_or_else(|| stop("mask source"))? as usize;
        if !dst.is_multiple_of(2)
            || !src.is_multiple_of(2)
            || !matches!(dst, 0..=104 | 126)
            || !matches!(src, 0..=104 | 126)
            || self.sgpr[dst..dst + 2].contains(&Scalar::Pending)
            || self.sgpr[src..src + 2] != [Scalar::Mask; 2]
        {
            return Err(stop("mask copy not from vertex EXEC"));
        }
        self.sgpr[dst..dst + 2].fill(Scalar::Mask);
        Ok(())
    }

    fn vector(&mut self, i: &Inst) -> Res<()> {
        let dst = i.field("VDST").ok_or_else(|| stop("vector destination"))? as usize;
        if dst >= 255 {
            return Err(stop("live vertex key or scratch"));
        }
        let src = i.field("SRC0").ok_or_else(|| stop("vector source"))?;
        let projected = match src {
            0..=105 => {
                let Scalar::Data(word) = self.sgpr[src as usize] else {
                    return Err(stop("unwaited or unavailable scalar"));
                };
                instruction((i.raw[0] & !511) | word)?
            }
            128..=208 | 240..=248 => *i,
            255 if i.field("LITERAL").is_some() => *i,
            256..=511 if self.defined[src as usize - 256] => *i,
            _ => return Err(stop("unavailable vector source")),
        };
        self.known[dst] = match src {
            128..=192 => Some([src - 128; 3]),
            256..=511 => self.known[src as usize - 256],
            _ => None,
        };
        self.vertex.push(projected);
        self.defined[dst] = true;
        Ok(())
    }

    fn index(&mut self, i: &Inst) -> Res<()> {
        let dst = (i.raw[0] >> 17 & 255) as usize;
        let src = (i.raw[0] >> 9 & 255) as usize;
        let amount = i.raw[0] & 511;
        if i.encoding().name != "ENC_VOP2" || !(128..=159).contains(&amount) || dst == 255 {
            return Err(stop("index operation controls"));
        }
        let values = self.known[src].ok_or_else(|| stop("unbounded index source"))?;
        self.known[dst] = Some(values.map(|v| {
            if i.name() == "V_AND_B32" {
                v & (amount - 128)
            } else {
                v << (amount - 128)
            }
        }));
        self.defined[dst] = true;
        self.vertex.push(*i);
        Ok(())
    }

    fn relative(&mut self, i: &Inst, key: u32) -> Res<()> {
        let dst = i.raw[0] >> 17 & 255;
        let base = i.raw[0] & 255;
        let keys = self.known[key as usize].ok_or_else(|| stop("unknown vertex key"))?;
        if i.encoding().name != "ENC_VOP1"
            || i.raw[0] & 256 == 0
            || dst == key
            || dst == 255
            || keys
                .iter()
                .any(|&k| k > 64 || base + k >= 255 || !self.defined[(base + k) as usize])
        {
            return Err(stop("relative key range or key overwrite"));
        }
        self.vertex
            .push(instruction(0x7e00_0300 | 255 << 17 | (base + keys[0]))?);
        for (n, &k) in keys.iter().enumerate().skip(1) {
            if !keys[..n].contains(&k) {
                self.vertex.push(instruction(0x7d84_0080 | key << 9 | k)?);
                self.vertex
                    .push(instruction(0x0200_01ff | 255 << 17 | (base + k) << 9)?);
            }
        }
        self.vertex.push(instruction(0x7e00_03ff | dst << 17)?);
        self.defined[dst as usize] = true;
        self.known[dst as usize] = None;
        Ok(())
    }

    fn round(&mut self, p: &[Inst], restore: &Inst) -> Res<()> {
        let [first, body @ .., remove, next, latch] = p else {
            return Err(stop("partition length"));
        };
        let key = first.raw[0] & 255;
        let ks = first.raw[0] >> 17 & 255;
        let rank = remove
            .field("SDST")
            .ok_or_else(|| stop("remainder destination"))?;
        let saved = restore.field("SSRC0").ok_or_else(|| stop("saved mask"))?;
        if first.name() != "V_READFIRSTLANE_B32"
            || first.encoding().name != "ENC_VOP1"
            || first.raw[0] & 256 == 0
            || ks > 105
            || remove.name() != "S_ANDN2_B64"
            || remove.field("SSRC0") != Some(rank)
            || remove.field("SSRC1") != Some(126)
            || next.name() != "S_MOV_B64"
            || next.field("SDST") != Some(126)
            || next.field("SSRC0") != Some(rank)
            || latch.name() != "S_CBRANCH_SCC1"
            || restore.name() != "S_MOV_B64"
            || restore.field("SDST") != Some(126)
        {
            return Err(stop("first-key retirement or restore"));
        }
        if rank == saved
            || [rank, saved].into_iter().any(|r| {
                r > 104
                    || !r.is_multiple_of(2)
                    || r == ks & !1
                    || self.sgpr[r as usize..r as usize + 2] != [Scalar::Mask; 2]
            })
        {
            return Err(stop("entry mask and saved copy"));
        }
        if self.pending.is_some() {
            return Err(stop("pending partition read"));
        }
        let (mut equal, mut copied, mut relative) = (false, false, false);
        for i in body {
            match i.name() {
                "V_CMPX_EQ_U32"
                    if !equal
                        && i.encoding().name == "ENC_VOPC"
                        && i.field("SRC0") == Some(ks)
                        && i.field("VSRC1") == Some(key) =>
                {
                    equal = true
                }
                "S_MOV_B32" if i.field("SDST") == Some(124) && i.field("SSRC0") == Some(ks) => {
                    copied = true
                }
                "V_MOVRELS_B32" if equal && copied => {
                    self.relative(i, key)?;
                    relative = true;
                }
                "S_NOP" => (),
                "S_WAITCNT" => self.wait(i)?,
                _ => return Err(stop(&format!("unsupported partition body {}", i.name()))),
            }
        }
        if !relative {
            return Err(stop("missing relative read"));
        }
        self.sgpr[rank as usize..rank as usize + 2].fill(Scalar::Unknown);
        self.sgpr[ks as usize] = Scalar::Unknown;
        Ok(())
    }

    fn prefix(&mut self, p: &[Inst], users: u32) -> Res<()> {
        let mut wave = Wave {
            scalar: vec![Value::Unknown; 256],
            ..Wave::default()
        };
        wave.scalar[3] = Value::Merged;
        let mut exported = false;
        for i in p {
            match i.name() {
                "S_NOP" | "S_INST_PREFETCH" => (),
                "S_WAITCNT" => self.wait(i)?,
                "S_SENDMSG"
                    if !wave.allocated
                        && i.raw[0] & 0xffff == 9
                        && wave.scalar[124] == Value::Allocation =>
                {
                    wave.allocated = true
                }
                "EXP"
                    if wave.primitive
                        && !exported
                        && !wave.vertices
                        && i.raw[0] == 0xf8000941
                        && i.raw[1] & 255 == 0 =>
                {
                    exported = true
                }
                "S_MOV_B32" | "S_MOV_B64" if !wave.primitive => {
                    wave.entry_copy(i, users)?;
                    let dst = (i.raw[0] >> 16 & 127) as usize;
                    let width = if i.name() == "S_MOV_B64" { 2 } else { 1 };
                    self.sgpr[dst..dst + width].fill(Scalar::Unknown);
                }
                name if !wave.vertices && name.starts_with("S_") && i.raw[0] >> 30 == 2 => {
                    wave.scalar(i)?;
                    let dst = (i.raw[0] >> 16 & 127) as usize;
                    self.sgpr[dst] = Scalar::Unknown;
                    if wave.vertices {
                        self.sgpr[126..].fill(Scalar::Mask);
                    }
                }
                "S_LOAD_DWORDX2" | "S_LOAD_DWORDX8" if wave.vertices => self.load(i)?,
                "S_MOV_B64" if wave.vertices => self.copy(i)?,
                "V_AND_B32" | "V_LSHLREV_B32" if wave.vertices => self.index(i)?,
                "V_ADD_NC_U32" | "V_CVT_F32_I32"
                    if wave.vertices && matches!(i.encoding().name, "ENC_VOP1" | "ENC_VOP2") =>
                {
                    let dst = (i.raw[0] >> 17 & 255) as usize;
                    if dst == 255 {
                        return Err(stop("reserved projection scratch"));
                    }
                    super::vector(i, &mut self.defined, true)?;
                    self.known[dst] = None;
                    self.vertex.push(*i);
                }
                "V_MOV_B32"
                    if wave.vertices
                        && matches!(i.encoding().name, "ENC_VOP1" | "VOP1_INST_LITERAL") =>
                {
                    self.vector(i)?
                }
                _ => return Err(stop(&format!("unsupported prefix {}", i.name()))),
            }
        }
        if !exported || !wave.vertices || self.reads != 2 || self.pending.is_some() {
            return Err(stop("incomplete vertex or read prefix"));
        }
        Ok(())
    }

    fn exports(&mut self, p: &[Inst], mut outputs: usize, middle: bool) -> Res<()> {
        for (at, i) in p.iter().enumerate() {
            match i.name() {
                "S_NOP" => (),
                "S_WAITCNT" => self.wait(i)?,
                "S_MOV_B64" => self.copy(i)?,
                "V_MOV_B32" if matches!(i.encoding().name, "ENC_VOP1" | "VOP1_INST_LITERAL") => {
                    self.vector(i)?
                }
                "EXP"
                    if matches!(
                        (outputs, i.raw[0]),
                        (0, 0xf80008cf) | (1, 0xf8000203 | 0xf800020f)
                    ) =>
                {
                    if i.raw[1]
                        .to_le_bytes()
                        .iter()
                        .enumerate()
                        .any(|(j, &r)| i.raw[0] & (1 << j) != 0 && !self.defined[r as usize])
                    {
                        return Err(stop("uninitialized export"));
                    }
                    self.vertex.push(*i);
                    outputs += 1;
                }
                "S_ENDPGM" if !middle && at + 1 == p.len() && outputs == 2 => {
                    self.vertex.push(*i);
                    return Ok(());
                }
                _ => return Err(stop(&format!("unsupported suffix {}", i.name()))),
            }
        }
        if middle && outputs == 1 {
            Ok(())
        } else {
            Err(stop("incomplete exports"))
        }
    }
}

/// Project one or two waited first-key NGG partitions onto an automatic triangle.
/// The returned snapshot recipe must be validated before every draw.
pub fn lower_ngg_partition(graph: &Graph, users: u32) -> Res<(Vec<u32>, RawWindow)> {
    if !(2..=24).contains(&users) || graph.nodes.iter().any(|n| n.inst.isa != Isa::Ps5) {
        return Err(stop("ordinary user root"));
    }
    let mut cycles = Vec::new();
    for (n, node) in graph.nodes.iter().enumerate() {
        match node.flow {
            Flow::Next(to) if to == n + 1 && to < graph.nodes.len() => (),
            Flow::Branch { taken, fallthrough }
                if cycles.len() < 2
                    && cycles.last().is_none_or(|&(_, latch)| taken >= latch + 2)
                    && taken < n
                    && fallthrough == n + 1
                    && fallthrough < graph.nodes.len() =>
            {
                cycles.push((taken, n))
            }
            Flow::End if n + 1 == graph.nodes.len() => (),
            _ => return Err(stop("not disjoint straight partitions")),
        }
    }
    let &(head, latch) = cycles.first().ok_or_else(|| stop("no key loop"))?;
    progress::prove(graph, WaveSize::Wave64).map_err(stop)?;
    let p: Vec<_> = graph.nodes.iter().map(|n| n.inst).collect();
    let mut projection = Projection::new(users)?;
    projection.prefix(&p[..head], users)?;
    projection.round(&p[head..=latch], &p[latch + 1])?;
    if let Some(&(second, end)) = cycles.get(1) {
        projection.exports(&p[latch + 2..second], 0, true)?;
        projection.round(&p[second..=end], &p[end + 1])?;
        projection.exports(&p[end + 2..], 1, false)?;
    } else {
        projection.exports(&p[latch + 2..], 0, false)?;
    }
    if ![false, true]
        .iter()
        .all(|&wide| crate::lower::vertex_lane_local(&projection.vertex, wide))
    {
        return Err(stop("nonlocal projected vertex"));
    }
    let mut o = Options::graphics(Stage::Vertex, 32, 0);
    o.float_mode = 0xc0;
    let spv = tx::lower_packed_arithmetic(&projection.vertex, &o, false)?;
    Ok((
        spv,
        RawWindow {
            wide: projection.recipe,
            ..RawWindow::default()
        },
    ))
}
