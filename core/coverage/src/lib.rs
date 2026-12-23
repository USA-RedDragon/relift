//! The spec coverage of every guest: what the spec lists, and what relift's
//! code handles, read from the code on every run.
//!
//! Each guest folder under `docs/coverage/<guest>/` holds:
//!
//! - surface tables (`<table>.tsv`): the spec side only, one row per entry
//!   of the guest's spec (id, name, the spec's group), made once from the
//!   downloaded spec;
//! - `notes.tsv`: the only hand-kept status, the entries relift handles in
//!   part (`partial`) and the spec entries that do not apply (`n/a`), each
//!   with the reason;
//! - `suites.tsv`: the public conformance suites for the guest.
//!
//! The status of each entry is derived: [`derive`] reads the guest's real
//! dispatch tables (syscall `match` arms and `switch` cases, the SVC and IPC
//! command tables, the device register decoders) and the `coverage:` marks
//! next to handlers that no table lists ([`scan`]). An entry with a handler
//! is implemented (partial when a note says so); one with none is missing
//! (n/a when a note says so). [`check`] fails on a stale note, on a handler
//! for an id no spec row has, and on a broken table; [`summary`],
//! [`guest_page`], [`entries`], [`plan`], [`suites`] and [`guests`] print
//! the Markdown of `docs/reference/coverage.md`, its per-guest pages and the
//! README's guest table. `docs/coverage/README.md` defines the formats.

pub mod areas;
pub mod derive;
pub mod guests;
pub mod instructions;
pub mod scan;

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;
use std::path::{Path, PathBuf};

pub use guests::guests;
use scan::Sources;

/// The status of one surface entry in relift.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Status {
    /// A handler exists and no note says it is partial.
    Implemented,
    /// A handler exists that stubs, ignores arguments or covers only some
    /// modes; a note says what is missing.
    Partial,
    /// No handler.
    Missing,
    /// The spec lists the entry but it does not apply to a program; a note
    /// says why.
    NotApplicable,
}

impl Status {
    /// The status a table or note uses, or `None` for anything else.
    pub fn parse(text: &str) -> Option<Status> {
        match text {
            "implemented" => Some(Status::Implemented),
            "partial" => Some(Status::Partial),
            "missing" => Some(Status::Missing),
            "n/a" => Some(Status::NotApplicable),
            _ => None,
        }
    }

    /// The word for the status.
    pub fn word(self) -> &'static str {
        match self {
            Status::Implemented => "implemented",
            Status::Partial => "partial",
            Status::Missing => "missing",
            Status::NotApplicable => "n/a",
        }
    }
}

/// The status of one conformance suite in relift's CI.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum SuiteStatus {
    /// Wired into CI.
    Used,
    /// Some of it wired, or run by hand only.
    Partial,
    /// Not run.
    Missing,
}

impl SuiteStatus {
    /// The status written in `suites.tsv`, or `None` for anything else.
    pub fn parse(text: &str) -> Option<SuiteStatus> {
        match text {
            "used" => Some(SuiteStatus::Used),
            "partial" => Some(SuiteStatus::Partial),
            "missing" => Some(SuiteStatus::Missing),
            _ => None,
        }
    }

    /// The word `suites.tsv` uses for the status.
    pub fn word(self) -> &'static str {
        match self {
            SuiteStatus::Used => "used",
            SuiteStatus::Partial => "partial",
            SuiteStatus::Missing => "missing",
        }
    }
}

/// The header lines every table starts with.
#[derive(Clone, Debug, Default)]
pub struct Header {
    /// What the table lists.
    pub title: String,
    /// The spec, its URL and the revision read.
    pub source: String,
    /// What is in and what is left out.
    pub scope: String,
    /// `# outside:` ids the code handles that the spec leaves out on
    /// purpose (the scope says why), space-separated; `x*` is every id that
    /// starts with `x`.
    pub outside: Vec<String>,
    /// `# evidence: tests`: an entry whose code has no `coverage-test:`
    /// mark is partial, not implemented.
    pub needs_tests: bool,
}

impl Header {
    /// Whether the `# outside:` line covers this id.
    pub fn is_outside(&self, id: &str) -> bool {
        self.outside.iter().any(|p| match p.strip_suffix('*') {
            Some(pre) => id.starts_with(pre),
            None => p == id,
        })
    }
}

/// One row of a surface table: the spec's entry.
#[derive(Clone, Debug)]
pub struct Entry {
    /// The line in the file, from 1.
    pub line: usize,
    pub id: String,
    pub name: String,
    /// The spec's grouping of the entry (subsystem, device, service).
    pub group: String,
}

/// One surface table (the spec side).
#[derive(Clone, Debug)]
pub struct Table {
    /// The file name without `.tsv`.
    pub name: String,
    pub path: PathBuf,
    pub header: Header,
    pub entries: Vec<Entry>,
}

/// One row of `notes.tsv`: a status and a reason for some ids of a table.
#[derive(Clone, Debug)]
pub struct Note {
    pub line: usize,
    pub table: String,
    /// `partial` or `n/a`; `None` for anything else.
    pub status: Option<Status>,
    pub status_text: String,
    pub ids: Vec<String>,
    pub note: String,
}

/// One row of `suites.tsv`.
#[derive(Clone, Debug)]
pub struct Suite {
    pub line: usize,
    pub suite: String,
    pub source: String,
    pub license: String,
    pub status: Option<SuiteStatus>,
    pub status_text: String,
    pub runs: String,
    /// A committed file of the suite's results, relative to the root, or
    /// empty.
    pub results: String,
    pub note: String,
}

/// One guest folder.
#[derive(Clone, Debug)]
pub struct Guest {
    /// The folder name.
    pub name: String,
    pub tables: Vec<Table>,
    pub notes: Vec<Note>,
    pub has_notes: bool,
    pub suites_header: Header,
    pub suites: Vec<Suite>,
    /// Set when the folder has a `suites.tsv`.
    pub has_suites: bool,
}

/// Counts of one table or one guest.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Counts {
    pub entries: usize,
    pub implemented: usize,
    pub partial: usize,
    pub missing: usize,
    pub not_applicable: usize,
}

impl Counts {
    fn add(&mut self, status: Status) {
        self.entries += 1;
        match status {
            Status::Implemented => self.implemented += 1,
            Status::Partial => self.partial += 1,
            Status::Missing => self.missing += 1,
            Status::NotApplicable => self.not_applicable += 1,
        }
    }

    fn merge(&mut self, other: Counts) {
        self.entries += other.entries;
        self.implemented += other.implemented;
        self.partial += other.partial;
        self.missing += other.missing;
        self.not_applicable += other.not_applicable;
    }

    /// The entries that apply (all but n/a).
    pub fn applicable(&self) -> usize {
        self.entries - self.not_applicable
    }

    /// Implemented entries as a share of the entries that apply, in
    /// percent, rounded down.
    pub fn percent_implemented(&self) -> usize {
        (self.implemented * 100)
            .checked_div(self.applicable())
            .unwrap_or(0)
    }

    /// The share as text: `<1%` when something is implemented but under
    /// one percent, else the rounded-down percent.
    pub fn percent_text(&self) -> String {
        match self.percent_implemented() {
            0 if self.implemented > 0 => "<1%".to_string(),
            p => format!("{p}%"),
        }
    }
}

/// The column line of a surface table.
pub const TABLE_COLUMNS: [&str; 3] = ["id", "name", "group"];
/// The column line of `notes.tsv`.
pub const NOTE_COLUMNS: [&str; 4] = ["table", "status", "ids", "note"];
/// The column line of `suites.tsv`.
pub const SUITE_COLUMNS: [&str; 7] = [
    "suite", "source", "license", "status", "runs", "results", "note",
];

/// The repository root: the nearest folder at or above `start` that holds
/// `docs/coverage`.
pub fn find_root(start: &Path) -> Option<PathBuf> {
    start
        .ancestors()
        .find(|p| p.join("docs/coverage").is_dir())
        .map(Path::to_path_buf)
}

/// One parsed file: header, column line and rows of fields with their line
/// numbers.
struct Parsed {
    header: Header,
    columns: Vec<String>,
    rows: Vec<(usize, Vec<String>)>,
    problems: Vec<String>,
}

fn parse_tsv(path: &Path, text: &str) -> Parsed {
    let mut header = Header::default();
    let mut columns = Vec::new();
    let mut rows = Vec::new();
    let mut problems = Vec::new();
    let shown = path.display();
    for (i, raw) in text.lines().enumerate() {
        let line = i + 1;
        let raw = raw.strip_suffix('\r').unwrap_or(raw);
        if raw.trim().is_empty() {
            continue;
        }
        if let Some(rest) = raw.strip_prefix('#') {
            let rest = rest.trim();
            if let Some((key, value)) = rest.split_once(':') {
                let value = value.trim().to_string();
                match key.trim() {
                    "title" => header.title = value,
                    "source" => header.source = value,
                    "scope" => header.scope = value,
                    "outside" => header
                        .outside
                        .extend(value.split_whitespace().map(str::to_string)),
                    "evidence" => match value.as_str() {
                        "tests" => header.needs_tests = true,
                        "code" => {}
                        other => problems.push(format!(
                            "{shown}:{line}: '# evidence:' is 'tests' or 'code', not {other:?}"
                        )),
                    },
                    _ => {}
                }
            }
            continue;
        }
        let fields: Vec<String> = raw.split('\t').map(|f| f.trim().to_string()).collect();
        if columns.is_empty() {
            columns = fields;
            continue;
        }
        if fields.len() != columns.len() {
            problems.push(format!(
                "{shown}:{line}: {} fields, the column line has {}",
                fields.len(),
                columns.len()
            ));
            continue;
        }
        rows.push((line, fields));
    }
    for (key, value) in [
        ("title", &header.title),
        ("source", &header.source),
        ("scope", &header.scope),
    ] {
        if value.is_empty() {
            problems.push(format!("{shown}: no '# {key}:' header line"));
        }
    }
    Parsed {
        header,
        columns,
        rows,
        problems,
    }
}

fn read(path: &Path, problems: &mut Vec<String>) -> Option<String> {
    match std::fs::read_to_string(path) {
        Ok(t) => Some(t),
        Err(e) => {
            problems.push(format!("{}: {e}", path.display()));
            None
        }
    }
}

/// Reads every guest folder under `<root>/docs/coverage`, in name order.
/// Problems that keep a file from being read (a wrong column line, a row
/// with the wrong number of fields, a missing header line) are returned
/// with it; [`check`] adds the rest.
pub fn load(root: &Path) -> (Vec<Guest>, Vec<String>) {
    let mut problems = Vec::new();
    let mut guests = Vec::new();
    let dir = root.join("docs/coverage");
    let mut names: Vec<PathBuf> = match std::fs::read_dir(&dir) {
        Ok(rd) => rd
            .filter_map(Result::ok)
            .map(|e| e.path())
            .filter(|p| p.is_dir())
            .collect(),
        Err(e) => {
            problems.push(format!("{}: {e}", dir.display()));
            return (guests, problems);
        }
    };
    names.sort();
    for gdir in names {
        let name = gdir
            .file_name()
            .map(|n| n.to_string_lossy().into_owned())
            .unwrap_or_default();
        let mut files: Vec<PathBuf> = std::fs::read_dir(&gdir)
            .map(|rd| {
                rd.filter_map(Result::ok)
                    .map(|e| e.path())
                    .filter(|p| p.extension().is_some_and(|x| x == "tsv"))
                    .collect()
            })
            .unwrap_or_default();
        files.sort();
        let texts = files
            .into_iter()
            .filter_map(|path| {
                let t = read(&path, &mut problems)?;
                // Shown relative to the root in problems and pages.
                let rel = path
                    .strip_prefix(root)
                    .map(Path::to_path_buf)
                    .unwrap_or(path);
                Some((rel, t))
            })
            .collect();
        guests.push(parse_guest(name, texts, &mut problems));
    }
    (guests, problems)
}

fn columns_problem(path: &Path, have: &[String], want: &[&str]) -> Option<String> {
    (have != want).then(|| {
        format!(
            "{}: the column line is {:?}, not {:?}",
            path.display(),
            have,
            want
        )
    })
}

/// One guest from its files' paths and texts, in the order given.
pub fn parse_guest(
    name: String,
    files: Vec<(PathBuf, String)>,
    problems: &mut Vec<String>,
) -> Guest {
    let mut guest = Guest {
        name,
        tables: Vec::new(),
        notes: Vec::new(),
        has_notes: false,
        suites_header: Header::default(),
        suites: Vec::new(),
        has_suites: false,
    };
    for (path, text) in files {
        let stem = path
            .file_stem()
            .map(|s| s.to_string_lossy().into_owned())
            .unwrap_or_default();
        if stem == "areas" {
            continue;
        }
        let parsed = parse_tsv(&path, &text);
        problems.extend(parsed.problems);
        match stem.as_str() {
            "suites" => {
                guest.has_suites = true;
                if let Some(p) = columns_problem(&path, &parsed.columns, &SUITE_COLUMNS) {
                    problems.push(p);
                    continue;
                }
                guest.suites_header = parsed.header;
                for (line, f) in parsed.rows {
                    guest.suites.push(Suite {
                        line,
                        status: SuiteStatus::parse(&f[3]),
                        suite: f[0].clone(),
                        source: f[1].clone(),
                        license: f[2].clone(),
                        status_text: f[3].clone(),
                        runs: f[4].clone(),
                        results: f[5].clone(),
                        note: f[6].clone(),
                    });
                }
            }
            "notes" => {
                guest.has_notes = true;
                if let Some(p) = columns_problem(&path, &parsed.columns, &NOTE_COLUMNS) {
                    problems.push(p);
                    continue;
                }
                for (line, f) in parsed.rows {
                    guest.notes.push(Note {
                        line,
                        table: f[0].clone(),
                        status: Status::parse(&f[1]),
                        status_text: f[1].clone(),
                        ids: f[2].split_whitespace().map(str::to_string).collect(),
                        note: f[3].clone(),
                    });
                }
            }
            _ => {
                if let Some(p) = columns_problem(&path, &parsed.columns, &TABLE_COLUMNS) {
                    problems.push(p);
                    continue;
                }
                let entries = parsed
                    .rows
                    .into_iter()
                    .map(|(line, f)| Entry {
                        line,
                        id: f[0].clone(),
                        name: f[1].clone(),
                        group: f[2].clone(),
                    })
                    .collect();
                guest.tables.push(Table {
                    name: stem,
                    path,
                    header: parsed.header,
                    entries,
                });
            }
        }
    }
    guest
}

/// One entry with its derived status.
#[derive(Clone, Debug)]
pub struct Row<'a> {
    pub entry: &'a Entry,
    pub status: Status,
    /// The file that handles the entry, relative to the root.
    pub file: Option<String>,
    /// The note's reason, for partial and n/a.
    pub note: Option<&'a str>,
}

/// One table with the derived status of every entry.
#[derive(Clone, Debug)]
pub struct Derived<'a> {
    pub table: &'a Table,
    pub rows: Vec<Row<'a>>,
    /// How the status was read: the extractor's description, `marks` or
    /// `none` (no code for this table: every entry is missing or n/a).
    pub how: String,
}

impl Derived<'_> {
    /// The counts by status.
    pub fn counts(&self) -> Counts {
        let mut c = Counts::default();
        for r in &self.rows {
            c.add(r.status);
        }
        c
    }
}

/// Every guest with the derived status of each table, and every problem:
/// those of the files, those of the code read, stale notes and handlers
/// for ids no spec row has.
pub struct Report<'a> {
    pub guests: Vec<(&'a Guest, Vec<Derived<'a>>)>,
    pub problems: Vec<String>,
}

impl Report<'_> {
    /// One guest's derived tables.
    pub fn guest(&self, name: &str) -> Option<&(&Guest, Vec<Derived<'_>>)> {
        self.guests.iter().find(|(g, _)| g.name == name)
    }
}

/// The counts of one guest's derived tables.
pub fn guest_counts(tables: &[Derived<'_>]) -> Counts {
    let mut c = Counts::default();
    for t in tables {
        c.merge(t.counts());
    }
    c
}

/// Derives the status of every entry from the code under `sources.root`.
pub fn derive_all<'a>(guests: &'a [Guest], sources: &Sources) -> Report<'a> {
    let mut problems: Vec<String> = sources.problems.clone();
    let mut out = Vec::new();
    let known: BTreeSet<String> = guests
        .iter()
        .flat_map(|g| {
            g.tables
                .iter()
                .map(move |t| format!("{}/{}", g.name, t.name))
        })
        .collect();
    for m in &sources.marks {
        if !known.contains(&m.table) {
            problems.push(format!(
                "{}:{}: coverage mark names table {}, which docs/coverage does not have",
                m.file, m.line, m.table
            ));
        }
    }
    for r in &sources.regions {
        let table = r.name.split_whitespace().next().unwrap_or("");
        if !known.contains(table) {
            problems.push(format!(
                "{}:{}: coverage:region names table {table}, which docs/coverage does not have",
                r.file,
                r.line - 1
            ));
        }
    }
    for g in guests {
        let notes_path = format!("docs/coverage/{}/notes.tsv", g.name);
        // (table, id) -> (status, reason, line)
        let mut notes: BTreeMap<(&str, &str), (&Note, &str)> = BTreeMap::new();
        for n in &g.notes {
            let at = format!("{notes_path}:{}", n.line);
            match n.status {
                Some(Status::Partial | Status::NotApplicable) => {}
                _ => {
                    problems.push(format!(
                        "{at}: status {:?}; a note is partial or n/a (every other status is derived)",
                        n.status_text
                    ));
                    continue;
                }
            }
            if n.note.is_empty() {
                problems.push(format!("{at}: no reason"));
            }
            if n.ids.is_empty() {
                problems.push(format!("{at}: no ids"));
            }
            let Some(table) = g.tables.iter().find(|t| t.name == n.table) else {
                problems.push(format!(
                    "{at}: stale note: there is no table {} in docs/coverage/{}",
                    n.table, g.name
                ));
                continue;
            };
            for id in &n.ids {
                if !table.entries.iter().any(|e| e.id == *id) {
                    problems.push(format!("{at}: stale note: {} has no entry {id}", n.table));
                } else if let Some((other, _)) =
                    notes.insert((n.table.as_str(), id.as_str()), (n, &n.note))
                {
                    problems.push(format!(
                        "{at}: {} {id} has a note on line {} already",
                        n.table, other.line
                    ));
                }
            }
        }
        let mut tables = Vec::new();
        for t in &g.tables {
            let key = format!("{}/{}", g.name, t.name);
            let shown = t.path.display().to_string();
            let mut handled: BTreeMap<String, String> = BTreeMap::new();
            let mut how = Vec::new();
            let spec = derive::SpecIds::new(t.entries.iter().map(|e| e.id.as_str()));
            match derive::handlers(sources, &g.name, &t.name, &spec) {
                Some(Ok(found)) => {
                    how.push(found.how);
                    handled.extend(found.ids);
                    for (at, ids) in found.unknown {
                        if ids.iter().any(|id| t.header.is_outside(id)) {
                            continue;
                        }
                        problems.push(format!(
                            "{at}: unknown id: {key} {} has a handler but no spec row in {shown} (add the row, or list it under '# outside:' when the spec leaves it out)",
                            ids.join(" or ")
                        ));
                    }
                }
                Some(Err(e)) => problems.push(format!("{key}: reading the code: {e}")),
                None => {}
            }
            let mut marks = 0;
            let mut tested: BTreeSet<String> = BTreeSet::new();
            for m in sources.marks.iter().filter(|m| m.table == key && m.test) {
                for id in &m.ids {
                    if id != "*" && !spec.contains(id) && !t.header.is_outside(id) {
                        problems.push(format!(
                            "{}:{}: unknown id: {key} {id} is tested but has no spec row in {shown}",
                            m.file, m.line
                        ));
                    } else if id == "*" {
                        tested.extend(t.entries.iter().map(|e| e.id.clone()));
                    } else {
                        tested.insert(id.clone());
                    }
                }
            }
            for m in sources.marks.iter().filter(|m| m.table == key && !m.test) {
                marks += 1;
                for id in &m.ids {
                    if id == "*" {
                        for e in &t.entries {
                            handled
                                .entry(e.id.clone())
                                .or_insert_with(|| m.file.clone());
                        }
                    } else if spec.contains(id) {
                        handled.entry(id.clone()).or_insert_with(|| m.file.clone());
                    } else if !t.header.is_outside(id) {
                        problems.push(format!(
                            "{}:{}: unknown id: {key} {id} is marked handled but has no spec row in {shown}",
                            m.file, m.line
                        ));
                    }
                }
            }
            if marks > 0 {
                how.push(format!("{marks} `coverage:` marks"));
            }
            if t.header.needs_tests {
                how.push(format!(
                    "{} entries with a `coverage-test:` mark; code with no test is partial",
                    tested.len()
                ));
            }
            if t.header.needs_tests {
                for id in &tested {
                    if spec.contains(id) && !handled.contains_key(id) {
                        problems.push(format!(
                            "{shown}: {key} {id} is tested but no code handles it (drop the test mark or mark the code)"
                        ));
                    }
                }
            }
            for e in &t.entries {
                if t.header.is_outside(&e.id) {
                    problems.push(format!(
                        "{shown}:{}: {} is a row and also under '# outside:'",
                        e.line, e.id
                    ));
                }
            }
            let mut seen = BTreeSet::new();
            let mut rows = Vec::new();
            for e in &t.entries {
                let at = format!("{shown}:{}", e.line);
                if e.id.is_empty() {
                    problems.push(format!("{at}: empty id"));
                } else if !seen.insert(e.id.as_str()) {
                    problems.push(format!("{at}: id {} appears twice", e.id));
                }
                let file = handled.get(&e.id).cloned();
                let note = notes.get(&(t.name.as_str(), e.id.as_str()));
                let untested = t.header.needs_tests && !tested.contains(&e.id);
                let status = match (&file, note.and_then(|(n, _)| n.status)) {
                    (Some(_), None) if untested => Status::Partial,
                    (Some(_), None) => Status::Implemented,
                    (Some(_), Some(Status::Partial)) => Status::Partial,
                    (Some(f), Some(_)) => {
                        problems.push(format!(
                            "{notes_path}:{}: stale note: {key} {} is n/a but {f} handles it; drop the id from the note",
                            note.map_or(0, |(n, _)| n.line),
                            e.id
                        ));
                        Status::Implemented
                    }
                    (None, Some(Status::NotApplicable)) => Status::NotApplicable,
                    (None, Some(_)) => {
                        problems.push(format!(
                            "{notes_path}:{}: stale note: {key} {} is partial but no code handles it any more; drop the id from the note",
                            note.map_or(0, |(n, _)| n.line),
                            e.id
                        ));
                        Status::Missing
                    }
                    (None, None) => Status::Missing,
                };
                let note = match note {
                    Some((_, r)) => Some(*r),
                    None if status == Status::Partial && untested => {
                        Some("handled in code; no test exercises it")
                    }
                    None => None,
                };
                rows.push(Row {
                    entry: e,
                    status,
                    file,
                    note,
                });
            }
            tables.push(Derived {
                table: t,
                rows,
                how: if how.is_empty() {
                    "none".to_string()
                } else {
                    how.join("; ")
                },
            });
        }
        out.push((g, tables));
    }
    Report {
        guests: out,
        problems,
    }
}

/// Every rule the coverage under `root` breaks, one line each.
pub fn check(root: &Path) -> Vec<String> {
    let (guests, mut problems) = load(root);
    let sources = Sources::read(root);
    let report = derive_all(&guests, &sources);
    problems.extend(check_files(&guests));
    problems.extend(report.problems);
    problems.extend(guests::check(root, &guests));
    problems
}

/// The rules about the files themselves: a guest with no table, no notes
/// or no suites, an empty table, a bad suite row.
pub fn check_files(guests: &[Guest]) -> Vec<String> {
    let mut problems = Vec::new();
    if guests.is_empty() {
        problems.push("docs/coverage: no guest folders".to_string());
    }
    for g in guests {
        if g.tables.is_empty() {
            problems.push(format!("docs/coverage/{}: no surface table", g.name));
        }
        if !g.has_suites {
            problems.push(format!("docs/coverage/{}: no suites.tsv", g.name));
        }
        if !g.has_notes {
            problems.push(format!("docs/coverage/{}: no notes.tsv", g.name));
        }
        for t in &g.tables {
            if t.entries.is_empty() {
                problems.push(format!("{}: no entries", t.path.display()));
            }
        }
        let mut names = BTreeSet::new();
        for s in &g.suites {
            let at = format!("docs/coverage/{}/suites.tsv:{}", g.name, s.line);
            if s.suite.is_empty() {
                problems.push(format!("{at}: empty suite name"));
            } else if !names.insert(s.suite.as_str()) {
                problems.push(format!("{at}: suite {} appears twice", s.suite));
            }
            if s.status.is_none() {
                problems.push(format!(
                    "{at}: {} is unclassified (status {:?}; use used, partial or missing)",
                    s.suite, s.status_text
                ));
            }
            if s.runs.is_empty() {
                problems.push(format!("{at}: {} does not say how it runs", s.suite));
            }
        }
    }
    problems
}

fn cell(text: &str) -> String {
    text.replace('|', "\\|")
}

/// The summary table: one row per guest and table, with the counts.
///
/// Planned guests with no spec table yet get a row each after the guests.
pub fn summary(report: &Report<'_>, planned: &[guests::Planned]) -> String {
    let mut out = String::new();
    out.push_str(
        "| Guest | Table | Entries | Implemented | Partial | Missing | n/a | Implemented of applicable |\n",
    );
    out.push_str("|---|---|---:|---:|---:|---:|---:|---:|\n");
    let mut all = Counts::default();
    for (g, tables) in &report.guests {
        for t in tables {
            let c = t.counts();
            let _ = writeln!(
                out,
                "| {} | {} | {} | {} | {} | {} | {} | {} |",
                g.name,
                t.table.name,
                c.entries,
                c.implemented,
                c.partial,
                c.missing,
                c.not_applicable,
                c.percent_text()
            );
        }
        let c = guest_counts(tables);
        all.merge(c);
        let _ = writeln!(
            out,
            "| **{}** | all | **{}** | **{}** | **{}** | **{}** | **{}** | **{}** |",
            g.name,
            c.entries,
            c.implemented,
            c.partial,
            c.missing,
            c.not_applicable,
            c.percent_text()
        );
    }
    for p in planned {
        if report.guest(&p.guest).is_none() {
            let _ = writeln!(
                out,
                "| {} | no public spec table yet | 0 | 0 | 0 | 0 | 0 | 0% |",
                p.guest
            );
        }
    }
    let _ = writeln!(
        out,
        "| **all** | all | **{}** | **{}** | **{}** | **{}** | **{}** | **{}** |",
        all.entries,
        all.implemented,
        all.partial,
        all.missing,
        all.not_applicable,
        all.percent_text()
    );
    out
}

/// The suites of every guest: one row per suite.
pub fn suites(guests: &[Guest]) -> String {
    let mut out = String::new();
    out.push_str("| Guest | Suite | Status | License | How it runs | Note |\n");
    out.push_str("|---|---|---|---|---|---|\n");
    for g in guests {
        for s in &g.suites {
            let _ = writeln!(
                out,
                "| {} | {} | {} | {} | {} | {} |",
                g.name,
                cell(&s.suite),
                s.status.map_or(s.status_text.as_str(), |x| x.word()),
                cell(&s.license),
                cell(&s.runs),
                cell(&s.note)
            );
        }
    }
    out
}

/// The inputs of the plan per guest: the counts that apply, the suites by
/// status, and the groups with the most missing entries.
pub fn plan(report: &Report<'_>) -> String {
    let mut out = String::new();
    out.push_str(
        "| Guest | Applicable | Implemented | Partial | Missing | Suites used / partial / not wired | Most missing (group: entries) |\n",
    );
    out.push_str("|---|---:|---:|---:|---:|---|---|\n");
    for (g, tables) in &report.guests {
        let c = guest_counts(tables);
        let mut by = [0usize; 3];
        for s in &g.suites {
            match s.status {
                Some(SuiteStatus::Used) => by[0] += 1,
                Some(SuiteStatus::Partial) => by[1] += 1,
                Some(SuiteStatus::Missing) => by[2] += 1,
                None => {}
            }
        }
        let mut missing: BTreeMap<String, usize> = BTreeMap::new();
        for t in tables {
            for r in &t.rows {
                if r.status == Status::Missing {
                    *missing
                        .entry(format!("{} {}", t.table.name, r.entry.group))
                        .or_default() += 1;
                }
            }
        }
        let mut top: Vec<(String, usize)> = missing.into_iter().collect();
        top.sort_by(|a, b| b.1.cmp(&a.1).then_with(|| a.0.cmp(&b.0)));
        let top: Vec<String> = top
            .iter()
            .take(3)
            .map(|(k, n)| format!("{}: {n}", cell(k)))
            .collect();
        let _ = writeln!(
            out,
            "| {} | {} | {} | {} | {} | {} / {} / {} | {} |",
            g.name,
            c.applicable(),
            c.implemented,
            c.partial,
            c.missing,
            by[0],
            by[1],
            by[2],
            top.join(", ")
        );
    }
    out
}

/// One guest's tables: per table its header lines, how the status is
/// read, its counts and the counts per group.
pub fn guest_page(name: &str, tables: &[Derived<'_>]) -> String {
    let mut out = String::new();
    for d in tables {
        let t = d.table;
        let c = d.counts();
        let _ = writeln!(out, "#### {name} `{}`\n", t.name);
        let _ = writeln!(
            out,
            "{}. Source: {}. Scope: {}\n",
            t.header.title.trim_end_matches('.'),
            t.header.source,
            t.header.scope
        );
        let _ = writeln!(out, "Status read from: {}.\n", d.how);
        let _ = writeln!(
            out,
            "{} entries: {} implemented, {} partial, {} missing, {} n/a.\n",
            c.entries, c.implemented, c.partial, c.missing, c.not_applicable
        );
        let mut groups: BTreeMap<&str, Counts> = BTreeMap::new();
        for r in &d.rows {
            groups
                .entry(r.entry.group.as_str())
                .or_default()
                .add(r.status);
        }
        out.push_str("| Group | Entries | Implemented | Partial | Missing | n/a |\n");
        out.push_str("|---|---:|---:|---:|---:|---:|\n");
        for (group, c) in groups {
            let _ = writeln!(
                out,
                "| {} | {} | {} | {} | {} | {} |",
                cell(group),
                c.entries,
                c.implemented,
                c.partial,
                c.missing,
                c.not_applicable
            );
        }
        out.push('\n');
    }
    out
}

/// Every entry of one guest's tables with its derived status, the file that
/// handles it and the note.
pub fn entries(name: &str, tables: &[Derived<'_>]) -> String {
    let mut out = String::new();
    for d in tables {
        let _ = writeln!(out, "#### {name} `{}`\n", d.table.name);
        out.push_str("| Id | Name | Group | Status | Handled in | Note |\n");
        out.push_str("|---|---|---|---|---|---|\n");
        for r in &d.rows {
            let _ = writeln!(
                out,
                "| {} | {} | {} | {} | {} | {} |",
                cell(&r.entry.id),
                cell(&r.entry.name),
                cell(&r.entry.group),
                r.status.word(),
                r.file.as_deref().unwrap_or(""),
                cell(r.note.unwrap_or(""))
            );
        }
        out.push('\n');
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn statuses_round_trip() {
        for s in [
            Status::Implemented,
            Status::Partial,
            Status::Missing,
            Status::NotApplicable,
        ] {
            assert_eq!(Status::parse(s.word()), Some(s));
        }
        assert_eq!(Status::parse(""), None);
        assert_eq!(Status::parse("todo"), None);
    }

    #[test]
    fn a_short_row_is_reported() {
        let short = "# title: t\n# source: s\n# scope: c\nid\tname\tgroup\n1\ta\n";
        assert_eq!(parse_tsv(Path::new("x.tsv"), short).problems.len(), 1);
    }
}
