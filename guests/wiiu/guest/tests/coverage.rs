//! Check the Cafe OS binding list against the runtime's four function tables
//! and count the log fixture's implemented and missing imports.

use std::collections::BTreeSet;

use relift_wiiu::program::Program;

const ROOT: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/../../..");

fn table() -> BTreeSet<String> {
    include_str!("fixture/expected/cafeos-bindings.txt")
        .lines()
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
    assert_eq!(t, b, "update cafeos-bindings.txt with the runtime bindings");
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
