use super::{
    Definition::{self, Entry, Write},
    Definitions, Flow, Graph,
    Slot::{self, Scalar, Scc, Vector},
};
use crate::Inst;
use std::collections::BTreeSet;

mod constants;
use constants::Constants;
pub(crate) use constants::matrix_alu;
pub use constants::{Constant, ConstantSource};
mod global;
pub use global::{GlobalRows, RowSource, trace_global_rows};
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Field {
    pub read: usize,
    pub word: u32,
    pub shift: u32,
    pub mask: u32,
    pub scale: u32,
    pub bias: u32,
}
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Read {
    pub at: usize,
    pub root: u8,
    pub offset: u32,
    pub words: u32,
    pub dynamic: Option<Field>,
}
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Replacement {
    pub word: u32,
    pub keep: u32,
    pub format: Field,
    pub shift: u32,
    pub key: Field,
    pub entries: [u16; 4],
}
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Fetch {
    pub at: usize,
    pub early_index: Option<usize>,
    pub descriptor_read: usize,
    pub descriptor_word: u32,
    pub replacement: Option<Replacement>,
    pub soffset: Option<Field>,
    pub index: Field,
    pub equal: u32,
    pub if_true: u32,
    pub if_false: u32,
}
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FetchPlan {
    pub remove: Vec<usize>,
    pub reads: Vec<Read>,
    pub fetches: Vec<Fetch>,
    pub constants: Vec<Constant>,
}
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum FetchError {
    Control,
    Root,
    Order,
    Count,
    AttributeCount,
    Descriptor,
    Mask,
    Exec,
    Index,
    Offset,
    Format,
    Literal,
    SecondDynamic,
    Escape,
    MoveForm,
    MoveSource,
    MoveDestination,
    MoveDead,
    Unsupported,
    Wait,
    ConstantRoot,
    ConstantRange,
    ConstantWait,
    ConstantOverlap,
    ConstantOperand,
}
use FetchError::*;
impl std::fmt::Display for FetchError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Count => f.write_str("requires one to four fetches"),
            AttributeCount => f.write_str("attribute read width does not match fetch count"),
            _ => write!(f, "{self:?}"),
        }
    }
}
impl std::error::Error for FetchError {}
type Result<T> = std::result::Result<T, FetchError>;
fn require(ok: bool, error: FetchError) -> Result<()> {
    if ok { Ok(()) } else { Err(error) }
}

struct Trace<'a> {
    g: &'a Graph,
    d: Definitions,
    first: usize,
    used: BTreeSet<usize>,
    reads: Vec<Read>,
    exec: [Definition; 2],
    constants: Constants,
}

pub fn trace_fetches(g: &Graph, user_base: u8, user_count: u8) -> Result<Option<FetchPlan>> {
    trace(g, user_base, user_count, None)
}

pub fn trace_global_fetches(g: &Graph) -> std::result::Result<(GlobalRows, FetchPlan), String> {
    let global = trace_global_rows(g)?;
    let plan = trace(g, 12, 4, Some(global.root))
        .map_err(|e| format!("NGG table proof: {e}"))?
        .ok_or("NGG table proof absent")?;
    Ok((global, plan))
}

fn trace(
    g: &Graph,
    user_base: u8,
    user_count: u8,
    global_root: Option<usize>,
) -> Result<Option<FetchPlan>> {
    let Some(first) = g
        .nodes
        .iter()
        .position(|n| n.inst.name().starts_with("S_LOAD_DWORD"))
    else {
        return Ok(None);
    };
    require(
        g.nodes.iter().enumerate().all(|(n, x)| {
            if n + 1 == g.nodes.len() {
                x.flow == Flow::End
            } else {
                x.flow == Flow::Next(n + 1)
            }
        }),
        Control,
    )?;
    let d = if global_root.is_some() {
        Definitions::analyze_global_rows(g)
    } else {
        Definitions::analyze_vertex_matrix(g)
    }
    .ok_or(Control)?;
    let exec = [126, 127].map(|r| d.before(first, Scalar(r)));
    let [Write { node, word: 0 }, Write { node: hi, word: 1 }] = exec else {
        return Err(Exec);
    };
    require(
        node == hi
            && g.nodes[node].inst.name() == "S_LSHR_B64"
            && g.nodes[node].inst.field("SSRC0") == Some(193),
        Exec,
    )?;
    require(
        user_count >= 4
            && user_base.is_multiple_of(2)
            && u16::from(user_base) + u16::from(user_count) <= 106,
        Root,
    )?;
    let mut t = Trace {
        g,
        d,
        first,
        used: BTreeSet::new(),
        reads: Vec::new(),
        exec,
        constants: Constants::default(),
    };
    let count = g.nodes[first..]
        .iter()
        .filter(|x| x.inst.name().starts_with("BUFFER_LOAD_FORMAT_"))
        .count();
    require((1..=4).contains(&count), Count)?;
    let matrix = global_root.is_none()
        && g.nodes.iter().any(|node| {
            matches!(
                node.inst.name(),
                "S_LOAD_DWORDX8" | "S_LOAD_DWORDX16" | "S_BUFFER_LOAD_DWORDX16"
            )
        });
    let pair = |i: Inst| -> Result<u8> {
        let root = i.field("SBASE").ok_or(Root)? * 2;
        require(
            root >= u32::from(user_base) && root + 2 <= u32::from(user_base + user_count),
            Root,
        )?;
        Ok(root as u8)
    };
    let desc_base = g
        .nodes
        .iter()
        .map(|n| n.inst)
        .find(|i| i.name() == "S_LOAD_DWORDX4" && i.raw[1] >> 25 != 125)
        .ok_or(Offset)
        .and_then(pair)?;
    let indexed_matrix = matrix && desc_base == user_base + 4;
    let attr_base = if matrix || global_root.is_some() {
        require(
            desc_base
                == user_base
                    + if indexed_matrix {
                        4
                    } else if matrix {
                        2
                    } else {
                        0
                    },
            Root,
        )?;
        desc_base + 2
    } else {
        pair(g.nodes[first].inst)?
    };
    require(
        attr_base != desc_base && attr_base + 2 <= user_base + user_count,
        Root,
    )?;
    let constant_base = user_base + if indexed_matrix { 2 } else { 0 };
    let mut fetches = Vec::with_capacity(count);
    for (at, x) in g.nodes.iter().enumerate().skip(first) {
        if global_root == Some(at) {
            t.used.insert(at);
            continue;
        }
        let i = x.inst;
        match i.name() {
            "S_WAITCNT" if matrix && i.raw[0] & 0x3f00 == 0 => t.constants.wait(),
            s if s.starts_with("S_LOAD_DWORD") => {
                if matrix {
                    t.constants.issue(i)?;
                }
                let table = i.field("SBASE").is_some_and(|p| {
                    p == u32::from(desc_base / 2) || p == u32::from(attr_base / 2)
                }) && i.field("SBASE").is_some_and(|p| {
                    [0, 1]
                        .into_iter()
                        .all(|j| t.d.before(at, Scalar((2 * p + j) as u8)) == Entry)
                });
                if matrix && !table {
                    t.constant(at, constant_base, false)?;
                } else {
                    t.load(at, desc_base, attr_base, count as u32)?;
                }
            }
            s if matrix && s.starts_with("S_BUFFER_LOAD_DWORD") => {
                t.constants.issue(i)?;
                t.constant(at, constant_base, true)?;
            }
            s if s.starts_with("BUFFER_LOAD_FORMAT_") => {
                fetches.push(t.fetch(at, global_root.is_some())?);
            }
            _ if matrix => t.constants.check_write(i)?,
            _ => {}
        }
    }
    let attrs = t.reads.iter().take_while(|r| r.dynamic.is_none());
    let expected = attrs
        .enumerate()
        .flat_map(|(i, r)| (0..r.words).map(move |w| (i, w)))
        .collect::<Vec<_>>();
    require(expected.len() == fetches.len(), AttributeCount)?;
    let mut order = fetches
        .iter()
        .map(|f| (f.index.read, f.index.word))
        .collect::<Vec<_>>();
    order.sort_unstable();
    require(order == expected, Order)?;
    require(t.reads.len() == t.attribute_reads() + fetches.len(), Order)?;
    if matrix {
        t.constants.finish()?;
    }
    t.closed(&fetches, global_root.is_some())?;
    Ok(Some(FetchPlan {
        remove: t.used.into_iter().collect(),
        reads: t.reads,
        fetches,
        constants: t.constants.values,
    }))
}

impl Trace<'_> {
    fn inst(&self, n: usize) -> Inst {
        self.g.nodes[n].inst
    }
    fn writer(&mut self, at: usize, slot: Slot, op: &str, error: FetchError) -> Result<usize> {
        let Write { node, word: 0 } = self.d.before(at, slot) else {
            return Err(error);
        };
        require(
            node >= self.first && node < at && self.inst(node).name() == op,
            error,
        )?;
        self.used.insert(node);
        Ok(node)
    }
    fn reg(&self, at: usize, field: &str) -> Result<u8> {
        let r = self.inst(at).field(field).ok_or(Unsupported)?;
        require(r <= 107, Unsupported)?;
        Ok(r as u8)
    }
    fn source(&mut self, at: usize, field: &str, op: &str, error: FetchError) -> Result<usize> {
        self.writer(at, Scalar(self.reg(at, field)?), op, error)
    }
    fn check_exec(&self, at: usize) -> Result<()> {
        require(
            [126, 127].map(|r| self.d.before(at, Scalar(r))) == self.exec,
            Exec,
        )
    }
    fn waited(&self, load: usize, at: usize) -> Result<()> {
        require(
            load < at
                && self.g.nodes[load + 1..at]
                    .iter()
                    .any(|n| n.inst.name() == "S_WAITCNT" && n.inst.raw[0] & 0x3f00 == 0),
            Wait,
        )
    }
    fn attribute_reads(&self) -> usize {
        self.reads
            .iter()
            .take_while(|r| r.dynamic.is_none())
            .count()
    }
    fn attribute(&self, at: usize, reg: u8, shift: u32, mask: u32, scale: u32) -> Result<Field> {
        let Write { node, word } = self.d.before(at, Scalar(reg)) else {
            return Err(Order);
        };
        let read = self
            .reads
            .iter()
            .take_while(|r| r.dynamic.is_none())
            .position(|r| r.at == node)
            .ok_or(Order)?;
        require(u32::from(word) < self.reads[read].words, Order)?;
        self.waited(node, at)?;
        Ok(Field {
            read,
            word: word.into(),
            shift,
            mask,
            scale,
            bias: 0,
        })
    }
    fn extract(&mut self, at: usize, reg: u8, shift: u32, width: u32) -> Result<Field> {
        let n = self.writer(at, Scalar(reg), "S_BFE_U32", Offset)?;
        let i = self.inst(n);
        require(
            i.field("SSRC1") == Some(255) && i.raw[1] == (width << 16 | shift),
            Offset,
        )?;
        self.attribute(n, self.reg(n, "SSRC0")?, shift, (1 << width) - 1, 1)
    }
    fn load(&mut self, at: usize, base: u8, attr: u8, count: u32) -> Result<()> {
        let i = self.inst(at);
        let words = match i.name() {
            "S_LOAD_DWORD" => 1,
            "S_LOAD_DWORDX2" => 2,
            "S_LOAD_DWORDX4" => 4,
            _ => return Err(Order),
        };
        let root = self.reg(at, "SBASE")? * 2;
        require(
            (root == attr || root == base)
                && [root, root + 1]
                    .iter()
                    .all(|&r| self.d.before(at, Scalar(r)) == Entry),
            Root,
        )?;
        let offset = i.raw[1] & 0x1ffffff;
        require(i.raw[0] & 0x3e000 == 0, Offset)?;
        let dynamic = if root == attr {
            require(self.reads.iter().all(|r| r.dynamic.is_none()), Order)?;
            require(
                i.raw[1] >> 25 == 125 && offset.is_multiple_of(4) && offset < 4 * count,
                Offset,
            )?;
            None
        } else {
            require(words == 4 && offset == 0, Offset)?;
            let reg = self.reg(at, "SOFFSET")?;
            if let Write { node, .. } = self.d.before(at, Scalar(reg))
                && self.inst(node).name() == "S_ADD_U32"
            {
                return Err(SecondDynamic);
            }
            let a = self.writer(at, Scalar(reg), "S_AND_B32", Offset)?;
            require(
                self.inst(a).field("SSRC1") == Some(255) && self.inst(a).raw[1] == 0x1f0,
                Offset,
            )?;
            let l = self.source(a, "SSRC0", "S_LSHL_B32", Offset)?;
            require(self.inst(l).field("SSRC1") == Some(132), Offset)?;
            Some(self.attribute(l, self.reg(l, "SSRC0")?, 0, 31, 16)?)
        };
        self.reads.push(Read {
            at,
            root,
            offset,
            words,
            dynamic,
        });
        self.used.insert(at);
        Ok(())
    }
    fn cmp(&mut self, at: usize, shift: u32, width: u32) -> Result<Field> {
        let n = self.writer(at, Scc, "S_CMP_EQ_U32", Mask)?;
        let reg = match (self.inst(n).field("SSRC0"), self.inst(n).field("SSRC1")) {
            (Some(128), Some(r)) | (Some(r), Some(128)) if r <= 107 => r as u8,
            _ => return Err(Mask),
        };
        self.extract(n, reg, shift, width)
    }
    fn index(&mut self, at: usize, vaddr: u8) -> Result<(Field, Option<usize>)> {
        self.check_exec(at)?;
        let n = self.writer(at, Vector(vaddr), "V_CNDMASK_B32", Index)?;
        self.check_exec(n)?;
        let i = self.inst(n);
        let pair = self.reg(n, "SRC2")?;
        require(
            pair.is_multiple_of(2)
                && i.raw[0] == 0xd5010000 | u32::from(vaddr)
                && i.raw[1] == (u32::from(pair) << 18 | 261 << 9 | 264),
            Index,
        )?;
        require(
            [5, 8]
                .into_iter()
                .all(|v| self.d.before(n, Vector(v)) == Entry),
            Index,
        )?;
        let early = [5, 8]
            .into_iter()
            .any(|v| self.d.before(at, Vector(v)) != Entry);
        let sel = self.writer(n, Scalar(pair), "S_CSELECT_B64", Mask)?;
        require(
            self.d.before(n, Scalar(pair + 1)) == Write { node: sel, word: 1 }
                && self.inst(sel).raw[0] & 0xffff == 0x807e,
            Mask,
        )?;
        self.check_exec(sel)?;
        Ok((self.cmp(sel, 26, 1)?, early.then_some(n)))
    }
    fn literal(&mut self, at: usize, r: u8) -> Result<u32> {
        let n = self.writer(at, Scalar(r), "S_MOV_B32", Literal)?;
        require(self.inst(n).field("SSRC0") == Some(255), Literal)?;
        Ok(self.inst(n).raw[1])
    }
    fn lookup(&mut self, n: usize) -> Result<(Field, [u16; 4])> {
        let r = self.reg(n, "SSRC0")?;
        require(r.is_multiple_of(2), Literal)?;
        let low = self.literal(n, r)?;
        let high = self.literal(n, r + 1)?;
        let control = self.source(n, "SSRC1", "S_LSHL4_ADD_U32", Format)?;
        let i = self.inst(control);
        require(i.field("SSRC1") == Some(255) && i.raw[1] == 0xc0000, Format)?;
        let key = self.extract(control, self.reg(control, "SSRC0")?, 5, 2)?;
        let table = u64::from(low) | (u64::from(high) << 32);
        Ok((
            key,
            std::array::from_fn(|k| ((table >> (16 * k)) & 4095) as u16),
        ))
    }
    fn word3(&self, at: usize, field: &str, load: usize) -> Result<()> {
        require(
            self.d.before(at, Scalar(self.reg(at, field)?))
                == Write {
                    node: load,
                    word: 3,
                },
            Descriptor,
        )?;
        self.waited(load, at)
    }
    fn replacement(&mut self, at: usize, reg: u8, load: usize) -> Result<Replacement> {
        let sel = self.writer(at, Scalar(reg), "S_CSELECT_B32", Descriptor)?;
        self.word3(sel, "SSRC0", load)?;
        let format = self.cmp(sel, 7, 7)?;
        let or = self.source(sel, "SSRC1", "S_OR_B32", Format)?;
        let lut = self.source(or, "SSRC1", "S_BFE_U64", Format)?;
        let (key, entries) = self.lookup(lut)?;
        let merge = self.source(or, "SSRC0", "S_OR_B32", Format)?;
        let (a, b) = match self.d.before(merge, Scalar(self.reg(merge, "SSRC0")?)) {
            Write { node, .. } if self.inst(node).name() == "S_AND_B32" => ("SSRC0", "SSRC1"),
            _ => ("SSRC1", "SSRC0"),
        };
        let keep = self.source(merge, a, "S_AND_B32", Format)?;
        self.word3(keep, "SSRC0", load)?;
        require(
            self.inst(keep).field("SSRC1") == Some(255) && self.inst(keep).raw[1] == 0xfff80000,
            Format,
        )?;
        let shift = self.source(merge, b, "S_LSHL_B32", Format)?;
        require(
            self.inst(shift).field("SSRC1") == Some(140)
                && self.extract(shift, self.reg(shift, "SSRC0")?, 7, 7)? == format,
            Format,
        )?;
        Ok(Replacement {
            word: 3,
            keep: 0xfff80000,
            format,
            shift: 12,
            key,
            entries,
        })
    }
    fn fetch(&mut self, at: usize, global: bool) -> Result<Fetch> {
        let i = self.inst(at);
        require(
            (matches!(i.raw[0], 0xe0042000 | 0xe0082000 | 0xe00c2000)
                || global && i.raw[0] == 0xe0002000)
                && i.raw[1] & 0x00e00000 == 0,
            Unsupported,
        )?;
        let base = self.reg(at, "SRSRC")? * 4;
        require(base <= 104, Descriptor)?;
        let Write { node, word: 0 } = self.d.before(at, Scalar(base)) else {
            return Err(Descriptor);
        };
        let descriptor_read = self
            .reads
            .iter()
            .position(|r| r.at == node && r.dynamic.is_some())
            .ok_or(Descriptor)?;
        let read = self.reads[descriptor_read];
        for word in 1..3 {
            require(
                self.d.before(at, Scalar(base + word))
                    == Write {
                        node: read.at,
                        word,
                    },
                Descriptor,
            )?;
        }
        let (index, early_index) = self.index(at, i.raw[1] as u8)?;
        let soffset = self.extract(at, self.reg(at, "SOFFSET")?, 14, 12)?;
        let replacement = self.replacement(at, base + 3, read.at)?;
        let origin = read.dynamic.ok_or(Order)?;
        for f in [index, soffset, replacement.format, replacement.key] {
            require((f.read, f.word) == (origin.read, origin.word), Order)?;
        }
        Ok(Fetch {
            at,
            early_index,
            descriptor_read,
            descriptor_word: 0,
            replacement: Some(replacement),
            soffset: Some(soffset),
            index,
            equal: 0,
            if_true: 5,
            if_false: 8,
        })
    }
    fn retained_move(&self, at: usize) -> Result<()> {
        let i = self.inst(at);
        self.check_exec(at)?;
        require(i.encoding().name == "ENC_VOP1", MoveForm)?;
        let src = i.raw[0] & 511;
        require(
            matches!(src, 128..=208 | 240..=248)
                || matches!(src, 261 | 264) && self.d.before(at, Vector(src as u8)) == Entry,
            MoveSource,
        )?;
        let dst = (i.raw[0] >> 17) as u8;
        require(dst != 0, MoveDestination)?;
        let value = Write { node: at, word: 0 };
        let live = self
            .g
            .nodes
            .iter()
            .enumerate()
            .skip(at + 1)
            .any(|(n, node)| {
                let export = node.inst;
                export.name() == "EXP"
                    && self.d.before(n, Vector(dst)) == value
                    && export.raw[1]
                        .to_le_bytes()
                        .iter()
                        .enumerate()
                        .any(|(c, &r)| r == dst && export.raw[0] & (1 << c) != 0)
            });
        require(live, MoveDead)
    }

    fn closed(&self, fetches: &[Fetch], global: bool) -> Result<()> {
        for (at, node) in self.g.nodes.iter().enumerate().skip(self.first) {
            if self.used.contains(&at)
                || fetches.iter().any(|f| f.at == at)
                || self.constants.values.iter().any(|c| c.at == at)
            {
                continue;
            }
            let i = node.inst;
            match i.name() {
                "S_WAITCNT" | "S_NOP" | "S_ENDPGM" => {}
                "GLOBAL_LOAD_DWORDX4"
                | "S_MOV_B32"
                | "V_CVT_F32_U32"
                | "V_ADD_F32"
                | "V_MUL_F32"
                | "V_ADD_NC_U32"
                | "V_LSHL_ADD_U32"
                | "V_MADAK_F32"
                | "V_CVT_I32_F32"
                | "V_LSHLREV_B32"
                | "V_MAD_F32"
                | "V_MAC_F32"
                | "V_MOV_B32"
                    if global => {}
                "EXP" => {
                    require(i.field("COMPR") == Some(0), Escape)?;
                    for (c, v) in i.raw[1].to_le_bytes().into_iter().enumerate() {
                        if i.raw[0] & (1 << c) != 0 {
                            match self.d.before(at, Vector(v)) {
                                Entry => {}
                                Write { node, .. } if !self.used.contains(&node) => {}
                                _ => return Err(Escape),
                            }
                        }
                    }
                }
                "V_MOV_B32" if self.constants.values.is_empty() => self.retained_move(at)?,
                "V_MAC_F32" | "V_MAD_F32" => self.constant_alu(at)?,
                _ if !self.constants.values.is_empty() && matrix_alu(&i).is_some() => {
                    self.constant_alu(at)?
                }
                _ => return Err(Escape),
            }
        }
        Ok(())
    }
}
