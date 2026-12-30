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
fn ctr_program_formats_count_reads_but_not_unsupported_structures() {
    let root = root();
    let (guests, _) = relift_coverage::load(&root);
    let report = derive_all(&guests, &Sources::read(&root));
    let (areas, problems) = relift_coverage::areas::from_tables(&root, &report, "3ds");
    assert!(problems.is_empty(), "{}", problems.join("\n"));
    let formats = areas
        .iter()
        .find(|area| area.kind == relift_coverage::instructions::Kind::Formats)
        .expect("3DS program formats area");
    assert!(formats.have > 0, "program formats must be measured");
    assert!(formats.have < formats.total);
    let (_, tables) = report.guest("3ds").unwrap();
    let table = tables
        .iter()
        .find(|table| table.table.name == "formats")
        .unwrap();
    for (id, status) in [
        ("3dsx.reloc.relative", Status::Implemented),
        ("ncch.exefs", Status::Implemented),
        ("cro.header", Status::Implemented),
        ("cro.aot", Status::Missing),
        ("romfs.ivfc.hashes", Status::Implemented),
        ("romfs.buckets", Status::Implemented),
        ("cia.header", Status::Implemented),
        ("cia.index", Status::Implemented),
        ("cia.contents", Status::Implemented),
        ("cia.tmd", Status::Implemented),
        ("ncsd.header", Status::Implemented),
        ("ncsd.partitions", Status::Implemented),
    ] {
        let row = table.rows.iter().find(|row| row.entry.id == id).unwrap();
        assert_eq!(row.status, status, "{id}");
    }
    assert_eq!(formats.total, table.rows.len());
    assert_eq!(
        formats.have,
        table
            .rows
            .iter()
            .filter(|row| row.status == Status::Implemented)
            .count()
    );
}

#[test]
fn every_guest_row_names_its_cpus() {
    let root = root();
    for g in relift_coverage::guests::folders(&root) {
        assert!(
            !relift_coverage::guests::cpus(&root, &g).is_empty(),
            "{g}: no # cpus: line"
        );
    }
}

#[test]
fn the_readme_bars_are_current() {
    let root = root();
    let (guests, _) = relift_coverage::load(&root);
    let sources = Sources::read(&root);
    let report = derive_all(&guests, &sources);
    let bars = relift_coverage::guests::bars(&root, &report).unwrap();
    assert!(!bars.is_empty());
    let problems = relift_coverage::guests::bar_problems(&root, &bars);
    assert!(
        problems.is_empty(),
        "run relift-coverage bars (docs/coverage/README.md):\n{}",
        problems.join("\n")
    );
}

#[test]
fn each_section_fills_by_its_own_measured_share() {
    let root = root();
    let (guests, _) = relift_coverage::load(&root);
    let sources = Sources::read(&root);
    let report = derive_all(&guests, &sources);
    let areas = relift_coverage::guests::areas(&root, &report).unwrap();
    assert!(!areas.is_empty());
    let mut census = Vec::new();
    for dir in ["cpus", "guests/wasm/guest", "gpus/r700"] {
        let base = root.join(dir);
        let files: Vec<PathBuf> = if dir == "cpus" {
            std::fs::read_dir(&base)
                .unwrap()
                .map(|e| e.unwrap().path().join("census.tsv"))
                .filter(|p| p.is_file())
                .collect()
        } else {
            vec![base.join("census.tsv")]
        };
        for f in files {
            let text = std::fs::read_to_string(&f).unwrap();
            assert!(
                text.lines().any(|l| !l.starts_with('#')),
                "control: {} has no census rows",
                f.display()
            );
            for line in text.lines().filter(|l| !l.starts_with('#')) {
                let c: Vec<&str> = line.split('\t').collect();
                if c[0] == "cortex-a78c" || c[0].starts_with(char::is_uppercase) {
                    continue;
                }
                let (have, total): (u128, u128) = (c[1].parse().unwrap(), c[2].parse().unwrap());
                census.push(1000 * have / total);
            }
        }
    }
    assert!(!census.is_empty(), "control: no census row was read");
    let mut seen = std::collections::BTreeSet::new();
    for (id, list) in &areas {
        let svg = std::fs::read_to_string(root.join(format!("assets/coverage/{id}.svg"))).unwrap();
        let sections: Vec<&str> = svg.split("<g>").skip(1).collect();
        assert_eq!(sections.len(), list.len(), "{id}: one section per area");
        for (sec, area) in sections.iter().zip(list) {
            let widths: Vec<f64> = sec
                .split("width='")
                .skip(1)
                .map(|w| w.split('\'').next().unwrap().parse().unwrap())
                .collect();
            let share = widths[0] * area.have as f64 / area.total.max(1) as f64;
            let want = (share + 1e-9 >= 0.01).then_some(share);
            match (want, widths.get(1)) {
                (None, None) => {}
                (Some(w), Some(got)) => assert!(
                    *got <= w + 1e-9 && w - got < 0.01,
                    "{id}: {} fills {got}, wants {w}",
                    area.name
                ),
                (w, g) => panic!("{id}: {}: want {w:?}, got {g:?}", area.name),
            }
            let tenths = 1000 * area.have as u128 / area.total.max(1) as u128;
            seen.insert(tenths);
            assert!(sec.contains(&format!(
                "<title>{}: {}.{}%</title>",
                area.name,
                tenths / 10,
                tenths % 10
            )));
        }
    }
    for pct in census {
        assert!(
            seen.contains(&pct),
            "no section shows the census share {pct} tenths"
        );
    }
}

#[test]
fn each_bar_prints_the_mean_of_its_area_fractions() {
    let root = root();
    let (guests, _) = relift_coverage::load(&root);
    let sources = Sources::read(&root);
    let report = derive_all(&guests, &sources);
    let areas = relift_coverage::guests::areas(&root, &report).unwrap();
    assert!(!areas.is_empty());
    let mut zero = 0;
    for (id, list) in &areas {
        let svg = std::fs::read_to_string(root.join(format!("assets/coverage/{id}.svg"))).unwrap();
        let printed = svg
            .split("<text ")
            .nth(1)
            .and_then(|t| t.split('>').nth(1))
            .and_then(|t| t.strip_suffix("</text"))
            .unwrap_or_else(|| panic!("{id}: no percentage in the bar"));
        let mean = if list.is_empty() {
            0.0
        } else {
            100.0
                * list
                    .iter()
                    .map(|a| a.have as f64 / a.total.max(1) as f64)
                    .sum::<f64>()
                / list.len() as f64
        };
        let want = if mean <= 0.0 {
            "0%".to_string()
        } else if mean < 1.0 {
            "<1%".to_string()
        } else {
            format!("{}%", (mean + 1e-9).floor())
        };
        let escaped = want.replace('<', "&lt;");
        assert_eq!(
            printed, escaped,
            "{id}: printed share is not the mean {mean}"
        );
        assert!(
            svg.contains(&format!("aria-label='Overall {escaped}")),
            "{id}: label does not lead with the overall share"
        );
        let readme = std::fs::read_to_string(root.join("README.md")).unwrap();
        assert!(
            readme.contains(&format!("assets/coverage/{id}.svg \"Overall {want}")),
            "{id}: README title does not lead with the overall share"
        );
        if want == "0%" {
            zero += 1;
        }
    }
    assert!(zero > 0, "control: a guest with nothing measured shows 0%");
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

fn write(dir: &std::path::Path, rel: &str, text: &str) {
    let path = dir.join(rel);
    std::fs::create_dir_all(path.parent().unwrap()).unwrap();
    relift_cache::write_if_changed(&path, text.as_bytes()).unwrap();
}

#[test]
fn coverage_check_requires_exact_guest_headings_in_gaps() {
    let s = Scratch::new("relift-gaps-headings");
    write(&s.0, "guests/demo/STATE.md", "# Demo\n\nState.\n");
    write(&s.0, "docs/coverage/demo/areas.tsv", "# cpus: CPU\n");
    write(
        &s.0,
        "docs/coverage/planned.tsv",
        "guest\tname\tcpu\tstate\tbranch\ncpc\tAmstrad CPC\tZ80\tIn progress.\t\nfmtowns\tFM Towns\ti386\tPlanned.\t\n",
    );
    let (guests, _) = relift_coverage::load(&s.0);
    let gaps = "# Gaps\n\n## 1. Guests\n\n### Different Display Name (`demo`)\n\n### Amstrad CPC (`cpc-plus`)\n\n#### FM Towns (`fmtowns`)\n\n```md\n### FM Towns (`fmtowns`)\n```\n\n## 2. Hosts\n\n### Amstrad CPC (`cpc`)\n";
    write(&s.0, "GAPS.md", gaps);
    assert_eq!(
        relift_coverage::guests::check(&s.0, &guests),
        [
            "GAPS.md: missing guest heading for `cpc` under '## 1. Guests'",
            "GAPS.md: missing guest heading for `fmtowns` under '## 1. Guests'",
        ],
        "expected missing GAPS.md guest heading diagnostics"
    );
    write(
        &s.0,
        "GAPS.md",
        &gaps.replace(
            "## 2. Hosts",
            "### Amstrad CPC (`cpc`)\n\n### FM Towns (`fmtowns`)\n\n## 2. Hosts",
        ),
    );
    let problems = relift_coverage::guests::check(&s.0, &guests);
    assert!(problems.is_empty(), "{problems:?}");
}

#[test]
fn a_group_pattern_with_whitespace_is_an_error() {
    let s = Scratch::new("relift-areas-space");
    write(
        &s.0,
        "docs/coverage/demo/areas.tsv",
        "area\tkind\ttable\tgroups\nGraphics\tgpu\tcalls\tnvdrv|vi \n",
    );
    write(&s.0, "docs/coverage/demo/calls.tsv", SPEC);
    let (guests, _) = relift_coverage::load(&s.0);
    let sources = Sources::from_texts(&s.0, &[]);
    let report = derive_all(&guests, &sources);
    let (_, problems) = relift_coverage::areas::from_tables(&s.0, &report, "demo");
    let all = problems.join("\n");
    assert!(all.contains("leading or trailing whitespace"), "{all}");
}

#[test]
fn code_that_maps_to_no_area_or_to_an_unmeasured_one_fails() {
    let s = Scratch::new("relift-components");
    write(&s.0, "runtime/guests/demo/a.c", "int a;\n");
    write(&s.0, "cpus/other/a.rs", "fn a() {}\n");
    write(&s.0, "gpus/lonely/a.rs", "fn a() {}\n");
    write(
        &s.0,
        "docs/coverage/components.tsv",
        "path\tguest\tarea\twhy\nruntime/guests/demo\tdemo\tCalls\t\ncpus/other\tdemo\tEmpty\t\n",
    );
    let areas = vec![(
        "demo".to_string(),
        vec![
            relift_coverage::instructions::Area {
                kind: relift_coverage::instructions::Kind::Os,
                name: "Calls".into(),
                have: 1,
                total: 2,
            },
            relift_coverage::instructions::Area {
                kind: relift_coverage::instructions::Kind::Os,
                name: "Empty".into(),
                have: 0,
                total: 2,
            },
        ],
    )];
    let all =
        relift_coverage::areas::component_problems(&s.0, &areas, &Default::default()).join("\n");
    assert!(
        all.contains("gpus/lonely: has code but maps to no area"),
        "{all}"
    );
    assert!(all.contains("counts nothing implemented"), "{all}");
    assert!(!all.contains("runtime/guests/demo:"), "{all}");
}

const REQUIRED: &str = "# title: t\n# source: s\n# scope: c\nclass\tarea\tkinds\nconsole\tCPU instructions\tcpu\nconsole\tGraphics\tgpu\nconsole\tAudio\taudio\nos\tCPU instructions\tcpu\nos\tKernel calls\tos\nos\tOS libraries\tos\n";

const AREAS_HEAD: &str = "# title: t\n# source: s\n# scope: c\narea\tkind\ttable\tgroups\n";

#[test]
fn shared_input_inherits_only_the_named_area_and_tracks_its_marks() {
    let s = Scratch::new("relift-shared-input");
    write(
        &s.0,
        "docs/coverage/demo/calls.tsv",
        &SPEC.replace("4\tclose\tfs", "4\tclose\tmisc"),
    );
    write(
        &s.0,
        "docs/coverage/demo/areas.tsv",
        &format!("{AREAS_HEAD}Input\tinput\tcalls\tfs\nOther\tinput\tcalls\tmisc\n"),
    );
    write(&s.0, "docs/coverage/expansion/calls.tsv", SPEC);
    write(
        &s.0,
        "docs/coverage/expansion/areas.tsv",
        &format!("{AREAS_HEAD}Shared ports\tinput\tarea:demo\tInput\nLocal\tos\tcalls\t*\n"),
    );
    let (guests, _) = relift_coverage::load(&s.0);
    for (code, have) in [("", 0), (CODE, 2)] {
        let sources = Sources::from_texts(&s.0, &[("source.c", code)]);
        let report = derive_all(&guests, &sources);
        let (areas, problems) = relift_coverage::areas::from_tables(&s.0, &report, "expansion");
        assert!(problems.is_empty(), "{problems:?}");
        let observed: Vec<_> = areas
            .iter()
            .map(|a| (a.name.as_str(), a.have, a.total))
            .collect();
        assert_eq!(observed, [("Shared ports", have, 3), ("Local", 0, 4)]);
    }
}

#[test]
fn coverage_check_rejects_broken_shared_areas() {
    let s = Scratch::new("relift-broken-shared-areas");
    for guest in ["demo", "expansion"] {
        write(&s.0, &format!("docs/coverage/{guest}/calls.tsv"), SPEC);
    }
    write(
        &s.0,
        "docs/coverage/demo/areas.tsv",
        &format!("{AREAS_HEAD}Input\tinput\tarea:expansion\tLoop\nLocal\tos\tcalls\t*\n"),
    );
    write(
        &s.0,
        "docs/coverage/expansion/areas.tsv",
        &format!(
            "{AREAS_HEAD}Missing guest\tinput\tarea:typo\tInput\nMissing area\tinput\tarea:demo\tTypo\nLoop\tinput\tarea:demo\tInput\nLocal\tos\tcalls\t*\n"
        ),
    );
    let (guests, _) = relift_coverage::load(&s.0);
    let sources = Sources::from_texts(&s.0, &[]);
    let report = derive_all(&guests, &sources);
    let all = relift_coverage::guests::area_problems(&s.0, &report)
        .unwrap()
        .join("\n");
    assert!(all.contains("unknown shared guest typo"), "{all}");
    assert!(all.contains("unknown shared area demo/Typo"), "{all}");
    assert!(all.contains("shared area cycle"), "{all}");
}

fn required_case(
    name: &str,
    header: &str,
    rows: &str,
) -> (
    Scratch,
    Vec<relift_coverage::instructions::Area>,
    Vec<String>,
) {
    let s = Scratch::new(name);
    write(&s.0, "docs/coverage/required.tsv", REQUIRED);
    write(&s.0, "docs/coverage/demo/calls.tsv", SPEC);
    write(&s.0, "cpus/z80/census.tsv", "# c\nz80\t3\t4\n");
    write(
        &s.0,
        "docs/coverage/demo/areas.tsv",
        &format!("{header}{AREAS_HEAD}{rows}"),
    );
    let (guests, _) = relift_coverage::load(&s.0);
    let sources = Sources::from_texts(&s.0, &[]);
    let report = derive_all(&guests, &sources);
    let (areas, mut problems) = relift_coverage::areas::from_tables(&s.0, &report, "demo");
    problems.extend(relift_coverage::areas::required_problems(&s.0, "demo"));
    (s, areas, problems)
}

#[test]
fn a_guest_lacking_a_required_area_fails() {
    let (_s, _, problems) = required_case(
        "relift-required-missing",
        "# class: console\n# cpus: Z80\n",
        "Graphics\tgpu\tcalls\t*\nZ80 opcodes\tcpu\tcensus:cpus/z80/census.tsv\tz80\n",
    );
    let all = problems.join("\n");
    assert!(all.contains("lacks the required area Audio"), "{all}");
    assert_eq!(problems.len(), 1, "{all}");
}

#[test]
fn an_unmeasured_area_is_listed_and_counts_zero() {
    let (_s, areas, problems) = required_case(
        "relift-required-zero",
        "# class: console\n# cpus: Z80\n",
        "Graphics\tgpu\tcalls\t*\nZ80 opcodes\tcpu\tcensus:cpus/z80/census.tsv\tz80\nAudio: PSG\taudio\t-\t-\n",
    );
    assert!(problems.is_empty(), "{problems:#?}");
    let got: Vec<(&str, usize, usize)> = areas
        .iter()
        .map(|a| (a.name.as_str(), a.have, a.total))
        .collect();
    assert_eq!(
        got,
        [
            ("Graphics", 0, 4),
            ("Z80 opcodes", 3, 4),
            ("Audio: PSG", 0, 0)
        ]
    );
    assert_eq!(areas[1].kind, relift_coverage::instructions::Kind::Cpu);
    assert_eq!(relift_coverage::guests::overall(&areas), "25%");
}

#[test]
fn an_na_area_needs_a_reason_and_leaves_the_bar() {
    let rows = "Graphics\tgpu\tcalls\t*\nZ80 opcodes\tcpu\tcensus:cpus/z80/census.tsv\tz80\nAudio\taudio\tn/a\t";
    let (_s, _, problems) = required_case(
        "relift-required-na-bare",
        "# class: console\n# cpus: Z80\n",
        &format!("{rows}\n"),
    );
    let all = problems.join("\n");
    assert!(all.contains("n/a needs a reason"), "{all}");
    let (_s, areas, problems) = required_case(
        "relift-required-na",
        "# class: console\n# cpus: Z80\n",
        &format!("{rows}the console has no sound hardware\n"),
    );
    assert!(problems.is_empty(), "{problems:#?}");
    assert!(areas.iter().all(|a| a.name != "Audio"), "{areas:?}");
}

#[test]
fn every_named_cpu_needs_its_own_area() {
    let (_s, _, problems) = required_case(
        "relift-required-cpu",
        "# class: console\n# cpus: Z80|SH-4\n",
        "Graphics\tgpu\tcalls\t*\nZ80 opcodes\tcpu\tcensus:cpus/z80/census.tsv\tz80\nAudio\taudio\t-\t-\n",
    );
    let all = problems.join("\n");
    assert!(all.contains("no CPU area for SH-4"), "{all}");
    assert_eq!(problems.len(), 1, "{all}");
}

#[test]
fn an_area_of_a_shared_kind_names_the_required_area_it_fills() {
    let (_s, _, problems) = required_case(
        "relift-required-ambiguous",
        "# class: os\n# cpus: Z80\n",
        "Calls\tos\tcalls\t*\nZ80 opcodes\tcpu\tcensus:cpus/z80/census.tsv\tz80\nLibraries\tos\t-\t-\tOS libraries\n",
    );
    let all = problems.join("\n");
    assert!(
        all.contains("Calls fits more than one required area"),
        "{all}"
    );
    let (_s, _, problems) = required_case(
        "relift-required-named",
        "# class: os\n# cpus: Z80\n",
        "Calls\tos\tcalls\t*\tKernel calls\nZ80 opcodes\tcpu\tcensus:cpus/z80/census.tsv\tz80\nLibraries\tos\t-\t-\tOS libraries\n",
    );
    assert!(problems.is_empty(), "{problems:#?}");
}

#[test]
fn a_guest_without_a_class_or_with_an_unknown_fill_fails() {
    let (_s, _, problems) = required_case("relift-required-class", "", "Graphics\tgpu\tcalls\t*\n");
    let all = problems.join("\n");
    assert!(all.contains("no # class: line"), "{all}");
    let (_s, _, problems) = required_case(
        "relift-required-fill",
        "# class: console\n# cpus: Z80\n",
        "Graphics\tgpu\tcalls\t*\tGPU\nZ80 opcodes\tcpu\tcensus:cpus/z80/census.tsv\tz80\nAudio\taudio\t-\t-\n",
    );
    let all = problems.join("\n");
    assert!(
        all.contains("fills GPU, which console does not require"),
        "{all}"
    );
}
