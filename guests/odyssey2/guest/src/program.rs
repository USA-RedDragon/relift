//! A console's code as lifted units and the program file that runs them.
//!
//! The instructions discovery found in the BIOS and the cartridge are one
//! unit, registered at their own addresses with every instruction a
//! dispatch entry, so a transfer to any instruction found finds lifted
//! code. Each is lifted from the bytes of the page discovery reached it in.
//! The external and timer interrupt entry blocks are a unit of their own.
//! Nothing else is lifted: a transfer anywhere else is a discovery miss, and
//! the runtime stops with a report when one is reached.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

use relift_cpu_mcs48::Entry as IrqEntry;
use relift_emit::{Function, Insn, Options, Output};
use relift_guest::{Frontend, LiftFailure};
use relift_ir::Block;
use relift_odyssey2_analyze::frontend;
use relift_odyssey2_formats::Board;

pub use relift_guest::Entry;

/// The code a unit holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum UnitTag {
    /// The interrupt entry blocks.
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
    /// The interrupt entry blocks.
    pub entries: Unit,
    /// The code unit.
    pub code: Unit,
    /// Instructions that did not lift.
    pub unlifted: Vec<Unlifted>,
}

/// The instructions a build lifts: address and bytes, as discovery found
/// them (`Report::bytes`).
pub type Code = BTreeMap<u16, Vec<u8>>;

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
        UnitTag::Entries => format!("odyssey2_entry_{}", addr & 0xFF),
        UnitTag::Code => format!("odyssey2_{:03x}", addr & 0xFFF),
    }
}

/// The C symbol of the unit of `tag`.
#[must_use]
pub fn unit_symbol(tag: UnitTag) -> String {
    format!("rl_unit_odyssey2_{}", unit_dir(tag))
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
        .take(2)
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

fn functions<'a>(blocks: &'a Blocks, code: &Code) -> Vec<Function<'a>> {
    let mut out: Vec<Function<'a>> = Vec::new();
    let mut end = u32::MAX;
    for (&a, bytes) in code {
        let a32 = u32::from(a);
        if a32 != end || out.is_empty() {
            out.push(new_function(
                u64::from(a),
                host_name(UnitTag::Code, u64::from(a)),
            ));
        }
        end = a32 + bytes.len().max(1) as u32;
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

fn emit_unit(tag: UnitTag, fns: &[Function<'_>], image_id: [u8; 32]) -> Unit {
    let symbol = unit_symbol(tag);
    let opts = Options {
        unit_name: unit_dir(tag),
        unit_symbol: symbol.clone(),
        io_map: relift_odyssey2_analyze::io_map(),
        image_id,
        enter_anywhere: (tag == UnitTag::Code).then_some(0xFFF),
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
    let lifted: Vec<(u64, Result<Block, LiftFailure>)> = [IrqEntry::External, IrqEntry::Timer]
        .into_iter()
        .map(|e| (e.addr(), fe.lift(&[0; 2], e.addr())))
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

/// Lifts the instructions of `code` into units; `image_id` identifies the
/// image set to the runtime.
#[must_use]
pub fn lift(code: &Code, image_id: [u8; 32]) -> Lifted {
    let fe = frontend();
    let mut blocks = Blocks::new();
    let mut unlifted = Vec::new();
    for (&a, bytes) in code {
        let r = fe.lift(bytes, u64::from(a));
        if let Err(e) = &r {
            unlifted.push(Unlifted {
                at: a,
                failure: e.clone(),
            });
        }
        blocks.insert(u64::from(a), (r, raw(bytes)));
    }
    let code_unit = emit_unit(UnitTag::Code, &functions(&blocks, code), image_id);
    Lifted {
        entries: entries(image_id),
        code: code_unit,
        unlifted,
    }
}

/// `rom.c`: the BIOS, the character ROM and the cartridge image as the
/// blobs `rl_odyssey2_bios`, `rl_odyssey2_charset` and `rl_odyssey2_rom`
/// (their bytes in `c/bios.bin`, `c/charset.bin` and `c/rom.bin`).
#[must_use]
pub fn rom_c(bios: &[u8], charset: &[u8], rom: &[u8]) -> String {
    let mut t = String::new();
    for (sym, file, bytes) in [
        ("rl_odyssey2_bios", "c/bios.bin", bios),
        ("rl_odyssey2_charset", "c/charset.bin", charset),
        ("rl_odyssey2_rom", "c/rom.bin", rom),
    ] {
        t.push_str(&relift_guest::blob::blob_c(sym, file, bytes));
    }
    t.push_str("#include <stddef.h>\nextern const size_t rl_odyssey2_bios_len;\nextern const size_t rl_odyssey2_rom_len;\n");
    let _ = writeln!(t, "const size_t rl_odyssey2_bios_len = {}u;", bios.len());
    let _ = writeln!(t, "const size_t rl_odyssey2_rom_len = {}u;", rom.len());
    t
}

/// The runtime's name of `board` (`o2_board` in `cart.h`).
#[must_use]
pub fn board_c(board: Board) -> &'static str {
    match board {
        Board::Standard => "O2_BOARD_STANDARD",
        Board::Page3k => "O2_BOARD_PAGE3K",
        Board::Latch16k => "O2_BOARD_LATCH16K",
        Board::P2Data => "O2_BOARD_P2DATA",
    }
}

/// `program.c`: the unit table and `main`.
#[must_use]
pub fn program_c(p: &Program<'_>, l: &Lifted) -> String {
    let mut s = String::from(
        "#include <stddef.h>\n#include <stdint.h>\n#include <string.h>\n#include <relift/finish.h>\n#include \"odyssey2main.h\"\n",
    );
    for u in [&l.entries, &l.code] {
        let _ = writeln!(s, "extern const rl_unit {};", u.symbol);
    }
    s.push_str("extern const uint8_t rl_odyssey2_bios[];\nextern const size_t rl_odyssey2_bios_len;\nextern const uint8_t rl_odyssey2_charset[];\nextern const uint8_t rl_odyssey2_rom[];\nextern const size_t rl_odyssey2_rom_len;\n");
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
        "    rl_odyssey2_program prog = {{ {}, rl_odyssey2_bios, rl_odyssey2_bios_len, rl_odyssey2_charset, rl_odyssey2_rom, rl_odyssey2_rom_len, {}, {}, units, 2u }};\n    return rl_finish_main(rl_odyssey2_main(&prog, argc, argv));\n}}\n",
        relift_guest::c_string(p.title),
        board_c(p.board),
        if p.pal { "O2_PAL" } else { "O2_NTSC" },
    );
    s
}
