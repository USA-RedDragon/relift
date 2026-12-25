//! Closures of synthetic apps over synthetic shared caches.

mod common;

use common::{
    LOAD, REEXPORT, WEAK, binary, cache, cache_init, framework_plist, info_plist, scratch, write,
};
use relift_ios::closure::{Closure, How, Missing, Source, closure};
use relift_ios::paths::{CachePaths, Mapped};
use relift_macos_formats::dsc::Cache;
use std::path::PathBuf;

const SYS: &str = "/usr/lib/libSystem.B.dylib";
const SYS_C: &str = "/usr/lib/system/libsystem_c.dylib";
const FOUNDATION: &str = "/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation";
const UIKIT_IOS: &str = "/System/Library/Frameworks/UIKit.framework/UIKit";
const UIKIT: &str = "/System/iOSSupport/System/Library/Frameworks/UIKit.framework/Versions/A/UIKit";
const WEBKIT_MAC: &str = "/System/Library/Frameworks/WebKit.framework/Versions/A/WebKit";
const WEBKIT: &str =
    "/System/iOSSupport/System/Library/Frameworks/WebKit.framework/Versions/A/WebKit";
const CORE_IOS: &str = "/System/Library/PrivateFrameworks/UIKitCore.framework/UIKitCore";
const CORE: &str =
    "/System/iOSSupport/System/Library/PrivateFrameworks/UIKitCore.framework/Versions/A/UIKitCore";

fn open(name: &str) -> Cache {
    let images: Vec<(&str, &[(u32, &str)])> = vec![
        (SYS, &[(REEXPORT, SYS_C)]),
        (SYS_C, &[]),
        (FOUNDATION, &[(LOAD, SYS)]),
        (UIKIT, &[(REEXPORT, CORE), (LOAD, FOUNDATION)]),
        (CORE, &[(LOAD, SYS)]),
        (WEBKIT_MAC, &[(LOAD, SYS)]),
        (WEBKIT, &[(LOAD, SYS)]),
        ("/usr/lib/libz.1.dylib", &[]),
    ];
    Cache::open(&cache(name, &images)).unwrap()
}

fn app(name: &str, files: &[(&str, Vec<u8>)]) -> PathBuf {
    let root = scratch(name).join("Game.app");
    write(&root, "Info.plist", &info_plist("Game"));
    for (rel, bytes) in files {
        write(&root, rel, bytes);
    }
    root
}

fn paths(c: &Closure, source: Source) -> Vec<&str> {
    c.of(source).map(|e| e.path.as_str()).collect()
}

#[test]
fn an_ios_apps_framework_paths_map_to_iossupport_and_macos_frameworks() {
    let cache = open("map");
    let main = binary(
        2,
        2,
        &[
            (LOAD, FOUNDATION.replace("/Versions/C", "").as_str()),
            (LOAD, UIKIT_IOS),
            (LOAD, "/System/Library/Frameworks/WebKit.framework/WebKit"),
            (LOAD, SYS),
        ],
        &[],
    );
    let c = closure(&app("map", &[("Game", main)]), &cache).unwrap();
    assert_eq!(c.platform, 2);
    assert!(c.missing.is_empty(), "{:?}", c.missing);
    let by = |p: &str| c.entries.iter().find(|e| e.path == p).unwrap();
    assert_eq!(by(FOUNDATION).mapped, Some(Mapped::MacFramework));
    assert_eq!(by(UIKIT).mapped, Some(Mapped::IosSupport));
    assert_eq!(by(UIKIT).source, Source::IosSupport);
    assert_eq!(by(WEBKIT).mapped, Some(Mapped::IosSupport));
    assert_eq!(by(SYS).mapped, None);
    assert_eq!(by(SYS).source, Source::Cache);
    assert!(c.entries.iter().all(|e| e.path != WEBKIT_MAC));
    assert_eq!(by(CORE).how, How::Analysis);
    assert_eq!(by(SYS_C).how, How::Analysis);
    assert_eq!(
        by(UIKIT).how,
        How::Link {
            from: "Game".into(),
            name: UIKIT_IOS.into()
        }
    );
}

#[test]
fn a_private_framework_path_maps_the_same_way() {
    let cache = open("private");
    let idx = CachePaths::new(&cache);
    let (i, m) = idx.resolve(2, CORE_IOS).unwrap();
    assert_eq!(cache.images[i].path, CORE);
    assert_eq!(m, Mapped::IosSupport);
    assert!(
        idx.resolve(2, "/System/Library/Frameworks/Nope.framework/Nope")
            .is_none()
    );
    assert!(
        idx.resolve(2, "/System/Library/Frameworks/UIKit.framework/Other")
            .is_none()
    );
}

#[test]
fn a_catalyst_apps_paths_are_looked_up_as_they_are() {
    let cache = open("catalyst");
    let main = binary(2, 6, &[(LOAD, UIKIT), (LOAD, FOUNDATION), (LOAD, SYS)], &[]);
    let c = closure(&app("catalyst", &[("Game", main)]), &cache).unwrap();
    assert_eq!(c.platform, 6);
    assert!(c.missing.is_empty());
    assert!(c.entries.iter().all(|e| e.mapped.is_none()));
    assert_eq!(
        paths(&c, Source::IosSupport),
        [UIKIT, CORE],
        "UIKit then its re-export"
    );
    let main = binary(2, 6, &[(LOAD, UIKIT_IOS)], &[]);
    let c = closure(&app("catalyst2", &[("Game", main)]), &cache).unwrap();
    assert_eq!(
        c.missing,
        [Missing {
            name: UIKIT_IOS.into(),
            from: "Game".into(),
            weak: false
        }]
    );
    assert!(c.cache_paths().is_empty());
}

#[test]
fn a_missing_framework_is_reported_with_who_linked_it() {
    let cache = open("missing");
    let main = binary(
        2,
        2,
        &[
            (LOAD, "/System/Library/Frameworks/Nope.framework/Nope"),
            (WEAK, "/System/Library/Frameworks/Later.framework/Later"),
            (LOAD, "@rpath/Gone.framework/Gone"),
            (LOAD, SYS),
        ],
        &["@executable_path/Frameworks"],
    );
    let c = closure(&app("missing", &[("Game", main)]), &cache).unwrap();
    assert_eq!(paths(&c, Source::Cache), [SYS, SYS_C]);
    let m: Vec<(&str, bool)> = c
        .missing
        .iter()
        .map(|m| (m.name.as_str(), m.weak))
        .collect();
    assert_eq!(
        m,
        [
            ("/System/Library/Frameworks/Nope.framework/Nope", false),
            ("/System/Library/Frameworks/Later.framework/Later", true),
            ("@rpath/Gone.framework/Gone", false),
        ]
    );
    assert!(c.missing.iter().all(|m| m.from == "Game"));
}

#[test]
fn rpath_links_resolve_into_the_bundles_frameworks() {
    let cache = open("rpath");
    let main = binary(
        2,
        2,
        &[(LOAD, "@rpath/Fx.framework/Fx"), (LOAD, SYS)],
        &["@executable_path/Frameworks"],
    );
    let fx = binary(
        6,
        2,
        &[
            (LOAD, "@rpath/Fy.framework/Fy"),
            (LOAD, "@loader_path/../libz.dylib"),
            (LOAD, UIKIT_IOS),
        ],
        &[],
    );
    let fy = binary(6, 2, &[(LOAD, "/usr/lib/libz.1.dylib")], &[]);
    let spare = binary(6, 2, &[], &[]);
    let root = app(
        "rpath",
        &[
            ("Game", main),
            ("Frameworks/Fx.framework/Info.plist", framework_plist("Fx")),
            ("Frameworks/Fx.framework/Fx", fx),
            ("Frameworks/Fy.framework/Info.plist", framework_plist("Fy")),
            ("Frameworks/Fy.framework/Fy", fy),
            ("Frameworks/libextra.dylib", spare.clone()),
            ("Frameworks/libz.dylib", spare),
        ],
    );
    let c = closure(&root, &cache).unwrap();
    assert!(c.missing.is_empty(), "{:?}", c.missing);
    assert_eq!(
        paths(&c, Source::Bundle),
        [
            "Game",
            "Frameworks/Fx.framework/Fx",
            "Frameworks/Fy.framework/Fy",
            "Frameworks/libz.dylib",
            "Frameworks/libextra.dylib",
        ]
    );
    let by = |p: &str| c.entries.iter().find(|e| e.path == p).unwrap();
    assert_eq!(
        by("Frameworks/Fy.framework/Fy").how,
        How::Link {
            from: "Frameworks/Fx.framework/Fx".into(),
            name: "@rpath/Fy.framework/Fy".into()
        }
    );
    assert_eq!(by("Frameworks/libextra.dylib").how, How::Embedded);
    assert!(paths(&c, Source::IosSupport).contains(&UIKIT));
    assert!(paths(&c, Source::Cache).contains(&"/usr/lib/libz.1.dylib"));
}

#[test]
fn a_bare_macos_program_resolves_exactly() {
    let cache = open("macos");
    let dir = scratch("macos-bin");
    let main = binary(
        2,
        1,
        &[(LOAD, FOUNDATION), (LOAD, SYS), (LOAD, UIKIT_IOS)],
        &[],
    );
    write(&dir, "hello", &main);
    let c = closure(&dir.join("hello"), &cache).unwrap();
    assert_eq!(c.platform, 1);
    assert_eq!(c.app, "hello");
    assert_eq!(paths(&c, Source::Cache), [FOUNDATION, SYS, SYS_C]);
    assert_eq!(c.missing.len(), 1);
    assert_eq!(c.missing[0].name, UIKIT_IOS);
}

#[test]
fn an_ipa_gives_the_closure_of_its_extracted_app() {
    use std::io::Write;
    let cache = open("ipa");
    let main = binary(2, 2, &[(LOAD, UIKIT_IOS), (LOAD, SYS)], &[]);
    let dir = app("ipa-dir", &[("Game", main.clone())]);
    let ipa = scratch("ipa-zip").join("Game.ipa");
    let mut z = zip::ZipWriter::new(std::io::Cursor::new(Vec::new()));
    let o = zip::write::SimpleFileOptions::default();
    for (n, b) in [
        ("Payload/Game.app/Info.plist", info_plist("Game")),
        ("Payload/Game.app/Game", main),
    ] {
        z.start_file(n, o).unwrap();
        z.write_all(&b).unwrap();
    }
    relift_cache::write_if_changed(&ipa, &z.finish().unwrap().into_inner()).unwrap();
    assert_eq!(
        closure(&ipa, &cache).unwrap(),
        closure(&dir, &cache).unwrap()
    );
}

#[test]
fn the_report_is_stable_text() {
    let cache = open("render");
    let main = binary(
        2,
        2,
        &[
            (LOAD, UIKIT_IOS),
            (LOAD, SYS),
            (LOAD, "/System/Library/Frameworks/Nope.framework/Nope"),
        ],
        &[],
    );
    let c = closure(&app("render", &[("Game", main)]), &cache).unwrap();
    let want = format!(
        "closure of Game.app (platform 2)\n\
         images: 6 (bundle 1, cache 3, iOSSupport 2), missing 1\n\
         bundle     Game  main\n\
         iOSSupport {UIKIT}  linked by Game as {UIKIT_IOS} [iOS path to iOSSupport]\n\
         cache      {SYS}  linked by Game\n\
         iOSSupport {CORE}  analysis\n\
         cache      {SYS_C}  analysis\n\
         cache      {FOUNDATION}  analysis\n\
         missing    /System/Library/Frameworks/Nope.framework/Nope  linked by Game\n"
    );
    assert_eq!(c.render(), want);
    assert_eq!(c.render(), c.render());
}

#[test]
fn linked_images_with_initializers_join_the_closure_even_when_linked_upward() {
    let init = "/usr/lib/libinit.dylib";
    let quiet = "/usr/lib/libquiet.dylib";
    let late = "/usr/lib/liblate.dylib";
    let sys_links = [(0x8000_0023, init), (0x8000_0023, quiet)];
    let init_links = [(LOAD, late)];
    let images: Vec<(&str, &[(u32, &str)])> = vec![
        (SYS, &sys_links),
        (init, &init_links),
        (quiet, &[]),
        (late, &[]),
    ];
    let cache = Cache::open(&cache_init("init", &images, &[init, late])).unwrap();
    let main = binary(2, 2, &[(LOAD, SYS)], &[]);
    let c = closure(&app("init", &[("Game", main)]), &cache).unwrap();
    let by = |p: &str| c.entries.iter().find(|e| e.path == p);
    assert_eq!(by(init).unwrap().how, How::Initializer);
    assert_eq!(by(late).unwrap().how, How::Initializer);
    assert!(by(quiet).is_none());
    assert_eq!(
        by(SYS).unwrap().how.clone(),
        How::Link {
            from: "Game".into(),
            name: SYS.into()
        }
    );
    assert!(c.render().contains("initializer"));
}
