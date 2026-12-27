//! The areas of a guest's meter. A guest's `areas.tsv` lists every area
//! of the platform: the groups of its spec tables that feed each area, the
//! CPU and shader censuses it shares with other guests, the areas nothing
//! measures yet (counted as 0%) and the ones that do not apply, with the
//! reason. `required.tsv` says which areas each class of guest must have,
//! so no bar can look better than the platform's state by leaving its hard
//! parts out. `components.tsv` says which area measures each piece of code.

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

/// The file naming the areas every class of guest must list.
pub const REQUIRED: &str = "docs/coverage/required.tsv";

enum Source {
    Table { table: String, groups: Vec<String> },
    Shared { guest: String, area: String },
    Census { path: String, profile: String },
    X86 { path: String },
    Maxwell,
    Unmeasured,
    NotApplicable,
}

struct Rule {
    area: String,
    kind: Kind,
    source: Source,
    fills: Option<String>,
}

impl Rule {
    fn takes(&self, table: &str, group: &str) -> bool {
        match &self.source {
            Source::Table { table: t, groups } => {
                t == table && groups.iter().any(|g| g == "*" || group.starts_with(g))
            }
            _ => false,
        }
    }
}

struct Spec {
    class: Option<String>,
    cpus: Vec<String>,
    rules: Vec<Rule>,
}

fn kind_of(name: &str) -> Option<Kind> {
    Kind::ALL.into_iter().find(|k| k.key() == name)
}

fn source(at: &str, table: &str, groups: &str) -> Result<Source, String> {
    if table == "-" {
        return if groups == "-" {
            Ok(Source::Unmeasured)
        } else {
            Err(format!("{at}: an unmeasured area has groups -"))
        };
    }
    if table == "n/a" {
        return if groups.trim().is_empty() {
            Err(format!("{at}: n/a needs a reason in the groups column"))
        } else {
            Ok(Source::NotApplicable)
        };
    }
    if let Some(guest) = table.strip_prefix("area:") {
        if !crate::guests::valid_id(guest) || groups.is_empty() || groups.trim() != groups {
            return Err(format!(
                "{at}: area: expects a guest id and an exact area name"
            ));
        }
        return Ok(Source::Shared {
            guest: guest.to_string(),
            area: groups.to_string(),
        });
    }
    if let Some(path) = table.strip_prefix("census:") {
        return Ok(Source::Census {
            path: path.to_string(),
            profile: groups.to_string(),
        });
    }
    if let Some(path) = table.strip_prefix("x86:") {
        return Ok(Source::X86 {
            path: path.to_string(),
        });
    }
    if table == "maxwell" {
        return Ok(Source::Maxwell);
    }
    if let Some(g) = groups.split('|').find(|g| g.is_empty() || g.trim() != *g) {
        return Err(format!(
            "{at}: group pattern {g:?} is empty or has leading or trailing whitespace"
        ));
    }
    Ok(Source::Table {
        table: table.to_string(),
        groups: groups.split('|').map(str::to_string).collect(),
    })
}

/// The CPUs a guest's `# cpus:` line names, in order; empty when the guest
/// has no areas file or the line is missing.
pub fn listed_cpus(root: &Path, guest: &str) -> Vec<String> {
    spec(root, guest)
        .ok()
        .flatten()
        .map(|s| s.cpus)
        .unwrap_or_default()
}

fn spec(root: &Path, guest: &str) -> Result<Option<Spec>, String> {
    let path = rules_path(guest);
    let Ok(text) = std::fs::read_to_string(root.join(&path)) else {
        return Ok(None);
    };
    let mut out = Spec {
        class: None,
        cpus: Vec::new(),
        rules: Vec::new(),
    };
    for (i, line) in text.lines().enumerate() {
        let at = format!("{path}:{}", i + 1);
        if let Some(class) = line.strip_prefix("# class:") {
            out.class = Some(class.trim().to_string());
            continue;
        }
        if let Some(cpus) = line.strip_prefix("# cpus:") {
            out.cpus = cpus
                .split('|')
                .map(str::trim)
                .filter(|c| !c.is_empty())
                .map(str::to_string)
                .collect();
            continue;
        }
        if line.starts_with('#') || line.trim().is_empty() || line.starts_with("area\t") {
            continue;
        }
        let f: Vec<&str> = line.split('\t').collect();
        let (area, kind, table, groups, fills) = match f.as_slice() {
            [a, k, t, g] => (a, k, t, g, None),
            [a, k, t, g, r] if !r.is_empty() => (a, k, t, g, Some(r.to_string())),
            _ => {
                return Err(format!(
                    "{at}: want area, kind, table, groups and an optional fills"
                ));
            }
        };
        let Some(kind) = kind_of(kind) else {
            return Err(format!("{at}: unknown kind {kind:?}"));
        };
        out.rules.push(Rule {
            area: area.to_string(),
            kind,
            source: source(&at, table, groups)?,
            fills,
        });
    }
    Ok(Some(out))
}

fn rules(root: &Path, guest: &str) -> Result<Vec<Rule>, String> {
    Ok(spec(root, guest)?.map(|s| s.rules).unwrap_or_default())
}

fn measured(root: &Path, r: &Rule) -> Option<Result<(usize, usize), String>> {
    Some(match &r.source {
        Source::Census { path, profile } => crate::instructions::census_at(root, path, profile),
        Source::X86 { path } => crate::instructions::x86(root, path),
        Source::Maxwell => crate::instructions::maxwell(root),
        _ => return None,
    })
}

/// The areas of `guest` in the order its `areas.tsv` lists them, the n/a
/// ones left out, plus the problems with its rules. An area nothing
/// measures yet has a total of 0, so it counts 0% in the bar.
pub fn from_tables(root: &Path, report: &Report<'_>, guest: &str) -> (Vec<Area>, Vec<String>) {
    from_tables_inner(root, report, guest, None, &mut Vec::new())
}

type AreaRef = (String, String);

fn shared_counts(
    root: &Path,
    report: &Report<'_>,
    guest: &str,
    area: &str,
    kind: Kind,
    visiting: &mut Vec<AreaRef>,
) -> Result<(usize, usize), String> {
    if report.guest(guest).is_none() {
        return Err(format!("unknown shared guest {guest}"));
    }
    let key = (guest.to_string(), area.to_string());
    if visiting.contains(&key) {
        return Err(format!("shared area cycle at {guest}/{area}"));
    }
    visiting.push(key);
    let (areas, problems) = from_tables_inner(root, report, guest, Some(area), visiting);
    visiting.pop();
    if let Some(problem) = problems.into_iter().next() {
        return Err(problem);
    }
    let Some(a) = areas.into_iter().next() else {
        return Err(format!("unknown shared area {guest}/{area}"));
    };
    if a.kind != kind {
        return Err(format!("shared area {guest}/{area} has a different kind"));
    }
    Ok((a.have, a.total))
}

fn from_tables_inner(
    root: &Path,
    report: &Report<'_>,
    guest: &str,
    only: Option<&str>,
    visiting: &mut Vec<AreaRef>,
) -> (Vec<Area>, Vec<String>) {
    let tables: &[Derived<'_>] = report.guest(guest).map_or(&[], |(_, t)| t);
    let rules = match rules(root, guest) {
        Ok(r) => r,
        Err(e) => return (Vec::new(), vec![e]),
    };
    let mut problems = Vec::new();
    let mut sums: BTreeMap<usize, (usize, usize)> = BTreeMap::new();
    for t in tables {
        for row in &t.rows {
            let Some(i) = rules
                .iter()
                .position(|r| r.takes(&t.table.name, &row.entry.group))
            else {
                if only.is_none() {
                    problems.push(format!(
                        "{}: {} group {:?} belongs to no area",
                        rules_path(guest),
                        t.table.name,
                        row.entry.group
                    ));
                }
                continue;
            };
            let e = sums.entry(i).or_insert((0, 0));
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
        if only.is_some_and(|area| area != r.area) {
            continue;
        }
        let (have, total) = match &r.source {
            Source::NotApplicable => continue,
            Source::Unmeasured => (0, 0),
            Source::Shared { guest: host, area } => {
                match shared_counts(root, report, host, area, r.kind, visiting) {
                    Ok(counts) => counts,
                    Err(e) => {
                        problems.push(format!("{}: {}: {e}", rules_path(guest), r.area));
                        continue;
                    }
                }
            }
            Source::Table { table, groups } => match sums.get(&i) {
                Some(&s) => s,
                None => {
                    problems.push(format!(
                        "{}: the rule for {} ({table} {}) matches no entry",
                        rules_path(guest),
                        r.area,
                        groups.join("|")
                    ));
                    continue;
                }
            },
            _ => match measured(root, r) {
                Some(Ok(s)) => s,
                Some(Err(e)) => {
                    problems.push(format!("{}: {}: {e}", rules_path(guest), r.area));
                    (0, 0)
                }
                None => (0, 0),
            },
        };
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
    for a in &merged {
        let declared = rules.iter().any(|r| {
            r.area == a.name && matches!(r.source, Source::Unmeasured | Source::Shared { .. })
        });
        if a.total == 0 && !declared {
            problems.push(format!(
                "{}: area {} has no measurement; list it with table - to count it 0%",
                rules_path(guest),
                a.name
            ));
        }
    }
    (merged, problems)
}

struct Required {
    class: String,
    area: String,
    kinds: Vec<Kind>,
}

fn required(root: &Path) -> Result<Vec<Required>, String> {
    let text =
        std::fs::read_to_string(root.join(REQUIRED)).map_err(|e| format!("{REQUIRED}: {e}"))?;
    let mut out = Vec::new();
    for (i, line) in text.lines().enumerate() {
        if line.starts_with('#') || line.trim().is_empty() || line.starts_with("class\t") {
            continue;
        }
        let f: Vec<&str> = line.split('\t').collect();
        let [class, area, kinds] = f.as_slice() else {
            return Err(format!("{REQUIRED}:{}: want class, area, kinds", i + 1));
        };
        let mut list = Vec::new();
        for k in kinds.split('|') {
            list.push(
                kind_of(k).ok_or_else(|| format!("{REQUIRED}:{}: unknown kind {k:?}", i + 1))?,
            );
        }
        out.push(Required {
            class: class.to_string(),
            area: area.to_string(),
            kinds: list,
        });
    }
    Ok(out)
}

/// The required areas `guest` lacks: each area `required.tsv` names for
/// the guest's class needs a row that fills it, measured, unmeasured (`-`,
/// counted 0%) or n/a with a reason, and every CPU the `# cpus:` line
/// names needs a CPU area that names it.
pub fn required_problems(root: &Path, guest: &str) -> Vec<String> {
    let path = rules_path(guest);
    let spec = match spec(root, guest) {
        Ok(Some(s)) => s,
        Ok(None) => return vec![format!("{path}: missing; every guest lists its areas")],
        Err(e) => return vec![e],
    };
    let all = match required(root) {
        Ok(r) => r,
        Err(e) => return vec![e],
    };
    let Some(class) = spec.class else {
        return vec![format!(
            "{path}: no # class: line naming the guest's class in {REQUIRED}"
        )];
    };
    let wanted: Vec<&Required> = all.iter().filter(|r| r.class == class).collect();
    if wanted.is_empty() {
        return vec![format!("{path}: class {class} is not in {REQUIRED}")];
    }
    let mut problems = Vec::new();
    let mut filled: Vec<&str> = Vec::new();
    for r in &spec.rules {
        match &r.fills {
            Some(name) => match wanted.iter().find(|w| w.area == *name) {
                Some(w) if w.kinds.contains(&r.kind) => filled.push(&w.area),
                Some(_) => problems.push(format!(
                    "{path}: {} is of kind {} but fills {name}, which wants another kind",
                    r.area,
                    r.kind.key()
                )),
                None => problems.push(format!(
                    "{path}: {} fills {name}, which {class} does not require",
                    r.area
                )),
            },
            None => {
                let fits: Vec<&&Required> = wanted
                    .iter()
                    .filter(|w| w.kinds.contains(&r.kind))
                    .collect();
                match fits.as_slice() {
                    [] => {}
                    [w] => filled.push(&w.area),
                    _ => problems.push(format!(
                        "{path}: {} fits more than one required area ({}); name one in the fifth column",
                        r.area,
                        fits.iter().map(|w| w.area.as_str()).collect::<Vec<_>>().join(", ")
                    )),
                }
            }
        }
    }
    for w in &wanted {
        if !filled.contains(&w.area.as_str()) {
            problems.push(format!(
                "{path}: lacks the required area {}; list it, with table - when nothing measures it yet (it counts 0%) or n/a and the reason",
                w.area
            ));
        }
    }
    if spec.cpus.is_empty() {
        problems.push(format!(
            "{path}: no # cpus: line naming the platform's CPUs"
        ));
    }
    for cpu in &spec.cpus {
        let named = spec
            .rules
            .iter()
            .any(|r| r.kind == Kind::Cpu && r.area.to_lowercase().contains(&cpu.to_lowercase()));
        if !named {
            problems.push(format!(
                "{path}: no CPU area for {cpu}; each CPU has an area that names it"
            ));
        }
    }
    problems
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
