use std::collections::BTreeSet;

use relift_orbis_formats::names::{self, Name};
use relift_orbis_formats::nid;

/// coverage-test: orbis/formats nid.names
#[test]
fn every_row_names_the_nid_computed_from_it() {
    let rows: Vec<Name> = names::all().collect();
    assert!(rows.len() > 1000, "{} rows", rows.len());
    for n in &rows {
        let id = nid::nid(n.name);
        assert!(names::names(id).contains(n), "{}", n.name);
    }
}

#[test]
fn rows_are_sorted_unique_names_with_known_sources() {
    let rows: Vec<Name> = names::all().collect();
    assert!(rows.windows(2).all(|w| w[0].name < w[1].name));
    let known = ["freebsd", "llvm", "orbdata", "relift"];
    for n in &rows {
        assert!(!n.name.is_empty() && !n.name.contains('#'), "{n:?}");
        assert!(n.sources.split(',').all(|s| known.contains(&s)), "{n:?}");
    }
}

#[test]
fn runtime_names_are_in_the_table() {
    let hle = include_str!("../../../../runtime/guests/orbis/hle_names.txt");
    for n in hle.split_whitespace() {
        let id = nid::nid(n);
        let hit = names::names(id).iter().find(|r| r.name == n);
        assert!(
            hit.is_some_and(|r| r.sources.split(',').any(|s| s == "relift")),
            "{n}"
        );
    }
}

#[test]
fn known_names_resolve_and_unknown_nids_do_not() {
    for n in ["exit", "pthread_mutex_lock", "sceKernelUsleep", "_Znwm"] {
        assert_eq!(names::name(nid::nid(n)), Some(n), "{n}");
    }
    assert!(names::names(nid::nid("relift test name nobody exports")).is_empty());
    assert_eq!(names::name(0), None);
}

#[test]
fn a_nid_with_two_names_returns_both() {
    let mut seen = BTreeSet::new();
    for n in names::all() {
        let id = nid::nid(n.name);
        if seen.insert(id) {
            continue;
        }
        let all = names::names(id);
        assert!(all.len() >= 2);
        assert_eq!(names::name(id), None);
    }
}
