//! A cartridge's code as lifted units and the program files that run it.
//!
//! Each flash chip's code is one unit, registered for dispatch at its own
//! addresses, so a transfer to any instruction found finds lifted code.
//! The 64 interrupt entry blocks are a unit of their own. Code in work RAM
//! is lifted from the bytes found there, in groups that hold one form of
//! the code at each address; those units are not registered, and dispatch
//! and the sync points of their code compare the bytes in RAM with those of
//! the group. Transfers into the BIOS area reach the runtime's C functions
//! of the BIOS (`runtime/guests/ngp/run/bios.c`), so nothing there is
//! lifted. Every instruction of a unit is a dispatch entry.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

use relift_cpu_tlcs900h::{ENTRIES, ENTRY, HALF};
use relift_emit::{Function, Insn, Options, Output};
use relift_guest::{Frontend, LiftFailure};
use relift_ir::{Block, Next};
use relift_ngp_analyze::{CART0, CART1, CHIP, CodeSrc, Image, Loc};

use crate::frontend::Ngp;

pub use relift_guest::Entry;

/// The most bytes of one instruction.
pub const INSN_MAX: usize = 12;

/// The code a unit holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum UnitTag {
    /// The interrupt entry blocks.
    Entries,
    /// A flash chip (0 at 0x200000, 1 at 0x800000).
    Cart(u8),
    /// A group of code in work RAM.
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

/// Everything a cartridge lifts to.
#[derive(Clone, Debug)]
pub struct Lifted {
    /// The interrupt entry blocks.
    pub entries: Unit,
    /// The cartridge and RAM units.
    pub units: Vec<Unit>,
    /// The instructions of each RAM group as (address, bytes), sorted.
    pub ram_groups: Vec<Vec<(u32, Vec<u8>)>>,
    /// Instructions that did not lift.
    pub unlifted: Vec<Unlifted>,
}

/// The instructions a build lifts, as discovery found them.
pub type Code = BTreeMap<Loc, u8>;

/// What the program file needs besides the units.
#[derive(Clone, Debug)]
pub struct Program<'a> {
    /// The title, for the window and reports.
    pub title: &'a str,
    /// Run as a Pocket Color.
    pub color: bool,
    /// How the program enters.
    pub entry: Entry,
}

/// The host name of the function that starts at `addr` in `tag`.
#[must_use]
pub fn host_name(tag: UnitTag, addr: u64) -> String {
    match tag {
        UnitTag::Entries => format!("ngp_entry_{}", addr & 0x3F),
        UnitTag::Cart(c) => format!("ngp_c{c}_{:06x}", addr & 0xFF_FFFF),
        UnitTag::Ram(g) => format!("ngp_r{g}_{:04x}", addr & 0xFF_FFFF),
    }
}

/// The C symbol of the unit of `tag`.
#[must_use]
pub fn unit_symbol(tag: UnitTag) -> String {
    format!("rl_unit_ngp_{}", unit_dir(tag))
}

fn unit_dir(tag: UnitTag) -> String {
    match tag {
        UnitTag::Entries => "entries".into(),
        UnitTag::Cart(c) => format!("cart{c}"),
        UnitTag::Ram(g) => format!("r{g}"),
    }
}

type Blocks = BTreeMap<u64, (Result<Block, LiftFailure>, u64)>;

fn raw(bytes: &[u8]) -> u64 {
    bytes
        .iter()
        .take(4)
        .fold(0u64, |acc, b| (acc << 8) | u64::from(*b))
}

fn lift_one(fe: &Ngp, bytes: &[u8], pc: u64, blocks: &mut Blocks) {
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

fn functions<'a>(tag: UnitTag, blocks: &'a Blocks, lens: &BTreeMap<u32, u8>) -> Vec<Function<'a>> {
    let mut out: Vec<Function<'a>> = Vec::new();
    let mut end = u32::MAX;
    for (&a, &n) in lens {
        if a != end || out.is_empty() {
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

fn emit_unit(tag: UnitTag, fe: &Ngp, fns: &[Function<'_>], image_id: [u8; 32]) -> Unit {
    let symbol = unit_symbol(tag);
    let opts = Options {
        unit_name: unit_dir(tag),
        unit_symbol: symbol.clone(),
        io_map: relift_ngp_analyze::io_map(),
        image_id,
        enter_anywhere: (tag != UnitTag::Entries).then_some(0xFF_FFFF),
        ..Options::default()
    };
    let output = relift_emit::emit(fe, fns, &[], &opts);
    Unit {
        tag,
        symbol,
        dir: unit_dir(tag),
        output,
        instructions: fns.iter().map(|f| f.insts.len()).sum(),
    }
}

fn entries(image_id: [u8; 32]) -> Unit {
    let fe = Ngp::cart();
    let mut blocks = Blocks::new();
    for n in 0..u64::from(ENTRIES) {
        blocks.insert(ENTRY + n, (fe.lift(&[0; INSN_MAX], ENTRY + n), 0));
    }
    let fns: Vec<Function<'_>> = blocks
        .iter()
        .map(|(&pc, (r, raw))| Function {
            entry: pc,
            name: host_name(UnitTag::Entries, pc - ENTRY),
            guest_name: None,
            span: 1,
            insts: std::iter::once((
                pc,
                match r {
                    Ok(block) => Insn::Lifted { block, raw: *raw },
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
    emit_unit(UnitTag::Entries, &fe, &fns, image_id)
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

/// Lifts the instructions of `code` in the cartridge image `rom` into
/// units; `image_id` identifies the image to the runtime.
#[must_use]
pub fn lift(rom: &[u8], code: &Code, image_id: [u8; 32]) -> Lifted {
    let img = Image::new(rom);
    let mut chips: BTreeMap<u8, BTreeMap<u32, u8>> = BTreeMap::new();
    let mut ram_at: BTreeMap<u32, Vec<Vec<u8>>> = BTreeMap::new();
    for (l, &n) in code {
        match &l.src {
            CodeSrc::Rom if img.rom_offset(l.addr).is_some() => {
                let chip = u8::from(l.addr >= CART1);
                chips.entry(chip).or_default().insert(l.addr, n);
            }
            CodeSrc::Ram { bytes } if Image::in_ram(l.addr) && !bytes.is_empty() => {
                let forms = ram_at.entry(l.addr).or_default();
                if !forms.contains(bytes) {
                    forms.push(bytes.clone());
                }
            }
            _ => {}
        }
    }
    let mut groups: Vec<BTreeMap<u32, Vec<u8>>> = Vec::new();
    for (addr, forms) in ram_at {
        for (k, b) in forms.into_iter().enumerate() {
            if groups.len() <= k {
                groups.resize_with(k + 1, BTreeMap::new);
            }
            groups[k].insert(addr, b);
        }
    }
    let mut unlifted = Vec::new();
    let mut units = Vec::new();
    for (&chip, lens) in &chips {
        let tag = UnitTag::Cart(chip);
        let fe = Ngp::cart();
        let mut blocks = Blocks::new();
        for &a in lens.keys() {
            let bytes: Vec<u8> = (0..INSN_MAX as u32)
                .map(|i| img.fixed(a + i).unwrap_or(0xFF))
                .collect();
            lift_one(&fe, &bytes, u64::from(a), &mut blocks);
        }
        collect_failures(&blocks, Loc::rom, &mut unlifted);
        units.push(emit_unit(
            tag,
            &fe,
            &functions(tag, &blocks, lens),
            image_id,
        ));
    }
    let mut ram_groups = Vec::new();
    for (g, insns) in groups.iter().enumerate() {
        let tag = UnitTag::Ram(g as u32);
        let fe = Ngp::ram(g as u32);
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
        units.push(emit_unit(
            tag,
            &fe,
            &functions(tag, &blocks, &lens),
            image_id,
        ));
        ram_groups.push(insns.iter().map(|(a, b)| (*a, b.clone())).collect());
    }
    let _ = (CART0, CHIP);
    Lifted {
        entries: entries(image_id),
        units,
        ram_groups,
        unlifted,
    }
}

/// `rom.c`: the image as the blob `rl_ngp_rom` (its bytes in `c/rom.bin`).
#[must_use]
pub fn rom_c(rom: &[u8]) -> String {
    let mut t = relift_guest::blob::blob_c("rl_ngp_rom", "c/rom.bin", rom);
    t.push_str("#include <stddef.h>\nextern const size_t rl_ngp_rom_len;\n");
    let _ = writeln!(t, "const size_t rl_ngp_rom_len = {}u;", rom.len());
    t
}

/// `program.c`: the unit tables and `main`.
#[must_use]
pub fn program_c(p: &Program<'_>, l: &Lifted) -> String {
    let mut s = String::from(
        "#include <stddef.h>\n#include <stdint.h>\n#include <string.h>\n#include <relift/finish.h>\n#include \"ngpmain.h\"\n",
    );
    for u in std::iter::once(&l.entries).chain(&l.units) {
        let _ = writeln!(s, "extern const rl_unit {};", u.symbol);
    }
    s.push_str("extern const uint8_t rl_ngp_rom[];\nextern const size_t rl_ngp_rom_len;\n");
    s.push_str("static const rl_unit *const units[] = {\n");
    let _ = writeln!(s, "    &{},", l.entries.symbol);
    let mut count = 1;
    for u in &l.units {
        if matches!(u.tag, UnitTag::Cart(_)) {
            let _ = writeln!(s, "    &{},", u.symbol);
            count += 1;
        }
    }
    s.push_str("};\n");
    for (g, insns) in l.ram_groups.iter().enumerate() {
        let _ = writeln!(s, "static const rl_ngp_ram_insn ram{g}[] = {{");
        for (a, b) in insns {
            let bytes: Vec<String> = b.iter().map(|x| format!("{x:#04x}")).collect();
            let _ = writeln!(
                s,
                "    {{ {a:#08x}u, {}u, {{ {} }} }},",
                b.len(),
                bytes.join(", ")
            );
        }
        s.push_str("};\n");
    }
    s.push_str("static const rl_ngp_ram_group rams[] = {\n");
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
        "    rl_ngp_program prog = {{ {}, rl_ngp_rom, rl_ngp_rom_len, {}, units, {count}u, rams, {}u }};\n    return rl_finish_main(rl_ngp_main(&prog, argc, argv));\n}}\n",
        relift_guest::c_string(p.title),
        if p.color { "true" } else { "false" },
        l.ram_groups.len(),
    );
    s
}
