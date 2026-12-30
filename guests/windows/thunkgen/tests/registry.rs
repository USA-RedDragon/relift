use std::collections::BTreeMap;

use relift_windows_thunkgen::signature::lookup;

#[test]
fn checks_arity_without_inventing_variadic_types() {
    let table = include_str!("../data/win32-abi.tsv");
    let user = |name, count| lookup(table, "USER32.dll", name, count);
    assert!(lookup(table, "dbghelp.dll", "EnumerateLoadedModules", 3).is_none());
    assert!(user("missing", 0).is_none());
    assert!(user("wsprintfa", 2).is_none());
    assert!(user("MonitorFromPoint", 3).is_none());
    assert_eq!(user("MonitorFromPoint", 2).unwrap().untyped_tail, None);
    assert!(user("wsprintfA", 1).is_none());
    assert_eq!(user("wsprintfA", 2).unwrap().untyped_tail, Some(0));
    let call = user("wsprintfA", 5).unwrap();
    assert_eq!(call.untyped_tail, Some(3));
    assert_eq!(call.arguments, "ptr8;ptr8");
    assert_eq!(call.result, "i4");
}

fn registry() -> BTreeMap<(&'static str, &'static str), Vec<&'static str>> {
    let mut rows = BTreeMap::new();
    let mut previous = None;
    for line in include_str!("../data/win32-abi.tsv").lines().skip(2) {
        let columns: Vec<_> = line.split('\t').collect();
        let [dll, name, kind, argc, result, args, callbacks] = columns.as_slice() else {
            panic!("malformed row: {line}");
        };
        let key = (*dll, *name);
        assert!(
            previous.is_none_or(|p| p < key),
            "unordered or duplicate: {key:?}"
        );
        previous = Some(key);
        match *kind {
            "fixed" | "variadic" => {
                let count: usize = argc.parse().unwrap();
                assert!(!result.is_empty());
                assert_eq!(count, args.split(';').filter(|a| !a.is_empty()).count());
            }
            "unsupported" => {
                assert!(argc.is_empty() && result.is_empty() && !args.is_empty());
            }
            _ => panic!("unrecognized row kind at {key:?}"),
        }
        rows.insert(
            key,
            vec![kind, argc, result, args, callbacks]
                .into_iter()
                .copied()
                .collect(),
        );
    }
    rows
}

#[test]
fn keeps_ordered_integer_float_and_aggregate_classes() {
    let rows = registry();
    assert_eq!(
        rows[&("gdiplus.dll", "GdipCreatePen1")],
        ["fixed", "4", "i4", "i4;f4;i4;ptr8", "-"]
    );
    assert_eq!(
        rows[&("d2d1.dll", "D2D1MakeRotateMatrix")],
        ["fixed", "3", "void", "f4;s8/4{0:f4,4:f4};ptr8", "-"]
    );
    assert_eq!(
        rows[&("user32.dll", "MonitorFromPoint")],
        ["fixed", "2", "ptr8", "s8/4{0:i4,4:i4};i4", "-"]
    );
}

#[test]
fn distinguishes_variadic_fixed_wide_and_missing() {
    let rows = registry();
    assert_eq!(
        rows[&("user32.dll", "wsprintfA")],
        ["variadic", "2", "i4", "ptr8;ptr8", "-"]
    );
    assert_eq!(
        rows[&("usp10.dll", "ScriptPlaceOpenType")][..3],
        ["fixed", "18", "i4"]
    );
    assert_eq!(rows[&("kernel32.dll", "CreateThread")][4], "arg:2");
    assert!(
        rows.values()
            .any(|r| r[0] == "unsupported" && r[3] == "architecture-specific export")
    );
    assert!(!rows.contains_key(&("kernel32.dll", "relift_nonexistent_symbol")));
}
