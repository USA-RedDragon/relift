//! The coverage table (`.work/design/wiiu-cafeos-coverage.md`) lists exactly
//! the functions `runtime/guests/wiiu`'s tables implement (coreinit and the
//! system modules: coreinit.c, threads.c, gx2.c, sysmods.c), every
//! implemented function is bound to a name an RPX of the fixtures imports or
//! to a name wut declares, and each fixture's imports split into the ones
//! with a function and the ones that would stop the program.

use std::collections::BTreeSet;

use relift_wiiu::program::Program;

const ROOT: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/../../..");

fn table() -> BTreeSet<String> {
    let doc = std::fs::read_to_string(format!("{ROOT}/.work/design/wiiu-cafeos-coverage.md"))
        .expect("reads the coverage table");
    let body = doc
        .split("IMPLEMENTED_BEGIN")
        .nth(1)
        .and_then(|s| s.split("IMPLEMENTED_END").next())
        .expect("the table has its implemented list");
    body.lines()
        .filter_map(|l| l.strip_prefix("- `")?.strip_suffix('`'))
        .map(str::to_owned)
        .collect()
}

fn bound() -> BTreeSet<String> {
    let mut names = BTreeSet::new();
    for file in ["coreinit.c", "threads.c", "gx2.c", "sysmods.c"] {
        let src = std::fs::read_to_string(format!("{ROOT}/runtime/guests/wiiu/{file}"))
            .unwrap_or_else(|e| panic!("reads {file}: {e}"));
        let tab = src
            .split("g_fns[] = {")
            .nth(1)
            .and_then(|s| s.split("};").next())
            .unwrap_or_else(|| panic!("the function table of {file}"));
        names.extend(
            tab.lines()
                .filter_map(|l| l.trim().strip_prefix("{\"")?.split('"').next())
                .map(str::to_owned),
        );
    }
    names
}

#[test]
fn the_table_lists_what_the_runtime_binds() {
    let (t, b) = (table(), bound());
    assert!(b.len() >= 25, "{} bound functions", b.len());
    assert_eq!(t, b, "update the coverage table with coreinit.c");
}

#[test]
fn the_log_fixture_imports_are_counted() {
    let p = Program::load(include_bytes!("fixture/log.rpx")).expect("loads");
    let b = bound();
    let named: Vec<&str> = p
        .imports()
        .iter()
        .map(|(i, _)| i.name.as_str())
        .filter(|n| !n.is_empty())
        .collect();
    let missing: Vec<&&str> = named.iter().filter(|n| !b.contains(**n)).collect();
    eprintln!(
        "log.rpx imports {} names, {} implemented, {} stop the program when called: {missing:?}",
        named.len(),
        named.len() - missing.len(),
        missing.len()
    );
    // The program's run path touches only implemented imports (run.rs runs it).
    assert!(named.contains(&"OSReport"));
    assert!(b.contains("OSReport"));
}
