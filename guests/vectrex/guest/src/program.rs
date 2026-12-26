//! A cartridge's code as lifted units.
//!
//! The instructions discovery found are grouped by where they live: one
//! unit per cartridge bank, one for code run from RAM, one for the user's
//! system ROM when there is one, and one for the interrupt entry blocks. In
//! each unit a run of consecutive instructions is a function, registered at
//! its own addresses with every instruction a dispatch entry, so a transfer
//! to any instruction found finds lifted code. A transfer to an address
//! discovery did not find is a miss at run time and the runtime stops with
//! a report; nothing is interpreted. Calls into the system ROM's range with
//! no ROM are kept in [`Lifted::external`]: the runtime stops at them with
//! a report naming the missing system ROM. The executive is never emulated;
//! a user who supplies the ROM gets it lifted like the cartridge.

use std::collections::{BTreeMap, BTreeSet};

use relift_cpu_m6809::{Entry as IrqEntry, HALF, OTHER};
use relift_emit::{Function, Insn, Options, Output};
use relift_guest::{Frontend, LiftFailure};
use relift_ir::Block;
use relift_vectrex_analyze::{
    Image, Loc, Report, WINDOW, continuations, frontend, io_map, lift_at, ram_offset,
};

/// The code a unit holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum UnitTag {
    /// The interrupt entry blocks.
    Entries,
    /// The cartridge code of a bank.
    Bank(u8),
    /// Code the cartridge runs from RAM.
    Ram,
    /// The user's system ROM.
    System,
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
    /// Functions emitted.
    pub functions: usize,
}

/// An instruction that did not lift.
#[derive(Clone, Debug)]
pub struct Unlifted {
    /// Where.
    pub at: Loc,
    /// Why.
    pub failure: LiftFailure,
}

/// Where the runtime starts: the entry points of a program.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct EntryPoints {
    /// The `code_start` of each bank, by bank.
    pub cartridge: Vec<Loc>,
    /// The vectors of the system ROM (SWI3, SWI2, FIRQ, IRQ, SWI, NMI,
    /// RESET), when there is one.
    pub system: Option<[u16; 7]>,
    /// The targets of the `JMP` the cartridge wrote to each RAM vector.
    pub ram_vectors: BTreeMap<u16, BTreeSet<u16>>,
}

/// Everything a cartridge's code lifts to.
#[derive(Clone, Debug)]
pub struct Lifted {
    /// The units: the entry blocks first, then banks, RAM and system.
    pub units: Vec<Unit>,
    /// Instructions that did not lift.
    pub unlifted: Vec<Unlifted>,
    /// The entry points.
    pub entry_points: EntryPoints,
    /// The calls into the system ROM's range with no ROM, by target.
    pub external: BTreeMap<u16, BTreeSet<Loc>>,
    /// The function entries discovery found.
    pub function_entries: BTreeSet<Loc>,
}

impl Lifted {
    /// The unit of `tag`.
    #[must_use]
    pub fn unit(&self, tag: UnitTag) -> Option<&Unit> {
        self.units.iter().find(|u| u.tag == tag)
    }
}

/// The unit that holds the code at `loc`.
#[must_use]
pub fn tag_of(loc: Loc) -> UnitTag {
    if loc.addr < WINDOW {
        UnitTag::Bank(loc.bank)
    } else if ram_offset(loc.addr).is_some() {
        UnitTag::Ram
    } else {
        UnitTag::System
    }
}

/// The host name of the function that starts at `addr` in `tag`.
#[must_use]
pub fn host_name(tag: UnitTag, addr: u64) -> String {
    match tag {
        UnitTag::Entries => format!("vectrex_entry_{}", addr & 0xFF),
        UnitTag::Bank(b) => format!("vectrex_b{b}_{:04x}", addr & 0xFFFF),
        UnitTag::Ram => format!("vectrex_ram_{:04x}", addr & 0xFFFF),
        UnitTag::System => format!("vectrex_sys_{:04x}", addr & 0xFFFF),
    }
}

/// The directory of the unit of `tag`.
#[must_use]
pub fn unit_dir(tag: UnitTag) -> String {
    match tag {
        UnitTag::Entries => "entries".into(),
        UnitTag::Bank(b) => format!("bank{b}"),
        UnitTag::Ram => "ram".into(),
        UnitTag::System => "system".into(),
    }
}

/// The C symbol of the unit of `tag`.
#[must_use]
pub fn unit_symbol(tag: UnitTag) -> String {
    format!("rl_unit_vectrex_{}", unit_dir(tag))
}

fn raw(bytes: &[u8]) -> u64 {
    bytes
        .iter()
        .take(5)
        .fold(0u64, |acc, b| (acc << 8) | u64::from(*b))
}

struct Lifted1 {
    result: Result<Block, LiftFailure>,
    raw: u64,
}

type Blocks = BTreeMap<(UnitTag, u64), Lifted1>;

fn failure(bytes: &[u8], e: relift_cpu_m6809::LiftError) -> LiftFailure {
    LiftFailure {
        insn: raw(bytes),
        message: e.to_string(),
    }
}

fn code_bytes(img: &Image, report: &Report, loc: Loc) -> Vec<u8> {
    if ram_offset(loc.addr).is_some() {
        return report.ram_code.get(&loc.addr).cloned().unwrap_or_default();
    }
    img.window(loc)
}

fn functions<'a>(tag: UnitTag, blocks: &'a Blocks, code: &[(u16, u8)]) -> Vec<Function<'a>> {
    let mut out: Vec<Function<'a>> = Vec::new();
    let mut end = u32::MAX;
    for &(a, n) in code {
        let a32 = u32::from(a);
        if a32 != end || out.is_empty() {
            out.push(Function {
                entry: u64::from(a),
                name: host_name(tag, u64::from(a)),
                guest_name: None,
                span: 0,
                insts: BTreeMap::new(),
                tables: BTreeMap::new(),
                pads: BTreeSet::new(),
                guesses: BTreeMap::new(),
                entries: BTreeMap::new(),
            });
        }
        end = a32 + u32::from(n.max(1));
        let f = out.last_mut().expect("a function");
        f.span = u64::from(end) - f.entry;
        for k in [u64::from(a), HALF | u64::from(a), OTHER | u64::from(a)] {
            let Some(b) = blocks.get(&(tag, k)) else {
                continue;
            };
            let i = match &b.result {
                Ok(block) => Insn::Lifted { block, raw: b.raw },
                Err(e) => Insn::Failed(e),
            };
            f.insts.insert(k, i);
        }
    }
    out
}

fn emit_unit(tag: UnitTag, banked: bool, fns: &[Function<'_>], image_id: [u8; 32]) -> Unit {
    let symbol = unit_symbol(tag);
    let opts = Options {
        unit_name: unit_dir(tag),
        unit_symbol: symbol.clone(),
        io_map: io_map(banked),
        image_id,
        enter_anywhere: (tag != UnitTag::Entries).then_some(0xFFFF),
        ..Options::default()
    };
    let output = relift_emit::emit(&frontend(banked), fns, &[], &opts);
    Unit {
        tag,
        symbol,
        dir: unit_dir(tag),
        output,
        instructions: fns.iter().map(|f| f.insts.len()).sum(),
        functions: fns.len(),
    }
}

fn entries(banked: bool, image_id: [u8; 32]) -> Unit {
    let fe = frontend(banked);
    let all = [
        IrqEntry::Irq,
        IrqEntry::Firq,
        IrqEntry::Nmi,
        IrqEntry::Reset,
        IrqEntry::Wake,
    ];
    let lifted: Vec<(u64, Result<Block, LiftFailure>)> = all
        .iter()
        .map(|e| (e.addr(), fe.lift(&[0; 5], e.addr())))
        .collect();
    let fns: Vec<Function<'_>> = lifted
        .iter()
        .map(|(pc, r)| Function {
            entry: *pc,
            name: host_name(UnitTag::Entries, *pc),
            guest_name: None,
            span: 1,
            insts: std::iter::once((
                *pc,
                match r {
                    Ok(block) => Insn::Lifted { block, raw: 0 },
                    Err(e) => Insn::Failed(e),
                },
            ))
            .collect(),
            tables: BTreeMap::new(),
            pads: BTreeSet::new(),
            guesses: BTreeMap::new(),
            entries: BTreeMap::new(),
        })
        .collect();
    emit_unit(UnitTag::Entries, banked, &fns, image_id)
}

/// Lifts the instructions `report` found in `img` into units; `image_id`
/// identifies the image set to the runtime.
#[must_use]
pub fn lift(img: &Image, report: &Report, image_id: [u8; 32]) -> Lifted {
    let banked = img.banked();
    let mut blocks = Blocks::new();
    let mut unlifted = Vec::new();
    let mut runs: BTreeMap<UnitTag, Vec<(u16, u8)>> = BTreeMap::new();
    for (&loc, &len) in &report.instructions {
        let tag = tag_of(loc);
        let bytes = code_bytes(img, report, loc);
        let mut keys = vec![u64::from(loc.addr)];
        let mut at = 0;
        while at < keys.len() {
            let key = keys[at];
            at += 1;
            let r = lift_at(&bytes, key, banked);
            let (result, next) = match r {
                Ok(f) => {
                    let n = if key & !0xFFFF == 0 {
                        continuations(&f.block)
                    } else {
                        Vec::new()
                    };
                    (Ok(f.block), n)
                }
                Err(e) => {
                    let f = failure(&bytes, e);
                    unlifted.push(Unlifted {
                        at: loc,
                        failure: f.clone(),
                    });
                    (Err(f), Vec::new())
                }
            };
            for k in next {
                if !keys.contains(&k) {
                    keys.push(k);
                }
            }
            blocks.insert(
                (tag, key),
                Lifted1 {
                    result,
                    raw: raw(&bytes),
                },
            );
        }
        runs.entry(tag).or_default().push((loc.addr, len));
    }
    let mut units = vec![entries(banked, image_id)];
    for (tag, code) in &runs {
        let fns = functions(*tag, &blocks, code);
        units.push(emit_unit(*tag, banked, &fns, image_id));
    }
    let mut cartridge: Vec<Loc> = img.entries.clone();
    cartridge.sort();
    Lifted {
        units,
        unlifted,
        entry_points: EntryPoints {
            cartridge,
            system: img.vectors,
            ram_vectors: report.ram_vectors.clone(),
        },
        external: report.external.clone(),
        function_entries: report.functions.clone(),
    }
}

pub use relift_guest::Entry;

/// What the program file needs besides the lifted units.
#[derive(Clone, Copy, Debug)]
pub struct Program<'a> {
    /// The title, for the window and reports.
    pub title: &'a str,
    /// Whether the cartridge is two PB6 banks.
    pub banked: bool,
    /// Whether the user supplied a system ROM.
    pub system: bool,
    /// How the program enters.
    pub entry: Entry,
}

/// `rom.c`: the cartridge image and, when the user supplied one, the
/// system ROM, as constant data.
#[must_use]
pub fn rom_c(cart: &[u8], system: Option<&[u8]>) -> String {
    use std::fmt::Write as _;
    let mut t = relift_guest::blob::blob_c("rl_vectrex_rom", "c/rom.bin", cart);
    if let Some(s) = system {
        t.push_str(&relift_guest::blob::blob_c(
            "rl_vectrex_sys",
            "c/system.bin",
            s,
        ));
    }
    t.push_str("#include <stddef.h>\nextern const size_t rl_vectrex_rom_len;\n");
    let _ = writeln!(t, "const size_t rl_vectrex_rom_len = {}u;", cart.len());
    t
}

/// `program.c`: the unit table, the entry points, the RAM code to check and
/// the system ROM transfers the build found, and `main`.
#[must_use]
pub fn program_c(p: &Program<'_>, l: &Lifted, report: &Report) -> String {
    use std::fmt::Write as _;
    let mut s = String::from(
        "#include <stddef.h>\n#include <stdint.h>\n#include <string.h>\n#include <relift/finish.h>\n#include \"vectrexmain.h\"\n",
    );
    for u in &l.units {
        let _ = writeln!(s, "extern const rl_unit {};", u.symbol);
    }
    s.push_str("extern const uint8_t rl_vectrex_rom[];\nextern const size_t rl_vectrex_rom_len;\n");
    if p.system {
        s.push_str("extern const uint8_t rl_vectrex_sys[];\n");
    }
    let registered = |u: &&Unit| !(p.banked && matches!(u.tag, UnitTag::Bank(_)));
    let regs: Vec<&Unit> = l.units.iter().filter(registered).collect();
    let banks: Vec<(u8, &Unit)> = l
        .units
        .iter()
        .filter_map(|u| match u.tag {
            UnitTag::Bank(b) if p.banked => Some((b, u)),
            _ => None,
        })
        .collect();
    s.push_str("static const rl_unit *const units[] = {\n");
    for u in &regs {
        let _ = writeln!(s, "    &{},", u.symbol);
    }
    s.push_str("};\nstatic const rl_vectrex_banked banked[] = {\n");
    for (b, u) in &banks {
        let _ = writeln!(s, "    {{{b}u, &{}}},", u.symbol);
    }
    if banks.is_empty() {
        s.push_str("    {0u, NULL},\n");
    }
    s.push_str("};\nstatic const rl_vectrex_entry entries[] = {\n");
    for e in &l.entry_points.cartridge {
        let _ = writeln!(s, "    {{{}u, 0x{:04x}u}},", e.bank, e.addr);
    }
    if l.entry_points.cartridge.is_empty() {
        s.push_str("    {0u, 0u},\n");
    }
    s.push_str("};\nstatic const rl_vectrex_ram_code ram_code[] = {\n");
    for (a, bytes) in &report.ram_code {
        let n = bytes.len().min(5);
        let list: Vec<String> = bytes.iter().take(5).map(|b| format!("0x{b:02x}")).collect();
        let _ = writeln!(s, "    {{0x{a:04x}u, {n}u, {{{}}}}},", list.join(", "));
    }
    if report.ram_code.is_empty() {
        s.push_str("    {0u, 0u, {0}},\n");
    }
    s.push_str("};\nstatic const uint16_t external[] = {\n");
    for t in l.external.keys() {
        let _ = writeln!(s, "    0x{t:04x}u,");
    }
    if l.external.is_empty() {
        s.push_str("    0u,\n");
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
    let _ = write!(
        s,
        "    rl_vectrex_program prog = {{ {}, {}, rl_vectrex_rom, rl_vectrex_rom_len, units, {}u, banked, {}u, entries, {}u, ram_code, {}u, external, {}u }};\n    return rl_finish_main(rl_vectrex_main(&prog, argc, argv));\n}}\n",
        relift_guest::c_string(p.title),
        if p.system { "rl_vectrex_sys" } else { "NULL" },
        regs.len(),
        banks.len(),
        l.entry_points.cartridge.len(),
        report.ram_code.len(),
        l.external.len(),
    );
    s
}
