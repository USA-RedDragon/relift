//! A cartridge's code as lifted units and the program file that runs it.
//!
//! Every instruction discovery found is lifted at the address the CPU
//! fetches it from (the ROM window or a mirror of it) into the cartridge
//! unit, each one a dispatch entry, so a transfer to any instruction found
//! finds lifted code. The entry blocks (the sixteen interrupt levels, the
//! NMI, the fatal entry of each exception code and the address trap) are a
//! unit of their own. Nothing is interpreted: a transfer to anything else
//! stops with the runtime's stop report.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

use relift_cpu_v810::{Entry, entry};
use relift_emit::{Function, Insn, Options, Output};
use relift_guest::{Frontend, LiftFailure};
use relift_ir::Block;
use relift_vb_analyze::Image;

use crate::frontend::Vb;

/// The code a unit holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum UnitTag {
    /// The entry blocks.
    Entries,
    /// The cartridge.
    Cart,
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
    pub at: u32,
    /// Why.
    pub failure: LiftFailure,
}

/// Everything a cartridge lifts to.
#[derive(Clone, Debug)]
pub struct Lifted {
    /// The entry blocks.
    pub entries: Unit,
    /// The cartridge unit, when any code was found.
    pub cart: Option<Unit>,
    /// Instructions that did not lift.
    pub unlifted: Vec<Unlifted>,
}

impl Lifted {
    /// The units in registration order.
    pub fn units(&self) -> impl Iterator<Item = &Unit> {
        std::iter::once(&self.entries).chain(self.cart.as_ref())
    }
}

/// The exception codes whose fatal entry is lifted: the floating-point
/// exceptions, divide by zero, the illegal instruction, the 32 traps and
/// the address trap.
#[must_use]
pub fn fatal_codes() -> Vec<u16> {
    let mut v = vec![0xFF60, 0xFF64, 0xFF68, 0xFF70, 0xFF80, 0xFF90];
    v.extend(0xFFA0..=0xFFBF);
    v.push(0xFFC0);
    v
}

/// The guest addresses of every entry block.
#[must_use]
pub fn entry_addrs() -> Vec<u64> {
    let mut v: Vec<u64> = (0..16).map(|l| entry(Entry::Interrupt, l)).collect();
    v.push(entry(Entry::Nmi, 0));
    v.extend(fatal_codes().into_iter().map(|c| entry(Entry::Fatal, c)));
    v.push(entry(Entry::AddressTrap, 0));
    v
}

/// The host name of the function that starts at `addr` in `tag`.
#[must_use]
pub fn host_name(tag: UnitTag, addr: u64) -> String {
    match tag {
        UnitTag::Entries => format!("vb_entry_{:x}", addr & 0xF_FFFF),
        UnitTag::Cart => format!("vb_c_{addr:08x}"),
    }
}

fn unit_dir(tag: UnitTag) -> &'static str {
    match tag {
        UnitTag::Entries => "entries",
        UnitTag::Cart => "cart",
    }
}

/// The C symbol of the unit of `tag`.
#[must_use]
pub fn unit_symbol(tag: UnitTag) -> String {
    format!("rl_unit_vb_{}", unit_dir(tag))
}

type Blocks = BTreeMap<u64, (Result<Block, LiftFailure>, u64)>;

fn raw(bytes: &[u8]) -> u64 {
    let h0 = u64::from(u16::from_le_bytes([bytes[0], bytes[1]]));
    let h1 = u64::from(u16::from_le_bytes([bytes[2], bytes[3]]));
    (h0 << 16) | h1
}

fn insn<'a>(r: &'a (Result<Block, LiftFailure>, u64)) -> Insn<'a> {
    match &r.0 {
        Ok(block) => Insn::Lifted { block, raw: r.1 },
        Err(e) => Insn::Failed(e),
    }
}

fn functions<'a>(blocks: &'a Blocks, lens: &BTreeMap<u32, u8>) -> Vec<Function<'a>> {
    let mut out: Vec<Function<'a>> = Vec::new();
    let mut end: u64 = u64::MAX;
    for (&a, &n) in lens {
        let a64 = u64::from(a);
        if a64 != end || out.is_empty() {
            out.push(Function {
                entry: a64,
                name: host_name(UnitTag::Cart, a64),
                guest_name: None,
                span: 0,
                insts: BTreeMap::new(),
                tables: BTreeMap::new(),
                pads: BTreeSet::new(),
                guesses: BTreeMap::new(),
                entries: BTreeMap::new(),
            });
        }
        end = a64 + u64::from(n.max(2));
        let f = out.last_mut().expect("a function");
        f.span = end - f.entry;
        if let Some(r) = blocks.get(&a64) {
            f.insts.insert(a64, insn(r));
        }
    }
    out
}

fn emit_unit(tag: UnitTag, fe: &Vb, fns: &[Function<'_>], image_id: [u8; 32]) -> Unit {
    let symbol = unit_symbol(tag);
    let opts = Options {
        unit_name: unit_dir(tag).into(),
        unit_symbol: symbol.clone(),
        io_map: relift_vb_analyze::io_map(),
        image_id,
        enter_anywhere: (tag == UnitTag::Cart).then_some(0xFFFF_FFFF),
        ..Options::default()
    };
    let output = relift_emit::emit(fe, fns, &[], &opts);
    Unit {
        tag,
        symbol,
        dir: unit_dir(tag).into(),
        output,
        instructions: fns.iter().map(|f| f.insts.len()).sum(),
    }
}

fn entries(image_id: [u8; 32]) -> Unit {
    let fe = Vb::new();
    let blocks: Blocks = entry_addrs()
        .into_iter()
        .map(|pc| (pc, (fe.lift(&[0; 4], pc), 0)))
        .collect();
    let fns: Vec<Function<'_>> = blocks
        .iter()
        .map(|(&pc, r)| Function {
            entry: pc,
            name: host_name(UnitTag::Entries, pc),
            guest_name: None,
            span: 1,
            insts: std::iter::once((pc, insn(r))).collect(),
            tables: BTreeMap::new(),
            pads: BTreeSet::new(),
            guesses: BTreeMap::new(),
            entries: BTreeMap::new(),
        })
        .collect();
    emit_unit(UnitTag::Entries, &fe, &fns, image_id)
}

/// Lifts the instructions `code` (address and length, as discovery found
/// them) of the cartridge image `rom`; `image_id` identifies the image to
/// the runtime.
#[must_use]
pub fn lift(rom: &[u8], code: &BTreeMap<u32, u8>, image_id: [u8; 32]) -> Lifted {
    let img = Image::new(rom);
    let fe = Vb::new();
    let mut blocks = Blocks::new();
    let mut lens = BTreeMap::new();
    let mut unlifted = Vec::new();
    for (&a, &n) in code {
        let Some(bytes) = img.fetch(a) else {
            continue;
        };
        let r = fe.lift(&bytes, u64::from(a));
        if let Err(e) = &r {
            unlifted.push(Unlifted {
                at: a,
                failure: e.clone(),
            });
        }
        blocks.insert(u64::from(a), (r, raw(&bytes)));
        lens.insert(a, n);
    }
    let cart = (!lens.is_empty())
        .then(|| emit_unit(UnitTag::Cart, &fe, &functions(&blocks, &lens), image_id));
    Lifted {
        entries: entries(image_id),
        cart,
        unlifted,
    }
}

/// `rom.c`: the image as `rl_vb_rom` and its length `rl_vb_rom_len`.
#[must_use]
pub fn rom_c(rom: &[u8]) -> String {
    let mut s =
        String::from("#include <stddef.h>\n#include <stdint.h>\nconst uint8_t rl_vb_rom[] = {\n");
    for chunk in rom.chunks(32) {
        let line: Vec<String> = chunk.iter().map(|b| format!("{b:#04x}")).collect();
        let _ = writeln!(s, "    {},", line.join(","));
    }
    let _ = writeln!(s, "}};\nconst size_t rl_vb_rom_len = {}u;", rom.len());
    s
}

/// `program.c`: the unit table and `main`, which answers `--relift-info`
/// with the build's self-description (`relift_info_main`, from the info
/// file of the build) and otherwise runs the headless main of
/// `runtime/guests/vb` (`rl_vb_main`).
#[must_use]
pub fn program_c(title: &str, l: &Lifted) -> String {
    let mut s = String::from(
        "#include <stddef.h>\n#include <stdint.h>\n#include <string.h>\n#include <relift/finish.h>\n#include \"vbrun.h\"\n",
    );
    for u in l.units() {
        let _ = writeln!(s, "extern const rl_unit {};", u.symbol);
    }
    s.push_str("extern const uint8_t rl_vb_rom[];\nextern const size_t rl_vb_rom_len;\n");
    s.push_str("static const rl_unit *const units[] = {\n");
    for u in l.units() {
        let _ = writeln!(s, "    &{},", u.symbol);
    }
    s.push_str("};\nRL_TEXT_BOUNDS_DEFINE()\nextern int relift_info_main(void);\n");
    let _ = write!(
        s,
        "int main(int argc, char **argv)\n{{\n    if (argc > 1 && strcmp(argv[1], \"--relift-info\") == 0)\n        return rl_finish_main(relift_info_main());\n    rl_vb_program prog = {{ {}, rl_vb_rom, rl_vb_rom_len, units, {}u }};\n    return rl_finish_main(rl_vb_main(&prog, argc, argv));\n}}\n",
        relift_guest::c_string(title),
        l.units().count()
    );
    s
}
