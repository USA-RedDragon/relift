//! A cartridge's code as lifted units and the program file that runs them.
//!
//! Every instruction is a dispatch entry. Banks with identical instructions
//! at the same addresses share a unit. Code units are not registered with the
//! core: the program gives their entries to the runtime as `sv_code`
//! (source, offset, function), and its dispatch picks the function of the
//! source `sv_code_source` names at run time, so the same address in two
//! banks runs the code of the bank shown. A direct transfer inside one unit
//! stays in that unit; every other transfer goes through dispatch. The IRQ,
//! NMI and RESET entry blocks are a registered unit. Nothing else is
//! lifted: a transfer anywhere else is a discovery miss, and the runtime
//! stops with a report when one is reached.

mod ram;

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

use relift_cpu_mos6502::{ENTRY, MAX_PATH};
use relift_emit::{Function, Insn, Options, Output};
use relift_guest::{Frontend, LiftFailure};
use relift_ir::{Block, Inst, Next, Op, Value};
use relift_supervision_analyze::{ENTRIES, FIXED_SOURCE, Loc, RAM_SOURCE, Source, frontend};

pub use relift_guest::Entry;

/// The code a unit holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum UnitTag {
    /// The interrupt entry blocks.
    Entries,
    /// The code of one source: a window bank or [`FIXED_SOURCE`].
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
    /// The sources whose dispatch entries name this unit: its own and each
    /// other source whose code is the same instructions at the same
    /// addresses, so lifts to the same functions.
    pub sources: Vec<Source>,
}

/// An instruction that did not lift.
#[derive(Clone, Debug)]
pub struct Unlifted {
    /// Where.
    pub at: Loc,
    /// Why.
    pub failure: LiftFailure,
}

/// Everything a cartridge's code lifts to.
#[derive(Clone, Debug)]
pub struct Lifted {
    /// The interrupt entry blocks.
    pub entries: Unit,
    /// The code units, by source.
    pub code: Vec<Unit>,
    /// Work RAM JMPs with live operands, checked separately from ROM.
    pub ram: relift_ramcode::Versions,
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
}

fn src_name(src: Source) -> String {
    match src {
        FIXED_SOURCE => "fixed".into(),
        RAM_SOURCE => "ram".into(),
        b => format!("bank{b}"),
    }
}

/// The host name of the function that starts at `addr` in `tag`.
#[must_use]
pub fn host_name(tag: UnitTag, addr: u64) -> String {
    match tag {
        UnitTag::Entries => format!("sv_entry_{}", addr & 0xFF),
        UnitTag::Code(s) => format!("sv_{}_{:04x}", src_name(s), addr & 0xFFFF),
    }
}

fn unit_dir(tag: UnitTag) -> String {
    match tag {
        UnitTag::Entries => "entries".into(),
        UnitTag::Code(s) => src_name(s),
    }
}

/// The C symbol of the unit of `tag`.
#[must_use]
pub fn unit_symbol(tag: UnitTag) -> String {
    format!("rl_unit_sv_{}", unit_dir(tag))
}

fn raw(bytes: &[u8]) -> u64 {
    bytes
        .iter()
        .take(3)
        .fold(0u64, |acc, b| (acc << 8) | u64::from(*b))
}

/// A source's exact instruction addresses and bytes.
type Sig = Vec<(u16, Vec<u8>, bool)>;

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

fn lift_paths(fe: &dyn Frontend, bytes: &[u8], pc: u16, switch: bool, blocks: &mut Blocks) {
    let mut work = vec![u64::from(pc)];
    while let Some(a) = work.pop() {
        if blocks.contains_key(&a) {
            continue;
        }
        let mut r = fe.lift(&padded(bytes), a);
        if switch
            && let Ok(b) = &mut r
            && let Next::Const(t @ 0..=0xffff) = b.exit.next
        {
            let v = Value(b.insts.len() as u32);
            b.insts.push(Inst {
                op: Op::konst(u128::from(t)),
                width: Some(b.addr_width),
            });
            b.exit.next = Next::Dynamic(v);
        }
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

fn emit_unit(tag: UnitTag, fns: &[Function<'_>], image_id: [u8; 32]) -> Unit {
    let symbol = unit_symbol(tag);
    let opts = Options {
        unit_name: unit_dir(tag),
        unit_symbol: symbol.clone(),
        io_map: relift_supervision_analyze::io_map(),
        image_id,
        enter_anywhere: matches!(tag, UnitTag::Code(_)).then_some(0xFFFF),
        ..Options::default()
    };
    let output = relift_emit::emit(&frontend(), fns, &[], &opts);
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
        sources: match tag {
            UnitTag::Code(s) => vec![s],
            UnitTag::Entries => Vec::new(),
        },
    }
}

fn entries(image_id: [u8; 32]) -> Unit {
    let fe = frontend();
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
    emit_unit(UnitTag::Entries, &fns, image_id)
}

/// Lifts `code`, sharing units across exact bank matches. `image_id`
/// identifies the image to the runtime.
#[must_use]
pub fn lift(code: &Code, switches: &BTreeSet<Loc>, image_id: [u8; 32]) -> Lifted {
    let fe = frontend();
    let mut by_src: BTreeMap<Source, (Blocks, Vec<(u16, usize)>)> = BTreeMap::new();
    let mut sigs: BTreeMap<Source, Sig> = BTreeMap::new();
    let mut unlifted = Vec::new();
    let mut ram = relift_ramcode::Versions::default();
    for (loc, bytes) in code {
        let switch = switches.contains(loc);
        sigs.entry(loc.src)
            .or_default()
            .push((loc.addr, bytes.clone(), switch));
        let (blocks, list) = by_src.entry(loc.src).or_default();
        if loc.src == RAM_SOURCE {
            let block = ram::lift(&fe, loc.addr, bytes, &mut ram);
            blocks.insert(u64::from(loc.addr), (block, raw(bytes)));
        } else {
            lift_paths(&fe, bytes, loc.addr, switch, blocks);
        }
        if let Some((Err(e), _)) = blocks.get(&u64::from(loc.addr)) {
            unlifted.push(Unlifted {
                at: *loc,
                failure: e.clone(),
            });
        }
        list.push((loc.addr, bytes.len()));
    }
    let mut units: Vec<Unit> = Vec::new();
    let mut shared: BTreeMap<&Sig, usize> = BTreeMap::new();
    for (src, (blocks, list)) in &by_src {
        let sig = &sigs[src];
        if let Some(&i) = shared.get(sig) {
            units[i].sources.push(*src);
            continue;
        }
        shared.insert(sig, units.len());
        let tag = UnitTag::Code(*src);
        units.push(emit_unit(tag, &functions(tag, blocks, list), image_id));
    }
    Lifted {
        entries: entries(image_id),
        code: units,
        ram,
        unlifted,
    }
}

/// `rom.c`: the cartridge image as the blob `rl_sv_rom` (its bytes in
/// `c/rom.bin`) and its length.
#[must_use]
pub fn rom_c(rom: &[u8]) -> String {
    let mut t = relift_guest::blob::blob_c("rl_sv_rom", "c/rom.bin", rom);
    t.push_str("#include <stddef.h>\nextern const size_t rl_sv_rom_len;\n");
    let _ = writeln!(t, "const size_t rl_sv_rom_len = {}u;", rom.len());
    t
}

fn src_c(src: Source) -> String {
    match src {
        FIXED_SOURCE => "SV_SRC_FIXED".into(),
        RAM_SOURCE => "SV_SRC_RAM".into(),
        b => format!("{b}u"),
    }
}

/// `program.c`: the unit tables and `main`.
#[must_use]
pub fn program_c(p: &Program<'_>, l: &Lifted) -> String {
    let mut s = String::from(
        "#include <stddef.h>\n#include <stdint.h>\n#include <string.h>\n#include <relift/finish.h>\n#include \"svmain.h\"\n",
    );
    for u in std::iter::once(&l.entries).chain(&l.code) {
        let _ = writeln!(s, "extern const rl_unit {};", u.symbol);
    }
    s.push_str("extern const uint8_t rl_sv_rom[];\nextern const size_t rl_sv_rom_len;\n");
    let _ = writeln!(
        s,
        "static const rl_unit *const units[] = {{\n    &{},\n}};",
        l.entries.symbol
    );
    s.push_str("static const rl_sv_banked banked[] = {\n");
    let mut banked = 0;
    for u in &l.code {
        for &src in &u.sources {
            if src == RAM_SOURCE {
                continue;
            }
            banked += 1;
            let _ = writeln!(s, "    {{{}, &{}}},", src_c(src), u.symbol);
        }
    }
    if banked == 0 {
        s.push_str("    {0u, NULL},\n");
    }
    s.push_str("};\nRL_TEXT_BOUNDS_DEFINE()\nextern int relift_info_main(void);\n");
    let ram = if l.ram.by_key.is_empty() {
        "NULL"
    } else {
        s.push_str(&relift_ramcode::versions_c(&l.ram, "sv_ram", &|_| {
            unit_symbol(UnitTag::Code(RAM_SOURCE))
        }));
        "&sv_ram"
    };
    let mobile = |s: &mut String, header: &str, sig: &str, init: &str| {
        let _ = write!(
            s,
            "#include <relift/{header}>\n#include <relift/settings.h>\n{sig}\n{{\n    {init}();\n    rl_settings_set_app(\"relift\");\n    if (argc > 1 && strcmp(argv[1], \"--relift-info\") == 0)\n        return rl_finish_main(relift_info_main());\n"
        );
    };
    match p.entry {
        Entry::Android => mobile(
            &mut s,
            "android.h",
            "__attribute__((visibility(\"default\"))) int SDL_main(int argc, char **argv)",
            "rl_android_init",
        ),
        Entry::Ios => mobile(
            &mut s,
            "ios.h",
            "int rl_ios_main(int argc, char **argv)",
            "rl_ios_init",
        ),
        Entry::Main => s.push_str(
            "int main(int argc, char **argv)\n{\n    if (argc > 1 && strcmp(argv[1], \"--relift-info\") == 0)\n        return rl_finish_main(relift_info_main());\n",
        ),
    }
    let _ = write!(
        s,
        "    rl_sv_program prog = {{ {}, rl_sv_rom, rl_sv_rom_len, units, 1u, {ram}, banked, {banked}u }};\n    return rl_finish_main(rl_sv_main(&prog, argc, argv));\n}}\n",
        relift_guest::c_string(p.title),
    );
    s
}
