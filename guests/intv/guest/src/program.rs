//! A cartridge's code as lifted units.
//!
//! The instructions discovery found in the system ROM (when the user gives
//! one) and the cartridge are one unit, registered at their own word
//! addresses with every instruction a dispatch entry, so a transfer to any
//! instruction found (the header's start address, the code after the
//! title, an ISR written to the vector, the return after a `JSR R5` and its
//! inline argument words, a system ROM entry) finds lifted code. Each is
//! lifted from the words of the page or bank discovery reached it through;
//! discovery reports an address reached with different words as a miss, so
//! one build lifts one instruction per address. The instruction after SDBD
//! is the block at its address plus [`DBD`], kept with the instruction at
//! that address. The interrupt and reset entry blocks are a unit of their
//! own. Nothing else is lifted: a transfer anywhere else (code copied to
//! RAM among them) is a discovery miss, and the runtime stops with a report
//! when one is reached.

use std::collections::{BTreeMap, BTreeSet};

use relift_cpu_cp1610::{DBD, ENTRY, Entry as CpuEntry};
use relift_emit::{Function, Insn, Options, Output};
use relift_guest::{Frontend, LiftFailure};
use relift_intv_analyze::frontend;
use relift_ir::Block;

/// The code a unit holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum UnitTag {
    /// The interrupt and reset entry blocks.
    Entries,
    /// The system ROM and cartridge code.
    Code,
}

/// One lifted unit.
#[derive(Clone, Debug)]
pub struct Unit {
    /// The code it holds.
    pub tag: UnitTag,
    /// The C symbol of the unit table.
    pub symbol: String,
    /// The directory of its files, relative to the C directory.
    pub dir: String,
    /// The emitted files.
    pub output: Output,
    /// Blocks lifted (an instruction after SDBD is a block of its own).
    pub instructions: usize,
}

/// An instruction that did not lift.
#[derive(Clone, Debug)]
pub struct Unlifted {
    /// The block address.
    pub at: u64,
    /// Why.
    pub failure: LiftFailure,
}

/// Everything a cartridge's code lifts to.
#[derive(Clone, Debug)]
pub struct Lifted {
    /// The interrupt and reset entry blocks.
    pub entries: Unit,
    /// The code unit.
    pub code: Unit,
    /// Instructions that did not lift.
    pub unlifted: Vec<Unlifted>,
}

/// The instructions a build lifts: block address and words, as discovery
/// found them (`Report::words`).
pub type Code = BTreeMap<u64, Vec<u16>>;

/// The host name of the function that starts at `addr` in `tag`.
#[must_use]
pub fn host_name(tag: UnitTag, addr: u64) -> String {
    match tag {
        UnitTag::Entries => format!("intv_entry_{}", addr & 0xFF),
        UnitTag::Code => format!("intv_{:04x}", addr & 0xFFFF),
    }
}

/// The C symbol of the unit of `tag`.
#[must_use]
pub fn unit_symbol(tag: UnitTag) -> String {
    format!("rl_unit_intv_{}", unit_dir(tag))
}

fn unit_dir(tag: UnitTag) -> String {
    match tag {
        UnitTag::Entries => "entries".into(),
        UnitTag::Code => "code".into(),
    }
}

fn bytes(words: &[u16]) -> Vec<u8> {
    words.iter().flat_map(|w| w.to_le_bytes()).collect()
}

fn raw(words: &[u16]) -> u64 {
    words
        .iter()
        .take(3)
        .fold(0u64, |acc, w| (acc << 16) | u64::from(*w))
}

type Blocks = BTreeMap<u64, (Result<Block, LiftFailure>, u64)>;

fn new_function<'a>(entry: u64, name: String) -> Function<'a> {
    Function {
        entry,
        name,
        guest_name: None,
        span: 0,
        insts: BTreeMap::new(),
        tables: BTreeMap::new(),
        pads: BTreeSet::new(),
        guesses: BTreeMap::new(),
        entries: BTreeMap::new(),
    }
}

fn functions<'a>(blocks: &'a Blocks, code: &Code) -> Vec<Function<'a>> {
    let mut lens: BTreeMap<u64, u64> = BTreeMap::new();
    for (&a, w) in code {
        let n = lens.entry(a & 0xFFFF).or_default();
        *n = (*n).max(w.len().max(1) as u64);
    }
    let mut out: Vec<Function<'a>> = Vec::new();
    let mut end = u64::MAX;
    for (&a, &n) in &lens {
        if a != end || out.is_empty() {
            out.push(new_function(a, host_name(UnitTag::Code, a)));
        }
        end = a + n;
        let f = out.last_mut().expect("a function");
        f.span = end - f.entry;
        for key in [a, a | DBD] {
            if let Some((r, raw)) = blocks.get(&key) {
                let i = match r {
                    Ok(block) => Insn::Lifted { block, raw: *raw },
                    Err(e) => Insn::Failed(e),
                };
                f.insts.insert(key, i);
            }
        }
    }
    out
}

fn emit_unit(tag: UnitTag, fns: &[Function<'_>], image_id: [u8; 32]) -> Unit {
    let symbol = unit_symbol(tag);
    let opts = Options {
        unit_name: unit_dir(tag),
        unit_symbol: symbol.clone(),
        io_map: relift_intv_analyze::io_map(),
        image_id,
        enter_anywhere: (tag == UnitTag::Code).then_some(0xFFFF),
        ..Options::default()
    };
    let output = relift_emit::emit(&frontend(), fns, &[], &opts);
    Unit {
        tag,
        symbol,
        dir: unit_dir(tag),
        output,
        instructions: fns.iter().map(|f| f.insts.len()).sum(),
    }
}

fn entries(image_id: [u8; 32]) -> Unit {
    let fe = frontend();
    let lifted: Vec<(u64, Result<Block, LiftFailure>)> = [CpuEntry::Interrupt, CpuEntry::Reset]
        .into_iter()
        .map(|e| (e.addr(), fe.lift(&[], e.addr())))
        .collect();
    let fns: Vec<Function<'_>> = lifted
        .iter()
        .map(|(pc, r)| {
            let mut f = new_function(*pc, host_name(UnitTag::Entries, pc - ENTRY));
            f.span = 1;
            f.insts.insert(
                *pc,
                match r {
                    Ok(block) => Insn::Lifted { block, raw: 0 },
                    Err(e) => Insn::Failed(e),
                },
            );
            f
        })
        .collect();
    emit_unit(UnitTag::Entries, &fns, image_id)
}

/// Lifts the instructions of `code` into units; `image_id` identifies the
/// image set to the runtime. Entry blocks in `code` (discovery's reset and
/// interrupt roots) belong to the entries unit and are skipped here.
#[must_use]
pub fn lift(code: &Code, image_id: [u8; 32]) -> Lifted {
    let fe = frontend();
    let code: Code = code
        .iter()
        .filter(|(a, _)| *a & !0xFFFF != ENTRY)
        .map(|(a, w)| (*a, w.clone()))
        .collect();
    let mut blocks = Blocks::new();
    let mut unlifted = Vec::new();
    for (&a, w) in &code {
        let r = fe.lift(&bytes(w), a);
        if let Err(e) = &r {
            unlifted.push(Unlifted {
                at: a,
                failure: e.clone(),
            });
        }
        blocks.insert(a, (r, raw(w)));
    }
    let code_unit = emit_unit(UnitTag::Code, &functions(&blocks, &code), image_id);
    Lifted {
        entries: entries(image_id),
        code: code_unit,
        unlifted,
    }
}
