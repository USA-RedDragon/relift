//! `reached_with` maps roots through a resolver and reports the roots no
//! image answers to; `reached` keeps the exact lookup.

#[path = "../../../ios/guest/tests/common/mod.rs"]
mod common;

use common::{LOAD, REEXPORT, cache};
use relift_macos::images::{exact, reached, reached_with};
use relift_macos_formats::dsc::Cache;

const SYS: &str = "/usr/lib/libSystem.B.dylib";
const SYS_C: &str = "/usr/lib/system/libsystem_c.dylib";
const NEW: &str = "/usr/lib/libnew.dylib";

fn open(name: &str) -> Cache {
    let images: Vec<(&str, &[(u32, &str)])> = vec![
        (SYS, &[(REEXPORT, SYS_C)]),
        (SYS_C, &[]),
        (NEW, &[(LOAD, SYS)]),
    ];
    Cache::open(&cache(name, &images)).unwrap()
}

fn names(v: &[relift_macos_formats::dsc::Image]) -> Vec<&str> {
    v.iter().map(|i| i.path.as_str()).collect()
}

#[test]
fn reached_looks_roots_up_exactly_and_skips_the_unknown() {
    let c = open("reached_looks_roots_up_exactly");
    let all = reached(&c, &["/usr/lib/libnone.dylib", SYS]).unwrap();
    assert_eq!(names(&all), [SYS, SYS_C]);
    assert_eq!(exact(&c, SYS), Some(0));
    assert_eq!(exact(&c, "/usr/lib/libnone.dylib"), None);
}

#[test]
fn reached_with_the_exact_resolver_is_reached_and_reports_the_unresolved() {
    let c = open("reached_with_the_exact_resolve");
    let roots = ["/usr/lib/libnone.dylib", NEW, "/usr/lib/libgone.dylib"];
    let r = reached_with(&c, &roots, |p| exact(&c, p)).unwrap();
    assert_eq!(names(&r.images), [NEW, SYS]);
    assert_eq!(
        r.unresolved,
        ["/usr/lib/libnone.dylib", "/usr/lib/libgone.dylib"]
    );
    assert_eq!(names(&r.images), names(&reached(&c, &roots).unwrap()));
}

#[test]
fn a_resolver_maps_root_names_to_other_images() {
    let c = open("a_resolver_maps_root_names_to_");
    let r = reached_with(&c, &["/ios/libSystem", "/ios/none"], |p| {
        (p == "/ios/libSystem").then(|| exact(&c, SYS)).flatten()
    })
    .unwrap();
    assert_eq!(names(&r.images), [SYS, SYS_C]);
    assert_eq!(r.unresolved, ["/ios/none"]);
}
