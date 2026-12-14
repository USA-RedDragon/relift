//! Total AOT coverage: superset roots for the words discovery leaves out
//! of a module's executable pages (`docs/abi.md` section 5.2).

use std::collections::{BTreeMap, BTreeSet};

use relift_guest::{Frontend, Module, SectionKind};
use relift_ir::{Flow, Next};

use crate::{EntryKind, Layout, Outline, outline_more_leaving};

/// How many rounds of superset roots run before the rest is rooted at
/// every word.
const ROUNDS: usize = 6;

/// What a word holds when no function covers it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Spare {
    /// Zero.
    Zero,
    /// A nop, a `udf` or a `brk`: alignment padding.
    Pad,
    /// No instruction the frontend lifts.
    Undecodable,
    /// An instruction; `falls` when it may go on to the next word.
    Code {
        /// Whether it may go on to the next word.
        falls: bool,
        /// Its length in bytes: a sweep of a variable-length ISA goes on
        /// after it, not at the next byte.
        len: u64,
    },
}

pub fn word_at(module: &Module, pc: u64) -> Option<u32> {
    module
        .bytes_at(pc)
        .and_then(|b| b.get(..4))
        .map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
}

pub fn spare(fe: &dyn Frontend, module: &Module, pc: u64) -> Spare {
    let Some(w) = word_at(module, pc) else {
        return Spare::Zero;
    };
    let in_code = module
        .sections
        .iter()
        .any(|s| s.kind == SectionKind::Code && (s.addr..s.addr + s.size).contains(&pc));
    if w == 0 || !in_code {
        return Spare::Zero;
    }
    let pad = if fe.granule() == 1 {
        let b = w.to_le_bytes();
        b[0] == 0x90 || b[0] == 0xCC || (b[0] == 0 && b[1] == 0)
    } else {
        w == 0xD503_201F || w & 0xFFE0_001F == 0xD420_0000 || w & 0xFFFF_0000 == 0
    };
    if pad {
        return Spare::Pad;
    }
    if module
        .bytes_at(pc)
        .is_some_and(|b| fe.undefined_word(b).is_some())
    {
        return Spare::Undecodable;
    }
    match module.bytes_at(pc).map(|b| fe.lift(b, pc)) {
        Some(Ok(b)) => Spare::Code {
            len: u64::from(b.len),
            falls: b
                .fall_through()
                .is_some_and(|f| f.addr == pc + u64::from(b.len))
                || !matches!(
                    (b.exit.flow, b.exit.next),
                    (Flow::Return, _) | (Flow::Jump, Next::Dynamic(_))
                ) && !matches!((b.exit.flow, b.exit.next), (Flow::Jump, Next::Const(t)) if t != pc + u64::from(b.len)),
        },
        _ => Spare::Undecodable,
    }
}

/// How far a sweep of the executable pages goes on after the covered
/// instruction at `pc`: its length on a variable-length ISA (a byte inside
/// it is no instruction start), the granule otherwise.
pub fn sweep_step(fe: &dyn Frontend, module: &Module, pc: u64, granule: u64) -> u64 {
    if granule != 1 {
        return granule;
    }
    module
        .bytes_at(pc)
        .and_then(|b| fe.lift(b, pc).ok())
        .map_or(1, |b| u64::from(b.len).max(1))
}

/// The executable pages of `module`: its code sections, each up to the
/// end of its last page.
pub fn exec_range(module: &Module) -> Option<(u64, u64)> {
    let code: Vec<_> = module
        .sections
        .iter()
        .filter(|s| s.kind == SectionKind::Code)
        .collect();
    let lo = code.iter().map(|s| s.addr).min()?;
    let hi = code.iter().map(|s| s.addr + s.size).max()?;
    Some((lo, hi.div_ceil(0x1000) * 0x1000))
}

/// One bit per word of `[lo, hi)`.
pub struct Bits {
    lo: u64,
    granule: u64,
    v: Vec<u64>,
}

impl Bits {
    /// Bits for `[lo, hi)` with one bit per `granule` bytes (4 for A64
    /// words, 1 for a variable-length ISA).
    pub fn new(lo: u64, hi: u64, granule: u64) -> Bits {
        Bits {
            lo,
            granule,
            v: vec![0; ((hi - lo) / granule).div_ceil(64) as usize],
        }
    }

    fn index(&self, pc: u64) -> Option<usize> {
        let i = usize::try_from(pc.checked_sub(self.lo)? / self.granule).ok()?;
        (i / 64 < self.v.len()).then_some(i)
    }

    pub fn set(&mut self, pc: u64) {
        if let Some(i) = self.index(pc) {
            self.v[i / 64] |= 1 << (i % 64);
        }
    }

    pub fn get(&self, pc: u64) -> bool {
        self.index(pc)
            .is_some_and(|i| self.v[i / 64] >> (i % 64) & 1 != 0)
    }

    pub fn cover(&mut self, o: &Outline) {
        for (first, n) in o.runs.iter() {
            for k in 0..u64::from(n) {
                self.set(first + self.granule * k);
            }
        }
    }
}

/// The superset functions of a module and how they were found.
#[derive(Clone, Debug, Default)]
pub struct Superset {
    /// The functions that are not functions of the hot layout.
    pub layout: Layout,
    /// The roots given to discovery.
    pub roots: usize,
}

/// The functions that cover every word of `module`'s executable pages
/// that the functions of `hot` leave out and that holds an instruction:
/// a root at each such word that no such word before it falls into, then
/// discovery from them, until none is left.
pub fn superset(fe: &(dyn Frontend + Sync), module: &Module, hot: &Layout) -> Superset {
    let mut out = Superset {
        layout: Layout::default(),
        roots: 0,
    };
    let Some((lo, hi)) = exec_range(module) else {
        return out;
    };
    let g = fe.granule();
    let mut covered = Bits::new(lo, hi, g);
    for o in hot.functions.values() {
        covered.cover(o);
    }
    for round in 0..=ROUNDS {
        let mut roots = Vec::new();
        let mut falls = false;
        let mut pc = lo;
        while pc < hi {
            if covered.get(pc) {
                falls = false;
                pc += sweep_step(fe, module, pc, g);
            } else {
                match spare(fe, module, pc) {
                    Spare::Code { falls: f, len } => {
                        if !falls || round == ROUNDS {
                            roots.push(pc);
                        }
                        falls = f;
                        pc += if g == 1 { len.max(1) } else { g };
                    }
                    _ => {
                        falls = false;
                        pc += g;
                    }
                }
            }
        }
        if roots.is_empty() {
            break;
        }
        out.roots += roots.len();
        let known: BTreeMap<u64, EntryKind> = hot
            .functions
            .values()
            .chain(out.layout.functions.values())
            .map(|o| (o.entry, o.kind))
            .collect();
        let held: BTreeSet<u64> = hot
            .functions
            .values()
            .chain(out.layout.functions.values())
            .flat_map(|o| o.pcs())
            .filter(|pc| !known.contains_key(pc))
            .collect();
        // Outlines only: the cold emit lifts each function again as it goes.
        let more = outline_more_leaving(fe, module, &known, &held, &roots);
        for o in more.functions.values() {
            covered.cover(o);
        }
        out.layout.functions.extend(more.functions);
    }
    out
}
