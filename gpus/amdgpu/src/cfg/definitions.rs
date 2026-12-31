use super::{Graph, Shape, is_branch, ngg};
use crate::{Inst, Isa, table::Kind};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Slot {
    Vector(u8),
    Scalar(u8),
    Scc,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Definition {
    Entry,
    Write { node: usize, word: u8 },
    Ambiguous,
    Unknown,
}

use Definition::{Ambiguous, Entry, Unknown, Write};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum WaveSize {
    Wave32,
    Wave64,
}

const SCC: usize = 128;
const VECTOR: usize = SCC + 1;
const SLOTS: usize = VECTOR + 256;
type State = [Definition; SLOTS];

pub struct Definitions {
    predecessors: Vec<Vec<usize>>,
    incoming: Vec<State>,
}

impl Definitions {
    pub fn analyze(graph: &Graph) -> Option<Self> {
        Self::build(graph, None, false, false)
    }

    pub fn analyze_vertex_matrix(graph: &Graph) -> Option<Self> {
        if !graph
            .nodes
            .iter()
            .any(|node| node.inst.name() == "V_RSQ_F32")
        {
            return Self::analyze(graph);
        }
        Self::build_with_matrix(graph, None, false, false, true)
    }

    pub fn analyze_wave(graph: &Graph, size: WaveSize) -> Option<Self> {
        Self::build(graph, Some(size), false, false)
    }

    pub(super) fn analyze_global_rows(graph: &Graph) -> Option<Self> {
        Self::build(graph, None, true, false)
    }

    /// Track ordinary SGPRs and SCC only. A pending load can still overwrite
    /// a later definition; a wait retires the load, not the ambiguity.
    pub(super) fn image_words(graph: &Graph, wave: WaveSize) -> Option<Self> {
        let mut pending = vec![0_u128; graph.nodes.len()];
        Self::walk(graph, |defs, out, node, i| {
            let outstanding = defs
                .predecessors(node)
                .iter()
                .fold(0_u128, |mask, &p| mask | pending[p]);
            let (writes, scc) = image_effects(i, wave);
            if writes == u128::MAX {
                out[SCC] = Unknown;
            } else if scc {
                out[SCC] = Write { node, word: 0 };
            }
            pending[node] = if super::compute::complete_smem(i) {
                0
            } else if i.encoding().name == "ENC_SMEM" {
                outstanding | writes
            } else {
                outstanding
            };
            let ordinary = &mut out[..106];
            if writes == u128::MAX {
                ordinary.fill(Unknown);
                return;
            }
            let first = writes.trailing_zeros() as usize;
            for (r, slot) in ordinary.iter_mut().enumerate().skip(first) {
                if writes & (1_u128 << r) != 0 {
                    *slot = if outstanding & (1_u128 << r) != 0 {
                        Unknown
                    } else {
                        Write {
                            node,
                            word: (r - first) as u8,
                        }
                    };
                }
            }
        })
    }

    pub(super) fn analyze_compute_origins(graph: &Graph) -> Option<Self> {
        Self::build(graph, None, false, true)
    }

    fn build(
        graph: &Graph,
        size: Option<WaveSize>,
        global_rows: bool,
        compute: bool,
    ) -> Option<Self> {
        Self::build_with_matrix(graph, size, global_rows, compute, false)
    }

    fn build_with_matrix(
        graph: &Graph,
        size: Option<WaveSize>,
        global_rows: bool,
        compute: bool,
        matrix: bool,
    ) -> Option<Self> {
        Self::walk(graph, |_, out, from, inst| {
            let exec = [out[126], out[127]];
            if matrix && inst.isa == Isa::Ps5 && super::vertex_tables::matrix_alu(inst).is_some() {
                vector_write(out, from, inst);
            } else if !compute || !compute_vector_writes(out, from, inst) {
                transfer(out, from, inst, size, global_rows, compute);
            }
            if out[126..128] != exec {
                for def in &mut out[VECTOR..] {
                    if *def != Entry {
                        *def = Unknown;
                    }
                }
            }
        })
    }

    pub(crate) fn analyze_ngg(
        graph: &Graph,
        mut check: impl FnMut(&Self, usize) -> Result<(), String>,
    ) -> Result<Self, String> {
        let mut error = None;
        let defs = Self::walk(graph, |defs, out, from, i| {
            if error.is_some() {
                return;
            }
            if let Err(reason) = check(defs, from) {
                error = Some(reason);
                return;
            }
            ngg_transfer(out, from, i);
            if out.contains(&Unknown) {
                error = Some(format!("NGG {} register effects unproved", i.name()));
            }
        });
        if let Some(error) = error {
            return Err(error);
        }
        defs.ok_or_else(|| "NGG forward graph unproved".into())
    }

    fn walk(graph: &Graph, mut step: impl FnMut(&Self, &mut State, usize, &Inst)) -> Option<Self> {
        let n = graph.nodes.len();
        if n == 0 || graph.shape != Shape::Acyclic {
            return None;
        }
        let mut predecessors = vec![Vec::new(); n];
        for (from, node) in graph.nodes.iter().enumerate() {
            for to in node.flow.successors() {
                let list = predecessors.get_mut(to)?;
                if list.last() != Some(&from) {
                    list.push(from);
                }
            }
        }
        if !predecessors[0].is_empty() {
            return None;
        }
        let mut pending: Vec<_> = predecessors.iter().map(Vec::len).collect();
        let mut defs = Self {
            predecessors,
            incoming: vec![[Entry; SLOTS]; n],
        };
        let mut ready = vec![0];
        let mut visited = 0;
        while let Some(from) = ready.pop() {
            visited += 1;
            let node = &graph.nodes[from];
            let mut out = defs.incoming[from];
            step(&defs, &mut out, from, &node.inst);
            let mut previous = None;
            for to in node.flow.successors() {
                if previous == Some(to) {
                    continue;
                }
                previous = Some(to);
                if pending[to] == defs.predecessors[to].len() {
                    defs.incoming[to] = out;
                } else {
                    for (dst, src) in defs.incoming[to].iter_mut().zip(out) {
                        if *dst != src {
                            *dst = if *dst == Unknown || src == Unknown {
                                Unknown
                            } else {
                                Ambiguous
                            };
                        }
                    }
                }
                pending[to] -= 1;
                if pending[to] == 0 {
                    ready.push(to);
                }
            }
        }
        (visited == n).then_some(defs)
    }

    pub fn predecessors(&self, node: usize) -> &[usize] {
        self.predecessors.get(node).map_or(&[], Vec::as_slice)
    }

    pub fn before(&self, node: usize, slot: Slot) -> Definition {
        let index = match slot {
            Slot::Scalar(r @ (0..=107 | 126..=127)) => usize::from(r),
            Slot::Scalar(_) => return Unknown,
            Slot::Vector(r) => {
                if !self.incoming.get(node).is_some_and(known_exec) {
                    return Unknown;
                }
                VECTOR + usize::from(r)
            }
            Slot::Scc => SCC,
        };
        self.incoming.get(node).map_or(Unknown, |s| s[index])
    }
}

#[test]
fn image_sop_effects_track_scc_and_sgpr_widths() {
    for (word, name, mask, scc) in [
        (0x8d90_0c08, "S_NOR_B64", 3 << 16, true),
        (0x8d91_0c08, "S_NOR_B64", u128::MAX, true),
        (0x9110_0c08, "S_ASHR_I32", 1 << 16, true),
        (0x8290_0c08, "S_SUBB_U32", 1 << 16, true),
        (0x82fd_0c08, "S_SUBB_U32", 0, true),
        (0xbbfd_0000, "S_WAITCNT_VSCNT", 0, false),
        (0xbb90_0000, "S_WAITCNT_VSCNT", 0, false),
    ] {
        let g = Graph::decode(Isa::Ps5, &[word, 0xbf81_0000]).unwrap();
        let i = &g.nodes[0].inst;
        assert_eq!(i.name(), name);
        for wave in [WaveSize::Wave32, WaveSize::Wave64] {
            assert_eq!(image_effects(i, wave), (mask, scc));
            let defs = Definitions::image_words(&g, wave).unwrap();
            let expected = if mask == u128::MAX {
                Unknown
            } else if scc {
                Write { node: 0, word: 0 }
            } else {
                Entry
            };
            assert_eq!(defs.before(1, Slot::Scc), expected);
        }
    }
}

#[test]
fn compute_masks_do_not_preserve_a_vector_definition_across_exec_writes() {
    for (mask, op) in [
        (0xbe902408, "S_AND_SAVEEXEC_B64"),
        (0x8afe0c08, "S_ANDN2_B64"),
        (0x8cfe0c08, "S_NAND_B64"),
        (0xbefe0808, "S_NOT_B64"),
    ] {
        let mut code = [mask, 0x7e020300, mask, 0x7e040301, 0xbf800000, 0xbf810000];
        let g = Graph::decode(Isa::Ps5, &code).unwrap();
        assert_eq!(g.nodes[2].inst.name(), op);
        let defs = Definitions::analyze_compute_origins(&g).unwrap();
        assert_eq!(defs.before(3, Slot::Vector(1)), Unknown);
        assert_eq!(defs.before(3, Slot::Scalar(2)), Entry);
        if op == "S_AND_SAVEEXEC_B64" {
            assert_eq!(defs.before(3, Slot::Scalar(126)), Unknown);
            assert_eq!(defs.before(3, Slot::Scalar(16)), Write { node: 2, word: 0 });
        } else {
            assert_eq!(
                defs.before(3, Slot::Scalar(126)),
                Write { node: 2, word: 0 }
            );
        }
        code[4] = 0xbf88fffd;
        let cyclic = Graph::decode(Isa::Ps5, &code).unwrap();
        assert!(Definitions::analyze_compute_origins(&cyclic).is_none());
    }
}

#[test]
fn compute_saveexec_effects() {
    for op in (36..=43).chain(55..=56).chain(60..=69) {
        let g = Graph::decode(Isa::Ps5, &[0xbe90_0008 | op << 8, 0xbf81_0000]).unwrap();
        let defs = Definitions::analyze_compute_origins(&g).unwrap();
        let wide = op < 60;
        assert_eq!(defs.before(1, Slot::Scalar(16)), Write { node: 0, word: 0 });
        assert_eq!(
            defs.before(1, Slot::Scalar(17)),
            if wide {
                Write { node: 0, word: 1 }
            } else {
                Entry
            }
        );
        assert_eq!(defs.before(1, Slot::Scalar(126)), Unknown);
        assert_eq!(
            defs.before(1, Slot::Scalar(127)),
            if wide { Unknown } else { Entry }
        );
        assert_eq!(defs.before(1, Slot::Scc), Write { node: 0, word: 0 });
        assert_eq!(defs.before(1, Slot::Scalar(8)), Entry);
    }
    assert_eq!(saveexec_words("S_FUTURE_SAVEEXEC_B64"), None);
}

fn known_exec(state: &State) -> bool {
    state[126..128]
        .iter()
        .all(|d| matches!(d, Entry | Write { .. }))
}

#[test]
fn matrix_definitions_without_rsq_are_unchanged() {
    let words = [
        0x7e200305, 0x0a202080, 0x102020ff, 0x3f800000, 0x202020ff, 0x3f000000, 0xbf810000,
    ];
    let graph = Graph::decode(Isa::Ps5, &words).unwrap();
    let ordinary = Definitions::analyze(&graph).unwrap();
    let matrix = Definitions::analyze_vertex_matrix(&graph).unwrap();
    assert_eq!(ordinary.incoming, matrix.incoming);
    assert_eq!(ordinary.predecessors, matrix.predecessors);
}

fn vector_write(state: &mut State, node: usize, i: &Inst) {
    let Some(dst) = i
        .op()
        .operands
        .iter()
        .find(|o| o.output && matches!(o.field, Some("VDST" | "VDATA")))
    else {
        return state[VECTOR..].fill(Unknown);
    };
    let Some(base) = dst.field.and_then(|f| i.field(f)) else {
        return state[VECTOR..].fill(Unknown);
    };
    let start = VECTOR + base as usize;
    let end = start + usize::from(dst.bits) / 32;
    if end > SLOTS
        || !known_exec(state)
        || i.field("TFE") == Some(1)
        || i.field("LDS") == Some(1)
        || i.encoding().name.contains("SDWA")
        || i.encoding().name.contains("DPP")
    {
        return state[VECTOR..].fill(Unknown);
    }
    for (word, d) in state[start..end].iter_mut().enumerate() {
        *d = Write {
            node,
            word: word as u8,
        };
    }
}

fn compare(state: &mut State, node: usize, i: &Inst, size: Option<WaveSize>) {
    let base = match i.encoding().name {
        "ENC_VOPC" => 106,
        "ENC_VOP3" => i.field("VDST").unwrap_or(128) as usize,
        _ => return state.fill(Unknown),
    };
    write_compare(state, node, base, size);
}

fn write_compare(state: &mut State, node: usize, base: usize, size: Option<WaveSize>) {
    if base > 106 || !base.is_multiple_of(2) {
        return state.fill(Unknown);
    }
    state[base] = if size.is_some() {
        Write { node, word: 0 }
    } else {
        Unknown
    };
    state[base + 1] = if size == Some(WaveSize::Wave64) {
        Write { node, word: 1 }
    } else {
        Unknown
    };
}

/// These PS5 families expose scalar destinations through the vector operand
/// table and the compare mask encoding controls.
fn compute_vector_writes(state: &mut State, node: usize, i: &Inst) -> bool {
    let enc = i.encoding().name;
    if i.isa != Isa::Ps5
        || !(enc.starts_with("ENC_VOP")
            || enc.starts_with("VOP")
            || enc.starts_with("MIMG_NSA")
            || enc.starts_with("ENC_FLAT")
            || matches!(enc, "ENC_MIMG" | "ENC_MUBUF" | "ENC_MTBUF" | "ENC_DS"))
    {
        return false;
    }
    state[VECTOR..].fill(Unknown);
    if i.name().starts_with("V_CMP") {
        let base = if i.name().starts_with("V_CMPX") {
            Some(126)
        } else if enc.contains("SDWA") {
            if i.field("SD") == Some(1) {
                i.field("SDST")
            } else {
                Some(106)
            }
        } else if enc.contains("VOP3") {
            i.field("VDST")
        } else if enc.contains("VOPC") {
            Some(106)
        } else {
            None
        };
        return match base {
            Some(125) => true,
            Some(r) if r <= 126 && r != 124 && r.is_multiple_of(2) => {
                state[r as usize..r as usize + 2].fill(Unknown);
                true
            }
            _ => {
                state.fill(Unknown);
                true
            }
        };
    }
    for o in i.op().operands.iter().filter(|o| o.output) {
        let result = match o.kind {
            Kind::Vgpr | Kind::VgprOrLds => continue,
            Kind::Vcc if o.field.is_none() => Some(106),
            Kind::Sreg | Kind::SregNonull | Kind::Sdst => o.field.and_then(|f| i.field(f)),
            _ => None,
        };
        let words = usize::from(o.bits).div_ceil(32);
        if result == Some(125) {
            continue;
        }
        let Some(r) = result
            .map(|r| r as usize)
            .filter(|r| words > 0 && r + words <= SCC && r.is_multiple_of(words.min(4)))
        else {
            state.fill(Unknown);
            return true;
        };
        for (word, d) in state[r..r + words].iter_mut().enumerate() {
            *d = Write {
                node,
                word: word as u8,
            };
        }
    }
    true
}

/// RDNA 2 §12.1: NOR writes a pair and SCC (nonzero), ASHR one dword
/// and SCC (nonzero), SUBB one dword and SCC (borrow, also an input).
/// §12.2: VSCNT reads its scalar argument, writing neither it nor SCC.
/// Keep these image-slice facts separate from existing lowering decisions.
fn image_effects(i: &Inst, wave: WaveSize) -> (u128, bool) {
    match i.name() {
        "S_WAITCNT_VSCNT" => (0, false),
        "S_ASHR_I32" | "S_SUBB_U32" => match i.field("SDST") {
            Some(125) => (0, true),
            Some(d @ (0..=107 | 126..=127)) => (1 << d, true),
            _ => (u128::MAX, true),
        },
        _ => scalar_effects(i, wave),
    }
}

pub(super) fn scalar_effects(i: &Inst, wave: WaveSize) -> (u128, bool) {
    let unknown = (u128::MAX, true);
    if i.isa == Isa::Ps5 && i.name() == "S_BUFFER_LOAD_DWORDX8" {
        return match i.field("SDATA") {
            Some(d) if d + 8 <= 106 && d.is_multiple_of(4) => (255 << d, false),
            _ => unknown,
        };
    }
    if i.isa == Isa::Ps5
        && matches!(
            i.name(),
            "S_PACK_LL_B32_B16" | "S_MAX_U32" | "S_MIN_U32" | "S_MUL_HI_U32" | "S_BREV_B32"
        )
    {
        let scc = matches!(i.name(), "S_MIN_U32" | "S_MAX_U32");
        return match i.field("SDST") {
            Some(125) => (0, scc),
            Some(d @ (0..=107 | 126..=127)) => (1 << d, scc),
            _ => unknown,
        };
    }
    if i.isa == Isa::Ps5 && i.name() == "V_ADD_CO_CI_U32" {
        let dst = match i.encoding().name {
            "ENC_VOP2" | "VOP2_INST_LITERAL" | "VOP2_VOP_DPP8" | "VOP2_VOP_DPP16" => Some(106),
            "VOP2_VOP_SDWA_SDST_ENC" => match i.field("SD") {
                Some(0) => Some(106),
                Some(1) => i.field("SDST"),
                _ => None,
            },
            "VOP3_SDST_ENC" | "VOP3_SDST_ENC_INST_LITERAL" => i.field("SDST"),
            _ => return unknown,
        };
        return match (dst, wave) {
            (Some(d @ 0..=106), WaveSize::Wave32) => (1 << d, false),
            (Some(d @ 0..=106), WaveSize::Wave64) if d.is_multiple_of(2) => (3 << d, false),
            _ => unknown,
        };
    }
    if i.isa == Isa::Ps5 && i.name() == "S_BFM_B64" {
        return match i.field("SDST") {
            Some(125) => (0, false),
            Some(dst @ (0..=106 | 126)) if dst.is_multiple_of(2) => (3 << dst, false),
            _ => unknown,
        };
    }
    if i.isa == Isa::Ps5 {
        match i.name() {
            "S_BITCMP1_B32" | "S_CMPK_LT_I32" => return (0, true),
            "S_QUADMASK_B64" => {
                return match i.field("SDST") {
                    Some(125) => (0, true),
                    Some(d @ (0..=106 | 126)) if d.is_multiple_of(2) => (3 << d, true),
                    _ => unknown,
                };
            }
            "S_MULK_I32" => {
                return match i.field("SDST") {
                    Some(d @ 0..=105) => (1 << d, false),
                    _ => unknown,
                };
            }
            _ => {}
        }
    }
    if i.isa == Isa::Ps5 && i.name() == "S_ADDK_I32" {
        return match i.field("SDST") {
            Some(d @ 0..=105) => (1 << d, true),
            _ => unknown,
        };
    }
    if i.isa == Isa::Ps5
        && matches!(i.encoding().name, "ENC_SOP2" | "SOP2_INST_LITERAL")
        && matches!(i.op().opcode, 22..=29)
    {
        let Some((dst, bits)) = i
            .op()
            .operands
            .iter()
            .find(|o| o.output && o.field == Some("SDST"))
            .and_then(|o| Some((i.field(o.field?)?, o.bits)))
        else {
            return unknown;
        };
        return match (dst, bits) {
            (125, 32 | 64) => (0, true),
            (0..=127, 32) => (1 << dst, true),
            (0..=122 | 126, 64) if dst.is_multiple_of(2) => (3 << dst, true),
            _ => unknown,
        };
    }
    if matches!(
        i.name(),
        "S_ANDN2_B32" | "S_BFM_B32" | "S_MOVK_I32" | "S_MUL_I32"
    ) {
        let Some(dst) = i
            .op()
            .operands
            .iter()
            .find(|o| o.output && o.bits == 32 && o.field == Some("SDST"))
            .and_then(|o| i.field(o.field?))
        else {
            return unknown;
        };
        return (1 << dst, i.name() == "S_ANDN2_B32");
    }
    if i.name().starts_with("V_CMP") {
        let dst = if i.name().starts_with("V_CMPX") {
            Some(126)
        } else {
            match i.encoding().name {
                "ENC_VOPC" | "VOPC_INST_LITERAL" => Some(106),
                "VOPC_VOP_SDWA_SDST_ENC" => match i.field("SD") {
                    Some(0) => Some(106),
                    Some(1) => i.field("SDST"),
                    _ => None,
                },
                "ENC_VOP3" | "VOP3_INST_LITERAL" => i
                    .op()
                    .operands
                    .iter()
                    .find(|o| o.output && matches!(o.field, Some("VDST" | "SDST")))
                    .and_then(|o| i.field(o.field?)),
                _ => None,
            }
        };
        let mask = if wave == WaveSize::Wave32 { 1u128 } else { 3 };
        return match dst {
            Some(107)
                if wave == WaveSize::Wave32 && i.encoding().name == "VOPC_VOP_SDWA_SDST_ENC" =>
            {
                (1 << 107, false)
            }
            Some(d)
                if (d <= 106 || d == 126) && (wave == WaveSize::Wave32 || d.is_multiple_of(2)) =>
            {
                (mask << d, false)
            }
            _ => unknown,
        };
    }
    if i.name().starts_with("S_CMP_")
        || (i.isa == Isa::Ps5 && i.name() == "S_CMPK_LG_U32" && i.encoding().name == "ENC_SOPK")
    {
        return (0, true);
    }
    if i.encoding().name == "ENC_VINTRP" || i.name() == "S_CLAUSE" {
        return (0, false);
    }
    let mut state = [Entry; SLOTS];
    if !compute_vector_writes(&mut state, 0, i) {
        transfer(&mut state, 0, i, None, false, true);
    }
    let mut writes = 0;
    for (reg, def) in state[..SCC].iter().enumerate() {
        if *def != Entry {
            writes |= 1u128 << reg;
        }
    }
    (writes, state[SCC] != Entry)
}

fn saveexec_words(name: &str) -> Option<usize> {
    let (op, width) = name.split_once("_SAVEEXEC_")?;
    if !matches!(
        op,
        "S_AND"
            | "S_OR"
            | "S_XOR"
            | "S_ANDN2"
            | "S_ORN2"
            | "S_NAND"
            | "S_NOR"
            | "S_XNOR"
            | "S_ANDN1"
            | "S_ORN1"
    ) {
        return None;
    }
    match width {
        "B32" => Some(1),
        "B64" => Some(2),
        _ => None,
    }
}

fn ngg_transfer(state: &mut State, node: usize, i: &Inst) {
    let name = i.name();
    match name {
        _ if name.starts_with("S_CMP_")
            || name.starts_with("S_CMPK_")
            || name.starts_with("S_BITCMP") =>
        {
            state[SCC] = Write { node, word: 0 };
        }
        _ if name.starts_with("V_CMPX_") => {
            state[126] = Write { node, word: 0 };
            state[127] = Write { node, word: 1 };
        }
        _ if name.starts_with("V_CMP_") => match i.encoding().name {
            "VOPC_INST_LITERAL" => write_compare(state, node, 106, Some(WaveSize::Wave64)),
            "VOP3_INST_LITERAL" => write_compare(
                state,
                node,
                i.field("VDST").unwrap_or(128) as usize,
                Some(WaveSize::Wave64),
            ),
            _ => compare(state, node, i, Some(WaveSize::Wave64)),
        },
        _ if ngg::typed_end(i).is_some() => vector_write(state, node, i),
        _ if ngg::integer(name) || ngg::float(name) => {
            if ngg::partial(name) {
                if let Some(dst) = i.field("VDST").filter(|&r| r < 256) {
                    state[VECTOR + dst as usize] = Write { node, word: 0 };
                } else {
                    state.fill(Unknown);
                }
            } else {
                vector_write(state, node, i);
            }
        }
        "V_MUL_LO_U32"
        | "V_BFE_U32"
        | "V_CVT_U32_F32"
        | "V_ADD3_U32"
        | "V_FMA_F32"
        | "V_FMAC_F32"
        | "BUFFER_LOAD_DWORD"
        | "BUFFER_LOAD_DWORDX2"
        | "BUFFER_LOAD_DWORDX3"
        | "BUFFER_LOAD_DWORDX4" => vector_write(state, node, i),
        _ => {
            if let Some((width, scc)) = ngg::scalar(name) {
                let dst = i.field("SDST").unwrap_or(128) as usize;
                if dst + width > 106 || !dst.is_multiple_of(width) {
                    return state.fill(Unknown);
                }
                for word in 0..width {
                    state[dst + word] = Write {
                        node,
                        word: word as u8,
                    };
                }
                if scc {
                    state[SCC] = Write { node, word: 0 };
                }
                return;
            }
            transfer(state, node, i, None, false, true);
            if let Some(words) = saveexec_words(name) {
                for word in 0..words {
                    state[126 + word] = Write {
                        node,
                        word: word as u8,
                    };
                }
            }
        }
    }
}

fn transfer(
    state: &mut State,
    node: usize,
    i: &Inst,
    size: Option<WaveSize>,
    global_rows: bool,
    compute: bool,
) {
    let ps5_compute = compute && i.isa == Isa::Ps5;
    let name = i.name();
    let write = Write { node, word: 0 };
    let saved_words = if ps5_compute {
        saveexec_words(name).unwrap_or(0)
    } else {
        0
    };
    match name {
        _ if saved_words != 0 => {
            state[126..126 + saved_words].fill(Unknown);
            state[SCC] = write;
        }
        "S_ENDPGM" | "S_NOP" | "S_WAITCNT" | "S_INST_PREFETCH" | "EXP" => return,
        "S_SENDMSG" if i.raw[0] & 0xffff == 9 => return,
        "V_CMP_EQ_F32" => return compare(state, node, i, size),
        "V_CVT_F32_U32"
        | "V_ADD_F32"
        | "V_ADD_NC_U32"
        | "V_MUL_F32"
        | "V_LSHL_ADD_U32"
        | "V_MADAK_F32"
        | "V_CVT_I32_F32"
        | "V_LSHLREV_B32"
        | "V_MAD_F32"
        | "V_MAC_F32"
        | "GLOBAL_LOAD_DWORDX4"
            if global_rows =>
        {
            return vector_write(state, node, i);
        }
        "V_MUL_F32" if i.isa == Isa::Ps5 && i.encoding().name == "ENC_VOP2" => {
            return vector_write(state, node, i);
        }
        "V_CNDMASK_B32"
        | "V_MOV_B32"
        | "V_MAC_F32"
        | "V_MAD_F32"
        | "BUFFER_LOAD_FORMAT_X"
        | "BUFFER_LOAD_FORMAT_XY"
        | "BUFFER_LOAD_FORMAT_XYZ"
        | "BUFFER_LOAD_FORMAT_XYZW" => return vector_write(state, node, i),
        _ if is_branch(name) => return,
        "S_CMP_EQ_U32" | "S_CMP_LG_U32" | "S_CMP_EQ_I32" | "S_CMP_LG_I32" => {
            state[SCC] = write;
            return;
        }
        "S_BUFFER_LOAD_DWORD" | "S_BUFFER_LOAD_DWORDX2" | "S_BUFFER_LOAD_DWORDX4"
            if ps5_compute => {}
        "S_ANDN2_B64" | "S_NAND_B64" | "S_NOT_B64" if ps5_compute => state[SCC] = write,
        "S_MOV_B32"
        | "S_MOV_B64"
        | "S_CMOV_B32"
        | "S_CMOV_B64"
        | "S_CSELECT_B32"
        | "S_CSELECT_B64"
        | "S_LOAD_DWORD"
        | "S_LOAD_DWORDX2"
        | "S_LOAD_DWORDX4"
        | "S_LOAD_DWORDX8"
        | "S_LOAD_DWORDX16"
        | "S_BUFFER_LOAD_DWORDX16" => {}
        "S_AND_B32" | "S_AND_B64" | "S_OR_B32" | "S_OR_B64" | "S_XOR_B32" | "S_XOR_B64"
        | "S_LSHL_B32" | "S_LSHL_B64" | "S_LSHR_B32" | "S_LSHR_B64" | "S_BFE_U32" | "S_BFE_U64"
        | "S_ADD_U32" | "S_SUB_U32" | "S_ADD_I32" | "S_SUB_I32" | "S_LSHL1_ADD_U32"
        | "S_LSHL2_ADD_U32" | "S_LSHL3_ADD_U32" | "S_LSHL4_ADD_U32" => state[SCC] = write,
        _ => return state.fill(Unknown),
    }
    let Some(dst) = i
        .op()
        .operands
        .iter()
        .find(|o| o.output && matches!(o.field, Some("SDST" | "SDATA")))
    else {
        return state.fill(Unknown);
    };
    let Some(base) = dst.field.and_then(|f| i.field(f)) else {
        return state.fill(Unknown);
    };
    let words = usize::from(dst.bits) / 32;
    let start = base as usize;
    let end = start + words;
    if words == 0 || end > SCC || !start.is_multiple_of(words.min(4)) {
        return state.fill(Unknown);
    }
    for (word, d) in state[start..end].iter_mut().enumerate() {
        *d = if name.starts_with("S_CMOV_") {
            Unknown
        } else {
            Write {
                node,
                word: word as u8,
            }
        };
    }
}
