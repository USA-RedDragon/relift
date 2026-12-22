//! The committed coverage breaks no rule: every table parses, every note
//! names a live entry and still matches the code, every handler the
//! dispatch tables list has a spec row, and every guest folder has its
//! coverage folder and state line.

use std::path::{Path, PathBuf};

use relift_coverage::scan::Sources;
use relift_coverage::{Status, derive_all, parse_guest};

fn root() -> PathBuf {
    let here = Path::new(env!("CARGO_MANIFEST_DIR"));
    relift_coverage::find_root(here).expect("docs/coverage above core/coverage")
}

#[test]
fn the_coverage_breaks_no_rule() {
    let problems = relift_coverage::check(&root());
    assert!(
        problems.is_empty(),
        "{} problems (see docs/coverage/README.md):\n{}",
        problems.len(),
        problems.join("\n")
    );
}

#[test]
fn a_guest_can_supply_its_own_frontend() {
    let root = root();
    let sources = Sources::read(&root);
    assert_eq!(
        relift_coverage::guests::cpus(&root, &sources, "wasm"),
        ["wasm"]
    );
}

#[test]
fn the_readme_bars_are_current() {
    let root = root();
    let (guests, _) = relift_coverage::load(&root);
    let sources = Sources::read(&root);
    let report = derive_all(&guests, &sources);
    let bars = relift_coverage::guests::bars(&root, &sources, &report);
    assert!(!bars.is_empty());
    let problems = relift_coverage::guests::bar_problems(&root, &bars);
    assert!(
        problems.is_empty(),
        "run relift-coverage bars (docs/coverage/README.md):\n{}",
        problems.join("\n")
    );
}

/// A fresh scratch directory owned by one test, under cargo's target
/// area. `create_dir` fails on an existing path, so nothing is reused or
/// deleted before it is made; only this directory is removed afterwards.
struct Scratch(std::path::PathBuf);

impl Scratch {
    fn new(name: &str) -> Self {
        static N: std::sync::atomic::AtomicUsize = std::sync::atomic::AtomicUsize::new(0);
        let n = N.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        let t = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let base = std::path::PathBuf::from(env!("CARGO_TARGET_TMPDIR"));
        std::fs::create_dir_all(&base).unwrap();
        let dir = base.join(format!("{name}-{}-{t}-{n}", std::process::id()));
        std::fs::create_dir(&dir).unwrap();
        Scratch(dir)
    }
}

impl Drop for Scratch {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

#[test]
fn a_missing_stale_orphan_or_unsafe_bar_is_reported() {
    let s = Scratch::new("relift-bars");
    let dir = &s.0;
    let assets = dir.join("assets/coverage");
    std::fs::create_dir_all(&assets).unwrap();
    relift_cache::write_if_changed(&assets.join("old.svg"), "x".as_bytes()).unwrap();
    relift_cache::write_if_changed(&assets.join("orphan.svg"), "x".as_bytes()).unwrap();
    relift_cache::write_if_changed(&assets.join("notes.txt"), "x".as_bytes()).unwrap();
    let bars = vec![
        ("assets/coverage/old.svg".to_string(), "y".to_string()),
        ("assets/coverage/new.svg".to_string(), "y".to_string()),
        ("assets/coverage/../x.svg".to_string(), "y".to_string()),
    ];
    let all = relift_coverage::guests::bar_problems(dir, &bars).join("\n");
    assert!(all.contains("old.svg: stale"), "{all}");
    assert!(all.contains("new.svg: missing"), "{all}");
    assert!(all.contains("orphan.svg: orphan"), "{all}");
    assert!(all.contains("invalid guest id"), "{all}");
    assert!(!all.contains("notes.txt"), "only svg orphans: {all}");
}

#[test]
fn malformed_bar_paths_are_rejected_and_never_read() {
    let s = Scratch::new("relift-bars-bad");
    let dir = &s.0;
    let assets = dir.join("assets/coverage");
    std::fs::create_dir_all(&assets).unwrap();
    // A file the malformed paths would reach if they were read.
    relift_cache::write_if_changed(&dir.join("secret"), "y".as_bytes()).unwrap();
    relift_cache::write_if_changed(&assets.join("a.png"), "y".as_bytes()).unwrap();
    let bars = vec![
        ("elsewhere/a.svg".to_string(), "y".to_string()),
        ("assets/coverage/a.png".to_string(), "y".to_string()),
        ("assets/coverage/".to_string(), "y".to_string()),
        ("../secret".to_string(), "y".to_string()),
    ];
    let bad = relift_coverage::guests::bar_id_problems(&bars);
    assert_eq!(bad.len(), 4, "{bad:?}");
    let all = relift_coverage::guests::bar_problems(dir, &bars).join("\n");
    // Rejected, and not also reported as stale or missing (no read).
    assert!(!all.contains("stale") && !all.contains("missing"), "{all}");
}

#[test]
fn a_bars_directory_that_cannot_be_read_is_reported() {
    let s = Scratch::new("relift-bars-dir");
    let dir = &s.0;
    // `assets/coverage` is a file, so listing it is an error.
    std::fs::create_dir_all(dir.join("assets")).unwrap();
    relift_cache::write_if_changed(&dir.join("assets/coverage"), "x".as_bytes()).unwrap();
    let all = relift_coverage::guests::bar_problems(dir, &[]).join("\n");
    assert!(all.contains("assets/coverage"), "{all}");
}

const SPEC: &str = "# title: t\n# source: s\n# scope: c\nid\tname\tgroup\n1\tread\tfs\n2\twrite\tfs\n3\topen\tfs\n4\tclose\tfs\n";
const SUITES: &str = "# title: t\n# source: s\n# scope: c\nsuite\tsource\tlicense\tstatus\truns\tresults\tnote\nx\ty\tMIT\tmissing\tz\t\t\n";

fn demo(notes: &str) -> relift_coverage::Guest {
    let mut problems = Vec::new();
    let g = parse_guest(
        "demo".to_string(),
        vec![
            ("docs/coverage/demo/calls.tsv".into(), SPEC.to_string()),
            ("docs/coverage/demo/notes.tsv".into(), notes.to_string()),
            ("docs/coverage/demo/suites.tsv".into(), SUITES.to_string()),
        ],
        &mut problems,
    );
    assert!(problems.is_empty(), "{problems:#?}");
    g
}

#[test]
fn a_table_can_require_tests_for_implemented_status() {
    let mut problems = Vec::new();
    let g = parse_guest(
        "demo".to_string(),
        vec![(
            "docs/coverage/demo/calls.tsv".into(),
            SPEC.replace("# scope: c\n", "# scope: c\n# evidence: tests\n"),
        )],
        &mut problems,
    );
    assert!(problems.is_empty(), "{problems:?}");
    let sources = Sources::from_texts(
        &root(),
        &[
            ("source.c", CODE),
            ("test.c", "// coverage-test: demo/calls 1\n"),
        ],
    );
    let guests = [g];
    let report = derive_all(&guests, &sources);
    assert!(report.problems.is_empty(), "{:?}", report.problems);
    let statuses: Vec<_> = report.guests[0].1[0]
        .rows
        .iter()
        .map(|row| row.status)
        .collect();
    assert_eq!(
        statuses,
        [
            Status::Implemented,
            Status::Partial,
            Status::Missing,
            Status::Missing
        ]
    );
}

const NOTES_HEAD: &str = "# title: t\n# source: s\n# scope: c\ntable\tstatus\tids\tnote\n";

const CODE: &str = "int f(int nr) {\n/* coverage:region demo/calls */\nswitch (nr) {\ncase 1: return r();\ncase 2: return w();\ncase 3: return -ENOSYS;\n}\n/* coverage:end */\n}\n";

#[test]
fn the_status_follows_the_code() {
    let g = demo(&format!(
        "{NOTES_HEAD}calls\tpartial\t2\tignores the flags\n"
    ));
    let s = Sources::from_texts(&root(), &[("x.c", CODE)]);
    let guests = [g];
    let r = derive_all(&guests, &s);
    assert!(r.problems.is_empty(), "{:#?}", r.problems);
    let st: Vec<Status> = r.guests[0].1[0].rows.iter().map(|r| r.status).collect();
    // A case that only answers ENOSYS is no handler.
    assert_eq!(
        st,
        [
            Status::Implemented,
            Status::Partial,
            Status::Missing,
            Status::Missing
        ]
    );
    // Adding a case makes the entry implemented, with no table edit.
    let more = CODE.replace("case 3: return -ENOSYS;", "case 4: return c();");
    let s = Sources::from_texts(&root(), &[("x.c", &more)]);
    let r = derive_all(&guests, &s);
    assert_eq!(r.guests[0].1[0].rows[3].status, Status::Implemented);
}

#[test]
fn a_stale_note_and_an_unknown_id_fail() {
    // A partial note on an entry no code handles, an n/a note on an entry
    // the code handles, and a note on an id the table lacks.
    let g = demo(&format!(
        "{NOTES_HEAD}calls\tpartial\t4\tstub\ncalls\tn/a\t1\tunused\ncalls\tn/a\t9\tgone\n"
    ));
    let code = CODE.replace("case 3: return -ENOSYS;", "case 7: return x();");
    let s = Sources::from_texts(&root(), &[("x.c", &code)]);
    let guests = [g];
    let r = derive_all(&guests, &s);
    let all = r.problems.join("\n");
    assert_eq!(r.problems.len(), 4, "{all}");
    assert_eq!(all.matches("stale note").count(), 3, "{all}");
    assert!(all.contains("unknown id: demo/calls 7"), "{all}");
}
