//! The discovery of a cartridge: the walk from the reset slot, entered as
//! the BIOS leaves the CPU, and from every interrupt slot that is not
//! blank, in rounds. Each round bounds tables by the data the previous one
//! saw read and lifts the code stored to RAM whose bytes the previous one
//! saw stored.

use std::collections::{BTreeMap, BTreeSet};
use std::rc::Rc;

use relift_cpu_s1c88::{Options, SyncPolicy, logical, physical};
use relift_discover::arch::{Arch, Kind};
use relift_discover::engine::{Engine, Key, Limits};
use relift_ir::{Flow, IoMap};
use relift_pokemini_formats::Vector;

use crate::arch::Mini;
use crate::image::{IO_END, Image, RAM, RAM_END, SLOTS, slot};
use crate::report::{CodeSrc, Loc, Report, Stats, Truncation, UnresolvedKind};
use crate::rewrite::{BIOS_END, BOOT, BOOT_RET, Bios, bios, direct, dispatch_target, dispatched};

/// What discovery may spend.
#[derive(Clone, Copy, Debug)]
pub struct Config {
    /// Abstract block runs per walk.
    pub budget: u64,
    /// Rounds of table bounding and RAM code.
    pub rounds: u32,
}

impl Default for Config {
    fn default() -> Config {
        Config {
            budget: 2_000_000,
            rounds: 4,
        }
    }
}

/// The address map of the console: the I/O registers and the open bus
/// above the cartridge window are devices, the rest is memory.
#[must_use]
pub fn io_map() -> IoMap {
    use relift_ir::{AddrClass, IoRange};
    let dev = |first: u64, last: u64| IoRange {
        first,
        last,
        read: AddrClass::Device,
        write: AddrClass::Device,
    };
    IoMap {
        ranges: vec![dev(0x2000, 0x20FF), dev(0x20_0000, 0xFF_FFFF)],
        default: AddrClass::Memory,
    }
}

/// The lift options discovery and the guest share.
#[must_use]
pub fn options() -> Options {
    Options {
        map: io_map(),
        sync: SyncPolicy::IoStores,
    }
}

/// Discovers the code of the cartridge image `rom` from its vector slots:
/// the reset slot and every other slot that is not blank.
#[must_use]
pub fn analyze(rom: &[u8], config: Config) -> Report {
    let img = Image::new(rom);
    let mut roots = Vec::new();
    let mut slots = BTreeMap::new();
    for index in 0..SLOTS {
        let addr = slot(index);
        let mut code = [0u8; 6];
        for (i, c) in code.iter_mut().enumerate() {
            *c = img.fixed(addr + i as u32).unwrap_or(0xFF);
        }
        let v = Vector { index, addr, code };
        if index == 0 || !v.is_blank() {
            slots.insert(index, addr);
            roots.push(addr);
        }
    }
    let mut r = analyze_from(rom, &roots, config);
    r.slots = slots;
    r
}

/// The RAM bytes a walk saw stored with one known value each.
fn ram_code(e: &Engine<'_>) -> BTreeMap<u32, u8> {
    e.stores
        .iter()
        .filter_map(|(k, vs)| match (k, vs.len()) {
            (Key::Ram(a, 1), 1) => vs.first().map(|v| (*a, *v as u8)),
            _ => None,
        })
        .collect()
}

/// [`analyze`] from the block addresses `roots`; the first is entered as
/// the BIOS leaves the CPU at reset (the code banks and the data pages 0),
/// the others as interrupt handlers.
#[must_use]
pub fn analyze_from(rom: &[u8], roots: &[u32], config: Config) -> Report {
    let img = Image::new(rom);
    let reset = roots.first().copied().unwrap_or(slot(0));
    let mut refs: Vec<u32> = Vec::new();
    let mut ram: BTreeMap<u32, u8> = BTreeMap::new();
    if config.rounds == 0 {
        return Report {
            stats: Stats {
                truncated: true,
                truncation: Some(Truncation::RoundLimit),
                ..Stats::default()
            },
            ..Report::default()
        };
    }
    let mut rounds = 0;
    loop {
        rounds += 1;
        let arch = Mini::new(img.clone(), ram.clone(), u64::from(reset));
        let mut eng = Engine::new(
            &arch,
            refs.clone(),
            Limits {
                steps: config.budget,
            },
        );
        eng.add_frame(BOOT as u32, "boot", Rc::from(Vec::new()));
        for r in roots.iter().skip(1) {
            if u64::from(*r) >= BIOS_END && arch.code(*r) {
                eng.add_frame(*r, "vector", Rc::from(Vec::new()));
            }
        }
        eng.run();
        let nr = eng.datarefs();
        let nram = ram_code(&eng);
        let wants_ram = eng
            .ram_targets
            .iter()
            .map(|(t, _)| t)
            .chain(eng.found.keys())
            .any(|t| (RAM..RAM_END).contains(&physical(u64::from(*t))));
        let more = nr != refs || (wants_ram && nram != ram);
        let truncation = if eng.truncated {
            Some(Truncation::StepBudget)
        } else if more && rounds == config.rounds {
            Some(Truncation::RoundLimit)
        } else {
            None
        };
        if !more || truncation.is_some() {
            let mut rep = report(&arch, &eng, reset);
            rep.stats.rounds = rounds;
            rep.stats.truncated = truncation.is_some();
            rep.stats.truncation = truncation;
            return rep;
        }
        refs = if rounds < 3 {
            let mut s: BTreeSet<u32> = refs.into_iter().collect();
            s.extend(nr);
            s.into_iter().collect()
        } else {
            nr
        };
        ram = nram;
    }
}

/// The location of the instruction at block address `a`.
fn loc(arch: &Mini<'_>, a: u32, len: u8) -> Loc {
    let phys = physical(u64::from(a));
    if Image::in_ram(phys) {
        Loc {
            addr: a,
            src: CodeSrc::Ram {
                bytes: arch.ram_bytes(phys, len),
            },
        }
    } else {
        Loc::rom(a)
    }
}

/// The block address a target of the walk names: itself, or the one a
/// dispatch block goes to when that is known.
fn real(t: u32) -> Option<u32> {
    let pc = u64::from(t);
    if dispatched(pc).is_some() {
        return dispatch_target(pc).and_then(|x| u32::try_from(x).ok());
    }
    Some(t)
}

fn add(rep: &mut Report, l: Loc, k: UnresolvedKind) {
    rep.unresolved.entry(l).or_default().insert(k);
}

/// The open transfer of the instruction at `site`, whose lifted block is
/// `lb`.
fn open_kind(lb: &relift_ir::Block) -> UnresolvedKind {
    if direct(lb) {
        return UnresolvedKind::Bank;
    }
    match lb.exit.flow {
        Flow::Return => UnresolvedKind::Return,
        Flow::Call { .. } => UnresolvedKind::Call,
        _ => UnresolvedKind::Jump,
    }
}

fn site_open(s: &relift_discover::engine::Site) -> bool {
    s.unresolved()
        || s.how.iter().any(|reason| {
            matches!(
                reason.as_str(),
                "unknown" | "empty-table" | "empty-branch-table"
            ) || reason.starts_with("narrow-")
                || reason.starts_with("symbol-")
        })
}

fn report(arch: &Mini<'_>, e: &Engine<'_>, reset: u32) -> Report {
    let mut rep = Report {
        stats: Stats {
            steps: e.steps,
            bounded: arch.bounded(),
            ..Stats::default()
        },
        ..Report::default()
    };
    for (a, len) in &e.found {
        for (x, n) in arch.parts(*a, *len) {
            rep.instructions.insert(loc(arch, x, n), n);
        }
    }
    for t in e.funcs.keys() {
        if let Some(a) = real(*t).filter(|a| arch.insn_addr(u64::from(*a)).is_some()) {
            rep.entries.insert(a);
        }
    }
    for (a, fids) in &e.frame_of {
        let (pc, bank) = logical(u64::from(*a));
        let fallthrough = e
            .found
            .range(a.saturating_sub(4)..*a)
            .any(|(p, l)| p + u32::from(*l) == *a && logical(u64::from(*p)).1 == bank);
        let far = fids
            .iter()
            .any(|f| logical(u64::from(e.frames[*f].entry)).1 != bank);
        if pc >= 0x8000 && far && !fallthrough {
            rep.entries.insert(*a);
        }
    }
    for a in e.found.keys() {
        if let Some(b) = arch.lifted(u64::from(*a)).as_ref().and_then(bios) {
            rep.bios_calls.insert(*a);
            if let Bios::Direct(t) = b {
                rep.bios_exits.insert(t as u32);
            }
        }
    }
    for (pc, s) in &e.indirect {
        if *pc == BOOT_RET || (!s.targets.is_empty() && s.how.iter().all(|h| h == "return-moved")) {
            continue;
        }
        let Some(site) = arch.site_addr(*pc) else {
            if dispatched(*pc).is_some() && site_open(s) {
                for (q, qs) in &e.indirect {
                    if !qs.targets.contains(&(*pc as u32)) {
                        continue;
                    }
                    if let Some(a) = arch.site_addr(*q) {
                        let len = e.found.get(&a).copied().unwrap_or(0);
                        add(&mut rep, loc(arch, a, len), UnresolvedKind::Bank);
                    }
                }
            }
            continue;
        };
        for t in s.targets.iter().filter_map(|t| real(*t)) {
            if u64::from(t) < BIOS_END {
                rep.bios_calls.insert(site);
                rep.bios_exits.insert(t);
            }
        }
        if !site_open(s) || s.kind == "exception" {
            continue;
        }
        if let Some(lb) = arch.lifted(*pc) {
            let len = e.found.get(&site).copied().unwrap_or(0);
            add(&mut rep, loc(arch, site, len), open_kind(&lb));
        }
    }
    for (a, fids) in &e.frame_of {
        let reset_frame = fids.iter().any(|f| e.frames[*f].entry == reset);
        let pc = u64::from(*a);
        let returns = arch.lift(pc).is_some_and(|b| b.kind == Kind::Ret)
            && arch.lifted(pc).is_some_and(|b| bios(&b).is_none());
        let resolved = e.indirect.get(&pc).is_some_and(|s| !s.targets.is_empty());
        if reset_frame && returns && !resolved {
            let len = e.found.get(a).copied().unwrap_or(0);
            add(&mut rep, loc(arch, *a, len), UnresolvedKind::Return);
        }
    }
    for pc in e.invalid.keys() {
        let Some(a) = real(*pc as u32).filter(|a| arch.insn_addr(u64::from(*a)).is_some()) else {
            continue;
        };
        let phys = physical(u64::from(a));
        let kind = if Image::in_ram(phys) && arch.fetch(phys).is_none() {
            UnresolvedKind::RamUnknown
        } else if !Image::in_ram(phys) && (phys < IO_END || arch.fetch(phys).is_none()) {
            UnresolvedKind::Unmapped
        } else {
            UnresolvedKind::Lift
        };
        let l = if Image::in_ram(phys) {
            Loc {
                addr: a,
                src: CodeSrc::Ram {
                    bytes: arch.fetch(phys).unwrap_or_default(),
                },
            }
        } else {
            Loc::rom(a)
        };
        add(&mut rep, l, kind);
    }
    for (t, _) in &e.ram_targets {
        let a = real(*t).unwrap_or(*t);
        let kind = if Image::in_ram(physical(u64::from(a))) {
            UnresolvedKind::RamUnknown
        } else {
            UnresolvedKind::Unmapped
        };
        add(&mut rep, Loc::rom(a & 0xFF_FFFF), kind);
    }
    rep
}

#[cfg(test)]
mod tests {
    use relift_discover::engine::Site;

    #[test]
    fn a_known_target_does_not_close_an_unknown_transfer() {
        let mut site = Site {
            kind: "jump",
            how: ["direct".to_string()].into(),
            targets: [0x2200].into(),
            proven: [0x2200].into(),
        };
        assert!(!super::site_open(&site));
        site.how.insert("unknown".into());
        assert!(super::site_open(&site));
    }
}
