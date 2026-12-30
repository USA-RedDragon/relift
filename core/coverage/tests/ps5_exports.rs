//! PS5 firmware exports and unmeasured modules must both stay in the denominator.

use relift_coverage::scan::Sources;
use relift_coverage::{Status, derive_all, find_root, load};
use std::path::Path;

#[test]
fn ps5_exports_keep_unknown_functions_and_unmeasured_modules() {
    let root = find_root(Path::new(env!("CARGO_MANIFEST_DIR"))).unwrap();
    let (guests, _) = load(&root);
    let report = derive_all(&guests, &Sources::read(&root));
    let (_, tables) = report.guest("ps5").unwrap();
    let exports = tables
        .iter()
        .find(|table| table.table.name == "exports")
        .expect("PS5 firmware export roster");
    assert!(exports.table.header.needs_tests);
    assert_eq!(exports.rows.len(), 5405);
    for (id, status) in [
        ("libSceAgc:+kSrjIVxKFE", Status::Missing),
        ("libSceAgc:LtTouSCZjHM", Status::Partial),
        ("libSceAgcDriver:UglJIZjGssM", Status::Partial),
        ("libSceNet:8Kcp5d-q1Uo", Status::Partial),
        ("libSceNet:beRjXBn-z+o", Status::Missing),
    ] {
        let row = exports.rows.iter().find(|r| r.entry.id == id).unwrap();
        assert_eq!(row.status, status, "{id}");
    }
    let (areas, problems) = relift_coverage::areas::from_tables(&root, &report, "ps5");
    assert!(problems.is_empty(), "{}", problems.join("\n"));
    assert_eq!(areas.len(), 8);
    for (prefix, total) in [
        ("OS libraries:", 5283),
        ("Graphics API:", 367),
        ("Audio:", 77),
    ] {
        let area = areas.iter().find(|a| a.name.starts_with(prefix)).unwrap();
        assert_eq!(area.total, total, "{prefix}");
    }
}
