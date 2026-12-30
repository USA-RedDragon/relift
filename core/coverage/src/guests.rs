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

use std::collections::BTreeSet;
use std::fmt::Write as _;
use std::path::Path;

use crate::instructions::Area;
use crate::{Guest, Report, SuiteStatus};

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

/// One planned guest from `docs/coverage/planned.tsv`: a planned guest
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
        if cpus(root, g).is_empty() {
            problems.push(format!(
                "{}: no # cpus: line naming the platform's CPUs; the README subline reads it",
                crate::areas::rules_path(g)
            ));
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
        if cpus(root, &p.guest).is_empty() {
            problems.push(format!(
                "{at}: {} has no # cpus: line in its areas file and no cpu names in the row",
                p.guest
            ));
        }
    }
    for g in guests {
        if !on_branch.contains(&g.name) && !seen.contains(g.name.as_str()) {
            problems.push(format!(
                "docs/coverage/{}: no guest folder and no row in {PLANNED}",
                g.name
            ));
        }
    }
    let ids = on_branch
        .iter()
        .map(String::as_str)
        .chain(seen)
        .collect::<BTreeSet<_>>();
    match std::fs::read_to_string(root.join("GAPS.md")) {
        Ok(text) => {
            let headings = gap_guest_ids(&text);
            for id in ids.difference(&headings) {
                problems.push(format!(
                    "GAPS.md: missing guest heading for `{id}` under '## 1. Guests'"
                ));
            }
        }
        Err(e) => problems.push(format!("GAPS.md: {e}")),
    }
    problems
}

fn gap_guest_ids(text: &str) -> BTreeSet<&str> {
    let mut ids = BTreeSet::new();
    let mut in_guests = false;
    let mut fence = None;
    for line in text.lines().map(str::trim_end) {
        let marker_line = line.trim_start_matches(' ');
        if line.len() - marker_line.len() <= 3
            && let Some(marker @ (b'`' | b'~')) = marker_line.bytes().next()
        {
            let width = marker_line.bytes().take_while(|&b| b == marker).count();
            match fence {
                Some((m, n)) if m == marker && width >= n && width == marker_line.len() => {
                    fence = None;
                    continue;
                }
                None if width >= 3 => fence = Some((marker, width)),
                _ => {}
            }
        }
        if fence.is_some() {
            continue;
        }
        if line == "## 1. Guests" {
            in_guests = true;
        } else if line.starts_with("## ") || line.starts_with("# ") {
            in_guests = false;
        } else if in_guests
            && let Some(title) = line.strip_prefix("### ")
            && let Some((name, id)) = title.strip_suffix("`)").and_then(|s| s.rsplit_once(" (`"))
            && !name.trim().is_empty()
            && valid_id(id)
        {
            ids.insert(id);
        }
    }
    ids
}

/// The CPUs of a guest's README subline: the `# cpus:` line of its
/// `areas.tsv`, else, for a planned guest with no coverage folder, the
/// `cpu` column of its `planned.tsv` row (same `|`-separated names).
pub fn cpus(root: &Path, guest: &str) -> Vec<String> {
    let listed = crate::areas::listed_cpus(root, guest);
    if !listed.is_empty() {
        return listed;
    }
    planned(root)
        .unwrap_or_default()
        .into_iter()
        .find(|p| p.guest == guest && !root.join(crate::areas::rules_path(guest)).exists())
        .map(|p| split_cpus(&p.cpu))
        .unwrap_or_default()
}

fn split_cpus(text: &str) -> Vec<String> {
    text.split('|')
        .map(str::trim)
        .filter(|c| !c.is_empty())
        .map(str::to_string)
        .collect()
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
    id: String,
    areas: Vec<Area>,
    guest: String,
    cpu: String,
    suites: String,
    state: String,
}

/// A guest's areas, in the order of the kinds of the legend.
fn areas_of(root: &Path, report: &Report<'_>, guest: &str) -> Vec<Area> {
    let (mut out, _) = crate::areas::from_tables(root, report, guest);
    out.sort_by_key(|a| a.kind);
    out
}

/// Every problem with the areas: rules that fit no entry, entries no rule
/// takes, areas nothing measures that are not listed as unmeasured, a
/// required area a guest lacks and code that maps to no area.
pub fn area_problems(root: &Path, report: &Report<'_>) -> Result<Vec<String>, String> {
    let mut problems = Vec::new();
    for (g, _) in &report.guests {
        problems.extend(crate::areas::from_tables(root, report, &g.name).1);
        problems.extend(crate::areas::required_problems(root, &g.name));
    }
    let list = areas(root, report)?;
    let mut evidence = std::collections::BTreeMap::new();
    for (g, _) in &list {
        for (area, files) in crate::areas::evidence(root, report, g) {
            evidence.insert((g.clone(), area), files);
        }
    }
    problems.extend(crate::areas::component_problems(root, &list, &evidence));
    Ok(problems)
}

fn cpu_line(root: &Path, guest: &str) -> Result<String, String> {
    let cpus = cpus(root, guest);
    if cpus.is_empty() {
        return Err(format!(
            "{}: no # cpus: line naming the platform's CPUs",
            crate::areas::rules_path(guest)
        ));
    }
    Ok(cpus.join(", "))
}

fn rows(root: &Path, report: &Report<'_>) -> Result<Vec<GuestRow>, String> {
    let mut out = Vec::new();
    for g in folders(root) {
        let state = std::fs::read_to_string(root.join(state_path(&g)))
            .ok()
            .and_then(|t| parse_state(&t).ok());
        let (title, state) = match state {
            Some(s) => (s.title, s.state),
            None => (g.clone(), "(no STATE.md)".to_string()),
        };
        let cpu = cpu_line(root, &g)?;
        let suites = match report.guest(&g) {
            Some((guest, _)) => {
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
                suites
            }
            None => "not wired".to_string(),
        };
        out.push(GuestRow {
            id: g.clone(),
            areas: areas_of(root, report, &g),
            guest: format!("{title} (`{g}`)"),
            cpu,
            suites,
            state,
        });
    }
    for p in planned(root).unwrap_or_default() {
        let cpu = cpu_line(root, &p.guest)?;
        out.push(GuestRow {
            id: p.guest.clone(),
            areas: areas_of(root, report, &p.guest),
            guest: if p.branch.is_empty() {
                let kind = if p.state.starts_with("In progress") {
                    "in progress"
                } else {
                    "planned"
                };
                format!("{} (`{}`, {kind})", p.name, p.guest)
            } else {
                format!("{} (`{}`, on a branch: `{}`)", p.name, p.guest, p.branch)
            },
            cpu,
            suites: "not wired".to_string(),
            state: p.state,
        });
    }
    Ok(out)
}

/// Where the progress-bar SVGs live, relative to the root.
pub const BARS_DIR: &str = "assets/coverage";

const SECTION_GAP: f64 = 2.0;
const BAR_W: f64 = 144.0;
const BAR_H: f64 = 14.0;
const LABEL_X: f64 = 150.0;
const VIEW_W: f64 = 184.0;

fn scaled(a: &Area, units: u128) -> u128 {
    units * a.have.min(a.total) as u128 / a.total.max(1) as u128
}

fn percent(a: &Area) -> String {
    let tenths = scaled(a, 1000);
    format!("{}.{}%", tenths / 10, tenths % 10)
}

/// The plain mean of the equal-width sections, rounded down. Unmeasured
/// areas contribute zero. A positive share below one percent reads `<1%`.
pub fn overall(areas: &[Area]) -> String {
    if !areas.iter().any(|a| a.have > 0 && a.total > 0) {
        return "0%".to_string();
    }
    let exact = areas.iter().try_fold((0u128, 1u128), |(sum, den), a| {
        let d = a.total.max(1) as u128;
        let n = a.have.min(a.total) as u128;
        Some((
            sum.checked_mul(d)?.checked_add(n.checked_mul(den)?)?,
            den.checked_mul(d)?,
        ))
    });
    let pct = exact
        .and_then(|(sum, den)| Some(sum.checked_mul(100)? / den / areas.len() as u128))
        .unwrap_or_else(|| {
            const SCALE: u128 = 1_000_000_000_000;
            areas.iter().map(|a| scaled(a, 100 * SCALE)).sum::<u128>() / SCALE / areas.len() as u128
        });
    if pct == 0 {
        "<1%".to_string()
    } else {
        format!("{pct}%")
    }
}

/// A guest's meter as SVG: one bar made of an equal-width section per
/// measured area, each tinted by the kind of area and filled by its own
/// measured share, with a hover title naming the area and its share, and
/// the overall share as text to the right of the bar. A guest with no
/// areas is one empty track. The label lists the overall share, then the
/// areas.
pub fn bar_svg(areas: &[Area]) -> String {
    let label = xml(&bar_title(areas));
    let mut body = String::new();
    if areas.is_empty() {
        let _ = write!(
            body,
            "<rect width='{BAR_W}' height='{BAR_H}' rx='4' fill='#8794a6' opacity='.3'/>"
        );
    }
    let n = areas.len().max(1) as f64;
    let w = (BAR_W - SECTION_GAP * (n - 1.0)) / n;
    for (i, a) in areas.iter().enumerate() {
        let x = i as f64 * (w + SECTION_GAP);
        let c = a.kind.color();
        let _ = write!(
            body,
            "<g><title>{}: {}</title><rect x='{x:.2}' width='{w:.2}' height='{BAR_H}' rx='3' fill='{c}' opacity='.25'/>",
            xml(&a.name),
            percent(a)
        );
        let fill = scaled(a, (w * 100.0).round_ties_even() as u128);
        if fill > 0 {
            let _ = write!(
                body,
                "<rect x='{x:.2}' width='{}.{:02}' height='{BAR_H}' rx='3' fill='{c}'/>",
                fill / 100,
                fill % 100
            );
        }
        body.push_str("</g>");
    }
    let _ = write!(
        body,
        "<text x='{LABEL_X}' y='{:.1}' font-family='sans-serif' font-size='{:.1}' fill='#8794a6'>{}</text>",
        BAR_H * 0.82,
        BAR_H * 0.86,
        xml(&overall(areas))
    );
    format!(
        "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 {VIEW_W} {BAR_H}' width='{VIEW_W}' height='{BAR_H}' role='img' aria-label='{label}'>{body}</svg>\n"
    )
}

fn xml(text: &str) -> String {
    text.replace('&', "&amp;")
        .replace('<', "&lt;")
        .replace('>', "&gt;")
        .replace('\'', "&apos;")
}

/// The legend under the guest table: one swatch and name per kind of area.
pub fn legend_svg() -> String {
    let mut body = String::new();
    let mut widest: f64 = 0.0;
    for (row, kinds) in crate::instructions::Kind::ALL.chunks(4).enumerate() {
        let y = row as f64 * 22.0;
        let mut x = 0.0;
        for k in kinds {
            let label = k.label();
            let _ = write!(
                body,
                "<rect x='{x:.0}' y='{:.0}' width='15' height='15' rx='3' fill='{}'/><text x='{:.0}' y='{:.0}' font-family='sans-serif' font-size='11' fill='#8794a6'>{label}</text>",
                y + 2.0,
                k.color(),
                x + 20.0,
                y + 14.0
            );
            x += 20.0 + label.len() as f64 * 6.0 + 14.0;
        }
        widest = widest.max(x);
    }
    let w = widest.ceil();
    format!(
        "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 {w} 41' width='{w}' height='41' role='img' aria-label='Colour of each kind of area'>{body}</svg>\n"
    )
}

/// The image title of a guest's bar: the overall share, then each area
/// and its share.
fn bar_title(areas: &[Area]) -> String {
    let list = areas
        .iter()
        .map(|a| format!("{}: {}", a.name.replace('"', ""), percent(a)))
        .collect::<Vec<_>>()
        .join("; ");
    if list.is_empty() {
        format!("Overall {}", overall(areas))
    } else {
        format!("Overall {}: {list}", overall(areas))
    }
}

/// Each shown guest's areas: (guest id, areas).
pub fn areas(root: &Path, report: &Report<'_>) -> Result<Vec<(String, Vec<Area>)>, String> {
    Ok(rows(root, report)?
        .into_iter()
        .map(|r| (r.id, r.areas))
        .collect())
}

/// The bar files of every shown guest: (path from the root, SVG).
pub fn bars(root: &Path, report: &Report<'_>) -> Result<Vec<(String, String)>, String> {
    Ok(rows(root, report)?
        .iter()
        .map(|r| (format!("{BARS_DIR}/{}.svg", r.id), bar_svg(&r.areas)))
        .chain(std::iter::once((
            format!("{BARS_DIR}/legend.svg"),
            legend_svg(),
        )))
        .collect())
}

/// A guest id that may name a bar file: lowercase letters, digits, `-`, `_`.
/// Checked before any bar path is built or written.
pub fn valid_id(id: &str) -> bool {
    !id.is_empty()
        && id
            .bytes()
            .all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'-' || b == b'_')
}

/// The guest id of a bar path, `None` unless the path is exactly
/// `BARS_DIR/<id>.svg` with a valid id.
fn bar_id(rel: &str) -> Option<&str> {
    let id = rel
        .strip_prefix(BARS_DIR)?
        .strip_prefix('/')?
        .strip_suffix(".svg")?;
    valid_id(id).then_some(id)
}

/// Bars whose path is malformed (not `BARS_DIR/<id>.svg`) or whose guest
/// id is unsafe as a file name, as problems; the writer refuses to write
/// anything while this is not empty.
pub fn bar_id_problems(bars: &[(String, String)]) -> Vec<String> {
    let prefix = format!("{BARS_DIR}/");
    bars.iter()
        .filter_map(|(rel, _)| {
            let Some(id) = rel
                .strip_prefix(&prefix)
                .and_then(|r| r.strip_suffix(".svg"))
            else {
                return Some(format!("{rel}: malformed bar path (want {prefix}<id>.svg)"));
            };
            (!valid_id(id))
                .then(|| format!("{rel}: invalid guest id {id:?} (use a-z, 0-9, - and _)"))
        })
        .collect()
}

/// The bar files against the disk: a missing or stale one, and an orphan
/// (an SVG in the bars directory that no shown guest owns). A malformed
/// path is reported and never read; a directory error is a problem too.
pub fn bar_problems(root: &Path, bars: &[(String, String)]) -> Vec<String> {
    let mut problems = bar_id_problems(bars);
    for (rel, svg) in bars {
        if bar_id(rel).is_none() {
            continue;
        }
        match std::fs::read_to_string(root.join(rel)) {
            Ok(have) if have == *svg => {}
            Ok(_) => problems.push(format!("{rel}: stale; run relift-coverage bars")),
            Err(_) => problems.push(format!("{rel}: missing; run relift-coverage bars")),
        }
    }
    match std::fs::read_dir(root.join(BARS_DIR)) {
        Ok(dir) => {
            for e in dir {
                match e {
                    Ok(e) => {
                        let name = e.file_name().to_string_lossy().into_owned();
                        if !name.ends_with(".svg") {
                            continue;
                        }
                        let rel = format!("{BARS_DIR}/{name}");
                        if !bars.iter().any(|(r, _)| *r == rel) {
                            problems
                                .push(format!("{rel}: orphan, no shown guest owns it; delete it"));
                        }
                    }
                    Err(err) => problems.push(format!("{BARS_DIR}: cannot list: {err}")),
                }
            }
        }
        Err(err) => problems.push(format!("{BARS_DIR}: cannot list: {err}")),
    }
    problems
}

/// The README's guest table: as aligned plain text (one block per guest,
/// for a fenced block) or, with `markdown`, as a Markdown table.
pub fn guests(root: &Path, report: &Report<'_>, markdown: bool) -> Result<String, String> {
    let rows = rows(root, report)?;
    let mut out = String::new();
    if markdown {
        out.push_str("| Guest and CPU | Coverage |\n|---|---|\n");
        for r in &rows {
            let bar = format!(
                "![Coverage by area]({}/{}.svg \"{}\")",
                BARS_DIR,
                r.id,
                bar_title(&r.areas)
            );
            let bar = if root.join("docs/coverage").join(&r.id).is_dir() {
                format!("[{bar}](docs/coverage/{}/)", r.id)
            } else {
                bar
            };
            let _ = writeln!(
                out,
                "| {}<br><sub>{}</sub> | {} |",
                r.guest.replace('|', "\\|"),
                r.cpu,
                bar
            );
        }
        let _ = writeln!(
            out,
            "\n![Colour of each kind of area]({BARS_DIR}/legend.svg)\n\nWhat's still missing for each platform is listed in [GAPS.md](GAPS.md)."
        );
        out.push_str("\n<details><summary>Conformance suites and status</summary>\n\n");
        for r in &rows {
            let _ = writeln!(
                out,
                "**{}**<br>Suites: {}<br>State: {}\n",
                r.guest.replace('|', "\\|"),
                r.suites.replace('|', "\\|"),
                r.state.replace('|', "\\|")
            );
        }
        out.push_str("</details>\n");
        return Ok(out);
    }
    for (i, r) in rows.iter().enumerate() {
        if i > 0 {
            out.push('\n');
        }
        let _ = writeln!(out, "{}", r.guest.replace('`', ""));
        let _ = writeln!(out, "  CPU:      {}", r.cpu);
        let _ = writeln!(out, "  Suites:   {}", r.suites);
        let _ = writeln!(out, "  State:    {}", r.state);
    }
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_subline_reads_the_cpus_line_and_never_none_yet() {
        let root = std::env::temp_dir().join(format!("relift-cpucol-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        std::fs::create_dir_all(root.join("docs/coverage/neo")).unwrap();
        std::fs::create_dir_all(root.join("docs/coverage/bare")).unwrap();
        relift_cache::write_if_changed(
            &root.join("docs/coverage/neo/areas.tsv"),
            "# class: console\n# cpus: M68000|Z80\narea\tkind\ttable\tgroups\n".as_bytes(),
        )
        .unwrap();
        relift_cache::write_if_changed(
            &root.join("docs/coverage/bare/areas.tsv"),
            "# class: console\narea\tkind\ttable\tgroups\n".as_bytes(),
        )
        .unwrap();
        relift_cache::write_if_changed(
            &root.join(PLANNED),
            "guest\tname\tcpu\tstate\tbranch\nfuture\tFuture\tSH-4|ARM7\tPlanned.\t\n".as_bytes(),
        )
        .unwrap();
        assert_eq!(cpu_line(&root, "neo").unwrap(), "M68000, Z80");
        assert_eq!(cpu_line(&root, "future").unwrap(), "SH-4, ARM7");
        assert!(cpu_line(&root, "bare").unwrap_err().contains("no # cpus:"));
        assert!(cpu_line(&root, "none").is_err());
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn sections_fill_by_their_own_share() {
        let area = |kind, have, total| Area {
            kind,
            name: "x".to_string(),
            have,
            total,
        };
        use crate::instructions::Kind;
        let svg = bar_svg(&[
            area(Kind::Cpu, 1, 1),
            area(Kind::Gpu, 0, 4),
            area(Kind::Os, 1, 2),
        ]);
        assert!(svg.contains("aria-label='Overall 50%: x: 100.0%; x: 0.0%; x: 50.0%'"));
        assert!(svg.contains(">50%</text>"));
        assert_eq!(svg.matches("<title>").count(), 3);
        assert!(svg.contains("<title>x: 50.0%</title>"));
        assert!(svg.contains("width='46.67'"));
        assert!(svg.contains("width='23.33'"));
        assert!(bar_svg(&[]).contains("opacity='.3'"));
    }

    #[test]
    fn the_overall_share_is_rounded_for_reading() {
        use crate::instructions::Kind;
        let one = |have, total| {
            vec![Area {
                kind: Kind::Cpu,
                name: "x".to_string(),
                have,
                total,
            }]
        };
        assert_eq!(overall(&[]), "0%");
        assert_eq!(overall(&one(0, 9)), "0%");
        assert_eq!(overall(&one(0, 0)), "0%");
        assert_eq!(overall(&one(1, 1000)), "<1%");
        assert_eq!(overall(&one(1, 200)), "<1%");
        assert_eq!(overall(&one(3, 200)), "1%");
        assert_eq!(overall(&one(199, 200)), "99%");
        assert_eq!(overall(&one(1, 1)), "100%");
        let mut mixed = one(1, 1);
        mixed.extend(one(0, 0));
        assert_eq!(overall(&mixed), "50%");
        let mut halves = one(1, 3);
        halves.extend(one(2, 3));
        assert_eq!(overall(&halves), "50%");
        let almost = one(usize::MAX - 1, usize::MAX);
        assert_eq!(overall(&almost), "99%");
        assert_eq!(percent(&almost[0]), "99.9%");
        assert!(bar_svg(&almost).contains("width='143.99'"));
        assert!(bar_svg(&one(1, 1)).contains("width='144.00'"));
        assert!(bar_svg(&one(1, 1000)).contains("width='0.14'"));
        for empty in [one(0, 0), one(0, 9), one(1, 100_000)] {
            assert_eq!(bar_svg(&empty).matches("<rect ").count(), 1);
        }
    }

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
