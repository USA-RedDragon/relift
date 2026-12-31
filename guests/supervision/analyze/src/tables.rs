//! Bind shared 6502 vector tables to the source that supplies each load.
use super::*;
use relift_cpu_mos6502::dispatch::Table;
use relift_discover::engine::mapped::{self, Site, TableRoots};

/// A flagged dispatch is provisional until the last discovered edge. If a
/// later root bypasses its guard, discard the walk and retry without flags.
pub(super) struct Incoming {
    predecessor: Vec<Option<u32>>,
    required: BTreeSet<(u16, u16)>,
}

impl Incoming {
    pub(super) fn new(enabled: bool) -> Self {
        Self {
            predecessor: if enabled {
                vec![None; BANK]
            } else {
                Vec::new()
            },
            required: BTreeSet::new(),
        }
    }

    pub(super) fn observe(&mut self, from: u32, to: u16) {
        if let Some(slot) = self.predecessor.get_mut(usize::from(to - FIXED)) {
            let first = slot.get_or_insert(from);
            if *first != from {
                *first = u32::MAX;
            }
        }
    }

    fn unique(&self, from: u16, to: u16) -> bool {
        from >= FIXED
            && to >= FIXED
            && self.predecessor.get(usize::from(to - FIXED)) == Some(&Some(u32::from(from)))
    }

    pub(super) fn valid(&self) -> bool {
        self.required
            .iter()
            .all(|&(from, to)| self.unique(from, to))
    }
}

pub fn roots(
    img: &Image,
    report: &mapped::Report,
    stores: &BTreeSet<u16>,
    incoming: &mut Incoming,
    decode: impl Fn(u64, Option<u32>) -> bool,
) -> Vec<TableRoots> {
    let mut slots = BTreeMap::<_, BTreeSet<_>>::new();
    for site in report.misses.keys().chain(report.guessed.keys()) {
        let slot = match report.code.get(site).map(Vec::as_slice) {
            Some([0x6c, lo, hi]) => u16::from_le_bytes([*lo, *hi]),
            Some([0x20, l, h]) if stores.contains(&u16::from_le_bytes([*l, *h])) => {
                u16::from_le_bytes([*l, *h]) + 1
            }
            _ => continue,
        };
        slots.entry(slot).or_default().insert(*site);
    }
    if slots.is_empty() {
        return Vec::new();
    }
    let mut boundaries = BTreeSet::new();
    for (site, ins) in &report.code {
        if let [0x20 | 0x4c | 0xbd | 0xb9, lo, hi] = ins.as_slice() {
            let addr = u16::from_le_bytes([*lo, *hi]);
            if addr >= WINDOW
                && !(1..=2).any(|back| {
                    site.addr.checked_sub(back).is_some_and(|addr| {
                        report
                            .code
                            .get(&Site { addr, ..*site })
                            .is_some_and(|prior| prior.len() > back as usize)
                    })
                })
            {
                boundaries.insert((
                    if addr >= FIXED {
                        FIXED_SOURCE
                    } else {
                        site.source
                    },
                    addr,
                ));
            }
        }
    }
    let mut out = Vec::new();
    for (&start, bytes) in &report.code {
        if !matches!(bytes.first(), Some(0xa9 | 0xa2 | 0xbd | 0xb9)) {
            continue;
        }
        let at = |addr: u16| {
            report
                .code
                .get(&Site {
                    addr: addr.into(),
                    source: if addr >= FIXED {
                        FIXED_SOURCE
                    } else {
                        start.source
                    },
                })
                .map(Vec::as_slice)
        };
        if let Some((slot, target, jump)) =
            relift_cpu_mos6502::dispatch::callback(start.addr as u16, at)
            && target >= WINDOW
            && let Some(sites) = slots.get(&slot)
        {
            for &site in sites {
                if site.addr != u32::from(jump)
                    || (site.source != FIXED_SOURCE && site.source != start.source)
                {
                    continue;
                }
                out.push(TableRoots {
                    site,
                    bank: (site.source != FIXED_SOURCE).then_some(site.source),
                    targets: vec![target.into()],
                });
            }
        }
        let boundary = |p| {
            boundaries.contains(&(
                if p >= FIXED {
                    FIXED_SOURCE
                } else {
                    start.source
                },
                p,
            ))
        };
        let indexed = Table::indexed(start.addr as u16, at, |p| p < 0x2000, boundary);
        let Some((table, jump)) = indexed.map(|(table, pc)| (table, Some(pc))).or_else(|| {
            Table::helper(
                start.addr as u16,
                at,
                |p| {
                    img.byte(
                        p,
                        (start.source != FIXED_SOURCE).then_some(start.source as u8),
                    )
                },
                |p| p < 0x2000,
            )
        }) else {
            continue;
        };
        let Some(sites) = slots.get(&table.slot) else {
            continue;
        };
        let bank = (start.source != FIXED_SOURCE).then_some(start.source);
        for &site in sites {
            if jump.is_some_and(|pc| site.addr != u32::from(pc)) {
                continue;
            }
            if site.source != start.source && site.source != FIXED_SOURCE {
                continue;
            }
            let read = |p| img.byte(p, bank.map(|b| b as u8));
            let code = |p: u16| p >= WINDOW && decode(p.into(), bank);
            let targets = if indexed.is_some()
                && start.source == FIXED_SOURCE
                && let Some(flags) = table.flagged(start.addr as u16, at)
            {
                if !flags.edges().all(|(from, to)| incoming.unique(from, to)) {
                    continue;
                }
                let Some(targets) = flags.targets(read, code, boundary) else {
                    continue;
                };
                incoming.required.extend(flags.edges());
                Some(targets)
            } else {
                table
                    .targets(read, code, |p| jump.is_some() && boundary(p))
                    .or_else(|| {
                        let (_, pc) = indexed?;
                        table
                            .return_targets(start.addr as u16, pc, at, read, code, boundary)
                            .or_else(|| {
                                if start.source != FIXED_SOURCE {
                                    return None;
                                }
                                table.stub_targets(pc, at, read, code, boundary)
                            })
                    })
            };
            if let Some(targets) = targets {
                out.push(TableRoots {
                    site,
                    bank,
                    targets: targets.into_iter().map(u32::from).collect(),
                });
            }
        }
    }
    out
}
