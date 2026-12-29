//! A ROM as lifted units and the program files that run it.
//!
//! Every segment `relift-n64-analyze` placed at an address in RDRAM becomes
//! one unit: each code word of the segment is lifted at its link address,
//! and the functions hold the instructions their entries reach (the
//! analysis's entries first, then one at the first word no function
//! reached, which stops at the words of earlier functions, until every
//! code word is in one). Dispatch may enter any
//! instruction, since an exception handler returns wherever its exception
//! was raised.
//!
//! No unit is in the dispatch table at the start. The program lists each
//! code run of the analysis (a [`relift_n64_analyze::Unit`]) with its
//! source, offset, length, link address and hash; the runtime binds a run
//! when the machine copies its source bytes to its link address (a PI DMA,
//! or the boot), checks the hash against RDRAM on the first entry into it
//! and enters the unit's functions only when it matches. A jump to an
//! address with no bound run, or a run whose bytes in RDRAM differ, is
//! missed code; nothing is interpreted. A call or jump from one run to
//! another goes through dispatch: the other run may hold other code by
//! then (an overlay loaded over the boot image's bytes), which only its
//! check sees.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

use relift_emit::{Function, Insn, Options, Output};
use relift_guest::{Entry, LiftFailure};
use relift_ir::{Block, Flow, Next, Op};
use relift_n64_analyze::{Boot, Report, SegmentOrigin, Source};
use relift_n64_formats::disk::{USER_LBA, lba_to_physical};
use relift_n64_formats::{Cic, Disk};

use crate::frontend::{
    ICACHE_LINE, JR_RA, N64, RDRAM_END, dispatch_exit, fetch_check, in_sp_memory, io_map, tlb_fetch,
};

/// The physical address bits of a kseg0 or kseg1 address.
const PHYS: u32 = 0x1FFF_FFFF;

/// The [`Code::source`] of code that runs from the 64DD disk: its
/// [`Code::offset`] is the offset in the disk's data in LBA order from
/// LBA 24 ([`relift_n64_analyze::disk_data`]). The ROM is 0 and decoded
/// stream `n` is `1 + n`.
pub const DISK_SOURCE: u32 = 0xFFFF_FFFE;

/// The [`Code::source`] of code that runs from the 64DD disk with index 1
/// (the second disk); disk `n` is `MORE_DISK_SOURCE - (n - 1)`. The IPL's
/// [`IPL_SOURCE`] (`0xFFFFFFFD`) sits between disk 0 and disk 1, so the ids
/// of disks 1 and up count down from `0xFFFFFFFC`. The runtime binds disk
/// code by its hash, so the id only has to be distinct.
pub const MORE_DISK_SOURCE: u32 = 0xFFFF_FFFC;

/// The [`Code::source`] of code that runs from disk `n` (0 is the first).
#[must_use]
pub const fn disk_source(n: u32) -> u32 {
    if n == 0 {
        DISK_SOURCE
    } else {
        MORE_DISK_SOURCE - (n - 1)
    }
}

/// The [`Code::source`] of code that runs from the user's 64DD IPL ROM: its
/// [`Code::offset`] is the offset in the IPL image (physical `0x06000000`).
pub const IPL_SOURCE: u32 = 0xFFFF_FFFD;

/// An instruction that did not lift.
#[derive(Clone, Debug)]
pub struct Unlifted {
    /// The segment.
    pub segment: u32,
    /// Where.
    pub pc: u64,
    /// Why.
    pub failure: LiftFailure,
}

/// One lifted segment.
#[derive(Clone, Debug)]
pub struct SegmentUnit {
    /// The segment, an index into the report's segments.
    pub segment: u32,
    /// The C symbol of its unit.
    pub symbol: String,
    /// The directory name of its files.
    pub dir: String,
    /// The emitted files.
    pub output: Output,
    /// Its functions.
    pub functions: usize,
}

/// A code run the runtime binds, as the program lists it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Code {
    /// The lifted unit, an index into [`Lifted::units`].
    pub unit: usize,
    /// 0 for the ROM, `1 + n` for decoded stream `n`, [`DISK_SOURCE`] for
    /// the disk, [`IPL_SOURCE`] for the IPL.
    pub source: u32,
    /// The offset in the source.
    pub offset: u32,
    /// The length in bytes.
    pub len: u32,
    /// The link address, sign-extended.
    pub link: u64,
    /// FNV-1a (64-bit) of the words, big-endian.
    pub hash: u64,
    /// GPR and FPR source masks of the compiled words in this run.
    pub load_reads: Vec<u64>,
    /// The mapped backing address, if this run does not use a direct segment.
    pub physical: Option<u32>,
}

/// Everything a ROM lifts to.
#[derive(Clone, Debug, Default)]
pub struct Lifted {
    /// One unit per lifted segment.
    pub units: Vec<SegmentUnit>,
    /// The code runs, by unit and link address.
    pub code: Vec<Code>,
    /// Instructions lifted.
    pub instructions: usize,
    /// Instructions that did not lift.
    pub unlifted: Vec<Unlifted>,
    /// Segments left out, with the reason.
    pub skipped: Vec<(u32, &'static str)>,
}

impl Lifted {
    /// The functions of every unit.
    #[must_use]
    pub fn functions(&self) -> usize {
        self.units.iter().map(|u| u.functions).sum()
    }
}

/// A kseg0 address as the VR4300 holds it.
#[must_use]
pub fn sext(a: u32) -> u64 {
    a as i32 as i64 as u64
}

fn be32(b: &[u8], at: usize) -> Option<u32> {
    let w = b.get(at..at.checked_add(4)?)?;
    Some(u32::from_be_bytes([w[0], w[1], w[2], w[3]]))
}

/// The host name of the function at `pc` of segment `seg`.
#[must_use]
pub fn host_name(seg: u32, pc: u64) -> String {
    format!("n64_s{seg}_{:08x}", pc as u32)
}

/// The C symbol of the unit of segment `seg`.
#[must_use]
pub fn unit_symbol(seg: u32) -> String {
    format!("rl_unit_n64_s{seg}")
}

type Blocks = BTreeMap<u64, (Result<Block, LiftFailure>, u64)>;

/// The code runs of a segment, as `[first, end)` address ranges.
#[derive(Clone, Debug, Default)]
struct Runs(Vec<(u64, u64)>);

impl Runs {
    /// Whether one run holds both `a` and `b`: a transfer between them
    /// stays in code the runtime bound in one piece.
    fn together(&self, a: u64, b: u64) -> bool {
        self.0
            .iter()
            .any(|&(lo, hi)| (lo..hi).contains(&a) && (lo..hi).contains(&b))
    }
}

/// Makes every instruction a run may start a fetch at go through the
/// instruction cache ([`fetch_check`]): the start of a line, the entries
/// of `entries`, a branch or jump target and the return of a call. An
/// instruction reached only from the one before it in the same line is
/// in the cache already.
fn fetch_entries(blocks: &mut Blocks, entries: &[u64]) {
    let mut at: BTreeSet<u64> = entries.iter().copied().collect();
    for (&pc, (r, _)) in blocks.iter() {
        if pc.is_multiple_of(ICACHE_LINE) {
            at.insert(pc);
        }
        let Ok(b) = r else {
            continue;
        };
        let after = pc.wrapping_add(u64::from(b.len));
        if let Flow::Call { ret } = b.exit.flow {
            at.insert(ret);
        }
        match b.exit.next {
            Next::Const(t) if t != after => {
                at.insert(t);
            }
            Next::Select {
                taken, not_taken, ..
            } => {
                at.insert(taken);
                if not_taken != after {
                    at.insert(not_taken);
                }
            }
            _ => {}
        }
    }
    for pc in at {
        if let Some((Ok(b), _)) = blocks.get_mut(&pc) {
            fetch_check(b, pc);
        }
    }
}

/// The instructions a run from `entry` reaches without calls, stopping at
/// those of `taken` (other functions', which a jump there enters through
/// dispatch).
fn reach(blocks: &Blocks, entry: u64, taken: &BTreeSet<u64>) -> BTreeSet<u64> {
    let mut seen = BTreeSet::new();
    let mut todo = vec![entry];
    while let Some(pc) = todo.pop() {
        if !blocks.contains_key(&pc) || (pc != entry && taken.contains(&pc)) || !seen.insert(pc) {
            continue;
        }
        let Some((Ok(b), _)) = blocks.get(&pc) else {
            continue;
        };
        let after = pc.wrapping_add(u64::from(b.len));
        match (b.exit.flow, b.exit.next) {
            (Flow::Call { ret }, _) => todo.push(ret),
            (Flow::Trap(_), _) => todo.push(after),
            (_, Next::Const(t)) => todo.push(t),
            (
                _,
                Next::Select {
                    taken, not_taken, ..
                },
            ) => {
                todo.push(taken);
                todo.push(not_taken);
            }
            (_, Next::Dynamic(_)) => {}
        }
        if b.insts.iter().any(|i| matches!(i.op, Op::Guard(..))) {
            todo.push(after);
        }
    }
    seen
}

/// The bytes of `source`: the ROM, a decoded stream, the disk's data or the
/// IPL.
fn source_bytes<'a>(
    rom: &'a [u8],
    (disks, ipl): (&'a [Vec<u8>], &'a [u8]),
    streams: &'a [Vec<u8>],
    s: Source,
) -> &'a [u8] {
    match s {
        Source::Rom => rom,
        Source::Disk(i) => disks.get(i as usize).map_or(&[][..], Vec::as_slice),
        Source::Ipl => ipl,
        Source::Stream(i) => streams.get(i as usize).map_or(&[][..], Vec::as_slice),
    }
}

/// Lifts every segment of `report` (the analysis of the big-endian image
/// `rom`) that is linked in RDRAM or SP memory (the boot code) and emits
/// one unit for each; `image_id`
/// identifies the ROM to the runtime.
#[must_use]
pub fn lift(rom: &[u8], report: &Report, image_id: [u8; 32]) -> Lifted {
    lift_with_hooks(rom, report, image_id, None)
}

/// [`lift`] with optional VR4300 RDRAM hooks.
#[must_use]
pub fn lift_with_hooks(
    rom: &[u8],
    report: &Report,
    image_id: [u8; 32],
    hooks: Option<relift_emit::HookSource<'_>>,
) -> Lifted {
    lift_with_disk(rom, &[], report, image_id, hooks)
}

/// [`lift_with_hooks`] for a title with 64DD disks: `disks` are the disks'
/// data ([`relift_n64_analyze::disk_data`]), disk `n` the bytes that
/// `Source::Disk(n)` names.
#[must_use]
pub fn lift_with_disk(
    rom: &[u8],
    disks: &[Vec<u8>],
    report: &Report,
    image_id: [u8; 32],
    hooks: Option<relift_emit::HookSource<'_>>,
) -> Lifted {
    lift_with_ipl(rom, (disks, &[]), report, image_id, hooks)
}

fn unambiguous_word(
    report: &Report,
    rom: &[u8],
    sources: (&[Vec<u8>], &[u8]),
    streams: &[Vec<u8>],
    address: u64,
) -> Option<u32> {
    let phys = address as u32 & PHYS;
    let mut word = None;
    let mut exact = false;
    for u in &report.units {
        let seg = report.segments.get(u.segment as usize)?;
        let Some(link) = u.link.or(seg.link) else {
            continue;
        };
        let Some(delta) = phys.checked_sub(link & PHYS) else {
            continue;
        };
        if delta + 4 > u.len {
            continue;
        }
        if u.reloc != 0 {
            return None;
        }
        let bytes = source_bytes(rom, sources, streams, seg.source);
        let candidate = be32(bytes, u.offset as usize + delta as usize)?;
        if word.is_some_and(|old| old != candidate) {
            return None;
        }
        word = Some(candidate);
        exact |= sext(link).wrapping_add(u64::from(delta)) == address;
    }
    if exact { word } else { None }
}

/// [`lift_with_disk`] for a 64DD title with the user's IPL ROM: `sources`
/// are the disks' data and the IPL image that [`Source::Disk`] and
/// [`Source::Ipl`] name.
#[must_use]
pub fn lift_with_ipl(
    rom: &[u8],
    sources: (&[Vec<u8>], &[u8]),
    report: &Report,
    image_id: [u8; 32],
    hooks: Option<relift_emit::HookSource<'_>>,
) -> Lifted {
    let streams: Vec<Vec<u8>> = report
        .streams
        .iter()
        .map(|s| s.kind.decode(&rom[s.offset..]).unwrap_or_default())
        .collect();
    let fe = N64;
    let successors = std::cell::RefCell::new(BTreeMap::new());
    let mut out = Lifted::default();
    for (si, seg) in report.segments.iter().enumerate() {
        let si = si as u32;
        let units: Vec<_> = report.units.iter().filter(|u| u.segment == si).collect();
        if units.is_empty() {
            continue;
        }
        let Some(link) = seg.link else {
            out.skipped.push((si, "no link address"));
            continue;
        };
        let mapped = match seg.origin {
            SegmentOrigin::Tlb { physical } => Some(physical),
            _ => None,
        };
        if mapped.is_none() && u64::from(link & PHYS) >= RDRAM_END && !in_sp_memory(sext(link)) {
            out.skipped.push((si, "linked outside RDRAM and SP memory"));
            continue;
        }
        let bytes = source_bytes(rom, sources, &streams, seg.source);
        let end = seg.offset.saturating_add(seg.len) as usize;
        let runs = Runs(
            units
                .iter()
                .map(|u| {
                    let first = sext(u.link.unwrap_or(link));
                    (first, first.wrapping_add(u64::from(u.len)))
                })
                .collect(),
        );
        let mut blocks: Blocks = BTreeMap::new();
        for u in &units {
            for k in (0..u.len).step_by(4) {
                let off = (u.offset + k) as usize;
                let pc = sext(u.link.unwrap_or(link).wrapping_add(k));
                let w = be32(bytes, off).unwrap_or(0);
                let slot = if off + 8 <= end {
                    be32(bytes, off + 4).unwrap_or(0)
                } else {
                    0
                };
                let mut r = fe.lift_run(pc, w, slot, |at| {
                    let start = sext(u.link.unwrap_or(link));
                    if let Some(delta) = at.checked_sub(start)
                        && delta < u64::from(u.len)
                        && delta + 4 <= u64::from(u.len)
                    {
                        return be32(bytes, u.offset as usize + delta as usize);
                    }
                    *successors
                        .borrow_mut()
                        .entry(at)
                        .or_insert_with(|| unambiguous_word(report, rom, sources, &streams, at))
                });
                if let Ok(b) = &mut r {
                    dispatch_exit(b, |t| runs.together(pc, t));
                    if let Some(base) = mapped {
                        tlb_fetch(b, base + pc as u32 - link, w, slot);
                    }
                }
                if let Err(e) = &r {
                    out.unlifted.push(Unlifted {
                        segment: si,
                        pc,
                        failure: e.clone(),
                    });
                }
                blocks.insert(pc, (r, u64::from(w) | (u64::from(slot) << 32)));
            }
        }
        out.instructions += blocks.len();
        let mut entries: Vec<u64> = report
            .functions
            .iter()
            .filter(|f| f.segment == si)
            .map(|f| sext(f.addr))
            .filter(|pc| blocks.contains_key(pc))
            .collect();
        entries.sort_unstable();
        entries.dedup();
        fetch_entries(&mut blocks, &entries);
        let mut covered: BTreeSet<u64> = BTreeSet::new();
        let mut fns: BTreeMap<u64, BTreeSet<u64>> = BTreeMap::new();
        let none = BTreeSet::new();
        for &e in &entries {
            let r = reach(&blocks, e, &none);
            covered.extend(&r);
            fns.insert(e, r);
        }
        let found = covered.clone();
        let pcs: Vec<u64> = blocks.keys().copied().collect();
        for pc in pcs {
            if covered.contains(&pc) {
                continue;
            }
            let r = reach(&blocks, pc, &covered);
            covered.extend(&r);
            fns.insert(pc, r);
        }
        let functions: Vec<Function<'_>> = fns
            .iter()
            .map(|(&entry, pcs)| {
                let last = pcs
                    .iter()
                    .copied()
                    .filter(|p| *p >= entry)
                    .max()
                    .unwrap_or(entry);
                Function {
                    entry,
                    name: host_name(si, entry),
                    guest_name: None,
                    span: last - entry + 4,
                    insts: pcs
                        .iter()
                        .map(|pc| {
                            let (r, raw) = &blocks[pc];
                            let i = match r {
                                Ok(block) => Insn::Lifted { block, raw: *raw },
                                Err(e) => Insn::Failed(e),
                            };
                            (*pc, i)
                        })
                        .collect(),
                    tables: BTreeMap::new(),
                    guesses: BTreeMap::new(),
                    entries: BTreeMap::new(),
                    pads: BTreeSet::new(),
                }
            })
            .collect();
        let symbol = unit_symbol(si);
        let opts = Options {
            unit_name: format!("seg{si}"),
            unit_symbol: symbol.clone(),
            module_base: sext(link),
            io_map: io_map(),
            image_id,
            enter_anywhere: Some(u64::MAX),
            entry_ranges: true,
            hooks: hooks
                .filter(|_| mapped.is_none())
                .map_or_else(BTreeMap::new, |source| collect_hooks(&functions, source)),
            ..Options::default()
        };
        let output = relift_emit::emit(&fe, &functions, &[], &opts);
        let index = out.units.len();
        let load_reads = |first: u64, len| {
            (0..len)
                .step_by(4)
                .map(|off| {
                    let pc = first + u64::from(off);
                    if opts.hooks.contains_key(&pc) {
                        return 0;
                    }
                    blocks
                        .get(&pc)
                        .filter(|(b, _)| b.is_ok())
                        .map_or(0, |(_, raw)| super::frontend::load_reads(*raw as u32))
                })
                .collect()
        };
        for u in &units {
            let source = match u.source {
                Source::Rom => 0,
                Source::Stream(n) => n + 1,
                Source::Disk(n) => disk_source(n),
                Source::Ipl => IPL_SOURCE,
            };
            let first = sext(u.link.unwrap_or(link));
            out.code.push(Code {
                unit: index,
                source,
                offset: u.offset,
                len: u.len,
                link: first,
                hash: u.hash,
                load_reads: load_reads(first, u.len),
                physical: mapped.map(|p| p + first as u32 - link),
            });
            if let Some((k0, k1)) = core(&found, first, u.len)
                && (k0, k1) != (0, u.len)
                && u.reloc == 0
            {
                let lo = (u.offset + k0) as usize;
                let hi = (u.offset + k1) as usize;
                out.code.push(Code {
                    unit: index,
                    source,
                    offset: u.offset + k0,
                    len: k1 - k0,
                    link: first.wrapping_add(u64::from(k0)),
                    hash: fnv(bytes.get(lo..hi).unwrap_or_default()),
                    load_reads: load_reads(first.wrapping_add(u64::from(k0)), k1 - k0),
                    physical: mapped.map(|p| p + first as u32 - link + k0),
                });
            }
        }
        out.units.push(SegmentUnit {
            segment: si,
            symbol,
            dir: format!("seg{si}"),
            output,
            functions: functions.len(),
        });
    }
    out
}

/// Collects hooks recognizing the VR4300's `jr ra` with its lifted delay slot,
/// which the emitter represents as a dynamic jump, not an IR return.
#[must_use]
pub fn collect_hooks(
    fns: &[Function<'_>],
    of: relift_emit::HookSource<'_>,
) -> BTreeMap<u64, Vec<relift_emit::Hook>> {
    relift_emit::collect_hooks_by(
        fns,
        of,
        |pc, inst| matches!(inst, Insn::Lifted { block, raw } if *raw as u32 == JR_RA && block.pc == pc && block.len == 8 && block.exit.flow == Flow::Jump),
    )
}

/// The part of the run of `len` bytes at `first` that the functions the
/// analysis entered cover, from the first such word to the last, as byte
/// offsets: the run less the words only the sweep added at its ends, which
/// may be data a loader does not bring along.
fn core(found: &BTreeSet<u64>, first: u64, len: u32) -> Option<(u32, u32)> {
    let end = first.wrapping_add(u64::from(len));
    let mut inside = found.range(first..end);
    let a = *inside.next()?;
    let b = inside.next_back().copied().unwrap_or(a);
    Some(((a - first) as u32, (b + 4 - first) as u32))
}

/// FNV-1a (64-bit) of `b`.
fn fnv(b: &[u8]) -> u64 {
    b.iter().fold(0xCBF2_9CE4_8422_2325, |h, &x| {
        (h ^ u64::from(x)).wrapping_mul(0x0100_0000_01B3)
    })
}

/// The boot variant number the runtime's boot takes: 6101, 6102, 6103,
/// 6105, 6106, 7102 or 8303, or 0 when unknown (booted as 6102).
#[must_use]
pub fn cic_number(boot: Boot) -> u32 {
    match boot {
        Boot::Standard(c) => match c {
            Cic::C6101 => 6101,
            Cic::C6102 => 6102,
            Cic::C6103 => 6103,
            Cic::C6105 => 6105,
            Cic::C6106 => 6106,
            Cic::C7102 => 7102,
            Cic::C8303 => 8303,
            _ => 0,
        },
        Boot::Elf(_) | Boot::Unknown | Boot::Disk { .. } => 0,
        Boot::Ipl => 8303,
    }
}

/// One copy of the high-level disk boot: `len` bytes at `offset` of the
/// physical disk image go to RDRAM physical address `dram`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct DdBootCopy {
    /// The offset in the physical image.
    pub offset: u32,
    /// The length in bytes.
    pub len: u32,
    /// The RDRAM physical address.
    pub dram: u32,
}

/// What a disk title adds to the program: its boot copies, the entry and
/// the imported disk's path.
#[derive(Clone, Debug)]
pub struct DdBoot<'a> {
    /// The boot copies, in LBA order.
    pub copies: Vec<DdBootCopy>,
    /// The entry point (the load address).
    pub entry: u32,
    /// The path of the imported disk, which names its save files; empty
    /// for none.
    pub disk_path: &'a str,
    /// Disks 2 and up as (path, SHA-256 in hex); the runtime can swap them
    /// in, and the hash names each one's save.
    pub more: Vec<(String, String)>,
    /// Whether the pause sheet offers Change disk (`game.disk_menu`).
    pub menu: bool,
}

/// The boot copies of `disk` for the high-level disk boot: for each LBA of
/// `[24, 24 + load_blocks)` its place in the physical image
/// (`lba_to_physical`, so the runtime does no LBA math) and its RDRAM
/// physical address, from the load address on.
///
/// # Errors
///
/// An LBA does not map inside the physical image.
pub fn dd_boot<'a>(
    disk: &Disk,
    disk_path: &'a str,
) -> Result<DdBoot<'a>, relift_n64_formats::Error> {
    let info = disk.load_info();
    let mut dram = info.load_addr & PHYS;
    let mut copies = Vec::new();
    for lba in USER_LBA..USER_LBA + u32::from(info.load_blocks) {
        let (offset, len) = lba_to_physical(disk.disk_type, &disk.system, lba)?;
        copies.push(DdBootCopy {
            offset: offset as u32,
            len: len as u32,
            dram,
        });
        dram = dram.wrapping_add(len as u32);
    }
    Ok(DdBoot {
        copies,
        entry: info.load_addr,
        disk_path,
        more: Vec::new(),
        menu: false,
    })
}

/// What the program file needs besides the units.
#[derive(Clone, Debug)]
pub struct Program<'a> {
    /// The title, for reports.
    pub title: &'a str,
    /// The path of the imported ROM, which names the save files; empty for none.
    pub rom_path: &'a str,
    /// The units' symbols, in [`Code::unit`] order.
    pub units: &'a [String],
    /// The code runs.
    pub code: &'a [Code],
    /// The boot variant ([`cic_number`]).
    pub cic: u32,
    /// The entry point the boot jumps to.
    pub entry: u32,
    /// The developer's picture defaults, `name=value` texts for
    /// `rl_n64_declare_picture` (empty: the console's picture).
    pub picture: &'a [String],
    /// The parallel-rdp pipeline variants a run recorded
    /// (`rdp-variants.txt`), warmed before they are needed; empty for none.
    pub rdp_variants: &'a str,
    /// How the program starts. An app's saves are named after `game` in
    /// its files folder, not after `rom_path`.
    pub launch: Entry,
    /// The disk boot of a 64DD title; `None` for a cartridge-only program,
    /// whose output is then unchanged.
    pub dd: Option<DdBoot<'a>>,
    /// The length of the user's 64DD IPL image `ipl.c` embeds
    /// ([`ipl_c`]); `None` when the project has none.
    pub ipl_len: Option<usize>,
}

#[cfg(test)]
#[test]
fn c_literal_preserves_combining_mark_and_trigraph() {
    assert_eq!(c_string("e\u{301}??/9"), r#""e\314\201\077\077/9""#);
}

use relift_guest::c_string;

/// `rom.c`, which embeds `rom.bin` (the big-endian ROM, empty for a title
/// that is a disk alone) and its build digest.
#[must_use]
pub fn rom_c(rom: &[u8], sha256: [u8; 32]) -> String {
    let mut t = relift_guest::blob::blob_c("rl_n64_rom", "c/rom.bin", rom);
    t.push_str("#include \"n64.h\"\nextern const size_t rl_n64_rom_len;\nextern const rl_n64_rom_identity rl_n64_embedded_rom;\n");
    let _ = writeln!(t, "const size_t rl_n64_rom_len = {}u;", rom.len());
    let crcs = rom
        .get(0x10..0x18)
        .unwrap_or(&[0; 8])
        .iter()
        .map(|b| format!("0x{b:02x}"))
        .collect::<Vec<_>>()
        .join(", ");
    let digest: String = sha256.iter().map(|b| format!("{b:02x}")).collect();
    let _ = writeln!(
        t,
        "const rl_n64_rom_identity rl_n64_embedded_rom = {{ rl_n64_rom, {}u, {{ {crcs} }}, \"{digest}\" }};",
        rom.len()
    );
    t
}

/// `ipl.c`, which embeds `ipl.bin` (the user's 64DD IPL ROM, as supplied).
#[must_use]
pub fn ipl_c(ipl: &[u8]) -> String {
    let mut t = relift_guest::blob::blob_c("rl_n64_ipl", "c/ipl.bin", ipl);
    let _ = writeln!(
        t,
        "#include <stddef.h>\nextern const size_t rl_n64_ipl_len;\nconst size_t rl_n64_ipl_len = {}u;",
        ipl.len()
    );
    t
}

/// `program.c`: the units, the code runs and `main`, which takes the RSP
/// images from `rsp_images.c` ([`crate::rsp::images_c`]).
#[must_use]
pub fn program_c(p: &Program<'_>) -> String {
    program_c_with_mods(p, false)
}

/// [`program_c`] with the shared runtime bundled-mod table when present.
#[must_use]
pub fn program_c_with_mods(p: &Program<'_>, bundled: bool) -> String {
    let mut s = String::from(
        "#include <stddef.h>\n#include <stdint.h>\n#include <string.h>\n#include <relift/finish.h>\n#include \"n64main.h\"\n",
    );
    if bundled {
        s.push_str("extern const rl_mods RL_MODS_BUNDLED;\n");
    }
    let mods = if bundled { "&RL_MODS_BUNDLED" } else { "NULL" };
    for u in p.units {
        let _ = writeln!(s, "extern const rl_unit {u};");
    }
    let units: Vec<String> = p.units.iter().map(|u| format!("&{u}")).collect();
    if units.is_empty() {
        s.push_str("static const rl_unit *const units[] = { NULL };\n");
    } else {
        let _ = writeln!(
            s,
            "static const rl_unit *const units[] = {{ {} }};",
            units.join(", ")
        );
    }
    for (i, c) in p.code.iter().enumerate() {
        if c.load_reads.iter().any(|v| *v != 0) {
            let _ = writeln!(s, "static const uint64_t load_reads_{i}[] = {{");
            for row in c.load_reads.chunks(8) {
                for v in row {
                    let _ = write!(s, "{v:#x}ull,");
                }
                s.push('\n');
            }
            s.push_str("};\n");
        }
    }
    s.push_str("static const rl_n64_code code[] = {\n");
    for (i, c) in p.code.iter().enumerate() {
        let masks = if c.load_reads.iter().any(|v| *v != 0) {
            format!("load_reads_{i}")
        } else {
            "NULL".into()
        };
        let physical = c.physical.map_or(0, |p| p + 1);
        let _ = writeln!(
            s,
            "    {{ {}u, {}u, {:#x}u, {:#x}u, UINT64_C({:#x}), UINT64_C({:#x}), {masks}, {physical:#x}u }},",
            c.unit, c.source, c.offset, c.len, c.link, c.hash
        );
    }
    if p.code.is_empty() {
        s.push_str("    { 0u, 0u, 0u, 0u, 0u, 0u, NULL, 0u },\n");
    }
    s.push_str("};\nstatic const char *const picture[] = { ");
    for d in p.picture {
        let _ = write!(s, "{}, ", c_string(d));
    }
    s.push_str("NULL };\n");
    let _ = writeln!(
        s,
        "const char *const rl_n64_rdp_variants = {};",
        if p.rdp_variants.is_empty() {
            "NULL".to_string()
        } else {
            c_string(p.rdp_variants)
        }
    );
    s.push_str("extern const uint8_t rl_n64_rom[];\nextern const size_t rl_n64_rom_len;\nextern const rl_n64_rom_identity rl_n64_embedded_rom;\nextern const rl_rsp_image *const rl_n64_rsp_images[];\nextern const uint32_t rl_n64_rsp_count;\nRL_TEXT_BOUNDS_DEFINE()\nextern int relift_info_main(void);\n#if defined(__wasi__)\n#define RL_N64_RENDERER NULL\n#else\nextern const rl_n64_renderer rl_n64_prdp;\n#define RL_N64_RENDERER &rl_n64_prdp\n#endif\n");
    let mobile = |s: &mut String, header: &str, sig: &str, init: &str, dir: &str| {
        let _ = write!(
            s,
            "#include <stdio.h>\n#include <relift/{header}>\n#include <relift/settings.h>\n{sig}\n{{\n    {init}();\n    rl_settings_set_app(\"relift\");\n    if (argc > 1 && strcmp(argv[1], \"--relift-info\") == 0)\n        return rl_finish_main(relift_info_main());\n    const char *dir = {dir}();\n    char rom_path[4096];\n    snprintf(rom_path, sizeof rom_path, \"%s/game\", dir ? dir : \".\");\n"
        );
    };
    if let Some(dd) = &p.dd {
        s.push_str("static const rl_n64_dd_boot_copy dd_boot[] = {\n");
        for c in &dd.copies {
            let _ = writeln!(
                s,
                "    {{ {:#x}u, {:#x}u, {:#x}u }},",
                c.offset, c.len, c.dram
            );
        }
        if dd.copies.is_empty() {
            s.push_str("    { 0u, 0u, 0u },\n");
        }
        s.push_str("};\n");
    }
    let dd_tail = p.dd.as_ref().map_or_else(String::new, |dd| {
        format!(
            ", dd_boot, {}u, {:#x}u, {}",
            dd.copies.len(),
            dd.entry,
            c_string(dd.disk_path)
        )
    });
    let more_tail =
        p.dd.as_ref()
            .filter(|dd| !dd.more.is_empty())
            .map_or_else(String::new, |dd| {
                s.push_str("static const rl_n64_disk more_disks[] = {\n");
                for (path, sha) in &dd.more {
                    let _ = writeln!(s, "    {{ {}, {} }},", c_string(path), c_string(sha));
                }
                s.push_str("};\n");
                format!(
                    ", .more_disks = more_disks, .more_disk_count = {}u{}",
                    dd.more.len(),
                    if dd.menu { ", .disk_menu = true" } else { "" }
                )
            });
    let ipl_tail = p.ipl_len.map_or_else(String::new, |n| {
        s.push_str("extern const uint8_t rl_n64_ipl[];\nextern const size_t rl_n64_ipl_len;\n");
        format!(", .ipl = rl_n64_ipl, .ipl_len = {n}u")
    });
    let rom_path = match p.launch {
        Entry::Android => {
            mobile(
                &mut s,
                "android.h",
                "__attribute__((visibility(\"default\"))) int SDL_main(int argc, char **argv)",
                "rl_android_init",
                "rl_android_files_dir",
            );
            "rom_path".to_string()
        }
        Entry::Ios => {
            mobile(
                &mut s,
                "ios.h",
                "int rl_ios_main(int argc, char **argv)",
                "rl_ios_init",
                "rl_ios_documents_dir",
            );
            "rom_path".to_string()
        }
        Entry::Main => {
            s.push_str("#if defined(__wasi__)\nint rl_wasi_boot(int argc, char **argv)\n{\n#else\nint main(int argc, char **argv)\n{\n    if (argc > 1 && strcmp(argv[1], \"--relift-info\") == 0)\n        return rl_finish_main(relift_info_main());\n#endif\n");
            c_string(p.rom_path)
        }
    };
    let _ = write!(
        s,
        "    rl_n64_program prog = {{ rl_n64_rom, rl_n64_rom_len, units, {}u, code, {}u, rl_n64_rsp_images, rl_n64_rsp_count, {}, {}u, {:#x}u, {rom_path}, RL_N64_RENDERER, picture, {mods}, &rl_n64_embedded_rom{dd_tail}{more_tail}{ipl_tail} }};\n    int status = rl_n64_main(&prog, argc, argv);\n{}    return rl_finish_main(status);\n}}\n",
        p.units.len(),
        p.code.len(),
        c_string(p.title),
        p.cic,
        p.entry,
        match p.launch {
            Entry::Ios => "    rl_ios_flush();\n",
            Entry::Android | Entry::Main => "",
        }
    );
    s
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_jr_ra_places_a_return_hook_before_the_delay_slot() {
        let entry = sext(0x8000_1000);
        let words = [0x03e0_0008, 0x2402_0001, 0x0320_0008, 0, 0x03e0_f809, 0];
        let blocks: Vec<_> = words
            .iter()
            .enumerate()
            .map(|(i, &w)| {
                let pc = entry + 4 * i as u64;
                let slot = words.get(i + 1).copied().unwrap_or(0);
                (pc, w, N64.lift_at(pc, w, slot).expect("lifts"))
            })
            .collect();
        assert_eq!(blocks[0].2.len, 8);
        let f = Function {
            entry,
            name: "f".into(),
            guest_name: None,
            span: 24,
            insts: blocks
                .iter()
                .map(|(pc, word, block)| {
                    (
                        *pc,
                        Insn::Lifted {
                            block,
                            raw: u64::from(*word),
                        },
                    )
                })
                .collect(),
            tables: BTreeMap::new(),
            guesses: BTreeMap::new(),
            entries: BTreeMap::new(),
            pads: BTreeSet::new(),
        };
        let hooks = collect_hooks(&[f], &|_, insts| {
            insts
                .iter()
                .filter(|(_, returns)| *returns)
                .map(|(pc, _)| {
                    (
                        *pc,
                        vec![relift_emit::Hook {
                            name: "on_return".into(),
                            may_return: false,
                        }],
                    )
                })
                .collect()
        });
        assert_eq!(hooks.keys().copied().collect::<Vec<_>>(), [entry]);
    }

    #[test]
    fn the_core_of_a_run_drops_only_its_sweep_only_ends() {
        let found: BTreeSet<u64> = [0x110, 0x114, 0x120].into_iter().collect();
        assert_eq!(core(&found, 0x100, 0x40), Some((0x10, 0x24)));
        assert_eq!(core(&found, 0x110, 0x14), Some((0, 0x14)));
        assert_eq!(core(&found, 0x200, 0x40), None);
    }
    use relift_n64_formats::synth::{self, Spec};

    /// A ROM whose boot image at 0x80001000 calls a leaf and loops.
    fn rom() -> Vec<u8> {
        let mut r = synth::rom(&Spec {
            entry: 0x8000_1000,
            crc_as: Some(Cic::C6102),
            ..Spec::default()
        });
        let code: [u32; 6] = [
            0x0C00_0404, // jal 0x80001010
            0x0000_0000,
            0x1000_FFFF, // b .
            0x0000_0000,
            0x03E0_0008, // jr ra
            0x2402_0001, // li v0, 1
        ];
        for (i, w) in code.iter().enumerate() {
            r[0x1000 + 4 * i..0x1004 + 4 * i].copy_from_slice(&w.to_be_bytes());
        }
        r
    }

    /// A ROM whose boot image calls a leaf in a code run of its own, past
    /// data.
    fn two_runs() -> Vec<u8> {
        let mut r = rom();
        for i in 0..0x40 {
            let at = 0x1020 + 4 * i;
            r[at..at + 4].copy_from_slice(&0xDEAD_BEEFu32.to_be_bytes());
        }
        let code: [(usize, u32); 4] = [
            (0x1000, 0x0C00_0440), // jal 0x80001100
            (0x1010, 0x1000_FFFF), // b . (the old leaf is gone)
            (0x1100, 0x03E0_0008), // jr ra
            (0x1104, 0x2402_0001), // li v0, 1
        ];
        for (at, w) in code {
            r[at..at + 4].copy_from_slice(&w.to_be_bytes());
        }
        r
    }

    #[test]
    fn a_call_into_another_code_run_goes_through_dispatch() {
        let r = two_runs();
        let report = relift_n64_analyze::analyze_with(
            &r,
            relift_n64_analyze::Options {
                cic: Some(Cic::C6102),
            },
        )
        .expect("analyzes");
        let runs: Vec<Option<u32>> = report.units.iter().map(|u| u.link).collect();
        assert_eq!(runs, [Some(0x8000_1000), Some(0x8000_1100)]);
        let l = lift(&r, &report, [0; 32]);
        let c: String = l.units[0]
            .output
            .files
            .iter()
            .map(|f| f.text.as_str())
            .collect();
        assert!(
            c.contains("rl_indirect(c, UINT64_C(0xffffffff80001100))"),
            "{c}"
        );
        assert!(!c.contains("rc = n64_s0_80001100(c, mem)"), "{c}");
    }

    #[test]
    fn a_load_in_a_call_slot_stalls_for_a_known_cross_run_consumer() {
        fn charge(consumer: u32) -> u64 {
            let mut r = two_runs();
            for (at, word) in [
                (0x1004, 0x8c83_0000u32),
                (0x1100, consumer),
                (0x1104, 0x03e0_0008),
                (0x1108, 0),
            ] {
                r[at..at + 4].copy_from_slice(&word.to_be_bytes());
            }
            let report = relift_n64_analyze::analyze_with(
                &r,
                relift_n64_analyze::Options {
                    cic: Some(Cic::C6102),
                },
            )
            .expect("analyzes");
            let runs: Vec<_> = report.units.iter().map(|u| u.link).collect();
            assert_eq!(runs, [Some(0x8000_1000), Some(0x8000_1100)]);
            let lifted = lift(&r, &report, [0; 32]);
            assert!(lifted.unlifted.is_empty());
            let c: String = lifted.units[0]
                .output
                .files
                .iter()
                .map(|f| f.text.as_str())
                .collect();
            assert!(c.contains("rl_indirect(c, UINT64_C(0xffffffff80001100))"));
            c.match_indices("budget -= INT64_C(")
                .map(|(at, key)| {
                    c[at + key.len()..]
                        .split_once(')')
                        .expect("clock literal")
                        .0
                        .parse::<u64>()
                        .expect("decimal clock literal")
                })
                .sum()
        }
        let independent = charge(0x24a2_0001);
        assert!(independent > 0);
        assert_eq!(charge(0x2462_0001), independent + 1);
    }

    #[test]
    fn cross_run_timing_refuses_conflicting_overlay_words() {
        let r = two_runs();
        let mut report = relift_n64_analyze::analyze_with(
            &r,
            relift_n64_analyze::Options {
                cic: Some(Cic::C6102),
            },
        )
        .expect("analyzes");
        let target = sext(0x8000_1100);
        let original = unambiguous_word(&report, &r, (&[], &[]), &[], target);
        assert_eq!(original, Some(0x03e0_0008));
        let mut overlay = report.units[1];
        overlay.offset = report.units[0].offset;
        overlay.len = 4;
        report.units.push(overlay);
        assert_eq!(unambiguous_word(&report, &r, (&[], &[]), &[], target), None);
    }

    #[test]
    fn the_boot_segment_lifts_into_one_unit_with_its_code_runs() {
        let r = rom();
        let report = relift_n64_analyze::analyze_with(
            &r,
            relift_n64_analyze::Options {
                cic: Some(Cic::C6102),
            },
        )
        .expect("analyzes");
        let l = lift(&r, &report, [0; 32]);
        assert!(l.unlifted.is_empty(), "{:?}", l.unlifted);
        assert_eq!(l.units.len(), 1);
        let c: String = l.units[0]
            .output
            .files
            .iter()
            .map(|f| f.text.as_str())
            .collect();
        assert!(c.contains("n64_s0_80001000"), "{c}");
        assert!(c.contains("rl_mips_call(c,"), "{c}");
        assert!(
            l.code
                .iter()
                .any(|k| k.link == 0xFFFF_FFFF_8000_1000 && k.source == 0)
        );
        let p = program_c(&Program {
            title: "T",
            rom_path: "",
            units: &[l.units[0].symbol.clone()],
            code: &l.code,
            cic: cic_number(report.boot),
            entry: report.entry,
            picture: &["upscale=2x".into()],
            rdp_variants: "",
            launch: Entry::Main,
            dd: None,
            ipl_len: None,
        });
        assert!(p.contains("units[] = { &rl_unit_n64_s0 }"), "{p}");
        assert!(p.contains("picture[] = { \"upscale=2x\", NULL };"), "{p}");
        assert!(
            p.contains("RL_N64_RENDERER, picture, NULL, &rl_n64_embedded_rom }"),
            "{p}"
        );
        assert!(
            p.contains("#if defined(__wasi__)\nint rl_wasi_boot(int argc, char **argv)"),
            "{p}"
        );
        assert!(
            p.contains("const char *const rl_n64_rdp_variants = NULL;"),
            "{p}"
        );
        assert!(p.contains("\"T\", 6102u, 0x80001000u"), "{p}");
        assert!(p.contains("int main(int argc"), "{p}");
        let app = program_c(&Program {
            title: "T",
            rom_path: "/home/rom.z64",
            units: &[l.units[0].symbol.clone()],
            code: &l.code,
            cic: cic_number(report.boot),
            entry: report.entry,
            picture: &[],
            rdp_variants: "0123 0=1\n",
            launch: Entry::Ios,
            dd: None,
            ipl_len: None,
        });
        assert!(app.contains("int rl_ios_main(int argc"), "{app}");
        assert!(app.contains("rl_ios_documents_dir()"), "{app}");
        assert!(
            app.contains("0x80001000u, rom_path, RL_N64_RENDERER"),
            "{app}"
        );
        assert!(
            app.contains("rl_n64_rdp_variants = \"0123 0=1\\012\";"),
            "{app}"
        );
        assert!(app.contains("rl_ios_flush();"), "{app}");
        assert!(
            !app.contains("/home/rom.z64") && !app.contains("int main("),
            "{app}"
        );
    }

    #[test]
    fn a_disk_title_lists_its_boot_copies_and_a_cartridge_one_does_not() {
        use relift_n64_formats::synth;
        let boot = vec![0u8; 0x4D08 + 0x100];
        let disk = Disk::parse(&synth::disk(0, 0x8010_0000, &boot)).expect("parses");
        let dd = dd_boot(&disk, "/g/disk.ndd").expect("copies");
        assert_eq!(dd.entry, 0x8010_0000);
        assert_eq!(dd.copies.len(), 2);
        let (o0, l0) = lba_to_physical(0, &disk.system, 24).expect("lba");
        let (o1, l1) = lba_to_physical(0, &disk.system, 25).expect("lba");
        assert_eq!(
            dd.copies[..],
            [
                DdBootCopy {
                    offset: o0 as u32,
                    len: l0 as u32,
                    dram: 0x0010_0000
                },
                DdBootCopy {
                    offset: o1 as u32,
                    len: l1 as u32,
                    dram: 0x0010_0000 + l0 as u32
                },
            ]
        );
        let base = Program {
            title: "T",
            rom_path: "",
            units: &[],
            code: &[],
            cic: 0,
            entry: 0x8010_0000,
            picture: &[],
            rdp_variants: "",
            launch: Entry::Main,
            dd: None,
            ipl_len: None,
        };
        let cart = program_c(&base);
        assert!(!cart.contains("dd_boot"), "{cart}");
        assert!(cart.contains("&rl_n64_embedded_rom };"), "{cart}");
        let p = program_c(&Program {
            dd: Some(dd),
            ..base
        });
        assert!(
            p.contains("static const rl_n64_dd_boot_copy dd_boot[] = {"),
            "{p}"
        );
        assert!(
            p.contains(&format!("{{ {o0:#x}u, {l0:#x}u, 0x100000u }},")),
            "{p}"
        );
        assert!(
            p.contains("&rl_n64_embedded_rom, dd_boot, 2u, 0x80100000u, \"/g/disk.ndd\" };"),
            "{p}"
        );
    }

    #[test]
    fn a_title_with_more_disks_lists_them_and_gives_each_source_a_distinct_id() {
        use relift_n64_formats::synth;
        let boot = vec![0u8; 0x4D08];
        let disk = Disk::parse(&synth::disk(0, 0x8010_0000, &boot)).expect("parses");
        let mut dd = dd_boot(&disk, "/g/disk.n64dd").expect("copies");
        dd.more = vec![("/g/disk2.n64dd".into(), "ab".repeat(32))];
        let p = program_c(&Program {
            title: "T",
            rom_path: "",
            units: &[],
            code: &[],
            cic: 6102,
            entry: 0x8000_1000,
            picture: &[],
            rdp_variants: "",
            launch: Entry::Main,
            dd: Some(dd),
            ipl_len: None,
        });
        assert!(
            p.contains("static const rl_n64_disk more_disks[] = {"),
            "{p}"
        );
        assert!(p.contains("\"/g/disk2.n64dd\""), "{p}");
        assert!(
            p.contains(".more_disks = more_disks, .more_disk_count = 1u"),
            "{p}"
        );
        let ids: Vec<u32> = (0..4).map(disk_source).collect();
        assert_eq!(ids, [DISK_SOURCE, 0xFFFF_FFFC, 0xFFFF_FFFB, 0xFFFF_FFFA]);
        assert!(!ids.contains(&IPL_SOURCE));
    }

    #[test]
    fn an_ipl_title_embeds_the_ipl_and_passes_it_to_the_program() {
        let base = Program {
            title: "T",
            rom_path: "",
            units: &[],
            code: &[],
            cic: 8303,
            entry: 0xA400_0040,
            picture: &[],
            rdp_variants: "",
            launch: Entry::Main,
            dd: None,
            ipl_len: Some(0x1000),
        };
        let p = program_c(&base);
        assert!(p.ends_with("&rl_n64_embedded_rom, .ipl = rl_n64_ipl, .ipl_len = 4096u };\n    int status = rl_n64_main(&prog, argc, argv);\n    return rl_finish_main(status);\n}\n") || p.contains(".ipl = rl_n64_ipl, .ipl_len = 4096u }"), "{p}");
        assert!(p.contains("extern const uint8_t rl_n64_ipl[];"), "{p}");
        assert!(
            !program_c(&Program {
                ipl_len: None,
                ..base
            })
            .contains("rl_n64_ipl")
        );
        let c = ipl_c(&[1, 2, 3, 4]);
        assert!(
            c.contains("rl_n64_ipl_len = 4u;") && c.contains("c/ipl.bin"),
            "{c}"
        );
        assert_eq!(cic_number(Boot::Ipl), 8303);
    }
}
