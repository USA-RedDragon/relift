//! Static PIX1 input provenance, not permission to fetch a byte.
use super::tx::{NULL, Tx};
use crate::Inst;
use crate::cfg::{Graph, WaveSize, scalar_writes};

#[cfg(test)]
mod tests;

/// The instruction consumes a pointer pair or a four-word scalar buffer descriptor.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    Pair,
    Buffer,
}

/// First word in the original launch or in an earlier site's exact result.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Root {
    User(u32),
    Read { site: u32, word: u32 },
}

/// Exact displacement and length in bytes if the site issues and fetches.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Hint {
    pub site: u32,
    pub kind: Kind,
    pub root: Root,
    pub offset: u32,
    pub bytes: u32,
}

/// A named refusal is not an empty read. Any refusal makes a byte plan incomplete.
#[derive(Debug, PartialEq, Eq)]
pub struct Demand {
    pub site: u32,
    pub node: u32,
    pub hint: Result<Hint, &'static str>,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Word {
    Unknown,
    Source { site: u32, word: u32, depth: u32 },
    Literal(u32),
    Bounded,
}

type State = [Word; 106];

fn operand(s: &State, code: u32) -> Word {
    match code {
        0..=105 => s[code as usize],
        128..=192 => Word::Literal(code - 128),
        _ => Word::Unknown,
    }
}

fn transfer(s: &mut State, i: &Inst) {
    let x = i.raw[0];
    let dst = (x >> 16 & 127) as usize;
    let src = x & 255;
    let old = *s;
    let writes = scalar_writes(i, WaveSize::Wave32) | scalar_writes(i, WaveSize::Wave64);
    for (k, w) in s.iter_mut().enumerate() {
        if writes & (1 << k) != 0 {
            *w = Word::Unknown;
        }
    }
    match i.name() {
        "S_MOV_B32" if dst < s.len() => s[dst] = operand(&old, src),
        "S_MOV_B64" if dst < 105 && src < 105 && (dst | src as usize).is_multiple_of(2) => {
            s[dst..dst + 2].copy_from_slice(&old[src as usize..src as usize + 2]);
        }
        "S_AND_B32" if dst < s.len() => {
            for code in [src, x >> 8 & 255] {
                if matches!(operand(&old, code), Word::Literal(_))
                    || (code == 255
                        && i.encoding().name == "SOP2_INST_LITERAL"
                        && i.raw[1] <= 0xfffff)
                {
                    s[dst] = Word::Bounded;
                }
            }
        }
        _ => {}
    }
}

fn source(s: &State, base: u32, width: u32) -> Option<(u32, u32, u32)> {
    let span = s.get(base as usize..(base + width) as usize)?;
    let Word::Source { site, word, depth } = span[0] else {
        return None;
    };
    for (k, &w) in span.iter().enumerate() {
        if w != (Word::Source {
            site,
            word: word + k as u32,
            depth,
        }) {
            return None;
        }
    }
    Some((site, word, depth))
}

fn incoming(graph: &Graph, users: u32) -> Vec<Option<State>> {
    let mut states = vec![None; graph.nodes.len()];
    let mut entry = [Word::Unknown; 106];
    for word in 0..users {
        entry[word as usize] = Word::Source {
            site: 0,
            word,
            depth: 0,
        };
    }
    states[0] = Some(entry);
    for (n, node) in graph.nodes.iter().enumerate() {
        for to in node.flow.successors().filter(|&to| to <= n) {
            states[to] = Some([Word::Unknown; 106]);
        }
    }
    states
}

fn merge(next: &mut Option<State>, s: &State) {
    if let Some(old) = next {
        for (a, &b) in old.iter_mut().zip(s) {
            if *a != b {
                *a = Word::Unknown;
            }
        }
    } else {
        *next = Some(*s);
    }
}

/// Decode widths through the same scalar table as PIX1. This smaller
/// provenance table accepts only direct pairs and single-hop consumers.
fn scalar(s: &State, i: &Inst, site: u32, words: u32) -> Result<Hint, &'static str> {
    const FORMS: [(Kind, u32, u32); 3] =
        [(Kind::Pair, 2, 0), (Kind::Pair, 2, 1), (Kind::Buffer, 4, 1)];
    let [x, y] = [i.raw[0], i.raw[1]];
    let base = 2 * (x & 63);
    let reg = y >> 25;
    let kind = if i.name().starts_with("S_BUFFER_") {
        Kind::Buffer
    } else {
        Kind::Pair
    };
    if x & 0x3e000 != 0 || y & 0x01f0_0003 != 0 || !matches!(reg, 0..=105 | NULL) {
        return Err("PIX1 hint controls");
    }
    let add = match reg {
        NULL => 0,
        r => match operand(s, r) {
            Word::Literal(value) if value.is_multiple_of(4) => value,
            Word::Literal(_) => return Err("PIX1 hint controls"),
            Word::Bounded => return Err("PIX1 hint bounded offset"),
            _ => return Err("PIX1 hint dynamic offset"),
        },
    };
    let width = if kind == Kind::Pair { 2 } else { 4 };
    if !base.is_multiple_of(width) {
        return Err("PIX1 hint controls");
    }
    let (parent, word, depth) = source(s, base, width).ok_or("PIX1 hint root")?;
    if !FORMS.contains(&(kind, width, depth)) {
        return Err(if depth == 0 {
            "PIX1 hint user descriptor"
        } else {
            "PIX1 hint chain depth"
        });
    }
    let root = if depth == 0 {
        Root::User(word)
    } else {
        Root::Read { site: parent, word }
    };
    Ok(Hint {
        site,
        kind,
        root,
        offset: (y & 0xfffff) + add,
        bytes: words * 4,
    })
}

fn issue(s: &mut State, i: &Inst, site: u32) -> Result<Hint, &'static str> {
    let Ok((dst, words)) = Tx::pixel_snapshot_span(i) else {
        s.fill(Word::Unknown);
        return Err("PIX1 hint extent");
    };
    if dst + words > 106 {
        s.fill(Word::Unknown);
        return Err("PIX1 hint controls");
    }
    let hint = scalar(s, i, site, words);
    for word in 0..words {
        s[(dst + word) as usize] = match hint {
            Ok(h) => Word::Source {
                site,
                word,
                depth: if matches!(h.root, Root::User(_)) {
                    1
                } else {
                    2
                },
            },
            Err(_) => Word::Unknown,
        };
    }
    hint
}

/// Use the final PS5 graph from the joined PIX1 compiler after its readiness
/// proof. This is not a decoder, reachability guard, or grant. Preserve the
/// one-based PIX1 site order, including gaps for separately bound images.
/// Discard facts at backward edges and retain only unanimous forward origins.
pub fn analyze(graph: &Graph, users: u32) -> Result<Vec<Demand>, &'static str> {
    let len = graph.nodes.len();
    if !(1..=4096).contains(&len)
        || !(2..=32).contains(&users)
        || graph
            .nodes
            .iter()
            .any(|n| n.inst.isa != crate::Isa::Ps5 || n.flow.successors().any(|to| to >= len))
    {
        return Err("PIX1 hint graph or users");
    }
    let mut states = incoming(graph, users);
    let mut out = Vec::new();
    let mut site = 0;
    for (n, node) in graph.nodes.iter().enumerate() {
        let mut s = states[n].take().ok_or("PIX1 hint graph or users")?;
        let i = &node.inst;
        let hint = match i.encoding().name {
            "ENC_SMEM" => Some(issue(&mut s, i, site + 1)),
            "ENC_MUBUF" | "ENC_MTBUF" => Some(Err("PIX1 hint extent")),
            "ENC_FLAT_GLBL" => Some(Err("PIX1 hint dynamic offset")),
            enc if enc.contains("MIMG") => {
                site += 1;
                None
            }
            _ => {
                transfer(&mut s, i);
                None
            }
        };
        if let Some(hint) = hint {
            site += 1;
            out.push(Demand {
                site,
                node: n as u32,
                hint,
            });
        }
        for to in node.flow.successors().filter(|&to| to > n) {
            merge(&mut states[to], &s);
        }
    }
    Ok(out)
}
