//! A cartridge's units lifted into C units and the program files that run
//! them.
//!
//! Every unit `relift-nds-analyze` reads (each processor's static binary
//! with its code autoload blocks, each overlay) becomes a C unit of its own,
//! named by its id and the hash of its bytes. A function found in a unit's
//! run belongs to the unit that holds its entry; the static binary's code
//! an overlay run finds joins the static unit. The first instruction of
//! every function checks, as the CPU enters it, that memory holds the bytes
//! it was lifted from; when it does not (another overlay is loaded there,
//! the game rewrote the code), the runtime goes on in the function of
//! another unit lifted from the bytes there, or stops with a report of the
//! CPU, the address and the bytes. Code no unit holds is never
//! interpreted: it stops the program the same way.
//!
//! With a cold copy ([`Cold`]), each unit also gets a second C unit that
//! dispatch enters at any instruction (the shared mechanism of the Switch
//! build: `enter_anywhere` in pieces, `RL_FN_RANGE` entries, direct calls
//! to the hot functions by name). The runtime goes there when a jump lands
//! inside a lifted function rather than at its entry, such as a thread's
//! context restored to the instruction after the one that saved it, once
//! the bytes of the function that holds the address match memory.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

use relift_emit::{Function, Insn, Options, Output};
use relift_guest::LiftFailure;
use relift_ir::{Block, Flow, Next};
use relift_nds_analyze::{EdgeKind, Loc, Program as Units, Report, UnitId, UnitReport};
use relift_nds_formats::Cpu;
use relift_nds_formats::checksum::{hex, sha256};

use crate::frontend::{Entry, Nds, RAW_THUMB, device_map};

/// An instruction that did not lift.
#[derive(Clone, Debug)]
pub struct Unlifted {
    /// The unit.
    pub unit: UnitId,
    /// Where.
    pub at: Loc,
    /// Why.
    pub failure: LiftFailure,
}

/// A lifted function as the runtime checks it at entry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Checked {
    /// The entry, with bit 0 set in Thumb state.
    pub at: u32,
    /// The bytes it was lifted from: where they start in the unit's blob
    /// and how many (from the entry, aligned).
    pub offset: u32,
    /// The length.
    pub len: u32,
    /// The host function.
    pub name: String,
}

/// One lifted unit.
#[derive(Clone, Debug)]
pub struct LiftedUnit {
    /// Which unit.
    pub id: UnitId,
    /// The directory of its C files and the stem of its symbols: the unit's
    /// name and the first bytes of its hash.
    pub dir: String,
    /// The C symbol of its `rl_unit`.
    pub symbol: String,
    /// The emitted files.
    pub output: Output,
    /// The functions, in the order of the entry checks' indices.
    pub functions: Vec<Checked>,
    /// The bytes the entry checks compare.
    pub blob: Vec<u8>,
    /// The cold copy, with the C symbol of its `rl_unit`.
    pub cold: Option<(String, Output)>,
    /// With a cold copy, the runs of consecutive instruction bytes of each
    /// function, which a cold entry compares with memory.
    pub runs: Vec<Run>,
}

/// A run of consecutive bytes one function was lifted from.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Run {
    /// The first address.
    pub at: u32,
    /// Where the bytes start in the unit's blob.
    pub offset: u32,
    /// How many bytes.
    pub len: u32,
    /// The function's index in the unit's checks.
    pub function: u32,
}

/// How to emit the cold copy of each unit.
#[derive(Clone, Copy, Debug)]
pub struct Cold {
    /// The most bytes of C per C function.
    pub piece_bytes: usize,
}

/// Everything a cartridge lifts to.
#[derive(Clone, Debug)]
pub struct Lifted {
    /// The units, the static binaries first.
    pub units: Vec<LiftedUnit>,
    /// Instructions lifted.
    pub instructions: usize,
    /// Instructions that did not lift.
    pub unlifted: Vec<Unlifted>,
    /// Entries left out because another function of the unit has the
    /// address and the same bytes.
    pub shadowed: Vec<(UnitId, Loc)>,
}

impl Lifted {
    /// Functions in all units.
    #[must_use]
    pub fn functions(&self) -> usize {
        self.units.iter().map(|u| u.functions.len()).sum()
    }
}

/// The short name of a unit in symbols and directories.
#[must_use]
pub fn tag(id: UnitId) -> String {
    id.name().replace('-', "_")
}

/// The letter of a CPU in host names.
fn cpu_digit(cpu: Cpu) -> char {
    match cpu {
        Cpu::Arm9 => '9',
        Cpu::Arm7 => '7',
    }
}

/// The host name of the function at `l` in unit `id`: `variant` is its
/// place among the unit's functions at that address whose bytes differ.
#[must_use]
pub fn host_name(id: UnitId, l: Loc, variant: usize) -> String {
    let copy = l.copy.map(|c| format!("_c{c}")).unwrap_or_default();
    let v = if variant > 0 {
        format!("_v{variant}")
    } else {
        String::new()
    };
    format!(
        "nds{}_{}_{}_{:08x}{copy}{v}",
        cpu_digit(id.cpu()),
        tag(id),
        if l.thumb { 't' } else { 'a' },
        l.addr
    )
}

/// The images a run lifts from: base and bytes.
type Images<'a> = Vec<(u32, &'a [u8])>;

/// The bytes at `l` and the address they start at: the run's RAM copy, or
/// the image that holds it.
fn image<'a>(images: &Images<'a>, report: &'a Report, l: Loc) -> Option<(&'a [u8], u32)> {
    if let Some(c) = l.copy.and_then(|c| report.copies.get(usize::from(c))) {
        return Some((&c.bytes, c.dst));
    }
    images.iter().find_map(|&(b, d)| {
        let off = l.addr.checked_sub(b)? as usize;
        (off < d.len()).then_some((d, b))
    })
}

/// The bytes the runtime's entry check compares for the function at `l`
/// ([`entry_span`]): what tells apart functions that different copies put
/// at one address.
fn head<'a>(images: &Images<'a>, report: &'a Report, l: Loc) -> Option<&'a [u8]> {
    let (img, base) = image(images, report, l)?;
    let off = l.addr.wrapping_sub(base) as usize;
    let n = entry_span(report.functions.get(&l)?, l) as usize;
    img.get(off..(off + n).min(img.len()))
}

/// Whether two functions' heads ([`head`]) hold the same code: runs that
/// found more or less of one function see heads of different lengths.
fn same_code(a: &[u8], b: &[u8]) -> bool {
    let n = a.len().min(b.len());
    a[..n] == b[..n]
}

/// How many bytes from `entry` the instructions of `f` cover without a
/// gap: what the entry check compares. Code the function reaches past a
/// gap (a vector's jump to its handler) is not part of it, as the bytes
/// between can be data.
fn entry_span(f: &relift_nds_analyze::Function, entry: Loc) -> u32 {
    let mut end = entry.addr + entry.size();
    for i in f.instructions.keys().filter(|i| i.addr >= entry.addr) {
        if i.addr > end {
            break;
        }
        end = end.max(i.addr + i.size());
    }
    end - entry.addr
}

fn raw(img: &[u8], base: u32, l: Loc) -> u64 {
    let off = l.addr.wrapping_sub(base) as usize;
    let v = img
        .get(off..off + l.size() as usize)
        .unwrap_or_default()
        .iter()
        .rev()
        .fold(0u64, |a, b| (a << 8) | u64::from(*b));
    if l.thumb { v | RAW_THUMB } else { v }
}

type Blocks = BTreeMap<u64, (Result<Block, LiftFailure>, u64)>;

/// C module identifier used for bundled hooks and RL_ADDR.
#[must_use]
pub fn hook_module(id: UnitId) -> String {
    match id {
        UnitId::Static(Cpu::Arm9) => "arm9".to_owned(),
        _ => tag(id),
    }
}

/// Resolve only within this unit's decompressed image, never by shared VA.
#[must_use]
pub fn hook_address(unit: &relift_nds_analyze::Unit, module: &str, offset: u64) -> Option<u64> {
    (offset < unit.bytes.len() as u64 && hook_module(unit.id) == module)
        .then(|| u64::from(unit.base) + offset)
}

/// Where the code mods' hooks go: given a unit, a function's entry and its
/// instructions (address, whether it returns), the hooks by instruction.
pub type HookSource<'a> =
    &'a (dyn Fn(UnitId, u64, &[(u64, bool)]) -> BTreeMap<u64, Vec<relift_emit::Hook>> + Sync);

/// The instructions of a function that neither its entry nor its jump
/// tables reach by falling through or by constant branches: where its
/// computed jumps can land inside it. A block that only branches to itself
/// is a landing.
fn landings(blocks: &Blocks, entry: u32, tables: &BTreeMap<u64, Vec<u64>>) -> Vec<u64> {
    let succ = |pc: u64| -> Vec<u64> {
        let Some((Ok(b), _)) = blocks.get(&pc) else {
            return Vec::new();
        };
        let mut out = match b.exit.next {
            Next::Const(t) => vec![t],
            Next::Select {
                taken, not_taken, ..
            } => vec![taken, not_taken],
            Next::Dynamic(_) => Vec::new(),
        };
        if !matches!(b.exit.flow, Flow::Jump)
            || b.insts
                .iter()
                .any(|i| matches!(i.op, relift_ir::Op::Guard(..)))
        {
            out.push(pc + u64::from(b.len));
        }
        out
    };
    let mut reached: BTreeSet<u64> = tables.values().flatten().copied().collect();
    reached.insert(u64::from(entry));
    let mut todo: Vec<u64> = reached.iter().copied().collect();
    while let Some(pc) = todo.pop() {
        for t in succ(pc) {
            if blocks.contains_key(&t) && reached.insert(t) {
                todo.push(t);
            }
        }
    }
    blocks
        .keys()
        .copied()
        .filter(|pc| !reached.contains(pc))
        .collect()
}

/// A function to emit: entry, instructions, span, jump tables and the
/// places a suspended thread resumes at inside it.
struct Lifting {
    entry: Loc,
    variant: usize,
    insts: Vec<(u64, Result<Block, LiftFailure>, u64)>,
    span: u64,
    tables: BTreeMap<u64, Vec<u64>>,
    resumes: Vec<Loc>,
}

/// A function a unit lifts: its entry, the run that found it, the run's
/// images, and the places a suspended thread resumes at inside it.
struct PendingFn<'a> {
    entry: Loc,
    report: &'a Report,
    images: Images<'a>,
    resumes: BTreeSet<Loc>,
}

/// What one unit collects before it is emitted.
struct Pending<'a> {
    id: UnitId,
    hash: [u8; 32],
    /// The functions by address, state and variant (its place among the
    /// functions at that address whose bytes differ).
    fns: BTreeMap<(u32, bool, usize), PendingFn<'a>>,
}

/// Lifts every unit of `units`, as `reports` (its analysis) found them;
/// `image_id` identifies the cartridge to the runtime; `cold` asks for the
/// cold copy of every unit.
#[must_use]
pub fn lift(
    units: &Units,
    reports: &[UnitReport],
    image_id: [u8; 32],
    cold: Option<Cold>,
) -> Lifted {
    lift_with_hooks(units, reports, image_id, cold, None)
}

/// [`lift`] with optional hooks scoped to one static binary or overlay.
#[must_use]
pub fn lift_with_hooks(
    units: &Units,
    reports: &[UnitReport],
    image_id: [u8; 32],
    cold: Option<Cold>,
    hooks: Option<HookSource<'_>>,
) -> Lifted {
    let mut pending: Vec<Pending<'_>> = units
        .units
        .iter()
        .map(|u| Pending {
            id: u.id,
            hash: u.sha256.unwrap_or_else(|| {
                let p = units.processors.iter().find(|p| p.cpu == u.id.cpu());
                let mut all = Vec::new();
                for (b, d) in p.map(|p| p.segments.as_slice()).unwrap_or_default() {
                    all.extend_from_slice(&b.to_le_bytes());
                    all.extend_from_slice(d);
                }
                sha256(&all)
            }),
            fns: BTreeMap::new(),
        })
        .collect();
    let mut shadowed = Vec::new();
    for r in reports {
        let Some(ui) = units.units.iter().position(|u| u.id == r.id) else {
            continue;
        };
        let cpu = r.id.cpu();
        let Some(p) = units.processors.iter().find(|p| p.cpu == cpu) else {
            continue;
        };
        let statics: Images<'_> = p.segments.iter().map(|(b, d)| (*b, d.as_slice())).collect();
        let mut images = statics.clone();
        if r.id.loaded() {
            let u = &units.units[ui];
            images.push((u.base, u.bytes.as_slice()));
        }
        let static_unit = units.units.iter().position(|u| u.id == UnitId::Static(cpu));
        for (entry, f) in &r.report.functions {
            if f.instructions.is_empty() {
                continue;
            }
            let in_static = statics
                .iter()
                .any(|(b, d)| entry.addr.wrapping_sub(*b) < d.len() as u32);
            let (lo, hi) = r.range;
            let owner = match (r.id, entry.copy) {
                (UnitId::Static(_), _) => ui,
                (_, Some(_)) => ui,
                (_, None) if (lo..hi).contains(&entry.addr) => ui,
                (_, None) if in_static => match static_unit {
                    Some(s) => s,
                    None => continue,
                },
                (_, None) => continue,
            };
            let Some(bytes) = head(&images, &r.report, *entry) else {
                continue;
            };
            let slot = &mut pending[owner].fns;
            let same: Vec<_> = slot
                .range((entry.addr, entry.thumb, 0)..=(entry.addr, entry.thumb, usize::MAX))
                .map(|(_, pf)| (pf.entry, head(&pf.images, pf.report, pf.entry)))
                .collect();
            if let Some((had, _)) = same
                .iter()
                .find(|(_, b)| b.is_some_and(|b| same_code(b, bytes)))
            {
                if had != entry {
                    shadowed.push((pending[owner].id, *entry));
                }
                continue;
            }
            slot.insert(
                (entry.addr, entry.thumb, same.len()),
                PendingFn {
                    entry: *entry,
                    report: &r.report,
                    images: images.clone(),
                    resumes: BTreeSet::new(),
                },
            );
        }
    }
    let mut placed: Vec<BTreeSet<(u32, bool)>> = vec![BTreeSet::new(); pending.len()];
    for r in reports {
        for (at, body) in &r.resumes {
            for (p, placed) in pending.iter_mut().zip(&mut placed) {
                let key = (at.addr, at.thumb);
                let starts = p
                    .fns
                    .range((at.addr, at.thumb, 0)..=(at.addr, at.thumb, usize::MAX))
                    .next()
                    .is_some();
                if p.id.cpu() != r.id.cpu() || starts || placed.contains(&key) {
                    continue;
                }
                if let Some(f) = p
                    .fns
                    .range_mut((body.addr, body.thumb, 0)..=(body.addr, body.thumb, usize::MAX))
                    .map(|(_, f)| f)
                    .find(|f| f.entry == *body)
                    && f.report
                        .functions
                        .get(body)
                        .is_some_and(|f| f.instructions.contains_key(at))
                {
                    f.resumes.insert(*at);
                    placed.insert(key);
                }
            }
        }
    }
    let mut unlifted = Vec::new();
    let mut instructions = BTreeSet::new();
    let mut out = Vec::new();
    for (k, p) in pending.iter().enumerate() {
        let cpu = p.id.cpu();
        let calls: BTreeSet<u32> = p
            .fns
            .values()
            .flat_map(|pf| {
                pf.report
                    .functions
                    .get(&pf.entry)
                    .into_iter()
                    .flat_map(|f| f.linked.iter().map(|l| l.addr))
            })
            .collect();
        let fe = Nds::with_calls(cpu, calls);
        let mut liftings = Vec::new();
        let mut checks = Vec::new();
        let mut blob = Vec::new();
        let mut runs = Vec::new();
        let mut resume_checks = Vec::new();
        let resume_base = p.fns.len();
        for (index, (&(_, _, variant), pf)) in p.fns.iter().enumerate() {
            let (entry, report, images) = (&pf.entry, pf.report, &pf.images);
            let f = &report.functions[entry];
            let resumes: Vec<_> = pf.resumes.iter().copied().collect();
            let check_base = resume_base + resume_checks.len();
            if cold.is_some() || !resumes.is_empty() {
                let mut spans: Vec<(&[u8], u32, Loc, u32)> = Vec::new();
                for &l in f.instructions.keys() {
                    let Some((img, base)) = image(images, report, l) else {
                        continue;
                    };
                    let end = l.addr + l.size();
                    match spans.last_mut() {
                        Some((i, b, _, e))
                            if *b == base && std::ptr::eq(*i, img) && l.addr <= *e =>
                        {
                            *e = (*e).max(end);
                        }
                        _ => spans.push((img, base, l, end)),
                    }
                }
                let mut spans = spans.into_iter().peekable();
                while let Some((img, base, begin, end)) = spans.next() {
                    let at = begin.addr;
                    let first = resumes.partition_point(|r| *r < begin);
                    let last = resumes.partition_point(|r| {
                        r.addr < end && spans.peek().is_none_or(|(_, _, next, _)| r < next)
                    });
                    let start = if cold.is_some() {
                        at
                    } else if first < last {
                        resumes[first].addr
                    } else {
                        continue;
                    };
                    let off = (start - base) as usize;
                    let n = ((end - start) as usize).min(img.len() - off);
                    let offset = blob.len() as u32;
                    if cold.is_some() {
                        runs.push(Run {
                            at,
                            offset,
                            len: n as u32,
                            function: index as u32,
                        });
                    }
                    // A resume beyond a gap must check its own run, not just the
                    // first instruction it may share with another overlay.
                    for &r in &resumes[first..last] {
                        let skip = r.addr - start;
                        resume_checks.push(Checked {
                            at: r.addr | u32::from(r.thumb),
                            offset: offset + skip,
                            len: n as u32 - skip,
                            name: host_name(p.id, r, variant),
                        });
                    }
                    blob.extend_from_slice(&img[off..off + n]);
                }
            }
            let mut blocks: Blocks = BTreeMap::new();
            for &l in f.instructions.keys() {
                let pc = u64::from(l.addr);
                if blocks.contains_key(&pc) {
                    continue;
                }
                let at_entry = l.addr == entry.addr && l.thumb == entry.thumb;
                let resume = resumes.binary_search(&l).ok();
                let check = if at_entry {
                    Some(Entry {
                        unit: k as u32,
                        function: index as u32,
                    })
                } else {
                    resume.map(|i| Entry {
                        unit: k as u32,
                        function: (check_base + i) as u32,
                    })
                };
                let r = match image(images, report, l) {
                    Some((img, base)) => (
                        fe.lift_at(img, base, l.addr, l.thumb, check),
                        raw(img, base, l),
                    ),
                    None => (
                        Err(LiftFailure {
                            insn: 0,
                            message: format!("{:#010x} has no bytes", l.addr),
                        }),
                        0,
                    ),
                };
                let first = instructions.insert((p.id.name(), l));
                if let Err(e) = &r.0
                    && first
                {
                    unlifted.push(Unlifted {
                        unit: p.id,
                        at: l,
                        failure: e.clone(),
                    });
                }
                blocks.insert(pc, r);
            }
            let span = u64::from(entry_span(f, *entry));
            if let Some((img, base)) = image(images, report, *entry) {
                let off = (entry.addr - base) as usize;
                let n = (span as usize).min(img.len() - off);
                checks.push(Checked {
                    at: entry.addr | u32::from(entry.thumb),
                    offset: blob.len() as u32,
                    len: n as u32,
                    name: host_name(p.id, *entry, variant),
                });
                blob.extend_from_slice(&img[off..off + n]);
            }
            let mut tables: BTreeMap<u64, Vec<u64>> = BTreeMap::new();
            for t in &f.tables {
                let v = tables.entry(u64::from(t.site.addr)).or_default();
                v.extend(t.targets.iter().map(|x| u64::from(x.addr)));
            }
            for e in &f.edges {
                if matches!(e.kind, EdgeKind::Tail | EdgeKind::Pointer) {
                    tables
                        .entry(u64::from(e.site.addr))
                        .or_default()
                        .push(u64::from(e.target.addr));
                }
            }
            let landing = landings(&blocks, entry.addr, &tables);
            for (&pc, (b, _)) in &blocks {
                if let Ok(b) = b
                    && matches!(b.exit.next, Next::Dynamic(_))
                    && !landing.is_empty()
                {
                    tables.entry(pc).or_default().extend(&landing);
                }
            }
            for v in tables.values_mut() {
                v.sort_unstable();
                v.dedup();
            }
            liftings.push(Lifting {
                entry: *entry,
                variant,
                insts: blocks.into_iter().map(|(pc, (r, w))| (pc, r, w)).collect(),
                span,
                tables,
                resumes,
            });
        }
        checks.extend(resume_checks);
        let dir = format!("{}_{}", tag(p.id), &hex(&p.hash)[..12]);
        let symbol = format!("rl_unit_nds_{dir}");
        let fns = functions(p.id, &liftings);
        let unit_hooks = match hooks {
            Some(h) => {
                // A byte-identical entry in another resident image cannot
                // prove overlay identity. Leave its hooks unplaced rather
                // than letting dispatch order decide which mod runs.
                let mut ambiguous = BTreeSet::new();
                if p.id.loaded() {
                    for check in &checks {
                        let at = check.at & !1;
                        let start = check.offset as usize;
                        let bytes = &blob[start..start + check.len as usize];
                        if units.units.iter().any(|other| {
                            let off = at.wrapping_sub(other.base) as usize;
                            other.id != p.id
                                && other.id.cpu() == cpu
                                && other
                                    .bytes
                                    .get(off..)
                                    .is_some_and(|rest| !rest.is_empty() && same_code(rest, bytes))
                        }) {
                            ambiguous.insert(u64::from(at));
                        }
                    }
                }
                let src = |entry: u64, insts: &[(u64, bool)]| {
                    if ambiguous.contains(&entry) {
                        return BTreeMap::new();
                    }
                    let sites: Vec<_> = insts
                        .iter()
                        .copied()
                        .filter(|(pc, _)| !ambiguous.contains(pc))
                        .collect();
                    h(p.id, entry, &sites)
                };
                relift_emit::collect_hooks_by(
                    &fns,
                    &src,
                    |_, inst| matches!(inst, Insn::Lifted { raw, .. } if relift_cpu_arm32::ret::is_return(*raw as u32, *raw & RAW_THUMB != 0)),
                )
            }
            None => BTreeMap::new(),
        };
        let opts = Options {
            unit_name: dir.clone(),
            unit_symbol: symbol.clone(),
            io_map: device_map(),
            image_id,
            hooks: unit_hooks,
            ..Options::default()
        };
        let output = relift_emit::emit(&fe, &fns, &[], &opts);
        let cold = cold.map(|c| {
            let sym = format!("rl_cold_nds_{dir}");
            (sym.clone(), emit_cold(&fe, &fns, &opts, sym, c))
        });
        out.push(LiftedUnit {
            id: p.id,
            dir,
            symbol,
            output,
            functions: checks,
            blob,
            cold,
            runs,
        });
    }
    Lifted {
        units: out,
        instructions: instructions.len(),
        unlifted,
        shadowed,
    }
}

/// The cold copy of a unit whose hot functions are `fns`, emitted with
/// `hot`'s options: each function once by entry (the first of an ARM and a
/// Thumb function at one address), entered at any instruction, calling the
/// hot functions by name.
fn emit_cold(fe: &Nds, fns: &[Function<'_>], hot: &Options, symbol: String, c: Cold) -> Output {
    let mut seen = BTreeSet::new();
    let mut cold = Vec::new();
    let mut calls = Vec::new();
    for f in fns {
        if !seen.insert(f.entry) {
            continue;
        }
        calls.push(relift_emit::Override {
            entry: f.entry,
            host_fn: f.name.clone(),
            may_unwind: true,
            resume_point: false,
            declare: true,
            lifted_code: true,
        });
        cold.push(Function {
            name: format!("{}_cold", f.name),
            entries: BTreeMap::new(),
            ..f.clone()
        });
    }
    let opts = Options {
        unit_name: format!("{} (cold)", hot.unit_name),
        unit_symbol: symbol,
        piece_bytes: c.piece_bytes,
        enter_anywhere: Some(u64::MAX),
        entry_ranges: true,
        calls,
        io_map: device_map(),
        image_id: hot.image_id,
        hooks: hot.hooks.clone(),
        ..Options::default()
    };
    relift_emit::emit(fe, &cold, &[], &opts)
}

/// The functions to emit for `lifted`.
fn functions(id: UnitId, lifted: &[Lifting]) -> Vec<Function<'_>> {
    lifted
        .iter()
        .map(|l| Function {
            entry: u64::from(l.entry.addr),
            name: host_name(id, l.entry, l.variant),
            guest_name: None,
            span: l.span,
            insts: l
                .insts
                .iter()
                .map(|(pc, r, raw)| {
                    let i = match r {
                        Ok(block) => Insn::Lifted { block, raw: *raw },
                        Err(e) => Insn::Failed(e),
                    };
                    (*pc, i)
                })
                .collect(),
            tables: l.tables.clone(),
            guesses: BTreeMap::new(),
            pads: BTreeSet::new(),
            entries: l
                .resumes
                .iter()
                .map(|r| (u64::from(r.addr), host_name(id, *r, l.variant)))
                .collect(),
        })
        .collect()
}

#[cfg(test)]
#[test]
fn c_literal_preserves_combining_mark_and_trigraph() {
    assert_eq!(c_string("e\u{301}??/9"), r#""e\314\201\077\077/9""#);
}

use relift_guest::c_string;

/// The file name of unit `k`'s blob next to `data.c`.
#[must_use]
pub fn blob_file(k: usize) -> String {
    format!("unit{k}.bin")
}

/// `data.c`, which embeds `rom.bin` (the cartridge) and each unit's blob
/// (`unit<k>.bin`, [`blob_file`]); `rom` and `blobs` are the bytes of those
/// files.
#[must_use]
pub fn data_c(rom: &[u8], blobs: &[&[u8]]) -> String {
    let mut s = relift_guest::blob::blob_c("rl_nds_rom", "c/rom.bin", rom);
    s.push_str("#include <stddef.h>\nextern const size_t rl_nds_rom_len;\n");
    let _ = writeln!(s, "const size_t rl_nds_rom_len = {}u;", rom.len());
    for (k, b) in blobs.iter().enumerate() {
        let symbol = format!("rl_nds_blob{k}");
        if b.is_empty() {
            let _ = writeln!(s, "extern const uint8_t {symbol}[];");
            let _ = writeln!(s, "const uint8_t {symbol}[1] = {{0}};");
        } else {
            s.push_str(&relift_guest::blob::blob_c(
                &symbol,
                &format!("c/{}", blob_file(k)),
                b,
            ));
        }
    }
    s
}

/// How the program enters and where it keeps its save.
#[derive(Clone, Copy, Debug)]
pub struct Host<'a> {
    /// How the program enters.
    pub entry: relift_guest::Entry,
    /// The save file's name in the app's own folder (the entry points other
    /// than [`relift_guest::Entry::Main`]); empty for none.
    pub save: &'a str,
    /// Link the project's Slot-1 initializer into the entry point.
    pub slot1: bool,
    /// Link the compiled DSP upload table.
    pub teak: bool,
    /// Optional numeric boot content ID selected by DSi title metadata.
    pub dsi_content_id: Option<u32>,
}

impl Host<'_> {
    /// An executable with `main` that keeps its save by the user's rules.
    pub const MAIN: Host<'static> = Host {
        entry: relift_guest::Entry::Main,
        save: "",
        slot1: false,
        teak: false,
        dsi_content_id: None,
    };
}

/// `program.c`: the units with their entry checks and the entry point,
/// which runs with the options `args` before the command line's.
#[must_use]
pub fn program_c(title: &str, units: &[LiftedUnit], args: &[String], host: Host<'_>) -> String {
    program_c_with_mods(title, units, args, host, false)
}

/// [`program_c`] with the shared runtime bundled-mod table when present.
#[must_use]
pub fn program_c_with_mods(
    title: &str,
    units: &[LiftedUnit],
    args: &[String],
    host: Host<'_>,
    bundled: bool,
) -> String {
    let mut s = String::from(
        "#include <stddef.h>\n#include <stdint.h>\n#include <string.h>\n#include <relift/finish.h>\n#include \"ndsmain.h\"\n",
    );
    if bundled {
        s.push_str("extern const rl_mods RL_MODS_BUNDLED;\n");
    }
    let mods = if bundled { "&RL_MODS_BUNDLED" } else { "NULL" };
    for (k, u) in units.iter().enumerate() {
        let _ = writeln!(s, "extern const rl_unit {};", u.symbol);
        if let Some((sym, _)) = &u.cold {
            let _ = writeln!(s, "extern const rl_unit {sym};");
        }
        let _ = writeln!(s, "extern const uint8_t rl_nds_blob{k}[];");
        for f in &u.functions {
            let _ = writeln!(s, "extern RL_LIFTED({});", f.name);
        }
    }
    for (k, u) in units.iter().enumerate() {
        let _ = writeln!(s, "static const rl_nds_fn fns{k}[] = {{");
        for f in &u.functions {
            let _ = writeln!(
                s,
                "    {{ {:#x}u, {:#x}u, {:#x}u, {} }},",
                f.at, f.offset, f.len, f.name
            );
        }
        if u.functions.is_empty() {
            s.push_str("    { 0u, 0u, 0u, NULL },\n");
        }
        s.push_str("};\n");
        if !u.runs.is_empty() {
            let _ = writeln!(s, "static const rl_nds_run_bytes runs{k}[] = {{");
            for r in &u.runs {
                let _ = writeln!(
                    s,
                    "    {{ {:#x}u, {:#x}u, {:#x}u, {}u }},",
                    r.at, r.offset, r.len, r.function
                );
            }
            s.push_str("};\n");
        }
    }
    s.push_str("static const rl_nds_unit units[] = {\n");
    for (k, u) in units.iter().enumerate() {
        let _ = writeln!(
            s,
            "    {{ {}, &{}, rl_nds_blob{k}, fns{k}, {}u, {}, {}, {}, {}u }},",
            match u.id.cpu() {
                Cpu::Arm9 => "RL_NDS_ARM9",
                Cpu::Arm7 => "RL_NDS_ARM7",
            },
            u.symbol,
            u.functions.len(),
            c_string(&u.dir),
            u.cold
                .as_ref()
                .map_or_else(|| "NULL".to_string(), |(sym, _)| format!("&{sym}")),
            if u.runs.is_empty() {
                "NULL".to_string()
            } else {
                format!("runs{k}")
            },
            u.runs.len()
        );
    }
    s.push_str("};\nstatic const char *const args[] = {\n");
    for a in args {
        let _ = writeln!(s, "    {},", c_string(a));
    }
    s.push_str("    NULL,\n};\n");
    s.push_str("extern const uint8_t rl_nds_rom[];\nextern const size_t rl_nds_rom_len;\nRL_TEXT_BOUNDS_DEFINE()\nextern int relift_info_main(void);\n");
    let teak = if host.teak {
        s.push_str("#include <relift/teak/dispatch.h>\nextern const rl_teak_upload rl_nds_teak_images[];\n");
        "rl_nds_teak_images"
    } else {
        "NULL"
    };
    let content = host.dsi_content_id.map_or_else(
        || "NULL".to_string(),
        |id| format!("&(const uint32_t){{{id:#010x}u}}"),
    );
    let program = format!(
        "rl_nds_program prog = {{ rl_nds_rom, rl_nds_rom_len, units, {}u, {}, args, {}u, {}, {mods}, {teak}, .dsi_content_id = {content} }};",
        units.len(),
        c_string(title),
        args.len(),
        if host.save.is_empty() {
            "NULL".to_string()
        } else {
            "save".to_string()
        }
    );
    let run = if host.slot1 {
        s.push_str("extern int rl_nds_slot1_init(rl_nds *m);\n");
        "rl_nds_main_with_slot1(&prog, argc, argv, rl_nds_slot1_init)"
    } else {
        "rl_nds_main(&prog, argc, argv)"
    };
    let mobile = |s: &mut String, header: &str, sig: &str, init: &str, dir: &str, flush: &str| {
        let _ = write!(
            s,
            "#include <relift/filesave.h>\n#include <relift/{header}>\n#include <relift/settings.h>\n{sig}\n{{\n    {init}();\n    rl_settings_set_app(\"relift\");\n    if (argc > 1 && strcmp(argv[1], \"--relift-info\") == 0)\n        return rl_finish_main(relift_info_main());\n    const char *dir = {dir}();\n    char save[4096];\n    (void)rl_file_save_path_in(save, sizeof save, dir, {});\n    {program}\n    int status = {run};\n{flush}    return rl_finish_main(status);\n}}\n",
            c_string(host.save)
        );
    };
    match host.entry {
        relift_guest::Entry::Android => mobile(
            &mut s,
            "android.h",
            "__attribute__((visibility(\"default\"))) int SDL_main(int argc, char **argv)",
            "rl_android_init",
            "rl_android_files_dir",
            "",
        ),
        relift_guest::Entry::Ios => mobile(
            &mut s,
            "ios.h",
            "int rl_ios_main(int argc, char **argv)",
            "rl_ios_init",
            "rl_ios_documents_dir",
            "    rl_ios_flush();\n",
        ),
        relift_guest::Entry::Main => {
            let _ = write!(
                s,
                "int main(int argc, char **argv)\n{{\n    if (argc > 1 && strcmp(argv[1], \"--relift-info\") == 0)\n        return rl_finish_main(relift_info_main());\n    {program}\n    return rl_finish_main({run});\n}}\n"
            );
        }
    }
    s
}

#[cfg(test)]
mod tests {
    use super::*;
    use relift_nds_formats::synth;

    fn arm(words: &[u32]) -> Vec<u8> {
        words.iter().flat_map(|w| w.to_le_bytes()).collect()
    }

    /// A cartridge whose ARM9 code is `code9` at `0x02000000` and ARM7
    /// code `code7` at `0x02380000`, both entered at their start.
    fn rom(code9: &[u8], code7: &[u8]) -> Vec<u8> {
        let mut r = vec![0u8; 0x200];
        let off9 = r.len();
        r.extend_from_slice(code9);
        r.resize(r.len().next_multiple_of(0x200), 0);
        let off7 = r.len();
        r.extend_from_slice(code7);
        r.resize(r.len().next_multiple_of(0x200), 0);
        for (at, off, ram, len) in [
            (0x20, off9, 0x0200_0000u32, code9.len()),
            (0x30, off7, 0x0238_0000, code7.len()),
        ] {
            r[at..at + 4].copy_from_slice(&(off as u32).to_le_bytes());
            r[at + 4..at + 8].copy_from_slice(&ram.to_le_bytes());
            r[at + 8..at + 12].copy_from_slice(&ram.to_le_bytes());
            r[at + 12..at + 16].copy_from_slice(&(len as u32).to_le_bytes());
        }
        let total = r.len() as u32;
        r[0x80..0x84].copy_from_slice(&total.to_le_bytes());
        r[0x84..0x88].copy_from_slice(&0x200u32.to_le_bytes());
        synth::fix_crcs(&mut r);
        r
    }

    fn lifted(r: &[u8]) -> Lifted {
        let rom = relift_nds_formats::Rom::parse(r).expect("parses");
        let units = Units::read(&rom).expect("reads");
        let reports = units.analyze(1, &|_| {});
        lift(&units, &reports, [0; 32], None)
    }

    #[test]
    fn thumb_resume_after_a_gap_stops_before_trailing_data() {
        let code = arm(&[
            0xFA00_0000, // blx to Thumb at +8
            0xEAFF_FFFE, // b .
            0xCAFE_E000, // b to +12; skipped halfword
            0x2001_4798, // blx r3; movs r0, #1
            0xE7FE_3002, // adds r0, #2; b .
            0xDEAD_BEEF, // data
        ]);
        let l = lifted(&rom(&code, &arm(&[0xEAFF_FFFE])));
        let unit = &l.units[0];
        let resume = unit.functions.iter().find(|f| f.at == 0x0200_000f).unwrap();
        let off = resume.offset as usize;
        assert_eq!(&unit.blob[off..off + resume.len as usize], &code[14..20]);
    }

    #[test]
    fn arm_resume_after_a_gap_stops_before_trailing_data() {
        let code = arm(&[
            0xEA00_0000, // b to +8
            0xCAFE_BABE, // skipped word
            0xE12F_FF33, // blx r3
            0xE3A0_0001, // mov r0, #1
            0xE280_0002, // add r0, r0, #2
            0xEAFF_FFFE, // b .
            0xDEAD_BEEF, // data
        ]);
        let l = lifted(&rom(&code, &arm(&[0xEAFF_FFFE])));
        let unit = &l.units[0];
        let resume = unit.functions.iter().find(|f| f.at == 0x0200_000c).unwrap();
        let off = resume.offset as usize;
        assert_eq!(&unit.blob[off..off + resume.len as usize], &code[12..24]);
    }

    #[test]
    fn checked_hooks_follow_redirects_in_static_and_overlapping_units() {
        let code = arm(&[0xE12F_FF1E]);
        let cart = rom(&code, &code);
        let mut units = Units::read(&relift_nds_formats::Rom::parse(&cart).unwrap()).unwrap();
        let base = 0x0201_0000;
        for id in [3, 7] {
            let bytes = arm(&[0xE3A0_0000 | id, 0xE12F_FF1E]);
            units.units.push(relift_nds_analyze::Unit {
                id: UnitId::Overlay(Cpu::Arm9, id),
                base,
                sha256: Some(sha256(&bytes)),
                bytes,
                roots: vec![Loc::rom(base, false)],
            });
        }
        let reports = units.analyze(1, &|_| {});
        let src = |id, entry, _: &[(u64, bool)]| {
            BTreeMap::from([(
                entry,
                vec![relift_emit::Hook {
                    name: format!("probe_{}", tag(id)),
                    may_return: true,
                }],
            )])
        };
        let l = lift_with_hooks(&units, &reports, [0; 32], None, Some(&src));
        assert_eq!(l.units.len(), 4);
        for u in &l.units {
            let text: String = u.output.files.iter().map(|f| f.text.as_str()).collect();
            let needle = format!("probe_{}(c, mem)", tag(u.id));
            let call = text.find(&needle).expect("hook placed");
            assert_eq!(text.matches(&needle).count(), 1);
            assert!(
                text[..call].contains("RL_MUSTTAIL return rl_nds_cpu_variant"),
                "{:?}: redirect must precede hook",
                u.id
            );
            assert!(!text[..call].contains("rl_arm32_fetch_line(c,"));
        }
        // An overlay whose checked bytes cannot distinguish it from another
        // image must not claim the hook. The project rejects unplaced hooks.
        units.units[3].bytes = units.units[2].bytes.clone();
        units.units[3].sha256 = units.units[2].sha256;
        let reports = units.analyze(1, &|_| {});
        let l = lift_with_hooks(&units, &reports, [0; 32], None, Some(&src));
        for u in &l.units[2..] {
            assert!(!u.output.files.iter().any(|f| f.text.contains("probe_")));
        }
    }

    #[test]
    fn modules_are_scoped_to_the_cpu_and_decompressed_unit() {
        let arm9 = UnitId::Static(Cpu::Arm9);
        let arm7 = UnitId::Static(Cpu::Arm7);
        assert_eq!(hook_module(arm9), "arm9");
        assert_eq!(hook_module(arm7), "arm7");
        let mut unit = relift_nds_analyze::Unit {
            id: UnitId::Overlay(Cpu::Arm7, 3),
            base: 0x0201_0000,
            bytes: vec![0x70, 0x47],
            sha256: None,
            roots: Vec::new(),
        };
        assert_eq!(hook_address(&unit, "arm7_ov3", 0), Some(0x0201_0000));
        assert_eq!(hook_address(&unit, "ov3", 0), None);
        assert_eq!(hook_address(&unit, "arm7_ov3", 2), None);
        unit.id = UnitId::Overlay(Cpu::Arm9, 3);
        assert_eq!(hook_address(&unit, "ov3", 0), Some(0x0201_0000));
        assert_eq!(hook_address(&unit, "ov7", 0), None);
        assert_eq!(hook_address(&unit, "arm9", 0), None);
    }

    #[test]
    fn missing_entry_guard_does_not_run_the_hook() {
        let pc = 0x0200_0000;
        let fe = Nds::new(Cpu::Arm9);
        let bytes = arm(&[0xE12F_FF1E]);
        let block = fe.lift_at(&bytes, pc, pc, false, None);
        assert!(block.is_ok());
        let lifted = [Lifting {
            entry: Loc::rom(pc, false),
            variant: 0,
            insts: vec![(u64::from(pc), block, 0xE12F_FF1E)],
            span: 4,
            tables: BTreeMap::new(),
            resumes: Vec::new(),
        }];
        let fns = functions(UnitId::Static(Cpu::Arm9), &lifted);
        let opts = Options {
            hooks: BTreeMap::from([(
                u64::from(pc),
                vec![relift_emit::Hook {
                    name: "unguarded".into(),
                    may_return: false,
                }],
            )]),
            ..Options::default()
        };
        let out = relift_emit::emit(&fe, &fns, &[], &opts);
        assert!(
            !out.files
                .iter()
                .any(|f| f.text.contains("unguarded(c, mem)"))
        );
    }

    #[test]
    fn an_entry_check_stops_at_the_first_gap_in_the_function_s_code() {
        let code9 = arm(&[
            0xE3A0_0001,
            0xEA00_0001,
            0x1234_5678,
            0x9ABC_DEF0,
            0xE12F_FF1E,
        ]);
        let code7 = arm(&[0xEF06_0000, 0xEAFF_FFFE]);
        let l = lifted(&rom(&code9, &code7));
        let f = &l.units[0].functions[0];
        assert_eq!(f.name, "nds9_static_a_02000000");
        assert_eq!(f.len, 8, "the data the branch skips can change");
    }

    #[test]
    fn nested_resume_checks_share_the_same_run_bytes() {
        let code = arm(&[
            0xea00_0000,
            0,
            0xe12f_ff33,
            0xe12f_ff34,
            0xe350_0000,
            0xe12f_ff1e,
        ]);
        let l = lifted(&rom(&code, &arm(&[0xe12f_ff1e])));
        let unit = &l.units[0];
        let check = |at| unit.functions.iter().find(|f| f.at == at).unwrap();
        let first = check(0x0200_000c);
        let next = check(0x0200_0010);
        assert_eq!((first.len, next.len), (12, 8));
        assert_eq!(first.offset + 4, next.offset);
    }

    #[test]
    fn a_resume_beyond_a_gap_checks_its_own_contiguous_code() {
        let code = arm(&[
            0xEA00_0000, // skip data
            0x1234_5678,
            0xE12F_FF33, // blx r3
            0xE350_0000, // cmp r0, #0
            0x0A00_0000, // beq to the second return
            0xE12F_FF1E,
            0xE12F_FF1E,
        ]);
        let l = lifted(&rom(&code, &arm(&[0xE12F_FF1E])));
        let unit = &l.units[0];
        let resume = unit.functions.iter().find(|f| f.at == 0x0200_000c).unwrap();
        let off = resume.offset as usize;
        assert_eq!(&unit.blob[off..off + resume.len as usize], &code[12..]);
    }

    #[test]
    fn each_static_binary_is_a_unit_whose_entries_check_their_bytes() {
        let code9 = arm(&[0xE3A0_0001, 0xEB00_0000, 0xEAFF_FFFE, 0xE12F_FF1E]);
        let code7 = arm(&[0xEF06_0000, 0xEAFF_FFFE]);
        let l = lifted(&rom(&code9, &code7));
        assert!(l.unlifted.is_empty(), "{:?}", l.unlifted);
        assert_eq!(l.units.len(), 2);
        let (u9, u7) = (&l.units[0], &l.units[1]);
        assert_eq!(u9.id, UnitId::Static(Cpu::Arm9));
        assert!(u9.dir.starts_with("static_"), "{}", u9.dir);
        assert!(u7.dir.starts_with("arm7_"), "{}", u7.dir);
        let names: Vec<&str> = u9.functions.iter().map(|f| f.name.as_str()).collect();
        assert_eq!(names, ["nds9_static_a_02000000", "nds9_static_a_0200000c"]);
        assert_eq!(u9.functions[1].offset, 12);
        assert_eq!(&u9.blob[12..16], &code9[12..16]);
        let c: String = u9.output.files.iter().map(|f| f.text.as_str()).collect();
        assert!(
            c.contains("rl_nds_cpu_enter(c, (uint32_t)(UINT32_C(0x0)), (uint32_t)(UINT32_C(0x1)))"),
            "{c}"
        );
        let c7: String = u7.output.files.iter().map(|f| f.text.as_str()).collect();
        assert!(c7.contains("rl_nds_swi_trap(c, mem, 0x6u)"), "{c7}");
        assert!(
            c7.contains(
                "rl_nds_cpu_enter(c, (uint32_t)(UINT32_C(0x1)), (uint32_t)(UINT32_C(0x0)))"
            ),
            "{c7}"
        );
    }

    #[test]
    fn compiled_uploads_are_opt_in() {
        assert!(!program_c("test", &[], &[], Host::MAIN).contains("rl_nds_teak_images"));
        let c = program_c(
            "test",
            &[],
            &[],
            Host {
                teak: true,
                ..Host::MAIN
            },
        );
        assert!(c.contains("extern const rl_teak_upload rl_nds_teak_images[];"));
        assert!(c.contains("args, 0u, NULL, NULL, rl_nds_teak_images, .dsi_content_id = NULL }"));
    }

    #[test]
    fn installed_title_content_and_compiled_uploads_share_the_initializer() {
        let plain = program_c("test", &[], &[], Host::MAIN);
        assert!(!plain.contains("rl_nds_teak_images"));
        assert!(plain.contains("args, 0u, NULL, NULL, NULL, .dsi_content_id = NULL }"));
        let installed = program_c(
            "installed test",
            &[],
            &[],
            Host {
                teak: true,
                dsi_content_id: Some(0x1020_3040),
                ..Host::MAIN
            },
        );
        assert!(installed.contains("extern const rl_teak_upload rl_nds_teak_images[];"));
        assert!(
            installed
                .contains("rl_nds_teak_images, .dsi_content_id = &(const uint32_t){0x10203040u}"),
            "installed program must retain both initializers"
        );
    }

    #[test]
    fn slot1_is_opt_in_on_every_host() {
        use relift_guest::Entry;
        for entry in [Entry::Main, Entry::Android, Entry::Ios] {
            let host = Host {
                entry,
                ..Host::MAIN
            };
            assert!(!program_c("test", &[], &[], host).contains("slot1"));
            let c = program_c(
                "test",
                &[],
                &[],
                Host {
                    slot1: true,
                    ..host
                },
            );
            assert!(c.contains("extern int rl_nds_slot1_init(rl_nds *m);"));
            assert_eq!(
                c.matches("rl_nds_main_with_slot1(&prog, argc, argv, rl_nds_slot1_init)")
                    .count(),
                1
            );
        }
    }

    #[test]
    fn the_program_lists_each_unit_with_its_checks() {
        let code9 = arm(&[0xEAFF_FFFE]);
        let l = lifted(&rom(&code9, &code9));
        let c = program_c(
            "T\"",
            &l.units,
            &["--peek".into(), "0x10".into()],
            Host::MAIN,
        );
        assert!(c.contains("static const rl_nds_fn fns0[] = {\n    { 0x2000000u, 0x0u, 0x4u, nds9_static_a_02000000 },"), "{c}");
        assert!(c.contains("{ RL_NDS_ARM7, &rl_unit_nds_arm7_"), "{c}");
        assert!(
            c.contains(
                "units, 2u, \"T\\\"\", args, 2u, NULL, NULL, NULL, .dsi_content_id = NULL }"
            ),
            "{c}"
        );
        assert!(
            c.contains("    \"--peek\",\n    \"0x10\",\n    NULL,"),
            "{c}"
        );
        assert!(
            c.contains("return rl_finish_main(rl_nds_main(&prog, argc, argv));"),
            "{c}"
        );
        let d = data_c(&[1, 2, 3], &[&[1], &[]]);
        assert!(d.contains("#embed \"c/unit0.bin\""), "{d}");
        assert!(d.contains("const uint8_t rl_nds_blob1[1] = {0};"), "{d}");
        assert!(!d.contains("c/unit1.bin"), "{d}");
        assert!(d.contains("rl_nds_rom_len = 3u"), "{d}");
        let android = program_c(
            "T",
            &l.units,
            &[],
            Host {
                entry: relift_guest::Entry::Android,
                save: "battery.sav",
                slot1: false,
                teak: false,
                dsi_content_id: None,
            },
        );
        assert!(
            android.contains("int SDL_main(int argc, char **argv)"),
            "{android}"
        );
        assert!(
            android.contains("rl_file_save_path_in(save, sizeof save, dir, \"battery.sav\")"),
            "{android}"
        );
        assert!(
            android.contains("args, 0u, save, NULL, NULL, .dsi_content_id = NULL }"),
            "{android}"
        );
        assert!(!android.contains("rl_android_flush"), "{android}");
        assert!(
            android.contains("return rl_finish_main(status);"),
            "{android}"
        );
        assert!(!android.contains("int main("), "{android}");
        let ios = program_c(
            "T",
            &l.units,
            &[],
            Host {
                entry: relift_guest::Entry::Ios,
                save: "battery.sav",
                slot1: false,
                teak: false,
                dsi_content_id: None,
            },
        );
        assert!(ios.contains("rl_ios_documents_dir()"), "{ios}");
        assert!(
            ios.contains("rl_file_save_path_in(save, sizeof save, dir, \"battery.sav\")"),
            "{ios}"
        );
    }

    #[test]
    fn functions_at_one_address_whose_bytes_differ_get_names_of_their_own() {
        let id = UnitId::Static(Cpu::Arm9);
        let at = Loc {
            addr: 0x01FF_B2C8,
            thumb: false,
            copy: None,
        };
        assert_eq!(host_name(id, at, 0), "nds9_static_a_01ffb2c8");
        assert_eq!(host_name(id, at, 1), "nds9_static_a_01ffb2c8_v1");
        let copied = Loc {
            copy: Some(2),
            ..at
        };
        assert_eq!(host_name(id, copied, 1), "nds9_static_a_01ffb2c8_c2_v1");
    }

    #[test]
    fn two_runs_that_found_one_function_to_different_lengths_lift_it_once() {
        let code9 = arm(&[0xE3A0_0001, 0xE3A0_0002, 0xE3A0_0003, 0xEAFF_FFFE]);
        let code7 = arm(&[0xEF06_0000, 0xEAFF_FFFE]);
        let r = rom(&code9, &code7);
        let rom = relift_nds_formats::Rom::parse(&r).expect("parses");
        let mut units = Units::read(&rom).expect("reads");
        let mut reports = units.analyze(1, &|_| {});
        let at = Loc {
            addr: 0x0200_0000,
            thumb: false,
            copy: None,
        };
        let mut other = reports[0].clone();
        other.id = UnitId::Overlay(Cpu::Arm9, 0);
        other.range = (0x0230_0000, 0x0230_0004);
        let f = other
            .report
            .functions
            .get_mut(&at)
            .expect("the entry is a function");
        f.instructions.retain(|l, _| l.addr < 0x0200_0008);
        units.units.push(relift_nds_analyze::Unit {
            id: other.id,
            base: 0x0230_0000,
            bytes: vec![0; 4],
            sha256: Some([1; 32]),
            roots: Vec::new(),
        });
        reports.push(other);
        let l = lift(&units, &reports, [0; 32], None);
        let u9 = &l.units[0];
        let at_entry = u9
            .functions
            .iter()
            .filter(|f| f.name.starts_with("nds9_static_a_02000000"))
            .count();
        assert_eq!(at_entry, 1, "one function at the entry");
        let c: String = u9.output.files.iter().map(|f| f.text.as_str()).collect();
        let defined = c.matches("RL_LIFTED(nds9_static_a_02000000)\n{").count();
        assert_eq!(defined, 1, "{c}");
    }
}
