use crate::cfg::{Flow, Graph};
use crate::{Inst, Isa};

pub mod offen;
pub mod smem;

const EXEC: usize = 126;
const VCC: usize = 106;
type Proof<T> = Result<T, &'static str>;

/// Entry facts for one specific Wave64. `start..end` are program word
/// offsets. Both endpoints must be decoded instructions. The caller proves
/// that this wave reaches start, that the supplied words are ready there on
/// every incoming edge, and that no outstanding writes can change them.
/// `broadcast` names one fully defined VGPR containing a single opaque word
/// replicated in all lanes. Unlisted registers are undefined, not zero.
#[derive(Clone, Copy)]
pub struct NggMaskInput<'a> {
    pub wave_index: u32,
    pub wave_count: u32,
    pub start: usize,
    pub end: usize,
    pub exec: u64,
    pub scc: Option<bool>,
    pub vectors: &'a [(u8, [u32; 64])],
    pub scalars: &'a [(u8, u32)],
    pub broadcast: Option<u8>,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Word {
    Pending,
    PendingVm,
    Unknown,
    Broadcast,
    Known(u32),
}

impl Word {
    fn value(self) -> Option<u32> {
        match self {
            Self::Known(v) => Some(v),
            _ => None,
        }
    }

    fn ready(self) -> Proof<Self> {
        if self == Self::PendingVm {
            return Err(offen::UNWAITED);
        }
        if self == Self::Pending {
            return Err(smem::UNWAITED);
        }
        (self != Self::Unknown)
            .then_some(self)
            .ok_or("NGG undefined mask source")
    }

    fn bits(self) -> Proof<u32> {
        self.value().ok_or("NGG mask needs concrete bits")
    }
}

/// Conditional register facts immediately before the endpoint, not a
/// launch, readiness, memory or export proof. A symbolic broadcast may be
/// copied but cannot be used to choose an edge or construct a vote.
pub struct NggMaskProof {
    pub wave_index: u32,
    pub wave_count: u32,
    path: Vec<usize>,
    exec: u64,
    scalar: [Word; 128],
    vector: Vec<[Word; 64]>,
    scc: Option<bool>,
}

impl NggMaskProof {
    /// Dense indices in Graph::decode(Isa::Ps5, words), including both
    /// start and the still unexecuted endpoint. No prefix is implied.
    pub fn path(&self) -> &[usize] {
        &self.path
    }

    pub fn scalar(&self, r: u8) -> Option<u32> {
        self.scalar.get(usize::from(r))?.value()
    }

    pub fn scalar_is_broadcast(&self, r: u8) -> bool {
        self.scalar.get(usize::from(r)) == Some(&Word::Broadcast)
    }

    pub fn vector(&self, r: u8, lane: u8) -> Option<u32> {
        self.vector[usize::from(r)].get(usize::from(lane))?.value()
    }

    pub fn vector_is_broadcast(&self, r: u8, lane: u8) -> bool {
        self.vector[usize::from(r)].get(usize::from(lane)) == Some(&Word::Broadcast)
    }

    pub fn scc(&self) -> Option<bool> {
        self.scc
    }

    pub fn exec(&self) -> u64 {
        self.exec
    }

    pub fn vcc(&self) -> Option<u64> {
        self.pair(VCC)
    }

    fn pair(&self, r: usize) -> Option<u64> {
        Some(u64::from(self.scalar[r].value()?) | u64::from(self.scalar[r + 1].value()?) << 32)
    }

    fn read_pair(&self, r: usize, undefined: &'static str) -> Proof<u64> {
        if self.scalar[r..r + 2].contains(&Word::Pending) {
            return Err(smem::UNWAITED);
        }
        self.pair(r).ok_or(undefined)
    }

    fn put(&mut self, r: usize, mask: u64) {
        if r == EXEC {
            self.exec = mask;
        }
        self.scalar[r] = Word::Known(mask as u32);
        self.scalar[r + 1] = Word::Known((mask >> 32) as u32);
    }

    fn new(input: NggMaskInput<'_>) -> Proof<Self> {
        if input.wave_index >= input.wave_count {
            return Err("NGG wave index outside group");
        }
        let mut state = Self {
            wave_index: input.wave_index,
            wave_count: input.wave_count,
            scalar: [Word::Unknown; 128],
            vector: vec![[Word::Unknown; 64]; 256],
            path: Vec::new(),
            exec: input.exec,
            scc: input.scc,
        };
        state.put(EXEC, input.exec);
        if let Some(r) = input.broadcast {
            state.vector[usize::from(r)].fill(Word::Broadcast);
        }
        for &(r, v) in input.scalars {
            if r > 107 || state.scalar[usize::from(r)] != Word::Unknown {
                return Err("NGG mask scalar input");
            }
            state.scalar[usize::from(r)] = Word::Known(v);
        }
        for (r, values) in input.vectors {
            let slot = &mut state.vector[usize::from(*r)];
            if slot[0] != Word::Unknown {
                return Err("NGG duplicate mask vector");
            }
            *slot = values.map(Word::Known);
        }
        Ok(state)
    }

    fn source(&self, code: usize, lane: usize) -> Proof<Word> {
        match code {
            0..=107 | 126..=127 => self.scalar[code].ready(),
            128..=208 => Ok(Word::Known(inline(code)? as u32)),
            256..=511 => self.vector[code - 256][lane].ready(),
            _ => Err("NGG mask source encoding"),
        }
    }

    fn branch(&self, i: &Inst) -> Proof<bool> {
        let name = i.name();
        let (value, polarity) = match name {
            "S_CBRANCH_EXECZ" | "S_CBRANCH_EXECNZ" => {
                (self.exec() != 0, name == "S_CBRANCH_EXECNZ")
            }
            "S_CBRANCH_VCCZ" | "S_CBRANCH_VCCNZ" => {
                let vote = self.read_pair(VCC, "NGG undefined VCC vote")?;
                (vote != 0, name == "S_CBRANCH_VCCNZ")
            }
            "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" => (
                self.scc.ok_or("NGG undefined SCC vote")?,
                name == "S_CBRANCH_SCC1",
            ),
            _ => return Err("NGG mask branch"),
        };
        Ok(value == polarity)
    }
}

fn inline(code: usize) -> Proof<u64> {
    super::super::salu::inline_int(code as u32)
        .map(|v| v as u64)
        .ok_or("NGG mask inline")
}

const RELATIONS: [(&str, u8); 6] = [
    ("LT", 1),
    ("EQ", 2),
    ("LE", 3),
    ("GT", 4),
    ("NE", 5),
    ("GE", 6),
];

fn pair_register(r: usize) -> bool {
    r == EXEC || r <= VCC && r.is_multiple_of(2)
}

impl NggMaskProof {
    fn scalar_step(&mut self, i: &Inst) -> Proof<()> {
        let w = i.raw[0] as usize;
        let src = w & 255;
        let d = w >> 16 & 127;
        let name = i.name();
        match (name, i.encoding().name) {
            ("S_NOP", "ENC_SOPP") => (),
            ("S_MOV_B32", "ENC_SOP1") if d < VCC => self.scalar[d] = self.source(src, 0)?,
            ("S_MOV_B64" | "S_AND_SAVEEXEC_B64" | "S_ANDN1_SAVEEXEC_B64", "ENC_SOP1")
                if pair_register(d) =>
            {
                let value = if pair_register(src) {
                    self.read_pair(src, "NGG undefined mask pair")?
                } else {
                    inline(src)?
                };
                if name == "S_MOV_B64" {
                    self.put(d, value);
                } else {
                    if d == EXEC {
                        return Err("NGG overlapping save destination");
                    }
                    let old = self.exec();
                    let mask = old
                        & if name == "S_AND_SAVEEXEC_B64" {
                            value
                        } else {
                            !value
                        };
                    self.put(d, old);
                    self.put(EXEC, mask);
                    self.scc = Some(mask != 0);
                }
            }
            ("S_BITCMP0_B32" | "S_BITCMP1_B32", "ENC_SOPC") => {
                let value = self.source(src, 0)?.bits()?;
                let index = self.source(w >> 8 & 255, 0)?.bits()?;
                self.scc = Some((value.wrapping_shr(index) & 1 != 0) == (name == "S_BITCMP1_B32"));
            }
            _ => return Err("NGG mask scalar operation"),
        }
        Ok(())
    }

    fn vector_step(&mut self, i: &Inst) -> Proof<()> {
        let w = i.raw[0] as usize;
        let z = i.raw[1] as usize;
        let exec = self.exec();
        let d = w >> 17 & 255;
        match (i.name(), i.encoding().name) {
            ("V_READFIRSTLANE_B32", "ENC_VOP1") if w & 256 != 0 && d < VCC => {
                if exec == 0 {
                    return Err("NGG empty first lane");
                }
                self.scalar[d] = self.source(w & 511, exec.trailing_zeros() as usize)?;
            }
            ("V_MOV_B32", "ENC_VOP1") => {
                for lane in active(exec) {
                    self.vector[d][lane] = self.source(w & 511, lane)?;
                }
            }
            ("V_MBCNT_LO_U32_B32" | "V_MBCNT_HI_U32_B32", "ENC_VOP3")
                if w & 0xff00 == 0 && z >> 18 == 0 =>
            {
                let start = if i.name() == "V_MBCNT_LO_U32_B32" {
                    0
                } else {
                    32
                };
                for lane in active(exec) {
                    let mask = self.source(z & 511, lane)?.bits()?;
                    let add = self.source(z >> 9, lane)?.bits()?;
                    let before = (1u64 << lane.saturating_sub(start).min(32)) - 1;
                    self.vector[w & 255][lane] =
                        Word::Known(add.wrapping_add((before as u32 & mask).count_ones()));
                }
            }
            _ => self.compare(i)?,
        }
        Ok(())
    }

    fn compare(&mut self, i: &Inst) -> Proof<()> {
        let name = i.name();
        let exec = name.starts_with("V_CMPX_");
        let operation = name
            .strip_prefix("V_CMPX_")
            .or_else(|| name.strip_prefix("V_CMP_"))
            .and_then(|s| s.split_once('_'))
            .ok_or("NGG mask vector operation")?;
        let signed = match operation.1 {
            "I32" => true,
            "U32" => false,
            _ => return Err("NGG mask comparison type"),
        };
        let (_, relation) = RELATIONS
            .into_iter()
            .find(|&(name, _)| name == operation.0)
            .ok_or("NGG mask comparison predicate")?;
        let w = i.raw[0] as usize;
        let z = i.raw[1] as usize;
        let (left, right, dst) = match i.encoding().name {
            "ENC_VOPC" => (w & 511, 256 + (w >> 9 & 255), VCC),
            "ENC_VOP3" if w & 0xff00 == 0 && z >> 18 == 0 => (z & 511, z >> 9, w & 255),
            _ => return Err("NGG mask comparison controls"),
        };
        if !exec && (!pair_register(dst) || dst == EXEC)
            || exec && i.encoding().name == "ENC_VOP3" && dst != 0
        {
            return Err("NGG mask comparison destination");
        }
        let bias: u32 = if signed { 1 << 31 } else { 0 };
        let mut result = 0u64;
        for lane in active(self.exec()) {
            let lhs = self.source(left, lane)?.bits()? ^ bias;
            let rhs = self.source(right, lane)?.bits()? ^ bias;
            let outcome: u8 = match lhs.cmp(&rhs) {
                std::cmp::Ordering::Less => 1,
                std::cmp::Ordering::Equal => 2,
                std::cmp::Ordering::Greater => 4,
            };
            if relation & outcome != 0 {
                result |= 1 << lane;
            }
        }
        self.put(if exec { EXEC } else { dst }, result);
        Ok(())
    }
}

fn active(exec: u64) -> impl Iterator<Item = usize> {
    (0..64).filter(move |lane| exec & (1u64 << lane) != 0)
}

/// Prove the exact path of an explicitly supplied software wave through a
/// forward, single-entry mask region. Validate all crossing edges, including
/// those not taken by this wave. Every branch condition must be known, so
/// joins need no union of alternative register states for this input.
/// Paths that bypass the region entirely are not certified.
pub fn ngg_wave64_masks(words: &[u32], input: NggMaskInput<'_>) -> Proof<NggMaskProof> {
    walk(words, input, NggMaskProof::step)
}

impl NggMaskProof {
    fn step(&mut self, i: &Inst) -> Proof<()> {
        if i.name().starts_with("V_") {
            self.vector_step(i)
        } else {
            self.scalar_step(i)
        }
    }
}

fn walk(
    words: &[u32],
    input: NggMaskInput<'_>,
    mut step: impl FnMut(&mut NggMaskProof, &Inst) -> Proof<()>,
) -> Proof<NggMaskProof> {
    let graph = Graph::decode(Isa::Ps5, words).map_err(|_| "NGG mask graph")?;
    let nodes = &graph.nodes;
    let index = |word| {
        nodes
            .binary_search_by_key(&word, |n| n.word)
            .map_err(|_| "NGG mask boundary")
    };
    let start = index(input.start)?;
    let end = index(input.end)?;
    if start >= end {
        return Err("NGG empty mask region");
    }
    for (at, node) in nodes.iter().enumerate() {
        let inside = (start..end).contains(&at);
        if inside && matches!(node.flow, Flow::End | Flow::SetPc | Flow::SwapPc) {
            return Err("NGG early mask exit");
        }
        for to in node.flow.successors() {
            if to <= at || inside && to > end || !inside && to > start && to < end {
                return Err("NGG mask crossing edge");
            }
        }
    }
    let mut state = NggMaskProof::new(input)?;
    let mut at = start;
    while at != end {
        state.path.push(at);
        let node = &nodes[at];
        let i = &node.inst;
        at = match node.flow {
            Flow::Next(next) => {
                step(&mut state, i)?;
                next
            }
            Flow::Jump(to) => to,
            Flow::Branch { taken, fallthrough } => {
                if state.branch(i)? {
                    taken
                } else {
                    fallthrough
                }
            }
            _ => return Err("NGG mask flow"),
        };
    }
    state.path.push(end);
    Ok(state)
}
