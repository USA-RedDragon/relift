//! Check the Cafe OS binding list against the runtime's function tables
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
    let dir = format!("{ROOT}/runtime/guests/wiiu");
    for entry in std::fs::read_dir(dir).expect("reads Wii U runtime sources") {
        let path = entry.expect("reads runtime directory entry").path();
        if path.extension().is_none_or(|ext| ext != "c") {
            continue;
        }
        let src = std::fs::read_to_string(&path)
            .unwrap_or_else(|e| panic!("reads {}: {e}", path.display()));
        let Some((_, rest)) = src.split_once("g_fns[] = {") else {
            continue;
        };
        let (tab, _) = rest
            .split_once("};")
            .unwrap_or_else(|| panic!("the function table of {}", path.display()));
        names.extend(tab.split("{\"").skip(1).map(|item| {
            let (name, _) = item.split_once('"').expect("quoted export name");
            name.to_owned()
        }));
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
fn inventory_includes_secondary_tables_and_comma_packed_entries() {
    let exports = bound();
    for name in [
        "AXInit",
        "AXInitWithParams",
        "FSAOpenFileEx",
        "FSACloseFile",
    ] {
        assert!(exports.contains(name), "runtime inventory missed {name}");
    }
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
