//! The areas of a guest's meter drawn from its spec tables. A guest's
//! `areas.tsv` says which area each group of each table belongs to, so
//! a table that mixes a GPU, devices and audio is split into the areas of the
//! platform, and `components.tsv` says which area measures each piece of
//! code. A group no area claims, an area no row feeds, and a component with
//! code that reads nothing are problems.

use std::collections::BTreeMap;
use std::path::Path;

use crate::instructions::{Area, Kind};
use crate::{Derived, Report};

/// The file of one guest's rules, relative to the root.
pub fn rules_path(guest: &str) -> String {
    format!("docs/coverage/{guest}/areas.tsv")
}

/// The file mapping every piece of code to an area.
pub const COMPONENTS: &str = "docs/coverage/components.tsv";

struct Rule {
    area: String,
    kind: Kind,
    table: String,
    groups: Vec<String>,
}

impl Rule {
    fn takes(&self, table: &str, group: &str) -> bool {
        self.table == table && self.groups.iter().any(|g| g == "*" || group.starts_with(g))
    }
}

fn kind_of(name: &str) -> Option<Kind> {
    Kind::ALL.into_iter().find(|k| k.key() == name)
}

fn rules(root: &Path, guest: &str) -> Result<Vec<Rule>, String> {
    let path = rules_path(guest);
    let Ok(text) = std::fs::read_to_string(root.join(&path)) else {
        return Ok(Vec::new());
    };
    let mut out = Vec::new();
    for (i, line) in text.lines().enumerate() {
        if line.starts_with('#') || line.trim().is_empty() || line.starts_with("area\t") {
            continue;
        }
        let f: Vec<&str> = line.split('\t').collect();
        let [area, kind, table, groups] = f.as_slice() else {
            return Err(format!("{path}:{}: want area, kind, table, groups", i + 1));
        };
        let Some(kind) = kind_of(kind) else {
            return Err(format!("{path}:{}: unknown kind {kind:?}", i + 1));
        };
        if let Some(g) = groups.split('|').find(|g| g.is_empty() || g.trim() != *g) {
            return Err(format!(
                "{path}:{}: group pattern {g:?} is empty or has leading or trailing whitespace",
                i + 1
            ));
        }
        out.push(Rule {
            area: area.to_string(),
            kind,
            table: table.to_string(),
            groups: groups.split('|').map(str::to_string).collect(),
        });
    }
    Ok(out)
}

/// The areas of `guest` from its tables, plus the problems with its rules.
pub fn from_tables(root: &Path, report: &Report<'_>, guest: &str) -> (Vec<Area>, Vec<String>) {
    let tables: &[Derived<'_>] = report.guest(guest).map_or(&[], |(_, t)| t);
    let rules = match rules(root, guest) {
        Ok(r) => r,
        Err(e) => return (Vec::new(), vec![e]),
    };
    let mut problems = Vec::new();
    if rules.is_empty() {
        let areas = tables
            .iter()
            .filter_map(|t| {
                let c = t.counts();
                (c.applicable() > 0).then(|| Area {
                    kind: Kind::of_table(&t.table.name),
                    name: format!("{} table", t.table.name),
                    have: c.implemented,
                    total: c.applicable(),
                })
            })
            .collect();
        return (areas, problems);
    }
    let mut sums: BTreeMap<usize, (usize, usize)> = BTreeMap::new();
    let mut order: Vec<usize> = Vec::new();
    for t in tables {
        for row in &t.rows {
            let Some(i) = rules
                .iter()
                .position(|r| r.takes(&t.table.name, &row.entry.group))
            else {
                problems.push(format!(
                    "{}: {} group {:?} belongs to no area",
                    rules_path(guest),
                    t.table.name,
                    row.entry.group
                ));
                continue;
            };
            let e = sums.entry(i).or_insert_with(|| {
                order.push(i);
                (0, 0)
            });
            match row.status {
                crate::Status::NotApplicable => {}
                crate::Status::Implemented => {
                    e.0 += 1;
                    e.1 += 1;
                }
                _ => e.1 += 1,
            }
        }
    }
    problems.sort();
    problems.dedup();
    let mut merged: Vec<Area> = Vec::new();
    for (i, r) in rules.iter().enumerate() {
        if !sums.contains_key(&i) {
            problems.push(format!(
                "{}: the rule for {} ({} {}) matches no entry",
                rules_path(guest),
                r.area,
                r.table,
                r.groups.join("|")
            ));
        }
    }
    order.sort();
    for i in order {
        let (have, total) = sums[&i];
        let r = &rules[i];
        match merged.iter_mut().find(|a| a.name == r.area) {
            Some(a) => {
                a.have += have;
                a.total += total;
            }
            None => merged.push(Area {
                kind: r.kind,
                name: r.area.clone(),
                have,
                total,
            }),
        }
    }
    (merged, problems)
}

/// The files that handle an implemented entry of each area of `guest`,
/// by area name; an area drawn from no table has none.
pub fn evidence(root: &Path, report: &Report<'_>, guest: &str) -> BTreeMap<String, Vec<String>> {
    let mut out: BTreeMap<String, Vec<String>> = BTreeMap::new();
    let rules = rules(root, guest).unwrap_or_default();
    let tables: &[Derived<'_>] = report.guest(guest).map_or(&[], |(_, t)| t);
    for t in tables {
        for row in &t.rows {
            let (crate::Status::Implemented, Some(file)) = (row.status, &row.file) else {
                continue;
            };
            if let Some(r) = rules
                .iter()
                .find(|r| r.takes(&t.table.name, &row.entry.group))
            {
                out.entry(r.area.clone()).or_default().push(file.clone());
            }
        }
    }
    out
}

fn dirs(root: &Path, base: &str) -> Vec<String> {
    let mut out: Vec<String> = std::fs::read_dir(root.join(base))
        .into_iter()
        .flatten()
        .filter_map(Result::ok)
        .filter(|e| e.path().is_dir())
        .map(|e| format!("{base}/{}", e.file_name().to_string_lossy()))
        .collect();
    out.sort();
    out
}

/// Every piece of code is named in `components.tsv`, and the area it maps
/// to exists in that guest and reads something. `areas` is each shown
/// guest's areas.
pub fn component_problems(
    root: &Path,
    areas: &[(String, Vec<Area>)],
    evidence: &BTreeMap<(String, String), Vec<String>>,
) -> Vec<String> {
    let Ok(text) = std::fs::read_to_string(root.join(COMPONENTS)) else {
        return vec![format!("{COMPONENTS}: missing")];
    };
    let mut problems = Vec::new();
    let mut mapped: BTreeMap<String, usize> = BTreeMap::new();
    let mut pairs: Vec<(String, String, String)> = Vec::new();
    for (i, line) in text.lines().enumerate() {
        if line.starts_with('#') || line.trim().is_empty() || line.starts_with("path\t") {
            continue;
        }
        let f: Vec<&str> = line.split('\t').collect();
        let [path, guest, area, why] = f.as_slice() else {
            problems.push(format!(
                "{COMPONENTS}:{}: want path, guest, area, why",
                i + 1
            ));
            continue;
        };
        *mapped.entry(path.to_string()).or_default() += 1;
        pairs.push((path.to_string(), guest.to_string(), area.to_string()));
        if !root.join(path).exists() {
            problems.push(format!("{COMPONENTS}:{}: {path} does not exist", i + 1));
        }
        if *guest == "-" {
            if why.trim().is_empty() {
                problems.push(format!(
                    "{COMPONENTS}:{}: {path} has no guest and no reason",
                    i + 1
                ));
            }
            continue;
        }
        match areas.iter().find(|(g, _)| g == guest) {
            None => problems.push(format!("{COMPONENTS}:{}: no shown guest {guest}", i + 1)),
            Some((_, list)) => match list.iter().find(|a| a.name == *area) {
                None => problems.push(format!(
                    "{COMPONENTS}:{}: guest {guest} has no area {area:?} for {path}",
                    i + 1
                )),
                Some(a) if a.have == 0 => problems.push(format!(
                    "{COMPONENTS}:{}: {path} has code but area {area:?} of {guest} counts nothing implemented",
                    i + 1
                )),
                Some(_) => {
                    let path = why.strip_prefix("wraps ").unwrap_or(path);
                    if let Some(files) = evidence.get(&(guest.to_string(), area.to_string()))
                        && !files.iter().any(|f| f.starts_with(&format!("{path}/")))
                    {
                        problems.push(format!(
                            "{COMPONENTS}:{}: no implemented entry of {area:?} of {guest} is handled by a file under {path}",
                            i + 1
                        ));
                    }
                }
            },
        }
    }
    for ((guest, area), files) in evidence {
        let mut seen: Vec<&str> = Vec::new();
        for f in files {
            let Some(comp) = mapped
                .keys()
                .filter(|c| f.starts_with(&format!("{c}/")))
                .max_by_key(|c| c.len())
            else {
                continue;
            };
            if seen.contains(&comp.as_str())
                || pairs.contains(&(comp.clone(), guest.clone(), area.clone()))
            {
                continue;
            }
            seen.push(comp);
            problems.push(format!(
                "{COMPONENTS}: {comp} handles entries of {area:?} of {guest} ({f}) but does not map to that area"
            ));
        }
    }
    let mut wanted: Vec<String> = Vec::new();
    for base in ["runtime/guests", "runtime/cpus", "cpus", "gpus"] {
        wanted.extend(dirs(root, base));
    }
    for g in dirs(root, "guests") {
        wanted.extend(dirs(root, &g));
    }
    for d in wanted {
        if !mapped.contains_key(&d) {
            problems.push(format!("{d}: has code but maps to no area in {COMPONENTS}"));
        }
    }
    problems
}
