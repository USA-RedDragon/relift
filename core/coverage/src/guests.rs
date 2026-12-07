//! The README's guest table: one row per guest folder on this branch
//! (`guests/*` and `runtime/guests/*`), then one per planned guest of
//! `docs/coverage/planned.tsv`, with its CPU frontends (read from
//! the guest crates' dependencies), its coverage (the derived status), its
//! conformance suites with their committed results, and its state, the one
//! line of prose kept in `guests/<guest>/STATE.md` next to the code.
//!
//! `STATE.md` is a title line and one line of state:
//!
//! ```text
//! # Game Boy and Game Boy Color
//!
//! Test ROMs from public suites pass in CI; retail games run in test runs.
//! ```

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;
use std::path::Path;

use crate::scan::Sources;
use crate::{Guest, Report, SuiteStatus, guest_counts};

/// The guest folders on this branch: the folder names under `guests/` and
/// `runtime/guests/`, sorted.
pub fn folders(root: &Path) -> Vec<String> {
    let mut out = BTreeSet::new();
    for dir in ["guests", "runtime/guests"] {
        let Ok(rd) = std::fs::read_dir(root.join(dir)) else {
            continue;
        };
        for e in rd.filter_map(Result::ok) {
            if e.path().is_dir() {
                out.insert(e.file_name().to_string_lossy().into_owned());
            }
        }
    }
    out.into_iter().collect()
}

/// A guest's `STATE.md`: its display name and its state line.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct State {
    pub title: String,
    pub state: String,
}

/// The path of a guest's state file, relative to the root.
pub fn state_path(guest: &str) -> String {
    format!("guests/{guest}/STATE.md")
}

/// Reads `STATE.md` text: `# <title>`, then exactly one non-empty line.
pub fn parse_state(text: &str) -> Result<State, String> {
    let mut lines = text.lines().map(str::trim).filter(|l| !l.is_empty());
    let title = lines
        .next()
        .and_then(|l| l.strip_prefix("# "))
        .ok_or("the first line is not '# <guest name>'")?
        .trim()
        .to_string();
    let state = lines
        .next()
        .ok_or("no state line after the title")?
        .to_string();
    if lines.next().is_some() {
        return Err("more than one state line; keep it to one line".to_string());
    }
    if state.starts_with('#') || state.starts_with('-') || state.starts_with('|') {
        return Err("the state is one line of prose, not a heading, list or table".to_string());
    }
    Ok(State { title, state })
}

/// The branch names a state line gives as ``branch `name` ``.
fn named_branches(state: &str) -> Vec<String> {
    let mut out = Vec::new();
    let lower = state.to_ascii_lowercase();
    let mut i = 0;
    while let Some(off) = lower[i..].find("branch `") {
        let start = i + off + "branch `".len();
        let Some(len) = state[start..].find('`') else {
            break;
        };
        out.push(state[start..start + len].to_string());
        i = start + len;
    }
    out
}

/// The repository paths a state line names in backticks (``guests/x``),
/// those that start with a top folder of the repository.
fn named_paths(state: &str) -> Vec<String> {
    state
        .split('`')
        .skip(1)
        .step_by(2)
        .filter(|s| {
            ["guests/", "runtime/", "cpus/", "gpus/", "core/", "check/"]
                .iter()
                .any(|p| s.starts_with(p))
        })
        .map(str::to_string)
        .collect()
}

/// One planned guest from `docs/coverage/planned.tsv`: a guest Jacob plans
/// with no folder on this branch yet.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Planned {
    pub line: usize,
    pub guest: String,
    pub name: String,
    pub cpu: String,
    pub state: String,
    /// The branch that holds code for the guest, or empty.
    pub branch: String,
}

/// The path of the planned guests file, relative to the root.
pub const PLANNED: &str = "docs/coverage/planned.tsv";

/// Reads `docs/coverage/planned.tsv`: header lines, the column line
/// `guest, name, cpu, state, branch` (tab-separated; `branch` may be empty),
/// one row per planned guest.
pub fn planned(root: &Path) -> Result<Vec<Planned>, String> {
    let text =
        std::fs::read_to_string(root.join(PLANNED)).map_err(|e| format!("{PLANNED}: {e}"))?;
    let mut out = Vec::new();
    let mut columns = false;
    for (i, line) in text.lines().enumerate() {
        if line.trim().is_empty() || line.starts_with('#') {
            continue;
        }
        let f: Vec<&str> = line.split('\t').map(str::trim).collect();
        if !columns {
            if f != ["guest", "name", "cpu", "state", "branch"] {
                return Err(format!(
                    "{PLANNED}:{}: the column line is not guest, name, cpu, state, branch",
                    i + 1
                ));
            }
            columns = true;
            continue;
        }
        let [guest, name, cpu, state, branch] = f.as_slice() else {
            return Err(format!("{PLANNED}:{}: {} fields, not 5", i + 1, f.len()));
        };
        out.push(Planned {
            line: i + 1,
            guest: (*guest).to_string(),
            name: (*name).to_string(),
            cpu: (*cpu).to_string(),
            state: (*state).to_string(),
            branch: (*branch).to_string(),
        });
    }
    Ok(out)
}

fn check_state(root: &Path, at: &str, state: &str, problems: &mut Vec<String>) {
    for b in named_branches(state) {
        problems.push(format!(
            "{at}: names branch {b}; the README describes this branch, so branch work goes to GAPS.md"
        ));
    }
    for p in named_paths(state) {
        if !root.join(p.trim_end_matches('/')).exists() {
            problems.push(format!("{at}: names {p}, which does not exist"));
        }
    }
}

/// The rules of the guest table: every guest folder has a state file with
/// one state line and a `docs/coverage` folder; every coverage folder with
/// no guest folder is a planned guest; a planned guest has no guest folder
/// (it is on this branch: give it a `STATE.md` instead); a state line names
/// no branch (branch work goes to GAPS.md) and only paths that exist.
pub fn check(root: &Path, guests: &[Guest]) -> Vec<String> {
    let mut problems = Vec::new();
    let on_branch = folders(root);
    for g in &on_branch {
        let path = state_path(g);
        match std::fs::read_to_string(root.join(&path)) {
            Err(_) => problems.push(format!(
                "{path}: missing; every guest folder has a state line for the README's guest table"
            )),
            Ok(text) => match parse_state(&text) {
                Err(e) => problems.push(format!("{path}: {e}")),
                Ok(s) => check_state(root, &path, &s.state, &mut problems),
            },
        }
        if !guests.iter().any(|x| x.name == *g) {
            problems.push(format!(
                "docs/coverage/{g}: missing; every guest folder has coverage tables"
            ));
        }
    }
    let planned = match planned(root) {
        Ok(p) => p,
        Err(e) => {
            problems.push(e);
            Vec::new()
        }
    };
    let mut seen = BTreeSet::new();
    for p in &planned {
        let at = format!("{PLANNED}:{}", p.line);
        if !seen.insert(p.guest.as_str()) {
            problems.push(format!("{at}: {} appears twice", p.guest));
        }
        if on_branch.contains(&p.guest) {
            problems.push(format!(
                "{at}: stale: {} has a guest folder now; drop the row and keep its state in {}",
                p.guest,
                state_path(&p.guest)
            ));
        }
        if p.name.is_empty() || p.state.is_empty() {
            problems.push(format!("{at}: {} needs a name and a state", p.guest));
        }
        check_state(root, &at, &p.state, &mut problems);
    }
    for g in guests {
        if !on_branch.contains(&g.name) && !seen.contains(g.name.as_str()) {
            problems.push(format!(
                "docs/coverage/{}: no guest folder and no row in {PLANNED}",
                g.name
            ));
        }
    }
    problems
}

/// The CPU frontends a guest's crates depend on: the folder under `cpus/`
/// of each `relift-cpu-*` dependency of a `Cargo.toml` under
/// `guests/<guest>/`, sorted.
pub fn cpus(root: &Path, sources: &Sources, guest: &str) -> Vec<String> {
    let workspace = std::fs::read_to_string(root.join("Cargo.toml")).unwrap_or_default();
    // crate name -> path, from [workspace.dependencies] lines `name = { path = "..." }`.
    let mut paths: BTreeMap<String, String> = BTreeMap::new();
    for line in workspace.lines() {
        let Some((name, rest)) = line.split_once('=') else {
            continue;
        };
        let name = name.trim();
        if let Some(p) = rest
            .split("path = \"")
            .nth(1)
            .and_then(|r| r.split('"').next())
        {
            paths.insert(name.to_string(), p.to_string());
        }
    }
    let mut out = BTreeSet::new();
    let mut manifests = Vec::new();
    collect_manifests(&root.join("guests").join(guest), &mut manifests);
    let _ = sources;
    for m in manifests {
        let text = std::fs::read_to_string(&m).unwrap_or_default();
        for line in text.lines() {
            let Some((name, _)) = line.split_once('=') else {
                continue;
            };
            let name = name.trim();
            if !name.starts_with("relift-cpu-") {
                continue;
            }
            if let Some(dir) = paths
                .get(name)
                .and_then(|p| p.strip_prefix("cpus/"))
                .and_then(|p| p.split('/').next())
            {
                out.insert(dir.to_string());
            }
        }
    }
    out.into_iter().collect()
}

fn collect_manifests(dir: &Path, out: &mut Vec<std::path::PathBuf>) {
    let Ok(rd) = std::fs::read_dir(dir) else {
        return;
    };
    let mut entries: Vec<_> = rd.filter_map(Result::ok).map(|e| e.path()).collect();
    entries.sort();
    for p in entries {
        let name = p
            .file_name()
            .map(|n| n.to_string_lossy().into_owned())
            .unwrap_or_default();
        if p.is_dir() {
            if name != "target" && !name.starts_with('.') && !p.join("CACHEDIR.TAG").exists() {
                collect_manifests(&p, out);
            }
        } else if name == "Cargo.toml" {
            out.push(p);
        }
    }
}

/// The results of a suite from its committed results file: (passed, total).
///
/// A results file is a tab-separated file whose lines are `<case>\t<result>`
/// with result `pass` or `fail`; `#` lines are comments.
pub fn suite_results(root: &Path, rel: &str) -> Result<(usize, usize), String> {
    let text =
        std::fs::read_to_string(root.join(rel)).map_err(|e| format!("{rel}: results file: {e}"))?;
    let mut pass = 0;
    let mut total = 0;
    for (i, line) in text.lines().enumerate() {
        let line = line.trim();
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        let Some((_, result)) = line.split_once('\t') else {
            return Err(format!("{rel}:{}: not <case>\\t<result>", i + 1));
        };
        match result.trim() {
            "pass" => pass += 1,
            "fail" => {}
            other => {
                return Err(format!(
                    "{rel}:{}: result {other:?}, not pass or fail",
                    i + 1
                ));
            }
        }
        total += 1;
    }
    Ok((pass, total))
}

/// One row of the guest table.
struct GuestRow {
    guest: String,
    cpu: String,
    coverage: String,
    suites: String,
    state: String,
}

fn rows(root: &Path, sources: &Sources, report: &Report<'_>) -> Vec<GuestRow> {
    let mut out = Vec::new();
    for g in folders(root) {
        let state = std::fs::read_to_string(root.join(state_path(&g)))
            .ok()
            .and_then(|t| parse_state(&t).ok());
        let (title, state) = match state {
            Some(s) => (s.title, s.state),
            None => (g.clone(), "(no STATE.md)".to_string()),
        };
        let cpu = match cpus(root, sources, &g).join(", ") {
            c if c.is_empty() => "none yet".to_string(),
            c => c,
        };
        let (coverage, suites) = match report.guest(&g) {
            Some((guest, tables)) => {
                let c = guest_counts(tables);
                let coverage = format!(
                    "{} ({} of {})",
                    c.percent_text(),
                    c.implemented,
                    c.applicable()
                );
                // Wired suites by name (with pass/total when a results file
                // is committed); the ones run in part or by hand as a count.
                let mut parts = Vec::new();
                let mut by_hand = 0;
                for s in &guest.suites {
                    match s.status {
                        Some(SuiteStatus::Used) => parts.push(if s.results.is_empty() {
                            s.suite.clone()
                        } else {
                            match suite_results(root, &s.results) {
                                Ok((p, t)) => format!("{} {p}/{t}", s.suite),
                                Err(_) => format!("{} (results unreadable)", s.suite),
                            }
                        }),
                        Some(SuiteStatus::Partial) => by_hand += 1,
                        _ => {}
                    }
                }
                let mut suites = if parts.is_empty() {
                    "not wired".to_string()
                } else {
                    parts.join("; ")
                };
                if by_hand > 0 {
                    let _ = write!(suites, " (and {by_hand} run in part or by hand)");
                }
                (coverage, suites)
            }
            None => ("no tables".to_string(), "not wired".to_string()),
        };
        out.push(GuestRow {
            guest: format!("{title} (`{g}`)"),
            cpu,
            coverage,
            suites,
            state,
        });
    }
    for p in planned(root).unwrap_or_default() {
        let coverage = match report.guest(&p.guest) {
            Some((_, tables)) => {
                let c = guest_counts(tables);
                format!(
                    "{} ({} of {})",
                    c.percent_text(),
                    c.implemented,
                    c.applicable()
                )
            }
            None => "no public spec table yet".to_string(),
        };
        out.push(GuestRow {
            guest: if p.branch.is_empty() {
                format!("{} (`{}`, planned)", p.name, p.guest)
            } else {
                format!("{} (`{}`, on a branch: `{}`)", p.name, p.guest, p.branch)
            },
            cpu: p.cpu,
            coverage,
            suites: "not wired".to_string(),
            state: p.state,
        });
    }
    out
}

/// The README's guest table: as aligned plain text (one block per guest,
/// for a fenced block) or, with `markdown`, as a Markdown table.
pub fn guests(root: &Path, sources: &Sources, report: &Report<'_>, markdown: bool) -> String {
    let rows = rows(root, sources, report);
    let mut out = String::new();
    if markdown {
        out.push_str("| Guest | CPU | Coverage | Conformance suites | State |\n");
        out.push_str("|---|---|---|---|---|\n");
        for r in &rows {
            let _ = writeln!(
                out,
                "| {} | {} | {} | {} | {} |",
                r.guest.replace('|', "\\|"),
                r.cpu,
                r.coverage,
                r.suites.replace('|', "\\|"),
                r.state.replace('|', "\\|")
            );
        }
        return out;
    }
    for (i, r) in rows.iter().enumerate() {
        if i > 0 {
            out.push('\n');
        }
        let _ = writeln!(out, "{}", r.guest.replace('`', ""));
        let _ = writeln!(out, "  CPU:      {}", r.cpu);
        let _ = writeln!(
            out,
            "  Coverage: {} of the spec entries that apply",
            r.coverage
        );
        let _ = writeln!(out, "  Suites:   {}", r.suites);
        let _ = writeln!(out, "  State:    {}", r.state);
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_state_file_is_a_title_and_one_line() {
        let s = parse_state("# Game Boy\n\nRuns.\n").unwrap();
        assert_eq!(s.title, "Game Boy");
        assert_eq!(s.state, "Runs.");
        assert!(parse_state("# A\n\none\ntwo\n").is_err());
        assert!(parse_state("A\n\none\n").is_err());
        assert!(parse_state("# A\n").is_err());
    }

    #[test]
    fn branches_and_paths_are_read_from_the_state() {
        assert_eq!(
            named_branches("Runs on branch `mips-ps`; see Branch `ppc`."),
            ["mips-ps", "ppc"]
        );
        assert_eq!(
            named_paths("Shaders (`gpus/sm86`, `x`) and `guests/gb`."),
            ["gpus/sm86", "guests/gb"]
        );
    }
}
