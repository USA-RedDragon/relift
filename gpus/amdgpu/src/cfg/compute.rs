use super::{Definition, Definitions, Graph, Slot};
use crate::{Inst, table::Kind};
use std::ops::Range;

pub mod image_sources;
pub mod image_store;

/// Recover image binding records from the same PS5 instructions used for lowering.
pub fn program_image_bindings(program: &[Inst], users: u32) -> Result<ImageBindings, String> {
    let words: Vec<_> = program
        .iter()
        .flat_map(|i| i.raw[..i.words()].iter().copied())
        .collect();
    let graph = Graph::decode(crate::Isa::Ps5, &words)
        .map_err(|e| format!("guarded image control: {e:?}"))?;
    let origins =
        Origins::analyze(&graph, users).map_err(|e| format!("guarded image origin: {e:?}"))?;
    let bindings = origins
        .image_bindings()
        .map_err(|e| format!("guarded image binding: {e:?}"))?;
    for (at, node) in graph.nodes.iter().enumerate() {
        if matches!(node.inst.name(), "IMAGE_LOAD" | "IMAGE_STORE") {
            origins.image_read_waits(at)?;
        }
    }
    Ok(bindings)
}

/// A scalar read identifies the value fetched at that instruction. Whether the
/// runtime can read the same table before dispatch requires a separate proof:
/// intervening stores can change memory without changing the loaded words.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Word {
    User(u8),
    Read {
        site: usize,
        pair: u8,
        offset: u32,
        words: u8,
        word: u8,
    },
    Constant(u32),
}
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Descriptor {
    pub words: [Word; 4],
}
/// The contiguous 256-bit image descriptor read from a user pointer.
/// This is a register origin, not a proof that guest memory can be snapshotted.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ImageDescriptor {
    pub user_pair: u8,
    pub load_offset: u32,
    pub load_words: u8,
    pub first_word: u8,
}
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ImageAccess {
    Read2d,
    Write3d,
    Write1d,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ImageBinding {
    pub descriptor: ImageDescriptor,
    pub access: ImageAccess,
}

#[derive(Debug, PartialEq, Eq)]
pub struct ImageBindings {
    pub bindings: Vec<ImageBinding>,
    pub uses: Vec<ImageUse>,
}

/// The raw UNORM bit is recorded, not approved for execution. RDNA 2 ISA
/// Table 41 requires this bit for image loads and stores.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ImageUse {
    pub binding: usize,
    pub unorm: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ImageBindingError {
    Field(&'static str),
    Origin(Refusal),
    Alias,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Special {
    Vcc,
    Trap,
    M0,
    Exec,
    Scc,
    Other,
}
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Refusal {
    Control,
    Users,
    MissingWait,
    PendingOverlap,
    Ambiguous,
    Unknown,
    Unbound,
    SplitPair,
    Producer(&'static str),
    Consumer(&'static str),
    Dynamic,
    Indirect,
    MultipleReads,
    Special(Special),
    BadUse,
    Alignment,
    ConstantForm,
}

use Word::{Constant, Read, User};

pub struct Origins<'a> {
    graph: &'a Graph,
    defs: Definitions,
    users: u8,
}

impl<'a> Origins<'a> {
    pub fn analyze(graph: &'a Graph, users: u32) -> Result<Self, Refusal> {
        if users > 16 {
            return Err(Refusal::Users);
        }
        Ok(Self {
            graph,
            defs: Definitions::analyze_compute_origins(graph).ok_or(Refusal::Control)?,
            users: users as u8,
        })
    }
    pub fn descriptor(&self, at: usize) -> Result<Descriptor, Refusal> {
        let i = &self.graph.nodes.get(at).ok_or(Refusal::BadUse)?.inst;
        let base = if i.name().starts_with("S_BUFFER_LOAD_DWORD") {
            i.field("SBASE").map(|s| s * 2)
        } else if matches!(i.encoding().name, "ENC_MUBUF" | "ENC_MTBUF") {
            i.field("SRSRC").map(|s| s * 4)
        } else {
            None
        }
        .ok_or(Refusal::Consumer(i.name()))? as u8;
        if !base.is_multiple_of(4) {
            return Err(Refusal::Alignment);
        }
        if base + 3 >= 106 {
            return Err(special(base.max(106)));
        }
        let get = |r| self.trace(at, r, true);
        let lo = get(base)?;
        let hi = get(base + 1)?;
        match (lo, hi) {
            (User(a), User(b)) if b == a + 1 => (),
            (
                Read {
                    site: a, word: x, ..
                },
                Read {
                    site: b, word: y, ..
                },
            ) if a == b && y == x + 1 => (),
            _ => return Err(Refusal::SplitPair),
        }
        let words = [lo, hi, get(base + 2)?, get(base + 3)?];
        let mut first = None;
        for w in words {
            if let Read { site, .. } = w
                && *first.get_or_insert(site) != site
            {
                return Err(Refusal::MultipleReads);
            }
        }
        Ok(Descriptor { words })
    }
    /// All eight words must reach the image instruction from one waited load.
    pub fn image_descriptor(&self, at: usize) -> Result<ImageDescriptor, Refusal> {
        let i = &self.graph.nodes.get(at).ok_or(Refusal::BadUse)?.inst;
        if !matches!(i.name(), "IMAGE_LOAD" | "IMAGE_STORE") || i.field("R128") != Some(0) {
            return Err(Refusal::Consumer(i.name()));
        }
        let base = 4 * i.field("SRSRC").ok_or(Refusal::Unknown)? as u8;
        if base + 7 >= 106 {
            return Err(special(base.max(106)));
        }
        let Read {
            site,
            pair,
            offset,
            words,
            word: first,
        } = self.trace(at, base, true)?
        else {
            return Err(Refusal::BadUse);
        };
        if !pair.is_multiple_of(2) || !first.is_multiple_of(4) || first + 8 > words {
            return Err(Refusal::Alignment);
        }
        for n in 1..8 {
            let expected = Read {
                site,
                pair,
                offset,
                words,
                word: first + n,
            };
            if self.trace(at, base + n, true)? != expected {
                return Err(Refusal::SplitPair);
            }
        }
        self.image_load_no_pending_overlap(site, (i.name() == "IMAGE_STORE").then_some(pair))?;
        Ok(ImageDescriptor {
            user_pair: pair,
            load_offset: offset,
            load_words: words,
            first_word: first,
        })
    }

    /// Describe direct image uses without admitting any guest surface layout.
    /// The records identify addresses, not equal values from distinct loads.
    /// The consumer must independently prove an immutable descriptor window.
    pub fn image_bindings(&self) -> Result<ImageBindings, ImageBindingError> {
        use ImageBindingError::{Alias, Field, Origin};
        let mut plan = ImageBindings {
            bindings: Vec::new(),
            uses: Vec::new(),
        };
        for (at, node) in self.graph.nodes.iter().enumerate() {
            let i = &node.inst;
            let (access, dim, mask) = match i.name() {
                "IMAGE_LOAD" => (ImageAccess::Read2d, 1, 3),
                "IMAGE_STORE" if i.field("DIM") == Some(0) => (ImageAccess::Write1d, 0, 1),
                "IMAGE_STORE" => (ImageAccess::Write3d, 2, 15),
                _ if i.encoding().name == "ENC_MIMG"
                    || i.encoding().name.starts_with("MIMG_NSA") =>
                {
                    return Err(Field("OP"));
                }
                _ => continue,
            };
            for (field, expected) in [
                ("DIM", dim),
                ("DMASK", mask),
                ("DA", 0),
                ("GLC", 0),
                ("DLC", 0),
                ("SLC", 0),
                ("R128", 0),
                ("A16", 0),
                ("D16", 0),
                ("NSA", 0),
                ("TFE", 0),
                ("LWE", 0),
            ] {
                if i.field(field) != Some(expected) {
                    return Err(Field(field));
                }
            }
            if i.field("VADDR").is_none_or(|r| r + dim >= 256) {
                return Err(Field("VADDR"));
            }
            if i.field("VDATA").is_none_or(|r| r + mask.count_ones() > 256) {
                return Err(Field("VDATA"));
            }
            let unorm = i.field("UNORM").ok_or(Field("UNORM"))? != 0;
            let descriptor = self.image_descriptor(at).map_err(Origin)?;
            if access == ImageAccess::Write1d
                && (descriptor.user_pair != 2
                    || descriptor.load_offset != 0x10
                    || descriptor.load_words != 8
                    || descriptor.first_word != 0)
            {
                return Err(Field("1D descriptor root or range"));
            }
            let offset = |d: ImageDescriptor| d.load_offset + 4 * u32::from(d.first_word);
            let mut matched = None;
            for (idx, binding) in plan.bindings.iter().enumerate() {
                let old = binding.descriptor;
                if old.user_pair != descriptor.user_pair {
                    continue;
                }
                if old == descriptor && binding.access == access {
                    matched = Some(idx);
                    break;
                }
                if offset(old).abs_diff(offset(descriptor)) < 32 {
                    return Err(Alias);
                }
            }
            let idx = matched.unwrap_or_else(|| {
                let idx = plan.bindings.len();
                plan.bindings.push(ImageBinding { descriptor, access });
                idx
            });
            plan.uses.push(ImageUse {
                binding: idx,
                unorm,
            });
        }
        Ok(plan)
    }

    fn image_read_waits(&self, at: usize) -> Result<(), String> {
        let use_ = &self.graph.nodes[at].inst;
        let reg = 4 * use_.field("SRSRC").unwrap_or(32);
        let Read { site, .. } = self
            .trace(at, reg as u8, true)
            .map_err(|e| format!("guarded image register origin: {e:?}"))?
        else {
            return Err("guarded image register has no descriptor read".into());
        };
        self.image_site_waits(at, site)
    }

    fn image_site_waits(&self, at: usize, site: usize) -> Result<(), String> {
        let loaded = scalar_load_dest(&self.graph.nodes[site].inst)
            .ok_or("missing guarded image SGPR range")?;
        let mut pending = vec![site];
        let mut seen = vec![false; self.graph.nodes.len()];
        while let Some(n) = pending.pop() {
            for next in self.graph.nodes[n].flow.successors() {
                if std::mem::replace(&mut seen[next], true) {
                    continue;
                }
                let i = &self.graph.nodes[next].inst;
                if complete_smem(i) {
                    continue;
                }
                if !descriptor_pending_safe(i, &loaded) {
                    return Err(format!(
                        "{} before guarded image descriptor lgkmcnt(0)",
                        i.name()
                    ));
                }
                if i.op().operands.iter().any(|o| {
                    o.input
                        && !o.output
                        && o.bits == 32
                        && matches!(o.kind, Kind::Src | Kind::SrcNolds)
                        && matches!(o.field.and_then(|f| i.field(f)), Some(106 | 107))
                }) && !self.vcc_ready_for_descriptor_valu(next)
                {
                    return Err(format!(
                        "{} reads VCC before pending scalar loads complete",
                        i.name()
                    ));
                }
                pending.push(next);
            }
        }
        seen.fill(false);
        pending.push(at);
        while let Some(n) = pending.pop() {
            for &prev in self.defs.predecessors(n) {
                if std::mem::replace(&mut seen[prev], true) {
                    continue;
                }
                let i = &self.graph.nodes[prev].inst;
                if i.name() == "S_WAITCNT" && i.raw[0] & 0xc00f == 0 {
                    continue;
                }
                let enc = i.encoding().name;
                if (enc.starts_with("ENC_FLAT") || matches!(enc, "ENC_MUBUF" | "ENC_MTBUF"))
                    && (i.name().contains("LOAD") || i.name().contains("ATOMIC"))
                {
                    return Err(format!(
                        "{} before guarded image coordinate vmcnt(0)",
                        i.name()
                    ));
                }
                pending.push(prev);
            }
        }
        Ok(())
    }

    fn vcc_ready_for_descriptor_valu(&self, at: usize) -> bool {
        let mut pending = vec![at];
        let mut seen = vec![false; self.graph.nodes.len()];
        while let Some(n) = pending.pop() {
            for &prev in self.defs.predecessors(n) {
                if std::mem::replace(&mut seen[prev], true) {
                    continue;
                }
                let i = &self.graph.nodes[prev].inst;
                if complete_smem(i) {
                    continue;
                }
                if i.encoding().name == "ENC_SMEM"
                    && scalar_load_dest(i).is_none_or(|r| ranges_overlap(&r, &(106..108)))
                {
                    return false;
                }
                pending.push(prev);
            }
        }
        true
    }

    fn image_load_no_pending_overlap(
        &self,
        site: usize,
        store_root: Option<u8>,
    ) -> Result<(), Refusal> {
        let load = &self.graph.nodes[site].inst;
        let written = scalar_load_dest(load).ok_or(Refusal::Unknown)?;
        let base = load.field("SBASE").ok_or(Refusal::Unknown)? * 2;
        let own_base = ranges_overlap(&written, &(base..base + 2));
        if own_base {
            if store_root != Some(2)
                || base != 2
                || written != (0..8)
                || load.name() != "S_LOAD_DWORDX8"
                || load.field("GLC") != Some(0)
                || load.field("DLC") != Some(0)
            {
                return Err(Refusal::PendingOverlap);
            }
            self.no_later_root_use(site, base)?;
        }
        let mut seen = vec![false; self.graph.nodes.len()];
        let mut pending = vec![site];
        while let Some(at) = pending.pop() {
            for &p in self.defs.predecessors(at) {
                if std::mem::replace(&mut seen[p], true) {
                    continue;
                }
                let i = &self.graph.nodes[p].inst;
                if complete_smem(i) {
                    continue;
                }
                if own_base && (i.encoding().name == "ENC_SMEM" || i.encoding().name == "ENC_DS") {
                    return Err(Refusal::PendingOverlap);
                }
                if i.encoding().name == "ENC_SMEM" {
                    let older = scalar_load_dest(i).ok_or(Refusal::Unknown)?;
                    let src = i.field("SBASE").ok_or(Refusal::Unknown)? * 2;
                    let width = if i.name().starts_with("S_BUFFER_LOAD_") {
                        4
                    } else {
                        2
                    };
                    let soffset = i.field("SOFFSET").ok_or(Refusal::Unknown)?;
                    if ranges_overlap(&written, &older)
                        || ranges_overlap(&written, &(src..src + width))
                        || (soffset < 106 && written.contains(&soffset))
                    {
                        return Err(Refusal::PendingOverlap);
                    }
                }
                pending.push(p);
            }
        }
        Ok(())
    }

    /// The gfx1036 no-XNACK self-overlap probe read the base before returning
    /// the newly loaded words. No later memory operand may reuse the pair.
    fn no_later_root_use(&self, site: usize, base: u32) -> Result<(), Refusal> {
        let root = base..base + 2;
        let mut seen = vec![false; self.graph.nodes.len()];
        let mut pending = vec![site];
        while let Some(n) = pending.pop() {
            for next in self.graph.nodes[n].flow.successors() {
                if std::mem::replace(&mut seen[next], true) {
                    continue;
                }
                let i = &self.graph.nodes[next].inst;
                if i.field("SBASE")
                    .is_some_and(|s| ranges_overlap(&root, &(2 * s..2 * s + 4)))
                    || i.field("SADDR")
                        .is_some_and(|s| ranges_overlap(&root, &(s..s + 2)))
                    || (i.name() != "IMAGE_STORE"
                        && i.field("SRSRC")
                            .is_some_and(|s| ranges_overlap(&root, &(4 * s..4 * s + 8))))
                {
                    return Err(Refusal::PendingOverlap);
                }
                pending.push(next);
            }
        }
        Ok(())
    }

    fn trace(&self, mut at: usize, mut reg: u8, allow_read: bool) -> Result<Word, Refusal> {
        loop {
            if reg >= 106 {
                return Err(special(reg));
            }
            let (node, word) = match self.defs.before(at, Slot::Scalar(reg)) {
                Definition::Unknown => return Err(Refusal::Unknown),
                Definition::Ambiguous => return Err(Refusal::Ambiguous),
                Definition::Entry => {
                    return if reg < self.users {
                        Ok(User(reg))
                    } else {
                        Err(Refusal::Unbound)
                    };
                }
                Definition::Write { node, word } => (node, word),
            };
            let i = &self.graph.nodes[node].inst;
            match i.name() {
                "S_MOV_B32" | "S_MOV_B64" => {
                    let src = i.field("SSRC0").ok_or(Refusal::Unknown)? as u8;
                    if src >= 106 {
                        return constant(i, src);
                    }
                    if i.name() == "S_MOV_B64" && !src.is_multiple_of(2) {
                        return Err(Refusal::Alignment);
                    }
                    reg = src + word;
                    at = node;
                }
                name if name.starts_with("S_LOAD_DWORD") => {
                    if !allow_read {
                        return Err(Refusal::Indirect);
                    }
                    return self.read(node, at, word);
                }
                name => return Err(Refusal::Producer(name)),
            }
        }
    }
    fn read(&self, site: usize, at: usize, word: u8) -> Result<Word, Refusal> {
        let i = &self.graph.nodes[site].inst;
        let offset = i
            .field("OFFSET")
            .filter(|off| *off < 1 << 20 && i.field("SOFFSET") == Some(125))
            .ok_or(Refusal::Dynamic)?;
        if !offset.is_multiple_of(4) {
            return Err(Refusal::Alignment);
        }
        let reg = i.field("SBASE").ok_or(Refusal::Unknown)? as u8 * 2;
        let (User(pair), User(hi)) = (
            self.trace(site, reg, false)?,
            self.trace(site, reg + 1, false)?,
        ) else {
            return Err(Refusal::SplitPair);
        };
        if hi != pair + 1 {
            return Err(Refusal::SplitPair);
        }
        let words = i
            .op()
            .operands
            .iter()
            .find(|o| o.output && o.field == Some("SDATA"))
            .map(|o| (o.bits / 32) as u8)
            .ok_or(Refusal::Unknown)?;
        self.waited(site, at)?;
        Ok(Read {
            site,
            pair,
            offset,
            words,
            word,
        })
    }
    fn waited(&self, site: usize, at: usize) -> Result<(), Refusal> {
        let mut seen = vec![false; self.graph.nodes.len()];
        let mut stack = vec![at];
        while let Some(n) = stack.pop() {
            for &p in self.defs.predecessors(n) {
                if p == site {
                    return Err(Refusal::MissingWait);
                }
                if std::mem::replace(&mut seen[p], true) {
                    continue;
                }
                let i = &self.graph.nodes[p].inst;
                if !complete_smem(i) {
                    stack.push(p)
                }
            }
        }
        Ok(())
    }
}
pub(super) fn complete_smem(i: &Inst) -> bool {
    i.name() == "S_WAITCNT" && i.raw[0] & 0x3f00 == 0
}

fn descriptor_pending_safe(i: &Inst, loaded: &Range<u32>) -> bool {
    if matches!(i.name(), "S_WAITCNT" | "S_NOP") {
        return true;
    }
    if matches!(
        i.encoding().name,
        "ENC_VOP1"
            | "ENC_VOP2"
            | "ENC_VOP3"
            | "ENC_VOPC"
            | "VOP1_INST_LITERAL"
            | "VOP2_INST_LITERAL"
            | "VOP3_INST_LITERAL"
            | "VOPC_INST_LITERAL"
    ) {
        return descriptor_pending_valu(i, loaded);
    }
    if i.encoding().name != "ENC_SMEM" || !i.name().starts_with("S_LOAD_DWORD") {
        return false;
    }
    let Some(written) = scalar_load_dest(i) else {
        return false;
    };
    let Some(src) = i.field("SBASE").map(|s| 2 * s) else {
        return false;
    };
    i.field("SOFFSET") == Some(125)
        && !ranges_overlap(loaded, &written)
        && !ranges_overlap(loaded, &(src..src + 2))
}

fn descriptor_pending_valu(i: &Inst, loaded: &Range<u32>) -> bool {
    let operands = i.op().operands;
    if operands.is_empty() || i.name().starts_with("V_MOVREL") {
        return false;
    }
    operands.iter().all(|o| {
        let Some(r) = o.field.and_then(|f| i.field(f)) else {
            return false;
        };
        let end = r + u32::from(o.bits).div_ceil(32).max(1);
        let disjoint = || end <= 106 && !ranges_overlap(loaded, &(r..end));
        match o.kind {
            Kind::Vgpr => true,
            Kind::SrcVgpr | Kind::Simm32 => o.input && !o.output,
            Kind::Sdst | Kind::Sreg | Kind::SregNonull => disjoint(),
            Kind::Src | Kind::SrcNolds if o.input && !o.output => {
                r >= 256
                    || (128..=208).contains(&r)
                    || (240..=248).contains(&r)
                    || r == 255
                    || disjoint()
                    || (o.bits == 32
                        && matches!(r, 106 | 107)
                        && !ranges_overlap(loaded, &(106..108)))
            }
            _ => false,
        }
    })
}

fn scalar_load_dest(i: &Inst) -> Option<Range<u32>> {
    let start = i.field("SDATA")?;
    let words = i
        .op()
        .operands
        .iter()
        .find(|o| o.output && o.field == Some("SDATA"))?
        .bits
        / 32;
    (words > 0).then_some(start..start + u32::from(words))
}

fn ranges_overlap(a: &Range<u32>, b: &Range<u32>) -> bool {
    a.start < b.end && b.start < a.end
}

fn special(src: u8) -> Refusal {
    Refusal::Special(match src {
        106 | 107 => Special::Vcc,
        108..=123 => Special::Trap,
        124 => Special::M0,
        126 | 127 => Special::Exec,
        253 => Special::Scc,
        _ => Special::Other,
    })
}
fn constant(i: &Inst, src: u8) -> Result<Word, Refusal> {
    if src == 125 {
        return Ok(Constant(0));
    }
    if !(128..=208).contains(&src) && !(240..=248).contains(&src) && src != 255 {
        return Err(special(src));
    }
    if i.name() != "S_MOV_B32" {
        return Err(Refusal::ConstantForm);
    }
    match src {
        128..=192 => Ok(Constant(u32::from(src - 128))),
        193..=208 => Ok(Constant(u32::from(src - 192).wrapping_neg())),
        255 => Ok(Constant(i.raw[1])),
        _ => Err(Refusal::ConstantForm),
    }
}

#[cfg(test)]
mod pending_tests {
    use super::*;

    #[test]
    fn descriptor_pending_checks_scalar_destinations_and_implicit_outputs() {
        let check = |words: &[u32], loaded| {
            let graph = Graph::decode(crate::Isa::Ps5, words).unwrap();
            descriptor_pending_safe(&graph.nodes[0].inst, &loaded)
        };
        assert!(!check(&[0xd4020002, 0x02020300, 0xbf810000], 0..8));
        assert!(check(&[0xd4020008, 0x02020300, 0xbf810000], 0..8));
        assert!(!check(&[0x7c040f02, 0xbf810000], 0..8));
        assert!(!check(&[0x7c240f02, 0xbf810000], 0..8));
    }
}
