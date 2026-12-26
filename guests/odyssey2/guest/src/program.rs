//! A console's code as lifted units and the program file that runs them.
//!
//! Every instruction is a dispatch entry. Cartridge pages with identical
//! instructions, addresses and page-switch fall-throughs share a unit.
//! Code units are not registered with the core: the program gives them
//! to the runtime as `rl_odyssey2_paged` (source, unit), and its dispatch picks the function
//! of the source `o2_code_source` names at run time, so the same address in
//! two pages runs the code of the page mapped. A direct transfer inside one
//! unit stays in that unit, except the fall-through after an instruction
//! that writes P1 or the page latch, which goes through dispatch; every
//! other transfer goes through dispatch too. The external and timer
//! interrupt entry blocks are a registered unit. Nothing else is lifted: a
//! transfer anywhere else is a discovery miss, and the runtime stops with a
//! report when one is reached.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

use relift_cpu_mcs48::Entry as IrqEntry;
use relift_emit::{Function, Insn, Options, Output};
use relift_guest::{Frontend, LiftFailure};
use relift_ir::{Block, Inst, Next, Op, Value};
use relift_odyssey2_analyze::{BIOS_SOURCE, Loc, Source, frontend};
use relift_odyssey2_formats::Board;

pub use relift_guest::Entry;

/// The code a unit holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum UnitTag {
    /// The interrupt entry blocks.
    Entries,
    /// The code of one source: a cartridge page or [`BIOS_SOURCE`].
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

/// Everything a console's code lifts to.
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
    /// The board.
    pub board: Board,
    /// Run as a PAL console.
    pub pal: bool,
    /// How the program enters.
    pub entry: Entry,
}

fn src_name(src: Source) -> String {
    match src {
        BIOS_SOURCE => "bios".into(),
        p => format!("page{p}"),
    }
}

/// The host name of the function that starts at `addr` in `tag`.
#[must_use]
pub fn host_name(tag: UnitTag, addr: u64) -> String {
    match tag {
        UnitTag::Entries => format!("odyssey2_entry_{}", addr & 0xFF),
        UnitTag::Code(s) => format!("odyssey2_{}_{:03x}", src_name(s), addr & 0xFFF),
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
        UnitTag::Code(s) => src_name(s),
    }
}

fn raw(bytes: &[u8]) -> u64 {
    bytes
        .iter()
        .take(2)
        .fold(0u64, |acc, b| (acc << 8) | u64::from(*b))
}

/// The instructions of one source as the unit lifts them: each address,
/// its bytes and whether its fall-through goes through dispatch. Two
/// sources with the same list lift to the same functions.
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

/// Sends the fall-through of a block that may change the page through
/// dispatch, so the next instruction comes from the page then mapped.
fn redispatch(block: &mut Block) {
    if let Next::Const(t) = block.exit.next {
        let v = Value(block.insts.len() as u32);
        block.insts.push(Inst {
            op: Op::konst(u128::from(t)),
            width: Some(block.addr_width),
        });
        block.exit.next = Next::Dynamic(v);
    }
}

fn emit_unit(tag: UnitTag, fns: &[Function<'_>], image_id: [u8; 32]) -> Unit {
    let symbol = unit_symbol(tag);
    let opts = Options {
        unit_name: unit_dir(tag),
        unit_symbol: symbol.clone(),
        io_map: relift_odyssey2_analyze::io_map(),
        image_id,
        enter_anywhere: matches!(tag, UnitTag::Code(_)).then_some(0xFFF),
        ..Options::default()
    };
    let output = relift_emit::emit(&frontend(), fns, &[], &opts);
    Unit {
        tag,
        symbol,
        dir: unit_dir(tag),
        output,
        instructions: fns.iter().map(|f| f.insts.len()).sum(),
        sources: match tag {
            UnitTag::Code(s) => vec![s],
            UnitTag::Entries => Vec::new(),
        },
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

/// Lifts `code`, sharing units across exact page matches. The
/// fall-through of each `switches` location goes through dispatch;
/// `image_id` identifies the image set to the runtime.
#[must_use]
pub fn lift(code: &Code, switches: &BTreeSet<Loc>, image_id: [u8; 32]) -> Lifted {
    let fe = frontend();
    let mut by_src: BTreeMap<Source, (Blocks, Vec<(u16, usize)>)> = BTreeMap::new();
    let mut sigs: BTreeMap<Source, Sig> = BTreeMap::new();
    let mut unlifted = Vec::new();
    for (loc, bytes) in code {
        sigs.entry(loc.src)
            .or_default()
            .push((loc.addr, bytes.clone(), switches.contains(loc)));
        let (blocks, list) = by_src.entry(loc.src).or_default();
        let mut r = fe.lift(bytes, u64::from(loc.addr));
        match &mut r {
            Err(e) => unlifted.push(Unlifted {
                at: *loc,
                failure: e.clone(),
            }),
            Ok(b) if switches.contains(loc) => redispatch(b),
            Ok(_) => {}
        }
        blocks.insert(u64::from(loc.addr), (r, raw(bytes)));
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
    for u in std::iter::once(&l.entries).chain(&l.code) {
        let _ = writeln!(s, "extern const rl_unit {};", u.symbol);
    }
    s.push_str("extern const uint8_t rl_odyssey2_bios[];\nextern const size_t rl_odyssey2_bios_len;\nextern const uint8_t rl_odyssey2_charset[];\nextern const uint8_t rl_odyssey2_rom[];\nextern const size_t rl_odyssey2_rom_len;\n");
    let _ = writeln!(
        s,
        "static const rl_unit *const units[] = {{\n    &{},\n}};",
        l.entries.symbol
    );
    s.push_str("static const rl_odyssey2_paged paged[] = {\n");
    for u in &l.code {
        for &src in &u.sources {
            let c = if src == BIOS_SOURCE {
                "O2_SRC_BIOS".to_string()
            } else {
                format!("{src}u")
            };
            let _ = writeln!(s, "    {{{c}, &{}}},", u.symbol);
        }
    }
    if l.code.is_empty() {
        s.push_str("    {0u, NULL},\n");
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
        "    rl_odyssey2_program prog = {{ {}, rl_odyssey2_bios, rl_odyssey2_bios_len, rl_odyssey2_charset, rl_odyssey2_rom, rl_odyssey2_rom_len, {}, {}, units, 1u, paged, {}u }};\n    return rl_finish_main(rl_odyssey2_main(&prog, argc, argv));\n}}\n",
        relift_guest::c_string(p.title),
        board_c(p.board),
        if p.pal { "O2_PAL" } else { "O2_NTSC" },
        l.code.iter().map(|u| u.sources.len()).sum::<usize>(),
    );
    s
}
