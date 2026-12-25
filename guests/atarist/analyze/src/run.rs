//! The walk of one unit: the shared discovery over the 68000 frontend,
//! seeded again with the handlers the code installs until none is new.

use std::collections::{BTreeMap, BTreeSet};

use relift_analyze::{EntryKind, Insn, discover, unresolved_transfers};
use relift_cpu_m68k::M68k;
use relift_guest::{Module, Root, RootKind, Section, SectionKind};
use relift_ir::{Flow, IoMap, Next};

use crate::input::{Config, Error, Unit, units};
use crate::report::{Finding, Function, Install, Open, OsCall, Report, UnitReport};
use crate::track::{self, Seen, slot_name};

/// Discovers the code of `bytes`: a GEMDOS executable, or a FAT12 volume
/// (its executable boot sector and `AUTO` programs).
///
/// # Errors
///
/// The input does not parse or is not code this reads.
pub fn analyze(bytes: &[u8], config: Config) -> Result<Report, Error> {
    Ok(Report {
        units: units(bytes, config)?
            .iter()
            .map(|u| analyze_unit(u, config))
            .collect(),
    })
}

fn module(u: &Unit, roots: &BTreeMap<u32, (RootKind, String)>) -> Module {
    let mut m = Module {
        name: u.name.clone(),
        base: u64::from(u.base),
        image: u.image.clone(),
        sections: vec![Section {
            addr: u64::from(u.text.start),
            size: u64::from(u.text.end - u.text.start),
            kind: SectionKind::Code,
        }],
        roots: Vec::new(),
        pads: Vec::new(),
        entry_regs: relift_guest::EntryRegs::default(),
    };
    if u.data.end > u.data.start {
        m.sections.push(Section {
            addr: u64::from(u.data.start),
            size: u64::from(u.data.end - u.data.start),
            kind: SectionKind::Data,
        });
    }
    for (a, (k, n)) in roots {
        m.roots.push(Root {
            addr: u64::from(*a),
            kind: *k,
            name: Some(n.clone()),
        });
    }
    m
}

fn how(kind: EntryKind, name: Option<&str>) -> String {
    match (kind, name) {
        (EntryKind::Root(_), Some(n)) => n.to_string(),
        (EntryKind::Root(_), None) => "root".into(),
        (EntryKind::Called, _) => "call".into(),
        (EntryKind::AddressTaken, _) => "address".into(),
    }
}

fn word_at(u: &Unit, a: u32) -> Option<u16> {
    let o = a.checked_sub(u.base)? as usize;
    let b = u.image.get(o..o + 2)?;
    Some(u16::from_be_bytes([b[0], b[1]]))
}

/// Discovers the code of one unit.
#[must_use]
pub fn analyze_unit(u: &Unit, config: Config) -> UnitReport {
    let fe = M68k::new(IoMap::memory());
    let mut roots: BTreeMap<u32, (RootKind, String)> = BTreeMap::new();
    roots.insert(u.entry, (RootKind::Entry, "entry".into()));
    for &p in &u.pointers {
        roots
            .entry(p)
            .or_insert((RootKind::Pointer, "pointer".into()));
    }
    let mut supervisor: BTreeSet<u32> = BTreeSet::new();
    let mut rounds = 0;
    let (analysis, seen) = loop {
        rounds += 1;
        let m = module(u, &roots);
        let analysis = discover(&fe, &m);
        let mut seen = Seen::default();
        let word = |a: u32| word_at(u, a);
        for f in analysis.functions.values() {
            let sv = u.supervisor || supervisor.contains(&(f.entry as u32));
            let s = track::scan(f, &word, &u.text, sv);
            seen.calls.extend(s.calls);
            seen.stores.extend(s.stores);
            seen.given.extend(s.given);
        }
        let mut grew = false;
        let wanted = seen
            .stores
            .iter()
            .map(|s| (s.handler, format!("install:{}", slot_name(s.slot)), false))
            .chain(seen.given.iter().map(|g| {
                let n = g.slot.map_or_else(|| g.via.to_string(), slot_name);
                (g.handler, format!("install:{n}"), g.via == "supexec")
            }));
        for (h, name, sv) in wanted {
            if sv || !u.supervisor {
                supervisor.insert(h);
            }
            if let std::collections::btree_map::Entry::Vacant(e) = roots.entry(h) {
                e.insert((RootKind::Hint, name));
                grew = true;
            }
        }
        if !grew || rounds >= config.rounds {
            break (analysis, seen);
        }
    };

    let mut instructions: BTreeMap<u32, u8> = BTreeMap::new();
    let mut open: BTreeMap<u32, Open> = BTreeMap::new();
    let mut functions = Vec::new();
    let mut leaders: BTreeSet<u32> = BTreeSet::new();
    let mut ends: BTreeSet<u32> = BTreeSet::new();
    for f in analysis.functions.values() {
        let (mut n, mut bytes) = (0u32, 0u32);
        leaders.insert(f.entry as u32);
        for (&pc, i) in &f.insts {
            let at = pc as u32;
            match i {
                Insn::Lifted(b) => {
                    let end = at + b.len;
                    if instructions.insert(at, b.len as u8).is_none() {
                        n += 1;
                        bytes += b.len;
                    }
                    let falls = matches!(b.exit.next, Next::Const(t) if t == u64::from(end))
                        && matches!(b.exit.flow, Flow::Jump);
                    if !falls {
                        ends.insert(end);
                    }
                    match b.exit.next {
                        Next::Const(t) if t != u64::from(end) => {
                            leaders.insert(t as u32);
                        }
                        Next::Select {
                            taken, not_taken, ..
                        } => {
                            leaders.insert(taken as u32);
                            leaders.insert(not_taken as u32);
                        }
                        _ => {}
                    }
                }
                Insn::Failed(e) => {
                    open.entry(at).or_insert(Open {
                        pc: at,
                        kind: "invalid",
                        why: e.message.clone(),
                    });
                }
            }
        }
        for ts in f.tables.values() {
            leaders.extend(ts.iter().map(|t| *t as u32));
        }
        let name = f.name.as_deref();
        functions.push(Function {
            entry: f.entry as u32,
            how: how(f.kind, name),
            instructions: n,
            bytes,
        });
        for t in unresolved_transfers(f, &[]) {
            let at = t.pc as u32;
            let w = word_at(u, at).unwrap_or(0);
            if w & 0xFFF0 == 0x4E40 || w & 0xF000 == 0xA000 {
                continue;
            }
            open.insert(
                at,
                Open {
                    pc: at,
                    kind: match t.kind {
                        relift_analyze::TransferKind::Call => "call",
                        relift_analyze::TransferKind::Jump => "jump",
                    },
                    why: format!("{:?}", t.source).to_ascii_lowercase(),
                },
            );
        }
    }
    let mut blocks: Vec<(u32, u32)> = Vec::new();
    for (&pc, &len) in &instructions {
        let end = pc + u32::from(len);
        match blocks.last_mut() {
            Some(b) if b.1 == pc && !leaders.contains(&pc) && !ends.contains(&pc) => b.1 = end,
            _ => blocks.push((pc, end)),
        }
    }
    let covered = instructions
        .iter()
        .map(|(&pc, &l)| {
            let (lo, hi) = (pc.max(u.text.start), (pc + u32::from(l)).min(u.text.end));
            hi.saturating_sub(lo)
        })
        .sum();

    let mut by_call: BTreeMap<(u8, Option<u32>), Vec<u32>> = BTreeMap::new();
    for c in &seen.calls {
        by_call.entry((c.trap, c.function)).or_default().push(c.pc);
    }
    let os_calls = by_call
        .into_iter()
        .map(|((trap, function), mut sites)| {
            sites.sort_unstable();
            sites.dedup();
            OsCall {
                trap,
                function,
                sites,
            }
        })
        .collect();

    let mut installs: BTreeSet<(u32, Option<u32>, u32, &'static str)> = BTreeSet::new();
    for s in &seen.stores {
        installs.insert((s.pc, Some(s.slot), s.handler, "store"));
    }
    for g in &seen.given {
        installs.insert((g.pc, g.slot, g.handler, g.via));
    }
    let installs = installs
        .into_iter()
        .map(|(site, slot, handler, via)| Install {
            site,
            slot,
            handler,
            via,
        })
        .collect();

    let mut findings: BTreeSet<(u32, String)> = BTreeSet::new();
    for c in &seen.calls {
        let what = match (c.trap, c.function) {
            (14, Some(8)) => "reads raw sectors (Floprd): code it loads needs a concrete run",
            (13, Some(4)) => {
                "reads or writes raw sectors (Rwabs): code it loads needs a concrete run"
            }
            (1, Some(0x4B)) => "loads a program at run time (Pexec): needs a concrete run",
            _ => continue,
        };
        findings.insert((c.pc, what.to_string()));
    }

    UnitReport {
        name: u.name.clone(),
        kind: u.kind,
        base: u.base,
        entry: u.entry,
        text_len: u.text.end - u.text.start,
        functions,
        blocks,
        instructions,
        covered,
        open: open.into_values().collect(),
        os_calls,
        installs,
        findings: findings
            .into_iter()
            .map(|(site, what)| Finding { site, what })
            .collect(),
        rounds,
    }
}
