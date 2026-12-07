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
