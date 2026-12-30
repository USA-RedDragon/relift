//! A cartridge's code as lifted units.
//!
//! A block key is the block address `CS << 16 | IP`. The same address in a
//! banked ROM window reads a different bank for each value of the window's
//! bank register, so each 64 KiB bank of the image is a unit of its own,
//! and a key is unique within its unit: the runtime picks the unit by the
//! bank the window maps when it dispatches. The 256 interrupt entry blocks
//! are a unit of their own. Code in internal RAM is lifted from the bytes
//! found there, in groups that hold one form of the code at each address;
//! dispatch and the sync points of that code compare the bytes in RAM with
//! those of the group. Every instruction of a unit is a dispatch entry.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

use relift_cpu_x86_v30mz::{ENTRY, HALF};
use relift_emit::{Function, Insn, Options, Output};
use relift_guest::{Frontend, LiftFailure};
use relift_ir::{Block, Next};
use relift_ws_analyze::{CodeSrc, Loc};

use crate::frontend::{Source, Ws};

/// The bytes lifting reads for one instruction (its prefixes included).
pub const INSN_MAX: usize = 16;

/// The interrupt entries.
pub const ENTRIES: u64 = 256;

/// The code a unit holds.
pub type UnitTag = Source;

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
    /// Instructions lifted.
    pub instructions: usize,
    /// The block addresses of the functions it holds.
    pub functions: Vec<u32>,
}

/// An instruction that did not lift.
#[derive(Clone, Debug)]
pub struct Unlifted {
    /// Where.
    pub at: Loc,
    /// Why.
    pub failure: LiftFailure,
}

/// Everything a cartridge lifts to.
#[derive(Clone, Debug)]
pub struct Lifted {
    /// The interrupt entry blocks.
    pub entries: Unit,
    /// The bank and internal RAM units, banks first.
    pub units: Vec<Unit>,
    /// The instructions of each internal RAM group as (block address,
    /// bytes), sorted.
    pub iram_groups: Vec<Vec<(u32, Vec<u8>)>>,
    /// Instructions that did not lift.
    pub unlifted: Vec<Unlifted>,
}

/// The instructions a build lifts, as discovery found them
/// ([`relift_ws_analyze::Report::instructions`]).
pub type Code = BTreeMap<Loc, u8>;

/// The host name of the function that starts at `pc` in `tag`.
#[must_use]
pub fn host_name(tag: UnitTag, pc: u64) -> String {
    match tag {
        Source::Entries => format!("ws_entry_{}", pc & 0xFF),
        Source::Bank(b) => format!("ws_b{b:02x}_{:08x}", pc & 0xFFFF_FFFF),
        Source::Iram(g) => format!("ws_r{g}_{:08x}", pc & 0xFFFF_FFFF),
    }
}

/// The C symbol of the unit of `tag`.
#[must_use]
pub fn unit_symbol(tag: UnitTag) -> String {
    format!("rl_unit_ws_{}", unit_dir(tag))
}

fn unit_dir(tag: UnitTag) -> String {
    match tag {
        Source::Entries => "entries".into(),
        Source::Bank(b) => format!("bank{b:02x}"),
        Source::Iram(g) => format!("r{g}"),
    }
}

type Blocks = BTreeMap<u64, (Result<Block, LiftFailure>, u64)>;

fn raw(bytes: &[u8]) -> u64 {
    bytes
        .iter()
        .take(4)
        .fold(0u64, |acc, b| (acc << 8) | u64::from(*b))
}

fn lift_one(fe: &Ws, bytes: &[u8], pc: u64, blocks: &mut Blocks) {
    let r = fe.lift(bytes, pc);
    let half = pc | HALF;
    let has_half = r.as_ref().is_ok_and(|b| match b.exit.next {
        Next::Const(t) => t == half,
        Next::Select {
            taken, not_taken, ..
        } => taken == half || not_taken == half,
        Next::Dynamic(_) => false,
    });
    blocks.insert(pc, (r, raw(bytes)));
    if has_half {
        blocks.insert(half, (fe.lift(bytes, half), raw(bytes)));
    }
}

fn new_function<'a>(tag: UnitTag, entry: u64, span: u64) -> Function<'a> {
    Function {
        entry,
        name: host_name(tag, entry),
        guest_name: None,
        span,
        insts: BTreeMap::new(),
        tables: BTreeMap::new(),
        pads: BTreeSet::new(),
        guesses: BTreeMap::new(),
        entries: BTreeMap::new(),
    }
}

fn functions<'a>(tag: UnitTag, blocks: &'a Blocks, lens: &BTreeMap<u32, u8>) -> Vec<Function<'a>> {
    let mut out: Vec<Function<'a>> = Vec::new();
    let mut end = u64::MAX;
    for (&a, &n) in lens {
        let a = u64::from(a);
        if a != end || out.is_empty() {
            out.push(new_function(tag, a, 0));
        }
        end = a + u64::from(n.max(1));
        let f = out.last_mut().expect("a function");
        f.span = end - f.entry;
        for key in [a, a | HALF] {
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
    let fe = Ws::new(tag);
    let symbol = unit_symbol(tag);
    let opts = Options {
        unit_name: unit_dir(tag),
        unit_symbol: symbol.clone(),
        io_map: relift_ws_analyze::io_map(),
        image_id,
        enter_anywhere: (tag != Source::Entries).then_some(0xFFFF_FFFF),
        ..Options::default()
    };
    let output = relift_emit::emit(&fe, fns, &[], &opts);
    Unit {
        tag,
        symbol,
        dir: unit_dir(tag),
        output,
        instructions: fns.iter().map(|f| f.insts.len()).sum(),
        functions: fns.iter().map(|f| f.entry as u32).collect(),
    }
}

fn entries(image_id: [u8; 32]) -> Unit {
    let fe = Ws::new(Source::Entries);
    let mut blocks = Blocks::new();
    for n in 0..ENTRIES {
        blocks.insert(ENTRY + n, (fe.lift(&[0; INSN_MAX], ENTRY + n), 0));
    }
    let fns: Vec<Function<'_>> = blocks
        .iter()
        .map(|(&pc, (r, raw))| {
            let mut f = new_function(Source::Entries, pc, 1);
            f.insts.insert(
                pc,
                match r {
                    Ok(block) => Insn::Lifted { block, raw: *raw },
                    Err(e) => Insn::Failed(e),
                },
            );
            f
        })
        .collect();
    emit_unit(Source::Entries, &fns, image_id)
}

fn collect_failures(blocks: &Blocks, loc: impl Fn(u32) -> Loc, out: &mut Vec<Unlifted>) {
    for (&pc, (r, _)) in blocks {
        if let Err(e) = r {
            out.push(Unlifted {
                at: loc((pc & 0xFFFF_FFFF) as u32),
                failure: e.clone(),
            });
        }
    }
}

/// `code.c`: the code tables of the runtime (`rl_ws_code` of
/// `runtime/guests/ws/run/wsprog.h`), named `symbol`: the interrupt entry
/// unit, the bank units by the image bank they hold, and the internal RAM
/// groups with the bytes each instruction was lifted from.
#[must_use]
pub fn code_c(l: &Lifted, symbol: &str) -> String {
    let mut s = String::from("#include <stddef.h>\n#include <stdint.h>\n#include \"wsprog.h\"\n");
    for u in std::iter::once(&l.entries).chain(&l.units) {
        let _ = writeln!(s, "extern const rl_unit {};", u.symbol);
    }
    s.push_str("static const rl_ws_bank_unit banks[] = {\n");
    let mut banks = 0usize;
    for u in &l.units {
        if let Source::Bank(b) = u.tag {
            let _ = writeln!(s, "    {{ {b}u, &{} }},", u.symbol);
            banks += 1;
        }
    }
    if banks == 0 {
        s.push_str("    { 0u, NULL },\n");
    }
    s.push_str("};\n");
    for (g, insns) in l.iram_groups.iter().enumerate() {
        let _ = writeln!(s, "static const rl_ws_iram_insn iram{g}[] = {{");
        for (a, b) in insns {
            let bytes: Vec<String> = b.iter().map(|x| format!("{x:#04x}")).collect();
            let _ = writeln!(
                s,
                "    {{ {a:#010x}u, {}u, {{ {} }} }},",
                b.len(),
                bytes.join(", ")
            );
        }
        s.push_str("};\n");
    }
    s.push_str("static const rl_ws_iram_group irams[] = {\n");
    for (g, insns) in l.iram_groups.iter().enumerate() {
        let _ = writeln!(
            s,
            "    {{ iram{g}, {}u, &{} }},",
            insns.len(),
            unit_symbol(Source::Iram(g as u32))
        );
    }
    if l.iram_groups.is_empty() {
        s.push_str("    { NULL, 0u, NULL },\n");
    }
    let _ = writeln!(
        s,
        "}};\nconst rl_ws_code {symbol} = {{ &{}, banks, {banks}u, irams, {}u }};",
        l.entries.symbol,
        l.iram_groups.len()
    );
    s
}

/// Lifts the instructions of `code` in the cartridge image `rom` into
/// units; `image_id` identifies the image to the runtime.
#[must_use]
pub fn lift(rom: &[u8], code: &Code, image_id: [u8; 32]) -> Lifted {
    let mut banks: BTreeMap<u16, BTreeMap<u32, (u8, u32)>> = BTreeMap::new();
    let mut iram_at: BTreeMap<u32, Vec<Vec<u8>>> = BTreeMap::new();
    for (l, &n) in code {
        match &l.src {
            CodeSrc::Rom { offset } if (*offset as usize) < rom.len() => {
                banks
                    .entry((offset >> 16) as u16)
                    .or_default()
                    .insert(l.pc, (n, *offset));
            }
            CodeSrc::Iram { bytes } if !bytes.is_empty() => {
                let forms = iram_at.entry(l.pc).or_default();
                if !forms.contains(bytes) {
                    forms.push(bytes.clone());
                }
            }
            _ => {}
        }
    }
    let mut groups: Vec<BTreeMap<u32, Vec<u8>>> = Vec::new();
    for (pc, forms) in iram_at {
        for (k, b) in forms.into_iter().enumerate() {
            if groups.len() <= k {
                groups.resize_with(k + 1, BTreeMap::new);
            }
            groups[k].insert(pc, b);
        }
    }
    let mut unlifted = Vec::new();
    let mut units = Vec::new();
    for (&bank, insns) in &banks {
        let tag = Source::Bank(bank);
        let fe = Ws::new(tag);
        let mut blocks = Blocks::new();
        let mut lens = BTreeMap::new();
        for (&pc, &(n, offset)) in insns {
            let bytes: Vec<u8> = (0..INSN_MAX)
                .map(|i| rom.get(offset as usize + i).copied().unwrap_or(0xFF))
                .collect();
            lift_one(&fe, &bytes, u64::from(pc), &mut blocks);
            lens.insert(pc, n);
        }
        collect_failures(
            &blocks,
            |pc| Loc::rom(pc, insns.get(&pc).map_or(0, |x| x.1)),
            &mut unlifted,
        );
        units.push(emit_unit(tag, &functions(tag, &blocks, &lens), image_id));
    }
    let mut iram_groups = Vec::new();
    for (g, insns) in groups.iter().enumerate() {
        let tag = Source::Iram(g as u32);
        let fe = Ws::new(tag);
        let mut blocks = Blocks::new();
        let mut lens = BTreeMap::new();
        for (&pc, b) in insns {
            let mut bytes = b.clone();
            bytes.resize(INSN_MAX, 0);
            lift_one(&fe, &bytes, u64::from(pc), &mut blocks);
            lens.insert(pc, b.len() as u8);
        }
        collect_failures(
            &blocks,
            |pc| Loc {
                pc,
                src: CodeSrc::Iram {
                    bytes: insns.get(&pc).cloned().unwrap_or_default(),
                },
            },
            &mut unlifted,
        );
        units.push(emit_unit(tag, &functions(tag, &blocks, &lens), image_id));
        iram_groups.push(insns.iter().map(|(a, b)| (*a, b.clone())).collect());
    }
    Lifted {
        entries: entries(image_id),
        units,
        iram_groups,
        unlifted,
    }
}
