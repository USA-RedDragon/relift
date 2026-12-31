//! Bind shared 6502 vector tables to the source that supplies each load.
use super::*;
use relift_cpu_mos6502::dispatch::Table;
use relift_discover::engine::mapped::{self, Site, TableRoots};

pub fn roots(
    img: &Image,
    report: &mapped::Report,
    decode: impl Fn(u64, Option<u32>) -> bool,
) -> Vec<TableRoots> {
    let mut slots = BTreeMap::<_, BTreeSet<_>>::new();
    for site in report.misses.keys().chain(report.guessed.keys()) {
        let slot = match report.code.get(site).map(Vec::as_slice) {
            Some([0x6c, lo, hi]) => u16::from_le_bytes([*lo, *hi]),
            _ => continue,
        };
        slots.entry(slot).or_default().insert(*site);
    }
    if slots.is_empty() {
        return Vec::new();
    }
    let mut out = Vec::new();
    for (&start, bytes) in &report.code {
        if !matches!(bytes.first(), Some(0xa9 | 0xa2)) {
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
        let Some(table) = Table::helper(start.addr as u16, at, |p| {
            img.byte(
                p,
                (start.source != FIXED_SOURCE).then_some(start.source as u8),
            )
        }) else {
            continue;
        };
        let Some(sites) = slots.get(&table.slot) else {
            continue;
        };
        let bank = (start.source != FIXED_SOURCE).then_some(start.source);
        for &site in sites {
            if site.source != start.source && site.source != FIXED_SOURCE {
                continue;
            }
            if let Some(targets) = table.targets(
                |p| img.byte(p, bank.map(|b| b as u8)),
                |p| p >= WINDOW && decode(p.into(), bank),
            ) {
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
