//! Total AOT coverage: superset roots for the words discovery leaves out
//! of a module's executable pages (`docs/abi.md` section 5.2).

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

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
    match fe.lift_in_module(module, pc) {
        Ok(b) => Spare::Code {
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

/// The guest page the class map is cut into: `RL_CODE_PAGE_SLOTS` words.
const PAGE_WORDS: u64 = 1024;

/// How many words of a module's executable pages fall in each class.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Census {
    /// The words of the executable pages.
    pub words: u64,
    /// The hot unit's entries.
    pub hot: u64,
    /// The words the cold functions cover.
    pub cold: u64,
    /// The traps that hold zero or sit inside an instruction.
    pub zero: u64,
    /// The traps that hold padding.
    pub pad: u64,
    /// The traps that hold no instruction the frontend decodes.
    pub undecodable: u64,
}

impl Census {
    /// Adds `o`'s counts to these.
    pub fn add(&mut self, o: &Census) {
        self.words += o.words;
        self.hot += o.hot;
        self.cold += o.cold;
        self.zero += o.zero;
        self.pad += o.pad;
        self.undecodable += o.undecodable;
    }

    /// The counts as one line of a build's notes.
    #[must_use]
    pub fn line(&self) -> String {
        format!(
            "{} words: {} hot entries, {} cold entries, {} traps ({} zero, {} padding, {} undecodable)",
            self.words,
            self.hot,
            self.cold,
            self.zero + self.pad + self.undecodable,
            self.zero,
            self.pad,
            self.undecodable
        )
    }
}

/// The class of every word of a module's executable pages.
#[derive(Debug)]
pub struct CodeMap {
    /// The address of the map's first word, at a page's start.
    pub lo: u64,
    /// `RL_CODE_PAGE_BYTES` per page: two bits per word.
    pub bits: Vec<u8>,
    /// The count of each class.
    pub census: Census,
}

/// The classes of `module`'s words: `RL_CODE_HOT` at each of `hot` (the
/// hot unit's entries), else `RL_CODE_COLD` at each instruction of the
/// `cold` functions, else `RL_CODE_TRAP`. A segment can start partway
/// into a page: the slots before it stay traps rather than the map
/// reaching past the last executable page.
///
/// # Errors
///
/// A word left a trap holds an instruction: coverage is not total.
pub fn code_map(
    fe: &dyn Frontend,
    module: &Module,
    hot: &BTreeSet<u64>,
    cold: &[&Outline],
) -> Result<CodeMap, String> {
    let Some((lo, hi)) = exec_range(module) else {
        return Ok(CodeMap {
            lo: 0,
            bits: Vec::new(),
            census: Census::default(),
        });
    };
    let g = fe.granule();
    let mut covered = Bits::new(lo, hi, g);
    for o in cold {
        covered.cover(o);
    }
    let words = (hi - lo) / g;
    let prefix = (lo / g) % PAGE_WORDS;
    let pages = (prefix + words).div_ceil(PAGE_WORDS);
    let mut bits = vec![0u8; usize::try_from(pages * PAGE_WORDS / 4).unwrap_or(0)];
    let mut c = Census {
        words,
        ..Census::default()
    };
    let mut open = Vec::new();
    let mut inside = lo;
    for k in 0..words {
        let pc = lo + g * k;
        let class = if hot.contains(&pc) {
            c.hot += 1;
            inside = inside.max(pc + sweep_step(fe, module, pc, g));
            1u8
        } else if covered.get(pc) {
            c.cold += 1;
            inside = inside.max(pc + sweep_step(fe, module, pc, g));
            2u8
        } else if pc < inside {
            c.zero += 1;
            0u8
        } else {
            match spare(fe, module, pc) {
                Spare::Zero => c.zero += 1,
                Spare::Pad => c.pad += 1,
                Spare::Undecodable => c.undecodable += 1,
                Spare::Code { len, .. } => {
                    open.push(pc);
                    inside = pc + if g == 1 { len.max(1) } else { g };
                }
            }
            0u8
        };
        let i = usize::try_from(prefix + k).unwrap_or(0);
        bits[i / 4] |= class << (2 * (i % 4));
    }
    if let Some(first) = open.first() {
        return Err(format!(
            "coverage of {} is not total: {} words that hold an instruction have no entry, the first at {:#x} ({}+{:#x})",
            module.name,
            open.len(),
            first,
            module.name,
            first - module.base
        ));
    }
    Ok(CodeMap {
        lo: lo - prefix * g,
        bits,
        census: c,
    })
}

/// The C of `map` as the `rl_code_map` named `sym` over the units `hot`
/// and `cold`, with identical pages kept once.
#[must_use]
pub fn code_map_c(
    headers: &[&str],
    map: &CodeMap,
    sym: &str,
    hot: &str,
    cold: &str,
    module: &str,
) -> String {
    let page = (PAGE_WORDS / 4) as usize;
    let mut index: BTreeMap<&[u8], u32> = BTreeMap::new();
    let mut patterns: Vec<&[u8]> = Vec::new();
    let mut pages = Vec::new();
    for p in map.bits.chunks(page) {
        let n = u32::try_from(patterns.len()).unwrap_or(u32::MAX);
        let k = *index.entry(p).or_insert_with(|| {
            patterns.push(p);
            n
        });
        pages.push(k);
    }
    let mut t = String::new();
    for h in headers {
        let _ = writeln!(t, "#include <{h}>");
    }
    let _ = writeln!(
        t,
        "extern const rl_unit {hot};\nextern const rl_unit {cold};"
    );
    t.push_str("static const uint32_t pages[] = {");
    for (k, p) in pages.iter().enumerate() {
        if k % 16 == 0 {
            t.push_str("\n   ");
        }
        let _ = write!(t, " {p}u,");
    }
    if pages.is_empty() {
        t.push_str(" 0u");
    }
    let _ = write!(
        t,
        "\n}};\nstatic const uint8_t patterns[{}] = {{",
        patterns.len().max(1) * page
    );
    for p in &patterns {
        for row in p.chunks(32) {
            t.push_str("\n   ");
            for b in row {
                let _ = write!(t, " {b:#04x},");
            }
        }
    }
    if patterns.is_empty() {
        t.push_str(" 0");
    }
    let _ = write!(
        t,
        "\n}};\nconst rl_code_map {sym};\nconst rl_code_map {sym} = {{ RL_CODE_MAP_VERSION, {}u, {}u, UINT64_C({:#x}), pages, patterns, &{hot}, &{cold}, {} }};\n",
        pages.len(),
        patterns.len(),
        map.lo,
        relift_guest::c_string(module)
    );
    t
}
