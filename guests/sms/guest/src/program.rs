//! A ROM's code as lifted units and the program files that run it.
//!
//! Each ROM bank, as one slot shows it, is a unit of its own, so lifted code
//! inside a unit may go on directly only while the slot shows that bank,
//! which the runtime checks at each such exit; every other transfer goes
//! through dispatch, which picks the function of the bank the slot shows at
//! run time. Code in work RAM is lifted from the bytes found there, in
//! groups that hold one form of the code at each address, with its operand
//! bytes read when it runs; dispatch and the checks compare the opcode bytes
//! in RAM with those of the group. The four
//! interrupt entry blocks are a unit of their own. Every instruction of a
//! unit is a dispatch entry.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

use relift_cpu_z80::{ENTRY, Entry as Interrupt, HALF};
use relift_emit::{Function, Insn, Options, Output};
use relift_guest::{Frontend, LiftFailure};
use relift_ir::{Block, Next};

use crate::code::{Code, CodeSrc, Loc};
use crate::frontend::{Layout, Sms, UnitTag, device_map};

/// The C symbol of the interrupt entries' unit.
pub const ENTRIES_SYMBOL: &str = "rl_unit_sms_entries";
/// The C symbol of the BIOS unit.
pub const BIOS_SYMBOL: &str = "rl_unit_sms_bios";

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

/// Everything a ROM lifts to.
#[derive(Clone, Debug)]
pub struct Lifted {
    /// The interrupt entry blocks.
    pub entries: Unit,
    /// The ROM and RAM units.
    pub units: Vec<Unit>,
    /// The instructions of each RAM group as (address, bytes), sorted.
    pub ram_groups: Vec<Vec<(u16, Vec<u8>)>>,
    /// Instructions that did not lift.
    pub unlifted: Vec<Unlifted>,
    /// The wait T-states per M1 cycle the code was lifted with.
    pub entries_m1_extra: u8,
}

pub use relift_guest::Entry;

/// The console the program runs as.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Console {
    /// A Master System II.
    Ms,
    /// A Game Gear running a Game Gear cartridge.
    Gg,
    /// A Game Gear running a Master System cartridge.
    GgMs,
    /// An SG-1000.
    Sg,
    /// A ColecoVision.
    Cv,
    /// An MSX1.
    Msx1,
}

impl Console {
    /// Where the console's code can sit.
    #[must_use]
    pub fn layout(self) -> Layout {
        match self {
            Console::Cv => Layout::CV,
            Console::Msx1 => Layout::MSX,
            Console::Ms | Console::Gg | Console::GgMs | Console::Sg => Layout::SEGA,
        }
    }
}

/// The video standard and region.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Region {
    /// NTSC, export.
    NtscU,
    /// NTSC, Japan.
    NtscJ,
    /// PAL.
    Pal,
}

/// The cartridge's bank hardware, as the runtime models it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Mapper {
    /// The Sega mapper; it also runs a cartridge of 48 KiB or less as it is.
    Sega,
    /// The Codemasters mapper.
    Codemasters,
    /// The Korean mapper.
    Korea,
    /// Master System Korean 8 KiB banking.
    KoreaMsx,
    /// Korean 8 KiB banking with the last page fixed at reset.
    Nemesis,
    /// No cartridge: the image is the console's BIOS.
    Bios,
    /// The ColecoVision MegaCart: the last bank at 0x8000 and the bank a
    /// read of 0xFFC0 to 0xFFFF selects at 0xC000.
    Megacart,
    /// MSX ASCII8: four 8 KiB banks at 0x4000 to 0xBFFF.
    Ascii8,
    /// MSX ASCII16: two 16 KiB banks at 0x4000 and 0x8000.
    Ascii16,
    /// MSX ASCII8 with 8 KiB of battery SRAM.
    Ascii8Sram,
    /// MSX ASCII16 with 2 KiB of battery SRAM.
    Ascii16Sram,
    /// MSX Konami: 8 KiB banks, the first fixed.
    Konami,
    /// MSX Konami SCC: four 8 KiB banks (the SCC sound is not modelled).
    KonamiScc,
}

impl Mapper {
    /// Whether CPU windows identify cartridge data as independent 8 KiB pages.
    #[must_use]
    pub fn korea8(self) -> bool {
        matches!(self, Self::KoreaMsx | Self::Nemesis)
    }
}

impl TryFrom<relift_sms_formats::MapperKind> for Mapper {
    type Error = String;

    fn try_from(k: relift_sms_formats::MapperKind) -> Result<Mapper, String> {
        use relift_sms_formats::MapperKind as K;
        match k {
            K::None | K::Sega => Ok(Mapper::Sega),
            K::Codemasters => Ok(Mapper::Codemasters),
            K::Korea => Ok(Mapper::Korea),
            K::KoreaMsx => Ok(Mapper::KoreaMsx),
            K::Nemesis => Ok(Mapper::Nemesis),
            K::MegaCart => Ok(Mapper::Megacart),
            K::Ascii8 => Ok(Mapper::Ascii8),
            K::Ascii16 => Ok(Mapper::Ascii16),
            K::Ascii8Sram => Ok(Mapper::Ascii8Sram),
            K::Ascii16Sram => Ok(Mapper::Ascii16Sram),
            K::Konami => Ok(Mapper::Konami),
            K::KonamiScc => Ok(Mapper::KonamiScc),
        }
    }
}

/// What the program file needs besides the units.
#[derive(Clone, Debug)]
pub struct Program<'a> {
    /// The title, for the window and reports.
    pub title: &'a str,
    /// The console.
    pub console: Console,
    /// The region.
    pub region: Region,
    /// The mapper.
    pub mapper: Mapper,
    /// How the program enters.
    pub entry: Entry,
}

/// The host name of the function that starts at `addr` in `tag`.
#[must_use]
pub fn host_name(tag: UnitTag, addr: u64) -> String {
    match tag {
        UnitTag::Entries => format!("sms_entry_{}", addr & 0xF),
        UnitTag::Rom { bank, slot } => format!("sms_b{bank:03x}_{slot}_{addr:04x}"),
        UnitTag::Ram { group } => format!("sms_r{group}_{addr:04x}"),
        UnitTag::OpenBus => format!("sms_open_{addr:04x}"),
        UnitTag::Bios => format!("sms_bios_{addr:04x}"),
        UnitTag::Cart { cart, unit, half } => format!("sms_c{cart}_{unit:03x}_{half}_{addr:04x}"),
    }
}

/// The C symbol of the unit of `tag`.
#[must_use]
pub fn unit_symbol(tag: UnitTag) -> String {
    match tag {
        UnitTag::Entries => ENTRIES_SYMBOL.into(),
        UnitTag::Rom { bank, slot } => format!("rl_unit_sms_b{bank:03x}_{slot}"),
        UnitTag::Ram { group } => format!("rl_unit_sms_r{group}"),
        UnitTag::OpenBus => "rl_unit_sms_open".into(),
        UnitTag::Bios => BIOS_SYMBOL.into(),
        UnitTag::Cart { cart, unit, half } => format!("rl_unit_sms_c{cart}_{unit:03x}_{half}"),
    }
}

fn unit_dir(tag: UnitTag) -> String {
    match tag {
        UnitTag::Entries => "entries".into(),
        UnitTag::Rom { bank, slot } => format!("b{bank:03x}_{slot}"),
        UnitTag::Ram { group } => format!("r{group}"),
        UnitTag::OpenBus => "open".into(),
        UnitTag::Bios => "bios".into(),
        UnitTag::Cart { cart, unit, half } => format!("c{cart}_{unit:03x}_{half}"),
    }
}

/// Four bytes of an MSX cartridge at `off` of the image padded to a power
/// of two by repeating it, as the machine pads it.
fn msx_bytes(rom: &[u8], off: usize) -> [u8; 4] {
    std::array::from_fn(|i| {
        if rom.is_empty() {
            0xFF
        } else {
            let size = rom.len().next_power_of_two();
            rom[((off + i) & (size - 1)) % rom.len()]
        }
    })
}

/// Four bytes from the cartridge bus, including mirrored ROM.
fn rom_bytes(rom: &[u8], off: usize) -> [u8; 4] {
    std::array::from_fn(|i| {
        relift_sms_formats::banks::mirrored_offset(rom.len(), off + i).map_or(0xFF, |at| rom[at])
    })
}

#[cfg(test)]
#[test]
fn lifting_reads_the_same_bytes_from_the_mirrored_half() {
    let mut rom = vec![0xc9; 0x2000];
    rom[0x10..0x14].copy_from_slice(&[0xc3, 0, 1, 0xc9]);
    assert_eq!(rom_bytes(&rom, 0x2010), [0xc3, 0, 1, 0xc9]);
}

#[cfg(test)]
#[test]
fn korean_cart_lift_refuses_a_traced_opcode_whose_operand_crosses_a_page() {
    let mut rom = vec![0; 0x8000];
    rom[0x1fff] = 0x3e;
    rom[0x2000] = 0x5a;
    rom[0x5fff] = 0xc9;
    let mut code = Code::default();
    for (unit, len) in [(0, 2), (2, 1)] {
        code.instructions.insert(
            Loc {
                addr: 0x5fff,
                src: CodeSrc::Cart { cart: 0, unit },
            },
            len,
        );
    }
    let lifted = lift_machine(
        &Machine {
            rom: &rom,
            bios: None,
            cart2: None,
            layout: Layout::SEGA_8K,
        },
        &code,
        [0; 32],
        None,
    );
    let dirs: Vec<_> = lifted.units.iter().map(|u| u.dir.as_str()).collect();
    assert_eq!(
        dirs,
        ["c0_002_2"],
        "cross-page Cart code must not be emitted"
    );
}

type Blocks = BTreeMap<u64, (Result<Block, LiftFailure>, u64)>;

fn raw(bytes: &[u8]) -> u64 {
    bytes
        .iter()
        .take(4)
        .fold(0u64, |acc, b| (acc << 8) | u64::from(*b))
}

/// Lifts the instruction at `pc` from `bytes`, and its taken half when it
/// has one, into `blocks`.
fn lift_one(fe: &Sms, bytes: &[u8], pc: u64, blocks: &mut Blocks) {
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

/// The functions of a unit: one per run of adjacent instructions.
fn functions<'a>(tag: UnitTag, blocks: &'a Blocks, lens: &BTreeMap<u16, u8>) -> Vec<Function<'a>> {
    let mut out: Vec<Function<'a>> = Vec::new();
    let mut end = u32::MAX;
    for (&a, &n) in lens {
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
        end = a32 + u32::from(n);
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

/// Where a code mod hooks the functions of a unit: given the unit, a
/// function's entry and its instructions (address, whether it returns), the
/// hooks by instruction.
pub type Hooks<'a> =
    &'a (dyn Fn(UnitTag, u64, &[(u64, bool)]) -> BTreeMap<u64, Vec<relift_emit::Hook>> + Sync);

fn emit_unit(
    (tag, layout): (UnitTag, Layout),
    fns: &[Function<'_>],
    (image_id, anywhere): ([u8; 32], bool),
    hooks: Option<Hooks<'_>>,
) -> Unit {
    let symbol = unit_symbol(tag);
    let opts = Options {
        unit_name: unit_dir(tag),
        unit_symbol: symbol.clone(),
        io_map: device_map(),
        regs_in_context: true,
        image_id,
        enter_anywhere: anywhere.then_some(0xFFFF),
        hooks: hooks
            .map(|h| relift_emit::collect_hooks(fns, &|entry, insts| h(tag, entry, insts)))
            .unwrap_or_default(),
        ..Options::default()
    };
    let output = relift_emit::emit(&Sms::new(tag, layout), fns, &[], &opts);
    Unit {
        tag,
        symbol,
        dir: unit_dir(tag),
        output,
        instructions: fns.iter().map(|f| f.insts.len()).sum(),
    }
}

fn entries(image_id: [u8; 32], layout: Layout) -> Unit {
    let fe = Sms::new(UnitTag::Entries, layout);
    let mut blocks = Blocks::new();
    for e in [
        Interrupt::Nmi,
        Interrupt::Im0,
        Interrupt::Im1,
        Interrupt::Im2,
    ] {
        blocks.insert(e.addr(), (fe.lift(&[0; 4], e.addr()), 0));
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
    emit_unit((UnitTag::Entries, layout), &fns, (image_id, false), None)
}

/// The bytes of `b` that select its template (`opcode_mask`), others zero.
#[must_use]
pub fn opcode_bytes(b: &[u8]) -> Vec<u8> {
    let mask = relift_cpu_z80::opcode_mask(b).unwrap_or(0xFF);
    b.iter()
        .enumerate()
        .map(|(k, &x)| if mask & (1 << k) != 0 { x } else { 0 })
        .collect()
}

/// The mask of the bytes of `b` the runtime checks at entry.
#[must_use]
pub fn check_mask(b: &[u8]) -> u8 {
    relift_cpu_z80::opcode_mask(b).unwrap_or(0xFF) & ((1u16 << b.len().min(8)) - 1) as u8
}

fn same_opcodes(a: &[u8], b: &[u8]) -> bool {
    a.len() == b.len() && opcode_bytes(a) == opcode_bytes(b)
}

/// Lifts the instructions of `code` (in `rom`, without a copier header)
/// into units; `image_id` identifies the ROM to the runtime.
#[must_use]
pub fn lift(rom: &[u8], code: &Code, image_id: [u8; 32]) -> Lifted {
    lift_with_hooks(rom, code, image_id, None)
}

/// [`lift`] with optional hooks in ROM units.
#[must_use]
pub fn lift_with_hooks(
    rom: &[u8],
    code: &Code,
    image_id: [u8; 32],
    hooks: Option<Hooks<'_>>,
) -> Lifted {
    lift_machine(
        &Machine {
            rom,
            bios: None,
            cart2: None,
            layout: Layout::SEGA,
        },
        code,
        image_id,
        hooks,
    )
}

/// The images and the memory layout a lift reads code from.
#[derive(Clone, Copy, Debug)]
pub struct Machine<'a> {
    /// The cartridge ROM, without a copier header.
    pub rom: &'a [u8],
    /// The BIOS image the console maps at 0x0000, if it maps one.
    pub bios: Option<&'a [u8]>,
    /// The MSX1's second cartridge (slot 2), if any.
    pub cart2: Option<&'a [u8]>,
    /// Where code can sit.
    pub layout: Layout,
}

/// [`lift_with_hooks`] for any console: the cartridge and BIOS of `m`.
#[must_use]
pub fn lift_machine(
    m: &Machine<'_>,
    code: &Code,
    image_id: [u8; 32],
    hooks: Option<Hooks<'_>>,
) -> Lifted {
    let (rom, layout) = (m.rom, m.layout);
    let mut rom_units: BTreeMap<UnitTag, BTreeMap<u16, u8>> = BTreeMap::new();
    let mut ram_at: BTreeMap<u16, Vec<Vec<u8>>> = BTreeMap::new();
    let mut open = BTreeSet::new();
    let mut bios = BTreeMap::new();
    for (l, &n) in &code.instructions {
        match &l.src {
            CodeSrc::Bios if layout.in_bios(u64::from(l.addr)) && m.bios.is_some() => {
                bios.insert(l.addr, n);
            }
            CodeSrc::Rom { bank } if layout.rom_slot(l.slot()) => {
                rom_units
                    .entry(UnitTag::Rom {
                        bank: *bank,
                        slot: l.slot(),
                    })
                    .or_default()
                    .insert(l.addr, n);
            }
            CodeSrc::Ram { bytes } if layout.in_ram(u64::from(l.addr)) => {
                let forms = ram_at.entry(l.addr).or_default();
                if !forms.iter().any(|f| same_opcodes(f, bytes)) {
                    forms.push(bytes.clone());
                }
            }
            CodeSrc::Cart { cart, unit } if layout.slots && *cart < 2 => {
                if layout == Layout::SEGA_8K {
                    let offset = usize::from(l.addr & 0x1fff);
                    let page = *unit as usize * 0x2000;
                    if *cart != 0 || l.addr >= 0xc000 || page + 0x2000 > rom.len() {
                        continue;
                    }
                    let remaining = 0x2000 - offset;
                    if usize::from(n) > remaining
                        || (remaining < 4
                            && !Sms::new(UnitTag::Entries, layout)
                                .lift(&msx_bytes(rom, page + offset), u64::from(l.addr))
                                .is_ok_and(|block| block.len as usize <= remaining))
                    {
                        continue;
                    }
                }
                rom_units
                    .entry(UnitTag::Cart {
                        cart: *cart,
                        unit: *unit,
                        half: (l.addr >> 13) as u8,
                    })
                    .or_default()
                    .insert(l.addr, n);
            }
            CodeSrc::OpenBus => {
                open.insert(l.addr);
            }
            _ => {}
        }
    }
    let mut groups: Vec<BTreeMap<u16, Vec<u8>>> = Vec::new();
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
    for (tag, lens) in &rom_units {
        let fe = Sms::new(*tag, layout);
        let mut blocks = Blocks::new();
        match *tag {
            UnitTag::Rom { bank, .. } => {
                for &a in lens.keys() {
                    let off = bank as usize * 0x4000 + usize::from(a & 0x3FFF);
                    lift_one(&fe, &rom_bytes(rom, off), u64::from(a), &mut blocks);
                }
                collect_failures(&blocks, |pc| Loc::rom(pc, bank), &mut unlifted);
            }
            UnitTag::Cart { cart, unit, .. } => {
                let image = if cart == 0 {
                    rom
                } else {
                    m.cart2.unwrap_or(&[])
                };
                for &a in lens.keys() {
                    let off = unit as usize * 0x2000 + usize::from(a & 0x1FFF);
                    lift_one(&fe, &msx_bytes(image, off), u64::from(a), &mut blocks);
                }
                collect_failures(
                    &blocks,
                    |pc| Loc {
                        addr: pc,
                        src: CodeSrc::Cart { cart, unit },
                    },
                    &mut unlifted,
                );
            }
            _ => continue,
        }
        units.push(emit_unit(
            (*tag, layout),
            &functions(*tag, &blocks, lens),
            (image_id, true),
            hooks,
        ));
    }
    let mut ram_groups = Vec::new();
    for (g, insns) in groups.iter().enumerate() {
        let tag = UnitTag::Ram { group: g as u32 };
        let fe = Sms::new(tag, layout);
        let mut blocks = Blocks::new();
        let mut lens = BTreeMap::new();
        for (&a, b) in insns {
            let mut bytes = b.clone();
            bytes.resize(4, 0);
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
            (tag, layout),
            &functions(tag, &blocks, &lens),
            (image_id, true),
            None,
        ));
        ram_groups.push(insns.iter().map(|(a, b)| (*a, b.clone())).collect());
    }
    if !open.is_empty() {
        let tag = UnitTag::OpenBus;
        let fe = Sms::new(tag, layout);
        let mut blocks = Blocks::new();
        let mut lens = BTreeMap::new();
        for &a in &open {
            lift_one(&fe, &[0xFF; 4], u64::from(a), &mut blocks);
            lens.insert(a, 1);
        }
        collect_failures(
            &blocks,
            |pc| Loc {
                addr: pc,
                src: CodeSrc::OpenBus,
            },
            &mut unlifted,
        );
        units.push(emit_unit(
            (tag, layout),
            &functions(tag, &blocks, &lens),
            (image_id, true),
            None,
        ));
    }
    if let (Some(image), false) = (m.bios, bios.is_empty()) {
        let tag = UnitTag::Bios;
        let fe = Sms::new(tag, layout);
        let mut blocks = Blocks::new();
        for &a in bios.keys() {
            let b: [u8; 4] =
                std::array::from_fn(|i| image.get(usize::from(a) + i).copied().unwrap_or(0xFF));
            lift_one(&fe, &b, u64::from(a), &mut blocks);
        }
        collect_failures(
            &blocks,
            |pc| Loc {
                addr: pc,
                src: CodeSrc::Bios,
            },
            &mut unlifted,
        );
        units.push(emit_unit(
            (tag, layout),
            &functions(tag, &blocks, &bios),
            (image_id, true),
            None,
        ));
    }
    Lifted {
        entries: entries(image_id, layout),
        units,
        ram_groups,
        unlifted,
        entries_m1_extra: layout.m1_extra,
    }
}

fn collect_failures(blocks: &Blocks, loc: impl Fn(u16) -> Loc, out: &mut Vec<Unlifted>) {
    for (&pc, (r, _)) in blocks {
        if let Err(e) = r {
            out.push(Unlifted {
                at: loc((pc & 0xFFFF) as u16),
                failure: e.clone(),
            });
        }
    }
}

/// `bios.c`: the BIOS image as the blob `rl_sms_bios` (its bytes in
/// `c/bios.bin`).
#[must_use]
pub fn bios_c(bios: &[u8]) -> String {
    let mut t = relift_guest::blob::blob_c("rl_sms_bios", "c/bios.bin", bios);
    t.push_str("#include <stddef.h>\nextern const size_t rl_sms_bios_len;\n");
    let _ = writeln!(t, "const size_t rl_sms_bios_len = {}u;", bios.len());
    t
}

/// `rom.c`: the ROM as the blob `rl_sms_rom` (its bytes in `c/rom.bin`).
#[must_use]
pub fn rom_c(rom: &[u8]) -> String {
    let mut t = relift_guest::blob::blob_c("rl_sms_rom", "c/rom.bin", rom);
    t.push_str("#include <stddef.h>\nextern const size_t rl_sms_rom_len;\n");
    let _ = writeln!(t, "const size_t rl_sms_rom_len = {}u;", rom.len());
    t
}

use relift_guest::c_string;

/// `program.c`: the unit tables and `main`.
#[must_use]
pub fn program_c(p: &Program<'_>, l: &Lifted) -> String {
    program_c_with_mods(p, l, false)
}

/// [`program_c`] with the shared runtime bundled-mod table when present.
#[must_use]
pub fn program_c_with_mods(p: &Program<'_>, l: &Lifted, bundled: bool) -> String {
    program_c_with_board(p, l, bundled, false)
}

/// [`program_c_with_mods`] with the Genesis slot's board wiring when `/M3` is low.
#[must_use]
pub fn program_c_with_board(
    p: &Program<'_>,
    l: &Lifted,
    bundled: bool,
    genesis_slot: bool,
) -> String {
    let mut s = String::from(
        "#include <stddef.h>\n#include <stdint.h>\n#include <string.h>\n#include <relift/finish.h>\n#include \"smsmain.h\"\n",
    );
    if bundled {
        s.push_str("extern const rl_mods RL_MODS_BUNDLED;\n");
    }
    for u in std::iter::once(&l.entries).chain(&l.units) {
        let _ = writeln!(s, "extern const rl_unit {};", u.symbol);
    }
    s.push_str("extern const uint8_t rl_sms_rom[];\nextern const size_t rl_sms_rom_len;\n");
    if l.units.iter().any(|u| u.tag == UnitTag::Bios) {
        s.push_str("extern const uint8_t rl_sms_bios[];\nextern const size_t rl_sms_bios_len;\n");
    }
    s.push_str("static const rl_sms_rom_unit roms[] = {\n");
    let mut roms = 0;
    for u in &l.units {
        if let UnitTag::Rom { bank, slot } = u.tag {
            let _ = writeln!(s, "    {{ {bank}u, {slot}u, &{} }},", u.symbol);
            roms += 1;
        }
    }
    if roms == 0 {
        s.push_str("    { 0u, 0u, NULL },\n");
    }
    s.push_str("};\n");
    let mut carts = 0;
    let cart_units = p.console == Console::Msx1 || p.mapper.korea8();
    if cart_units {
        s.push_str("static const rl_sms_cart_unit carts[] = {\n");
        for u in &l.units {
            if let UnitTag::Cart { cart, unit, half } = u.tag {
                let _ = writeln!(s, "    {{ {unit}u, {cart}u, {half}u, &{} }},", u.symbol);
                carts += 1;
            }
        }
        if carts == 0 {
            s.push_str("    { 0u, 0u, 0u, NULL },\n");
        }
        s.push_str("};\n");
    }
    for (g, insns) in l.ram_groups.iter().enumerate() {
        let _ = writeln!(s, "static const rl_sms_ram_insn ram{g}[] = {{");
        for (a, b) in insns {
            let bytes: Vec<String> = (0..4)
                .map(|k| format!("{:#04x}", b.get(k).copied().unwrap_or(0)))
                .collect();
            let _ = writeln!(
                s,
                "    {{ {a:#06x}u, {}u, {:#04x}u, {{ {} }} }},",
                b.len(),
                check_mask(b),
                bytes.join(", ")
            );
        }
        s.push_str("};\n");
    }
    s.push_str("static const rl_sms_ram_group rams[] = {\n");
    for (g, insns) in l.ram_groups.iter().enumerate() {
        let _ = writeln!(
            s,
            "    {{ ram{g}, {}u, &{} }},",
            insns.len(),
            unit_symbol(UnitTag::Ram { group: g as u32 })
        );
    }
    if l.ram_groups.is_empty() {
        s.push_str("    { NULL, 0u, NULL },\n");
    }
    let console = match p.console {
        Console::Ms => "SMS_SYSTEM_MS",
        Console::Gg => "SMS_SYSTEM_GG",
        Console::GgMs => "SMS_SYSTEM_GG_MS",
        Console::Sg => "SMS_SYSTEM_SG",
        Console::Cv => "SMS_SYSTEM_CV",
        Console::Msx1 => "SMS_SYSTEM_MSX1",
    };
    let region = match p.region {
        Region::NtscU => "SMS_REGION_NTSC_U",
        Region::NtscJ => "SMS_REGION_NTSC_J",
        Region::Pal => "SMS_REGION_PAL",
    };
    let mapper = match p.mapper {
        Mapper::Sega => "SMS_MAPPER_SEGA",
        Mapper::Codemasters => "SMS_MAPPER_CODEMASTERS",
        Mapper::Korea => "SMS_MAPPER_KOREA",
        Mapper::KoreaMsx => "SMS_MAPPER_KOREA_MSX",
        Mapper::Nemesis => "SMS_MAPPER_NEMESIS",
        Mapper::Bios => "SMS_MAPPER_BIOS",
        Mapper::Megacart => "SMS_MAPPER_MEGACART",
        Mapper::Ascii8 => "SMS_MAPPER_ASCII8",
        Mapper::Ascii16 => "SMS_MAPPER_ASCII16",
        Mapper::Ascii8Sram => "SMS_MAPPER_ASCII8_SRAM",
        Mapper::Ascii16Sram => "SMS_MAPPER_ASCII16_SRAM",
        Mapper::Konami => "SMS_MAPPER_KONAMI",
        Mapper::KonamiScc => "SMS_MAPPER_KONAMI_SCC",
    };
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
    let open = if l.units.iter().any(|u| u.tag == UnitTag::OpenBus) {
        format!("&{}", unit_symbol(UnitTag::OpenBus))
    } else {
        "NULL".into()
    };
    let mods = if bundled { "&RL_MODS_BUNDLED" } else { "NULL" };
    let has_bios = l.units.iter().any(|u| u.tag == UnitTag::Bios);
    let mut bios = if has_bios {
        format!(", rl_sms_bios, rl_sms_bios_len, &{BIOS_SYMBOL}")
    } else {
        String::new()
    };
    if cart_units {
        if !has_bios {
            bios = ", NULL, 0u, NULL".into();
        }
        let _ = write!(bios, ", carts, {carts}u, {}u", l.entries_m1_extra);
    }
    let board = if genesis_slot {
        ", .genesis_slot = true"
    } else {
        ""
    };
    let _ = write!(
        s,
        "    rl_sms_program prog = {{ rl_sms_rom, rl_sms_rom_len, {}, {console}, {region}, {mapper}, &{ENTRIES_SYMBOL}, roms, {roms}u, rams, {}u, {open}, {mods}{bios}{board} }};\n    return rl_finish_main(rl_sms_main(&prog, argc, argv));\n}}\n",
        c_string(p.title),
        l.ram_groups.len(),
    );
    s
}

#[cfg(test)]
mod cv_tests {
    use super::*;

    #[test]
    fn a_colecovision_program_has_cartridge_units_in_slots_2_and_3_the_bios_and_ram_at_0x6000() {
        let mut rom = vec![0u8; 0x8000];
        rom[0x0100..0x0103].copy_from_slice(&[0xC3, 0x00, 0xC0]);
        rom[0x4000] = 0xC9;
        let mut bios = vec![0xFF; 0x2000];
        bios[..3].copy_from_slice(&[0xC3, 0x00, 0x81]);
        let mut code = Code::default();
        code.instructions.insert(Loc::rom(0x8100, 0), 3);
        code.instructions.insert(Loc::rom(0xC000, 1), 1);
        code.instructions.insert(
            Loc {
                addr: 0x0000,
                src: CodeSrc::Bios,
            },
            3,
        );
        code.instructions.insert(
            Loc {
                addr: 0x6010,
                src: CodeSrc::Ram { bytes: vec![0xC9] },
            },
            1,
        );
        code.instructions.insert(
            Loc {
                addr: 0xC010,
                src: CodeSrc::Ram { bytes: vec![0xC9] },
            },
            1,
        );
        let m = Machine {
            rom: &rom,
            bios: Some(&bios),
            cart2: None,
            layout: Console::Cv.layout(),
        };
        let l = lift_machine(&m, &code, [0; 32], None);
        assert!(l.unlifted.is_empty(), "{:?}", l.unlifted);
        let dirs: Vec<&str> = l.units.iter().map(|u| u.dir.as_str()).collect();
        assert_eq!(dirs, ["b000_2", "b001_3", "r0", "bios"]);
        assert_eq!(l.ram_groups, vec![vec![(0x6010, vec![0xC9])]]);
        let p = Program {
            title: "t",
            console: Console::Cv,
            region: Region::NtscU,
            mapper: Mapper::Megacart,
            entry: Entry::Main,
        };
        let c = program_c(&p, &l);
        assert!(c.contains("{ 0u, 2u, &rl_unit_sms_b000_2 },"), "{c}");
        assert!(c.contains("{ 1u, 3u, &rl_unit_sms_b001_3 },"), "{c}");
        assert!(
            c.contains("SMS_SYSTEM_CV, SMS_REGION_NTSC_U, SMS_MAPPER_MEGACART"),
            "{c}"
        );
        assert!(
            c.contains("NULL, rl_sms_bios, rl_sms_bios_len, &rl_unit_sms_bios };"),
            "{c}"
        );
        assert!(c.contains("extern const uint8_t rl_sms_bios[];"), "{c}");
        let sega = lift(&rom, &code, [0; 32]);
        assert!(sega.units.iter().all(|u| u.tag != UnitTag::Bios));
        assert!(
            !program_c(
                &Program {
                    console: Console::Ms,
                    mapper: Mapper::Sega,
                    ..p
                },
                &sega
            )
            .contains("bios")
        );
    }
}
