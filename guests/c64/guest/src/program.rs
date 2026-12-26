//! The discovered code as lifted units and the descriptor the runtime's C64
//! layer is given.
//!
//! Each source of code is a unit of its own with every instruction a
//! dispatch entry. The banked sources (BASIC, KERNAL, ROML, ROMH) are not
//! registered with the core: the program gives their entries to the runtime
//! as `rl_c64_code` (source, offset, function), where the offset is the
//! address minus the source's base (`rl_c64_code_source`: `$A000` for
//! BASIC, `$E000` for the KERNAL, `$8000` for ROML, `$A000` or `$E000` for
//! ROMH), so the same address in RAM and in a ROM runs the code of the part
//! the PLA shows. RAM code and the IRQ, NMI and RESET entry blocks are
//! ordinary registered units, found by address. A direct transfer inside
//! one unit stays in that unit; every other transfer goes through dispatch.
//! Nothing else is lifted: a transfer anywhere else is a discovery miss, and
//! the runtime stops with a report when one is reached.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

use relift_c64_analyze::{
    ENTRIES, Loc, SRC_BASIC, SRC_CHAR, SRC_IO, SRC_KERNAL, SRC_OPEN, SRC_RAM, SRC_ROMH, SRC_ROML,
    Source, frontend,
};
use relift_cpu_mos6502::{ENTRY, MAX_PATH};
use relift_emit::{Function, Insn, Options, Output};
use relift_guest::{Frontend, LiftFailure};
use relift_ir::{Block, Next};

pub use relift_guest::Entry;

/// The code a unit holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum UnitTag {
    /// The interrupt entry blocks.
    Entries,
    /// The code of one source.
    Code(Source),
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
    /// Instructions lifted.
    pub instructions: usize,
}

/// An instruction that did not lift.
#[derive(Clone, Debug)]
pub struct Unlifted {
    /// Where.
    pub at: Loc,
    /// Why.
    pub failure: LiftFailure,
}

/// Everything the discovered code lifts to.
#[derive(Clone, Debug)]
pub struct Lifted {
    /// The interrupt entry blocks.
    pub entries: Unit,
    /// The code units, by source.
    pub code: Vec<Unit>,
    /// Instructions that did not lift.
    pub unlifted: Vec<Unlifted>,
}

/// The instructions a build lifts: location and bytes, as discovery found
/// them (`Report::code`).
pub type Code = BTreeMap<Loc, Vec<u8>>;

/// What the program file needs besides the units.
#[derive(Clone, Debug)]
pub struct Program<'a> {
    /// The title, for the window and reports.
    pub title: &'a str,
    /// How the program enters.
    pub entry: Entry,
    /// Whether the cartridge is in Ultimax mode: ROMH is at `$E000`, not
    /// `$A000`.
    pub ultimax: bool,
}

fn src_name(src: Source) -> &'static str {
    match src {
        SRC_RAM => "ram",
        SRC_IO => "io",
        SRC_BASIC => "basic",
        SRC_KERNAL => "kernal",
        SRC_CHAR => "char",
        SRC_ROML => "roml",
        SRC_ROMH => "romh",
        SRC_OPEN => "open",
        _ => "other",
    }
}

/// Whether the runtime keys `src`'s code by source and offset
/// (`rl_c64_code`) rather than finding it by address in a registered unit.
#[must_use]
pub fn banked(src: Source) -> bool {
    matches!(src, SRC_BASIC | SRC_KERNAL | SRC_CHAR | SRC_ROML | SRC_ROMH)
}

/// The address `src`'s offsets are counted from, for the cartridge mode.
#[must_use]
pub fn base(src: Source, ultimax: bool) -> u16 {
    match src {
        SRC_BASIC => 0xA000,
        SRC_KERNAL => 0xE000,
        SRC_CHAR => 0xD000,
        SRC_ROML => 0x8000,
        SRC_ROMH if ultimax => 0xE000,
        SRC_ROMH => 0xA000,
        _ => 0,
    }
}

/// The host name of the function that starts at `addr` in `tag`.
#[must_use]
pub fn host_name(tag: UnitTag, addr: u64) -> String {
    match tag {
        UnitTag::Entries => format!("c64_entry_{}", addr & 0xFF),
        UnitTag::Code(s) => format!("c64_{}_{:04x}", src_name(s), addr & 0xFFFF),
    }
}

fn unit_dir(tag: UnitTag) -> String {
    match tag {
        UnitTag::Entries => "entries".into(),
        UnitTag::Code(s) => src_name(s).into(),
    }
}

/// The C symbol of the unit of `tag`.
#[must_use]
pub fn unit_symbol(tag: UnitTag) -> String {
    format!("rl_unit_c64_{}", unit_dir(tag))
}

fn raw(bytes: &[u8]) -> u64 {
    bytes
        .iter()
        .take(3)
        .fold(0u64, |acc, b| (acc << 8) | u64::from(*b))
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

fn padded(bytes: &[u8]) -> Vec<u8> {
    let mut b = bytes.to_vec();
    b.resize(8, 0);
    b
}

fn lift_paths(fe: &dyn Frontend, bytes: &[u8], pc: u16, blocks: &mut Blocks) {
    let mut work = vec![u64::from(pc)];
    while let Some(a) = work.pop() {
        if blocks.contains_key(&a) {
            continue;
        }
        let r = fe.lift(&padded(bytes), a);
        if let Ok(b) = &r {
            let next: Vec<u64> = match b.exit.next {
                Next::Const(t) => vec![t],
                Next::Select {
                    taken, not_taken, ..
                } => vec![taken, not_taken],
                Next::Dynamic(_) => Vec::new(),
            };
            work.extend(
                next.into_iter().filter(|t| {
                    *t > 0xFFFF && *t & !0xFFFF != ENTRY && *t & 0xFFFF == u64::from(pc)
                }),
            );
        }
        let raw = if a == u64::from(pc) { raw(bytes) } else { 0 };
        blocks.insert(a, (r, raw));
    }
}

fn functions<'a>(tag: UnitTag, blocks: &'a Blocks, code: &[(u16, usize)]) -> Vec<Function<'a>> {
    let mut out: Vec<Function<'a>> = Vec::new();
    let mut end = u32::MAX;
    for &(a, len) in code {
        let a32 = u32::from(a);
        if a32 != end || out.is_empty() {
            out.push(new_function(u64::from(a), host_name(tag, u64::from(a))));
        }
        end = a32 + len.max(1) as u32;
        let f = out.last_mut().expect("a function");
        f.span = u64::from(end) - f.entry;
        let paths = (0..1u64 << (MAX_PATH + 1)).map(|code| u64::from(a) | (code << 16));
        for (k, (r, raw)) in paths.filter_map(|k| blocks.get_key_value(&k)) {
            let i = match r {
                Ok(block) => Insn::Lifted { block, raw: *raw },
                Err(e) => Insn::Failed(e),
            };
            f.insts.insert(*k, i);
        }
    }
    out
}

fn emit_unit(tag: UnitTag, fns: &[Function<'_>], image_id: [u8; 32], ultimax: bool) -> Unit {
    let symbol = unit_symbol(tag);
    let opts = Options {
        unit_name: unit_dir(tag),
        unit_symbol: symbol.clone(),
        io_map: relift_c64_analyze::io_map(ultimax),
        image_id,
        enter_anywhere: matches!(tag, UnitTag::Code(_)).then_some(0xFFFF),
        ..Options::default()
    };
    let output = relift_emit::emit(&frontend(ultimax), fns, &[], &opts);
    Unit {
        tag,
        symbol,
        dir: unit_dir(tag),
        output,
        instructions: fns
            .iter()
            .map(|f| {
                f.insts
                    .keys()
                    .filter(|k| **k <= 0xFFFF || **k & !0xFFFF == ENTRY)
                    .count()
            })
            .sum(),
    }
}

fn entries(image_id: [u8; 32], ultimax: bool) -> Unit {
    let fe = frontend(ultimax);
    let lifted: Vec<(u64, Result<Block, LiftFailure>)> = ENTRIES
        .into_iter()
        .map(|e| (e.addr(), fe.lift(&[0; 8], e.addr())))
        .collect();
    let fns: Vec<Function<'_>> = lifted
        .iter()
        .map(|(pc, r)| {
            let mut f = new_function(*pc, host_name(UnitTag::Entries, *pc));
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
    emit_unit(UnitTag::Entries, &fns, image_id, ultimax)
}

/// Lifts the instructions of `code` into one unit per source; `image_id`
/// identifies the image to the runtime and `ultimax` is the cartridge mode
/// the guest's address map is built for.
#[must_use]
pub fn lift(code: &Code, image_id: [u8; 32], ultimax: bool) -> Lifted {
    let fe = frontend(ultimax);
    let mut by_src: BTreeMap<Source, (Blocks, Vec<(u16, usize)>)> = BTreeMap::new();
    let mut unlifted = Vec::new();
    for (loc, bytes) in code {
        let (blocks, list) = by_src.entry(loc.src).or_default();
        lift_paths(&fe, bytes, loc.addr, blocks);
        if let Some((Err(e), _)) = blocks.get(&u64::from(loc.addr)) {
            unlifted.push(Unlifted {
                at: *loc,
                failure: e.clone(),
            });
        }
        list.push((loc.addr, bytes.len()));
    }
    let units = by_src
        .iter()
        .map(|(src, (blocks, list))| {
            let tag = UnitTag::Code(*src);
            emit_unit(tag, &functions(tag, blocks, list), image_id, ultimax)
        })
        .collect();
    Lifted {
        entries: entries(image_id, ultimax),
        code: units,
        unlifted,
    }
}

fn src_c(src: Source) -> String {
    match src {
        SRC_RAM => "RL_C64_SRC_RAM".into(),
        SRC_IO => "RL_C64_SRC_IO".into(),
        SRC_BASIC => "RL_C64_SRC_BASIC".into(),
        SRC_KERNAL => "RL_C64_SRC_KERNAL".into(),
        SRC_CHAR => "RL_C64_SRC_CHAR".into(),
        SRC_ROML => "RL_C64_SRC_ROML".into(),
        SRC_ROMH => "RL_C64_SRC_ROMH".into(),
        _ => "RL_C64_SRC_OPEN".into(),
    }
}

/// `program.c`: the unit tables the run loop gives `rl_c64_cpu_init`. The
/// ordinary units (the entry blocks and RAM code) are `rl_c64_guest_units`;
/// each banked unit is a `rl_c64_guest_banked` entry of its source, the
/// address its offsets count from and the unit, from whose functions the run
/// loop builds the `rl_c64_code` table (the offset is the function's
/// address, path bits kept, minus the base).
#[must_use]
pub fn program_c(p: &Program<'_>, l: &Lifted) -> String {
    let mut s = String::from(
        "#include <stddef.h>\n#include <stdint.h>\n#include <relift/abi_core.h>\n#include \"cpu.h\"\n",
    );
    let _ = writeln!(
        s,
        "const char rl_c64_guest_title[] = {};",
        relift_guest::c_string(p.title)
    );
    for u in std::iter::once(&l.entries).chain(&l.code) {
        let _ = writeln!(s, "extern const rl_unit {};", u.symbol);
    }
    s.push_str(
        "typedef struct rl_c64_guest_banked {\n    uint8_t src;\n    uint16_t base;\n    const rl_unit *unit;\n} rl_c64_guest_banked;\n",
    );
    s.push_str("const rl_unit *const rl_c64_guest_units[] = {\n");
    let _ = writeln!(s, "    &{},", l.entries.symbol);
    for u in &l.code {
        if matches!(u.tag, UnitTag::Code(src) if !banked(src)) {
            let _ = writeln!(s, "    &{},", u.symbol);
        }
    }
    s.push_str("};\nconst rl_c64_guest_banked rl_c64_guest_banked_units[] = {\n");
    let mut n = 0usize;
    for u in &l.code {
        match u.tag {
            UnitTag::Code(src) if banked(src) => {
                n += 1;
                let _ = writeln!(
                    s,
                    "    {{{}, 0x{:04X}u, &{}}},",
                    src_c(src),
                    base(src, p.ultimax),
                    u.symbol
                );
            }
            _ => {}
        }
    }
    if n == 0 {
        s.push_str("    {RL_C64_SRC_RAM, 0u, NULL},\n");
    }
    let ordinary = 1 + l
        .code
        .iter()
        .filter(|u| matches!(u.tag, UnitTag::Code(src) if !banked(src)))
        .count();
    let _ = writeln!(
        s,
        "}};\nconst uint32_t rl_c64_guest_unit_count = {ordinary}u;\nconst uint32_t rl_c64_guest_banked_count = {n}u;"
    );
    s
}
