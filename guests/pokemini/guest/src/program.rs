//! A cartridge's code as lifted units and the program file that runs it.
//!
//! The cartridge code discovery found is one unit, registered for dispatch
//! at its block addresses ([`relift_cpu_s1c88::block_of`]: the physical
//! address, with the bank-area mark while CB is 0), so a transfer to any
//! instruction found in the bank it was found in finds lifted code; the
//! taken half of a conditional call or of `DIV` is a block of its own at
//! the instruction's address plus [`HALF`]. The 128 exception entry blocks
//! are a unit of their own. Code in RAM is lifted from the bytes found
//! there, in groups that hold one form of the code at each address; those
//! units are not registered, and the run layer compares the bytes in RAM
//! with those of a group before it enters the group's code. The BIOS area
//! is the runtime's C, so nothing there is lifted. Every instruction of a
//! unit is a dispatch entry; a transfer anywhere else is a discovery miss,
//! and the runtime stops with a report when one is reached.
//!
//! The program file names `runtime/guests/pokemini/run/pokeminimain.h`:
//! `rl_pokemini_program` (title, image and its length, the registered
//! units and their count, the RAM groups and their count, as
//! `rl_pokemini_ram_group` of `rl_pokemini_ram_insn`) and
//! `rl_pokemini_main`.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

use relift_cpu_s1c88::{ENTRY, HALF, physical};
use relift_emit::{Function, Insn, Options, Output};
use relift_guest::{Frontend, LiftFailure};
use relift_ir::{Block, Exit, Flow, Next};
use relift_pokemini_analyze::{CodeSrc, Image, Loc, bios_vector};

use crate::frontend::{Code, entries as entry_blocks, frontend};

pub use relift_guest::Entry;

/// The most bytes of one instruction.
pub const INSN_MAX: usize = 4;

/// The code a unit holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum UnitTag {
    /// The exception entry blocks.
    Entries,
    /// The cartridge code.
    Cart,
    /// A group of code in RAM.
    Ram(u32),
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
    /// Blocks lifted.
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

/// Everything a cartridge lifts to.
#[derive(Clone, Debug)]
pub struct Lifted {
    /// The exception entry blocks.
    pub entries: Unit,
    /// The cartridge unit.
    pub cart: Unit,
    /// The units of the RAM groups.
    pub rams: Vec<Unit>,
    /// The instructions of each RAM group as (address, bytes), sorted.
    pub ram_groups: Vec<Vec<(u32, Vec<u8>)>>,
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
}

/// The host name of the function that starts at `addr` in `tag`.
#[must_use]
pub fn host_name(tag: UnitTag, addr: u64) -> String {
    match tag {
        UnitTag::Entries => format!("pokemini_entry_{}", addr & 0x7F),
        UnitTag::Cart => format!("pokemini_{:06x}", addr & 0xFF_FFFF),
        UnitTag::Ram(g) => format!("pokemini_r{g}_{:04x}", addr & 0xFF_FFFF),
    }
}

/// The C symbol of the unit of `tag`.
#[must_use]
pub fn unit_symbol(tag: UnitTag) -> String {
    format!("rl_unit_pokemini_{}", unit_dir(tag))
}

fn unit_dir(tag: UnitTag) -> String {
    match tag {
        UnitTag::Entries => "entries".into(),
        UnitTag::Cart => "cart".into(),
        UnitTag::Ram(g) => format!("r{g}"),
    }
}

type Blocks = BTreeMap<u64, (Result<Block, LiftFailure>, u64)>;

fn raw(bytes: &[u8]) -> u64 {
    bytes
        .iter()
        .take(INSN_MAX)
        .fold(0u64, |acc, b| (acc << 8) | u64::from(*b))
}

const BIOS_VECTOR_BASE: u64 = 0x300_0000;

fn stop_at_bios_vector(mut block: Block) -> Block {
    if let Some(vector) = bios_vector(&block) {
        block.insts.clear();
        block.exit = Exit {
            next: Next::Const(BIOS_VECTOR_BASE + vector),
            flow: Flow::Jump,
        };
    }
    block
}

fn lift_one(fe: &dyn Frontend, bytes: &[u8], pc: u64, blocks: &mut Blocks) {
    let r = fe.lift(bytes, pc).map(stop_at_bios_vector);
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
        blocks.insert(
            half,
            (fe.lift(bytes, half).map(stop_at_bios_vector), raw(bytes)),
        );
    }
}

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

fn functions<'a>(tag: UnitTag, blocks: &'a Blocks, lens: &BTreeMap<u32, u8>) -> Vec<Function<'a>> {
    let mut out: Vec<Function<'a>> = Vec::new();
    let mut end = u32::MAX;
    for (&a, &n) in lens {
        if a != end || out.is_empty() {
            out.push(new_function(u64::from(a), host_name(tag, u64::from(a))));
        }
        end = a + u32::from(n.max(1));
        let f = out.last_mut().expect("a function");
        f.span = u64::from(end) - f.entry;
        for key in [u64::from(a), u64::from(a) | HALF] {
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
        io_map: relift_pokemini_analyze::io_map(),
        image_id,
        enter_anywhere: (tag != UnitTag::Entries).then_some(0xFF_FFFF),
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
    let blocks: Blocks = entry_blocks()
        .into_iter()
        .map(|pc| (pc, (fe.lift(&[0; INSN_MAX], pc), 0)))
        .collect();
    let fns: Vec<Function<'_>> = blocks
        .iter()
        .map(|(&pc, (r, raw))| {
            let mut f = new_function(pc, host_name(UnitTag::Entries, pc - ENTRY));
            f.span = 1;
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
    emit_unit(UnitTag::Entries, &fns, image_id)
}

fn collect_failures(blocks: &Blocks, loc: impl Fn(u32) -> Loc, out: &mut Vec<Unlifted>) {
    for (&pc, (r, _)) in blocks {
        if let Err(e) = r {
            out.push(Unlifted {
                at: loc((pc & 0xFF_FFFF) as u32),
                failure: e.clone(),
            });
        }
    }
}

/// The forms of the code in RAM, as groups of (address, bytes) with one
/// form of each address in a group.
fn ram_groups(code: &Code) -> Vec<BTreeMap<u32, Vec<u8>>> {
    let mut at: BTreeMap<u32, Vec<Vec<u8>>> = BTreeMap::new();
    for l in code.keys() {
        if let CodeSrc::Ram { bytes } = &l.src
            && !bytes.is_empty()
        {
            let forms = at.entry(l.addr).or_default();
            if !forms.contains(bytes) {
                forms.push(bytes.clone());
            }
        }
    }
    let mut groups: Vec<BTreeMap<u32, Vec<u8>>> = Vec::new();
    for (addr, forms) in at {
        for (k, b) in forms.into_iter().enumerate() {
            if groups.len() <= k {
                groups.resize_with(k + 1, BTreeMap::new);
            }
            groups[k].insert(addr, b);
        }
    }
    groups
}

/// Lifts the instructions of `code` in the cartridge image `rom` into
/// units; `image_id` identifies the image to the runtime.
#[must_use]
pub fn lift(rom: &[u8], code: &Code, image_id: [u8; 32]) -> Lifted {
    let img = Image::new(rom);
    let fe = frontend();
    let mut unlifted = Vec::new();
    let mut lens: BTreeMap<u32, u8> = BTreeMap::new();
    let mut blocks = Blocks::new();
    for (l, &n) in code {
        if l.src != CodeSrc::Rom || img.rom_offset(physical(u64::from(l.addr))).is_none() {
            continue;
        }
        let p = physical(u64::from(l.addr));
        let bytes: Vec<u8> = (0..INSN_MAX as u32)
            .map(|i| img.fixed(p + i).unwrap_or(0xFF))
            .collect();
        lift_one(&fe, &bytes, u64::from(l.addr), &mut blocks);
        lens.insert(l.addr, n);
    }
    collect_failures(&blocks, Loc::rom, &mut unlifted);
    let cart = emit_unit(
        UnitTag::Cart,
        &functions(UnitTag::Cart, &blocks, &lens),
        image_id,
    );
    let mut rams = Vec::new();
    let mut groups_out = Vec::new();
    for (g, insns) in ram_groups(code).iter().enumerate() {
        let tag = UnitTag::Ram(g as u32);
        let mut blocks = Blocks::new();
        let mut lens = BTreeMap::new();
        for (&a, b) in insns {
            let mut bytes = b.clone();
            bytes.resize(INSN_MAX, 0);
            lift_one(&fe, &bytes, u64::from(a), &mut blocks);
            lens.insert(a, b.len() as u8);
        }
        collect_failures(
            &blocks,
            |pc| Loc {
                addr: pc,
                src: CodeSrc::Ram {
                    bytes: insns.get(&pc).cloned().unwrap_or_default(),
                },
            },
            &mut unlifted,
        );
        rams.push(emit_unit(tag, &functions(tag, &blocks, &lens), image_id));
        groups_out.push(insns.iter().map(|(a, b)| (*a, b.clone())).collect());
    }
    Lifted {
        entries: entries(image_id),
        cart,
        rams,
        ram_groups: groups_out,
        unlifted,
    }
}

/// `rom.c`: the image as the blob `rl_pokemini_rom` (its bytes in
/// `c/rom.bin`).
#[must_use]
pub fn rom_c(rom: &[u8]) -> String {
    let mut t = relift_guest::blob::blob_c("rl_pokemini_rom", "c/rom.bin", rom);
    t.push_str("#include <stddef.h>\nextern const size_t rl_pokemini_rom_len;\n");
    let _ = writeln!(t, "const size_t rl_pokemini_rom_len = {}u;", rom.len());
    t
}

/// `program.c`: the unit tables, the RAM groups and `main`.
#[must_use]
pub fn program_c(p: &Program<'_>, l: &Lifted) -> String {
    let mut s = String::from(
        "#include <stddef.h>\n#include <stdint.h>\n#include <string.h>\n#include <relift/finish.h>\n#include \"pokeminimain.h\"\n",
    );
    for u in [&l.entries, &l.cart].into_iter().chain(&l.rams) {
        let _ = writeln!(s, "extern const rl_unit {};", u.symbol);
    }
    s.push_str(
        "extern const uint8_t rl_pokemini_rom[];\nextern const size_t rl_pokemini_rom_len;\n",
    );
    let _ = writeln!(
        s,
        "static const rl_unit *const units[] = {{\n    &{},\n    &{},\n}};",
        l.entries.symbol, l.cart.symbol
    );
    for (g, insns) in l.ram_groups.iter().enumerate() {
        let _ = writeln!(s, "static const rl_pokemini_ram_insn ram{g}[] = {{");
        for (a, b) in insns {
            let bytes: Vec<String> = b.iter().map(|x| format!("{x:#04x}")).collect();
            let _ = writeln!(
                s,
                "    {{ {a:#06x}u, {}u, {{ {} }} }},",
                b.len(),
                bytes.join(", ")
            );
        }
        s.push_str("};\n");
    }
    s.push_str("static const rl_pokemini_ram_group rams[] = {\n");
    for (g, insns) in l.ram_groups.iter().enumerate() {
        let _ = writeln!(
            s,
            "    {{ ram{g}, {}u, &{} }},",
            insns.len(),
            unit_symbol(UnitTag::Ram(g as u32))
        );
    }
    if l.ram_groups.is_empty() {
        s.push_str("    { NULL, 0u, NULL },\n");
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
        "    rl_pokemini_program prog = {{ {}, rl_pokemini_rom, rl_pokemini_rom_len, units, 2u, rams, {}u }};\n    return rl_finish_main(rl_pokemini_main(&prog, argc, argv));\n}}\n",
        relift_guest::c_string(p.title),
        l.ram_groups.len(),
    );
    s
}
