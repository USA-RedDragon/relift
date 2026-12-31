//! Per-definition byte flow in a software wave. Only the observer supplies
//! register spans; these refinements never infer storage from an ABI slot.

use crate::Inst;
use crate::cfg::Graph;
use crate::lower::Register::{Scalar, Vector};
use crate::lower::tx::fast_images;
use crate::lower::valu::wave_half::{self, HalfUse, NarrowTracking};
use crate::lower::{RegisterAccess, salu, valu::Subword};
use std::collections::{BTreeMap, VecDeque};

#[cfg(test)]
mod tests;

/// The same lane may carry the byte under both EXEC polarities after a join.
#[derive(Clone, Copy, Default)]
struct Lanes {
    on: u64,
    off: u64,
}

impl Lanes {
    fn any(self) -> u64 {
        self.on | self.off
    }

    fn add(&mut self, other: Self) -> bool {
        let changed = other.on & !self.on != 0 || other.off & !self.off != 0;
        self.on |= other.on;
        self.off |= other.off;
        changed
    }

    fn after(mut self, i: &Inst, row: &RegisterAccess) -> Self {
        let lo = row.write.contains(&Scalar(126));
        let hi = row.write.contains(&Scalar(127));
        if !lo && !hi {
            return self;
        }
        let half = u64::from(u32::MAX);
        let changed = (if lo { half } else { 0 }) | (if hi { !half } else { 0 });
        let possible = self.any() & changed;
        let value = i.field("SSRC0").and_then(salu::inline_int);
        let exact = match (i.name(), value) {
            ("S_MOV_B64", Some(bits)) if lo && hi => Some(bits as u64),
            ("S_MOV_B32", Some(bits)) if lo != hi => {
                Some(u64::from(bits as u32) << if lo { 0 } else { 32 })
            }
            _ => None,
        };
        if let Some(mask) = exact {
            self.on = self.on & !changed | possible & mask;
            self.off = self.off & !changed | possible & !mask;
        } else {
            let subset = i.name().starts_with("V_CMPX_")
                || (i.name() == "S_AND_SAVEEXEC_B64" && i.field("SDST").is_some_and(|s| s < 125));
            if !subset {
                self.on |= possible;
            }
            self.off |= possible;
        }
        self
    }

    fn edge(mut self, i: &Inst, edge: usize) -> Self {
        if matches!(
            (i.name(), edge),
            ("S_CBRANCH_EXECZ", 0) | ("S_CBRANCH_EXECNZ", 1)
        ) {
            self.on = 0;
        }
        self
    }
}

fn entries(graph: &Graph, rows: &[RegisterAccess]) -> Vec<Lanes> {
    let mut at = vec![Lanes::default(); rows.len()];
    at[0] = Lanes {
        on: u64::MAX,
        off: u64::MAX,
    };
    let mut queue = VecDeque::from([0]);
    while let Some(k) = queue.pop_front() {
        let node = &graph.nodes[k];
        let out = at[k].after(&node.inst, &rows[k]);
        for (edge, to) in node.flow.successors().enumerate() {
            if at[to].add(out.edge(&node.inst, edge)) {
                queue.push_back(to);
            }
        }
    }
    at
}

fn export(i: &Inst, v: u32) -> bool {
    i.raw[1]
        .to_le_bytes()
        .into_iter()
        .enumerate()
        .any(|(n, reg)| {
            let enable = if i.raw[0] & 1024 == 0 {
                1 << n
            } else {
                (3 << (2 * n)) & 15
            };
            u32::from(reg) == v && i.raw[0] & enable != 0
        })
}

fn written(i: &Inst) -> Option<u8> {
    if wave_half::handles(i) {
        return wave_half::written_bytes(i);
    }
    let enc = i.encoding().name;
    if enc.contains("SDWA") {
        let (dst, unused) = Subword::sdwa_destination(i, true).ok()?;
        return Some(dst.written_bytes(unused));
    }
    if enc == "MIMG_NSA1" && fast_images::candidate(i) && i.raw[1] >> 31 == 0 {
        return Some(15);
    }
    if matches!(
        enc,
        "ENC_MUBUF" | "ENC_MTBUF" | "ENC_MIMG" | "ENC_DS" | "ENC_FLAT_GLBL"
    ) {
        return Some(15);
    }
    i.op()
        .operands
        .iter()
        .any(|o| o.output && o.field == Some("VDST") && o.bits == 32)
        .then_some(15)
}

fn selected(i: &Inst, slot: u32, bits: u16) -> u8 {
    let enc = i.encoding().name;
    if enc.contains("SDWA") {
        if i.name() == "V_MAX_F16" && wave_half::tracked(i)
            || i.name() == "V_SUB_F16" && wave_half::written_bytes(i) == Some(12)
        {
            return 3;
        }
        let select = i.raw[1] >> (16 + 8 * slot) & 7;
        return Subword::new(i, select).map_or(15, |s| s.written_bytes(2));
    }
    let slice = |sel: u32| if sel & (1 << slot) == 0 { 3 } else { 12 };
    let low = i.field("OP_SEL").unwrap_or(0);
    if enc.contains("VOP3P") {
        let high = i.field("OP_SEL_HI").unwrap_or(3) | i.field("OP_SEL_HI_2").unwrap_or(1) << 2;
        if i.name().starts_with("V_FMA_MIX") {
            return if high & (1 << slot) == 0 {
                15
            } else {
                slice(low)
            };
        }
        if i.name().starts_with("V_PK_") {
            return slice(low) | slice(high);
        }
        return 15;
    }
    if bits == 16
        && (matches!(i.name(), "V_CVT_F32_F16" | "V_MAX_F16") || i.name().starts_with("V_CMP"))
    {
        if i.name() == "V_CVT_F32_F16" {
            slice(low)
        } else {
            3 | slice(low)
        }
    } else {
        15
    }
}

/// V_LSHL_OR_B32 is (a << (b & 31)) | c. Only the shifted operand
/// drops both high bytes for the exact inline-16 encoding. Preserve the
/// full OR read even when it aliases the shifted source. For V_FMA_F16
/// arithmetic_half selects each input before ABS/NEG; OP_SEL bit 3 only
/// selects the destination. Neither operation consumes the other bytes.
fn reader_bytes(i: &Inst, v: u32) -> Option<u8> {
    if i.encoding().name != "ENC_VOP3" {
        return None;
    }
    let masks = match i.name() {
        "V_LSHL_OR_B32"
            if i.field("SRC1") == Some(144) && i.raw[0] & 0xff00 == 0 && i.raw[1] >> 27 == 0 =>
        {
            [3, 15, 15]
        }
        "V_FMA_F16" if crate::lower::valu::half::accepts(i) => {
            let select = i.field("OP_SEL")?;
            [1, 2, 4].map(|bit: u32| if select & bit == 0 { 3 } else { 12 })
        }
        _ => return None,
    };
    let mut mask = 0;
    for (field, demand) in ["SRC0", "SRC1", "SRC2"].into_iter().zip(masks) {
        if i.field(field)? == 256 + v {
            mask |= demand;
        }
    }
    (mask != 0).then_some(mask)
}

/// An old destination used only for PRESERVE is not a consumer. Include
/// every explicit alias before deciding whether a sibling is merely carried.
fn reads(i: &Inst, v: u32) -> u8 {
    if let Some(mask) = reader_bytes(i, v) {
        return mask;
    }
    let enc = i.encoding().name;
    if enc.contains("MIMG") {
        return fast_images::address_bytes(i, v).unwrap_or(15);
    }
    if !wave_half::handles(i)
        && !enc.contains("SDWA")
        && !enc.contains("VOP3P")
        && !i.name().starts_with("V_CMP")
    {
        return 15;
    }
    if i.name().starts_with("V_MAC") || i.name().starts_with("V_FMAC") {
        return 15;
    }
    let mut mask = 0;
    for operand in i.op().operands.iter().filter(|o| o.input) {
        let Some(field) = operand.field else { continue };
        let slot = match field {
            "VSRC0" | "SRC0" => 0,
            "VSRC1" | "SRC1" => 1,
            "SRC2" if !enc.contains("SDWA") => 2,
            "LITERAL" => continue,
            _ => return 15,
        };
        let Some(code) = i.field(field) else {
            return 15;
        };
        if operand.bits > 32 {
            return 15;
        }
        if field.starts_with('V') {
            if enc.contains("SDWA") && i.raw[1] & (1 << (23 + 8 * slot)) != 0 {
                continue;
            }
            if code != v {
                continue;
            }
        } else if code != 256 + v {
            continue;
        }
        mask |= selected(i, slot, operand.bits);
    }
    if mask == 0 && !(i.field("VDST") == Some(v) && written(i).is_some_and(|m| m != 15)) {
        15
    } else {
        mask
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
struct Byte {
    reg: u32,
    index: u32,
}

impl Byte {
    fn copied(self, i: &Inst) -> Option<Self> {
        if i.name() != "V_MOV_B32" {
            return None;
        }
        let reg = i.field("VDST")?;
        let index = match i.encoding().name {
            "ENC_VOP1" if i.field("SRC0") == Some(256 + self.reg) => self.index,
            "ENC_VOP3"
                if i.field("SRC0") == Some(256 + self.reg)
                    && i.raw[0] & 0xff00 == 0
                    && i.raw[1] >> 9 == 0 =>
            {
                self.index
            }
            "VOP1_VOP_SDWA"
                if i.field("VSRC0") == Some(self.reg) && i.raw[1] & 0xfff8_e000 == 0 =>
            {
                let (dst, unused) = Subword::sdwa_destination(i, true).ok()?;
                if unused == 1 {
                    return None;
                }
                let src = Subword::new(i, i.raw[1] >> 16 & 7).ok()?;
                let offset = self.index.checked_sub(src.shift / 8)?;
                if offset >= src.width.min(dst.width) / 8 {
                    return None;
                }
                dst.shift / 8 + offset
            }
            _ => return None,
        };
        Some(Self { reg, index })
    }
}

#[derive(Default)]
struct Report {
    first: Option<&'static str>,
    lanes: u64,
}

impl Report {
    fn observe(&mut self, i: &Inst, lanes: u64) {
        if lanes != 0 {
            self.first.get_or_insert(i.name());
            self.lanes |= lanes;
        }
    }
}

/// A work item is one origin byte at one graph point. Only new lane facts
/// propagate. Splitting copies keeps the source alive independently of the
/// destination, including when control returns to a previous instruction.
fn later(graph: &Graph, rows: &[RegisterAccess], k: usize, reg: u32, on: u64) -> Report {
    let mut report = Report::default();
    let mut seen = BTreeMap::<(usize, Byte), Lanes>::new();
    let mut work = VecDeque::new();
    for to in graph.nodes[k].flow.successors() {
        for index in [2, 3] {
            work.push_back((to, Byte { reg, index }, Lanes { on, off: 0 }));
        }
    }
    while let Some((at, byte, mut lanes)) = work.pop_front() {
        if !seen.entry((at, byte)).or_default().add(lanes) {
            continue;
        }
        let node = &graph.nodes[at];
        let i = &node.inst;
        let row = &rows[at];
        let reg = Vector(byte.reg);
        let name = i.name();
        let enc = i.encoding().name;
        if enc.contains("DPP")
            || name.starts_with("V_MOVREL")
            || name.starts_with("V_PERMLANE")
            || name == "V_WRITELANE_B32" && super::fast_lane::physical(i).is_none()
            || !(enc.contains("SOP")
                || enc.contains("VOP")
                || enc == "MIMG_NSA1" && fast_images::candidate(i)
                || matches!(
                    enc,
                    "ENC_DS"
                        | "ENC_EXP"
                        | "ENC_SMEM"
                        | "ENC_MIMG"
                        | "ENC_MUBUF"
                        | "ENC_MTBUF"
                        | "ENC_FLAT_GLBL"
                ))
        {
            report.observe(i, lanes.any());
            continue;
        }
        let copy = byte.copied(i);
        let active = lanes.on;
        if name == "EXP" {
            if export(i, byte.reg) {
                report.observe(i, active);
            }
        } else if row.read.contains(&reg)
            && copy.is_none()
            && reads(i, byte.reg) & (1 << byte.index) != 0
        {
            report.observe(
                i,
                match name {
                    "V_READLANE_B32" => {
                        lanes.any() & super::fast_lane::physical(i).unwrap_or(u64::MAX)
                    }
                    "V_READFIRSTLANE_B32" => active | (lanes.off & 1),
                    _ => active,
                },
            );
        }
        if row.write.contains(&reg) && written(i).is_some_and(|mask| mask & (1 << byte.index) != 0)
        {
            if name == "V_WRITELANE_B32" {
                let keep = !super::fast_lane::physical(i).unwrap_or(0);
                lanes.on &= keep;
                lanes.off &= keep;
            } else {
                lanes.on = 0;
            }
        }
        let out = lanes.after(i, row);
        for (edge, to) in node.flow.successors().enumerate() {
            if let Some(dst) = copy
                && active != 0
            {
                work.push_back((to, dst, Lanes { on: active, off: 0 }));
            }
            let next = out.edge(i, edge);
            if next.any() != 0 {
                work.push_back((to, byte, next));
            }
        }
    }
    report
}

#[derive(Clone, Copy, Debug)]
pub(in crate::lower) struct Proof {
    word: usize,
    inst: Inst,
    lanes: u64,
    reads: u64,
}

impl Proof {
    pub(in crate::lower) fn tracking(self, i: &Inst) -> Option<NarrowTracking> {
        if *i != self.inst {
            return None;
        }
        let obligation = HalfUse {
            word: self.word,
            vgpr: i.field("VDST")?,
            lanes: self.lanes,
            half: 1,
        };
        Some(NarrowTracking {
            word: self.word,
            may_exec: self.lanes,
            later: Box::new(move |actual| (actual == obligation).then_some(self.reads)),
        })
    }
}

pub(in crate::lower) type ProofSet = BTreeMap<usize, Proof>;

pub(super) fn prove(graph: &Graph, rows: &[RegisterAccess]) -> Result<ProofSet, String> {
    let mut proofs = ProofSet::new();
    if graph.nodes.len() != rows.len() || rows.is_empty() {
        return Err("FAST sibling rows".into());
    }
    let mut exec = None;
    for (k, node) in graph.nodes.iter().enumerate() {
        let i = &node.inst;
        if !wave_half::tracked(i) {
            continue;
        }
        let reg = i.field("VDST").ok_or("FAST sibling destination")?;
        if !rows[k].write.contains(&Vector(reg)) {
            return Err("FAST sibling write missing".into());
        }
        let lanes = exec.get_or_insert_with(|| entries(graph, rows))[k].on;
        let result = later(graph, rows, k, reg, lanes);
        if let Some(read) = result.first {
            return Err(format!("FAST {} live high half at {read}", i.name()));
        }
        proofs.insert(
            node.word,
            Proof {
                word: node.word,
                inst: *i,
                lanes,
                reads: result.lanes,
            },
        );
    }
    Ok(proofs)
}
