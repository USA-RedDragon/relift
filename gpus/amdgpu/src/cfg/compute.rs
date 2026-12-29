use super::{Definition, Definitions, Graph, Slot};
use crate::Inst;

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
            defs: Definitions::analyze(graph).ok_or(Refusal::Control)?,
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
                if i.name() != "S_WAITCNT" || i.raw[0] & 0x3f00 != 0 {
                    stack.push(p)
                }
            }
        }
        Ok(())
    }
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
