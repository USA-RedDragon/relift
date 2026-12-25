//! A console's code as lifted units and the program file that runs them.
//!
//! The instructions discovery found in the BIOS and the cartridge are one
//! unit, registered at their own addresses with every instruction a
//! dispatch entry, so a transfer to any instruction found finds lifted
//! code. The interrupt entry block is a unit of its own. Nothing is lifted
//! from RAM: a transfer there is a discovery miss, and the runtime stops
//! with a report when one is reached.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

use relift_channelf_analyze::{Image, frontend};
use relift_channelf_formats::Board;
use relift_cpu_f8::Entry as IrqEntry;
use relift_emit::{Function, Insn, Options, Output};
use relift_guest::{Frontend, LiftFailure};
use relift_ir::Block;

pub use relift_guest::Entry;

/// The code a unit holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum UnitTag {
    /// The interrupt entry block.
    Entries,
    /// The BIOS and cartridge code.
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
    /// Instructions lifted.
    pub instructions: usize,
}

/// An instruction that did not lift.
#[derive(Clone, Debug)]
pub struct Unlifted {
    /// Where.
    pub at: u16,
    /// Why.
    pub failure: LiftFailure,
}

/// Everything a console's code lifts to.
#[derive(Clone, Debug)]
pub struct Lifted {
    /// The interrupt entry block.
    pub entries: Unit,
    /// The code unit.
    pub code: Unit,
    /// Instructions that did not lift.
    pub unlifted: Vec<Unlifted>,
}

/// The instructions a build lifts: address and length, as discovery
/// found them.
pub type Code = BTreeMap<u16, u8>;

/// What the program file needs besides the units.
#[derive(Clone, Debug)]
pub struct Program<'a> {
    /// The title, for the window and reports.
    pub title: &'a str,
    /// The board.
    pub board: Board,
    /// Run as a PAL console.
    pub pal: bool,
    /// How the program enters.
    pub entry: Entry,
}

/// The host name of the function that starts at `addr` in `tag`.
#[must_use]
pub fn host_name(tag: UnitTag, addr: u64) -> String {
    match tag {
        UnitTag::Entries => format!("channelf_entry_{}", addr & 0xFF),
        UnitTag::Code => format!("channelf_{:04x}", addr & 0xFFFF),
    }
}

/// The C symbol of the unit of `tag`.
#[must_use]
pub fn unit_symbol(tag: UnitTag) -> String {
    format!("rl_unit_channelf_{}", unit_dir(tag))
}

fn unit_dir(tag: UnitTag) -> String {
    match tag {
        UnitTag::Entries => "entries".into(),
        UnitTag::Code => "code".into(),
    }
}

fn raw(bytes: &[u8]) -> u64 {
    bytes
        .iter()
        .take(3)
        .fold(0u64, |acc, b| (acc << 8) | u64::from(*b))
}

type Blocks = BTreeMap<u64, (Result<Block, LiftFailure>, u64)>;

fn functions<'a>(blocks: &'a Blocks, code: &Code) -> Vec<Function<'a>> {
    let mut out: Vec<Function<'a>> = Vec::new();
    let mut end = u32::MAX;
    for (&a, &n) in code {
        let a32 = u32::from(a);
        if a32 != end || out.is_empty() {
            out.push(Function {
                entry: u64::from(a),
                name: host_name(UnitTag::Code, u64::from(a)),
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
        if let Some((r, raw)) = blocks.get(&u64::from(a)) {
            let i = match r {
                Ok(block) => Insn::Lifted { block, raw: *raw },
                Err(e) => Insn::Failed(e),
            };
            f.insts.insert(u64::from(a), i);
        }
    }
    out
}

fn emit_unit(tag: UnitTag, board: Board, fns: &[Function<'_>], image_id: [u8; 32]) -> Unit {
    let symbol = unit_symbol(tag);
    let opts = Options {
        unit_name: unit_dir(tag),
        unit_symbol: symbol.clone(),
        io_map: relift_channelf_analyze::io_map(board),
        image_id,
        enter_anywhere: (tag == UnitTag::Code).then_some(0xFFFF),
        ..Options::default()
    };
    let output = relift_emit::emit(&frontend(board), fns, &[], &opts);
    Unit {
        tag,
        symbol,
        dir: unit_dir(tag),
        output,
        instructions: fns.iter().map(|f| f.insts.len()).sum(),
    }
}

fn entries(board: Board, image_id: [u8; 32]) -> Unit {
    let fe = frontend(board);
    let pc = IrqEntry::Interrupt.addr();
    let r = fe.lift(&[0; 3], pc);
    let f = Function {
        entry: pc,
        name: host_name(UnitTag::Entries, 0),
        guest_name: None,
        span: 1,
        insts: std::iter::once((
            pc,
            match &r {
                Ok(block) => Insn::Lifted { block, raw: 0 },
                Err(e) => Insn::Failed(e),
            },
        ))
        .collect(),
        tables: BTreeMap::new(),
        pads: BTreeSet::new(),
        guesses: BTreeMap::new(),
        entries: BTreeMap::new(),
    };
    emit_unit(UnitTag::Entries, board, &[f], image_id)
}

/// Lifts the instructions of `code` in `img` into units; `image_id`
/// identifies the image set to the runtime.
#[must_use]
pub fn lift(img: &Image, code: &Code, image_id: [u8; 32]) -> Lifted {
    let fe = frontend(img.board);
    let mut blocks = Blocks::new();
    let mut unlifted = Vec::new();
    for &a in code.keys() {
        let bytes = img.window(a);
        let r = fe.lift(&bytes, u64::from(a));
        if let Err(e) = &r {
            unlifted.push(Unlifted {
                at: a,
                failure: e.clone(),
            });
        }
        blocks.insert(u64::from(a), (r, raw(&bytes)));
    }
    let code_unit = emit_unit(
        UnitTag::Code,
        img.board,
        &functions(&blocks, code),
        image_id,
    );
    Lifted {
        entries: entries(img.board, image_id),
        code: code_unit,
        unlifted,
    }
}

/// `rom.c`: the BIOS and the cartridge image as the blobs
/// `rl_channelf_bios` and `rl_channelf_rom` (their bytes in `c/bios.bin`
/// and `c/rom.bin`).
#[must_use]
pub fn rom_c(bios: &[u8], rom: &[u8]) -> String {
    let mut t = relift_guest::blob::blob_c("rl_channelf_bios", "c/bios.bin", bios);
    t.push_str(&relift_guest::blob::blob_c(
        "rl_channelf_rom",
        "c/rom.bin",
        rom,
    ));
    t.push_str("#include <stddef.h>\nextern const size_t rl_channelf_bios_len;\nextern const size_t rl_channelf_rom_len;\n");
    let _ = writeln!(t, "const size_t rl_channelf_bios_len = {}u;", bios.len());
    let _ = writeln!(t, "const size_t rl_channelf_rom_len = {}u;", rom.len());
    t
}

/// The runtime's name of `board` (`channelf_board` in `cart.h`).
#[must_use]
pub fn board_c(board: Board) -> &'static str {
    match board {
        Board::Rom => "CHANNELF_BOARD_ROM",
        Board::Ram3853 => "CHANNELF_BOARD_RAM3853",
        Board::Ram2102Ports20 => "CHANNELF_BOARD_RAM2102_20",
        Board::Ram2102Ports24 => "CHANNELF_BOARD_RAM2102_24",
        Board::Multi => "CHANNELF_BOARD_MULTI",
    }
}

/// `program.c`: the unit table and `main`.
#[must_use]
pub fn program_c(p: &Program<'_>, l: &Lifted) -> String {
    let mut s = String::from(
        "#include <stddef.h>\n#include <stdint.h>\n#include <string.h>\n#include <relift/finish.h>\n#include \"channelfmain.h\"\n",
    );
    for u in [&l.entries, &l.code] {
        let _ = writeln!(s, "extern const rl_unit {};", u.symbol);
    }
    s.push_str("extern const uint8_t rl_channelf_bios[];\nextern const size_t rl_channelf_bios_len;\nextern const uint8_t rl_channelf_rom[];\nextern const size_t rl_channelf_rom_len;\n");
    let _ = writeln!(
        s,
        "static const rl_unit *const units[] = {{\n    &{},\n    &{},\n}};",
        l.entries.symbol, l.code.symbol
    );
    s.push_str("RL_TEXT_BOUNDS_DEFINE()\nextern int relift_info_main(void);\n");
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
        "    rl_channelf_program prog = {{ {}, rl_channelf_bios, rl_channelf_bios_len, rl_channelf_rom, rl_channelf_rom_len, {}, {}, units, 2u }};\n    return rl_finish_main(rl_channelf_main(&prog, argc, argv));\n}}\n",
        relift_guest::c_string(p.title),
        board_c(p.board),
        if p.pal {
            "CHANNELF_PAL"
        } else {
            "CHANNELF_NTSC"
        },
    );
    s
}
