//! A HuCard's code as lifted units and the program file that runs them.
//!
//! An instruction's identity is the ROM bank (or work RAM contents) its
//! page shows and the logical address it runs at, which its lifted block
//! names. Each ROM bank as one logical page shows it is a unit of its own,
//! and so is each work RAM page with one set of contents: a direct
//! transfer inside a unit stays in the page, where the same MPR holds, and
//! every other transfer goes through dispatch. Those units are not
//! registered with the core: the program gives their entries to the
//! runtime (`pce_code`: source, logical address, function, and for RAM code
//! the bytes it was lifted from) and its dispatch picks the function of the
//! bank the page's MPR shows at run time, or of RAM code whose bytes are
//! there now. The five interrupt entry blocks are a registered unit.
//! Nothing else is lifted: a transfer anywhere else is a discovery miss,
//! and the runtime stops with a report when one is reached.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

use relift_cpu_mos6502::{ENTRY, Entry as CpuEntry};
use relift_emit::{Function, Insn, Options, Output};
use relift_guest::{Frontend, LiftFailure};
use relift_ir::{Block, Next};
use relift_pce_analyze::{BANK, CodeSrc, Loc, Report};
use relift_pce_formats::{Mapper, System};

pub use relift_guest::Entry;

/// The interrupt entries of the HuC6280, in [`CpuEntry`] order.
pub const ENTRIES: [CpuEntry; 5] = [
    CpuEntry::Irq,
    CpuEntry::Nmi,
    CpuEntry::Reset,
    CpuEntry::Timer,
    CpuEntry::Irq2,
];

/// The code a unit holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum UnitTag {
    /// The interrupt entry blocks.
    Entries,
    /// ROM bank `bank` of the normalized image as logical page `page`
    /// (`0-7`) shows it.
    Rom {
        /// The ROM bank.
        bank: u32,
        /// The logical page.
        page: u8,
    },
    /// Work RAM code in logical page `page`; `copy` tells apart contents
    /// found at the same address.
    Ram {
        /// The logical page.
        page: u8,
        /// The contents.
        copy: u16,
    },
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
    /// For a RAM unit, each run of consecutive instructions: its logical
    /// address and the bytes it was lifted from.
    pub runs: Vec<(u16, Vec<u8>)>,
}

/// An instruction that did not lift.
#[derive(Clone, Debug)]
pub struct Unlifted {
    /// Where.
    pub at: Loc,
    /// Why.
    pub failure: LiftFailure,
}

/// Everything a HuCard's code lifts to.
#[derive(Clone, Debug)]
pub struct Lifted {
    /// The interrupt entry blocks.
    pub entries: Unit,
    /// The code units.
    pub code: Vec<Unit>,
    /// Instructions that did not lift.
    pub unlifted: Vec<Unlifted>,
}

/// What the program file needs besides the units.
#[derive(Clone, Debug)]
pub struct Program<'a> {
    /// The title, for the window and reports.
    pub title: &'a str,
    /// How the program enters.
    pub entry: Entry,
    /// The console.
    pub system: System,
    /// The card's mapper.
    pub mapper: Mapper,
}

/// The HuC6280 frontend over the physical map of `system`.
#[must_use]
pub fn frontend(system: System) -> relift_cpu_mos6502::Mos6502 {
    let o = relift_pce_analyze::options_for(system);
    let mut fe = relift_cpu_mos6502::Mos6502::with_variant(o.map, o.variant);
    fe.sync = o.sync;
    fe
}

fn unit_dir(tag: UnitTag) -> String {
    match tag {
        UnitTag::Entries => "entries".into(),
        UnitTag::Rom { bank, page } => format!("b{bank:03x}p{page}"),
        UnitTag::Ram { page, copy } => format!("ram{copy}p{page}"),
    }
}

/// The host name of the function that starts at `addr` in `tag`.
#[must_use]
pub fn host_name(tag: UnitTag, addr: u64) -> String {
    match tag {
        UnitTag::Entries => format!("pce_entry_{}", addr & 0xFF),
        UnitTag::Rom { bank, .. } => format!("pce_b{bank:03x}_{:04x}", addr & 0xFFFF),
        UnitTag::Ram { copy, .. } => format!("pce_ram{copy}_{:04x}", addr & 0xFFFF),
    }
}

/// The C symbol of the unit of `tag`.
#[must_use]
pub fn unit_symbol(tag: UnitTag) -> String {
    format!("rl_unit_pce_{}", unit_dir(tag))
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

fn own_path(pc: u16, t: u64) -> bool {
    t > 0xFFFF && t < ENTRY && t & 0xFFFF == u64::from(pc)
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
            work.extend(next.into_iter().filter(|t| own_path(pc, *t)));
        }
        let raw = if a == u64::from(pc) { raw(bytes) } else { 0 };
        blocks.insert(a, (r, raw));
    }
}

fn functions<'a>(tag: UnitTag, blocks: &'a Blocks, code: &[(u16, Vec<u8>)]) -> Vec<Function<'a>> {
    let mut out: Vec<Function<'a>> = Vec::new();
    let mut end = u32::MAX;
    for (a, bytes) in code {
        let a32 = u32::from(*a);
        if a32 != end || out.is_empty() {
            out.push(new_function(u64::from(*a), host_name(tag, u64::from(*a))));
        }
        end = a32 + bytes.len().max(1) as u32;
        let f = out.last_mut().expect("a function");
        f.span = u64::from(end) - f.entry;
        for (k, (r, raw)) in blocks
            .iter()
            .filter(|(k, _)| **k == u64::from(*a) || own_path(*a, **k))
        {
            let i = match r {
                Ok(block) => Insn::Lifted { block, raw: *raw },
                Err(e) => Insn::Failed(e),
            };
            f.insts.insert(*k, i);
        }
    }
    out
}

fn runs(code: &[(u16, Vec<u8>)]) -> Vec<(u16, Vec<u8>)> {
    let mut out: Vec<(u16, Vec<u8>)> = Vec::new();
    for (a, bytes) in code {
        match out.last_mut() {
            Some((at, run)) if u32::from(*at) + run.len() as u32 == u32::from(*a) => {
                run.extend_from_slice(bytes);
            }
            _ => out.push((*a, bytes.clone())),
        }
    }
    out
}

fn emit_unit(
    system: System,
    tag: UnitTag,
    fns: &[Function<'_>],
    image_id: [u8; 32],
    runs: Vec<(u16, Vec<u8>)>,
) -> Unit {
    let symbol = unit_symbol(tag);
    let opts = Options {
        unit_name: unit_dir(tag),
        unit_symbol: symbol.clone(),
        io_map: relift_pce_analyze::io_map_for(system),
        image_id,
        enter_anywhere: (tag != UnitTag::Entries).then_some(0xFFFF),
        ..Options::default()
    };
    let output = relift_emit::emit(&frontend(system), fns, &[], &opts);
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
        runs,
    }
}

fn entries(system: System, image_id: [u8; 32]) -> Unit {
    let fe = frontend(system);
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
    emit_unit(system, UnitTag::Entries, &fns, image_id, Vec::new())
}

/// The instructions of each unit: logical address, bytes and location.
pub type Code = BTreeMap<UnitTag, Vec<(u16, Vec<u8>, Loc)>>;

/// The instructions of `report` by unit, each with its logical address and
/// bytes: ROM instructions from `rom`, the normalized image discovery ran
/// on, RAM instructions from the bytes discovery found there.
#[must_use]
pub fn code(report: &Report, rom: &[u8]) -> Code {
    let mut out = Code::new();
    let mut taken: BTreeMap<(u8, u16), Vec<Vec<u8>>> = BTreeMap::new();
    for (loc, insn) in &report.instructions {
        let page = (loc.logical >> 13) as u8;
        let (tag, bytes) = match &loc.src {
            CodeSrc::Rom { offset } => {
                let o = *offset as usize;
                let end = (o + usize::from(insn.len)).min(rom.len());
                (
                    UnitTag::Rom {
                        bank: offset / BANK,
                        page,
                    },
                    rom[o.min(end)..end].to_vec(),
                )
            }
            CodeSrc::Ram { bytes } => {
                let seen = taken.entry((page, loc.logical)).or_default();
                let copy = match seen.iter().position(|b| b == bytes) {
                    Some(i) => i,
                    None => {
                        seen.push(bytes.clone());
                        seen.len() - 1
                    }
                };
                (
                    UnitTag::Ram {
                        page,
                        copy: copy as u16,
                    },
                    bytes.clone(),
                )
            }
        };
        out.entry(tag)
            .or_default()
            .push((loc.logical, bytes, loc.clone()));
    }
    for list in out.values_mut() {
        list.sort_by_key(|(a, _, _)| *a);
        list.dedup_by_key(|(a, _, _)| *a);
    }
    out
}

/// Lifts the instructions `report` found in `rom` (the normalized image)
/// on `system` into one unit per ROM bank and page and per RAM page and
/// contents; `image_id` identifies the image to the runtime.
#[must_use]
pub fn lift(report: &Report, rom: &[u8], system: System, image_id: [u8; 32]) -> Lifted {
    let fe = frontend(system);
    let mut unlifted = Vec::new();
    let mut units = Vec::new();
    for (tag, list) in code(report, rom) {
        let mut blocks = Blocks::new();
        for (a, bytes, loc) in &list {
            lift_paths(&fe, bytes, *a, &mut blocks);
            if let Some((Err(e), _)) = blocks.get(&u64::from(*a)) {
                unlifted.push(Unlifted {
                    at: loc.clone(),
                    failure: e.clone(),
                });
            }
        }
        let plain: Vec<(u16, Vec<u8>)> = list.into_iter().map(|(a, b, _)| (a, b)).collect();
        let r = match tag {
            UnitTag::Ram { .. } => runs(&plain),
            _ => Vec::new(),
        };
        units.push(emit_unit(
            system,
            tag,
            &functions(tag, &blocks, &plain),
            image_id,
            r,
        ));
    }
    Lifted {
        entries: entries(system, image_id),
        code: units,
        unlifted,
    }
}

/// `rom.c`: the normalized image as the blob `rl_pce_rom` (its bytes in
/// `c/rom.bin`) and its length.
#[must_use]
pub fn rom_c(rom: &[u8]) -> String {
    let mut t = relift_guest::blob::blob_c("rl_pce_rom", "c/rom.bin", rom);
    t.push_str("#include <stddef.h>\nextern const size_t rl_pce_rom_len;\n");
    let _ = writeln!(t, "const size_t rl_pce_rom_len = {}u;", rom.len());
    t
}

fn bytes_c(b: &[u8]) -> String {
    b.iter().map(|x| format!("0x{x:02x},")).collect()
}

/// `program.c`: the unit tables, the RAM runs and `main`.
#[must_use]
pub fn program_c(p: &Program<'_>, l: &Lifted) -> String {
    let mut s = String::from(
        "#include <stddef.h>\n#include <stdint.h>\n#include <string.h>\n#include <relift/finish.h>\n#include \"pcemain.h\"\n",
    );
    for u in std::iter::once(&l.entries).chain(&l.code) {
        let _ = writeln!(s, "extern const rl_unit {};", u.symbol);
    }
    s.push_str("extern const uint8_t rl_pce_rom[];\nextern const size_t rl_pce_rom_len;\n");
    let _ = writeln!(
        s,
        "static const rl_unit *const units[] = {{\n    &{},\n}};",
        l.entries.symbol
    );
    for (i, u) in l.code.iter().enumerate() {
        if u.runs.is_empty() {
            continue;
        }
        for (k, (_, b)) in u.runs.iter().enumerate() {
            let _ = writeln!(s, "static const uint8_t ram{i}_{k}[] = {{{}}};", bytes_c(b));
        }
        let _ = writeln!(s, "static const rl_pce_run ram{i}[] = {{");
        for (k, (at, b)) in u.runs.iter().enumerate() {
            let _ = writeln!(s, "    {{0x{at:04x}u, {}u, ram{i}_{k}}},", b.len());
        }
        s.push_str("};\n");
    }
    s.push_str("static const rl_pce_banked banked[] = {\n");
    for (i, u) in l.code.iter().enumerate() {
        match u.tag {
            UnitTag::Rom { bank, .. } => {
                let _ = writeln!(s, "    {{{bank}u, &{}, NULL, 0u}},", u.symbol);
            }
            UnitTag::Ram { .. } => {
                let _ = writeln!(
                    s,
                    "    {{PCE_SRC_RAM, &{}, ram{i}, {}u}},",
                    u.symbol,
                    u.runs.len()
                );
            }
            UnitTag::Entries => {}
        }
    }
    if l.code.is_empty() {
        s.push_str("    {0u, NULL, NULL, 0u},\n");
    }
    s.push_str("};\nRL_TEXT_BOUNDS_DEFINE()\nextern int relift_info_main(void);\n");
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
    let system = match p.system {
        System::Pce => "PCE_SYSTEM_PCE",
        System::SuperGrafx => "PCE_SYSTEM_SUPERGRAFX",
    };
    let mapper = match p.mapper {
        Mapper::StreetFighter2 => "PCE_MAPPER_SF2",
        Mapper::Plain => "PCE_MAPPER_PLAIN",
    };
    let _ = write!(
        s,
        "    rl_pce_program prog = {{ {}, rl_pce_rom, rl_pce_rom_len, units, 1u, banked, {}u, {system}, {mapper} }};\n    return rl_finish_main(rl_pce_main(&prog, argc, argv));\n}}\n",
        relift_guest::c_string(p.title),
        l.code.len(),
    );
    s
}
