use super::{CENTER, capture, catalog_inputs};

#[test]
fn sampled_mixed_discard_exits() {
    for (control, save, whole, reduce, restore) in [
        (1, 0xbe9e047e, 0xbefe0a7e, 0x8a9e6a1e, 0xbefe041e),
        (0x8001, 0xbe9e037e, 0xbefe097e, 0x8a1e6a1e, 0xbefe031e),
    ] {
        let launch = |w: &[u32]| catalog_inputs(w, 4, [0x302, 0x302, 2, 0xc0000, 0, control]);
        let null = [0xf8001890, 0, 0xbf810000];
        let words = [
            &CENTER[..6],
            &[save, whole, 0x7c0804ff, 0x41700000, reduce],
            &CENTER[8..15],
            &[reduce, 0xbf840007, restore, 0xbf880008],
            &CENTER[16..],
            &null,
            &null,
        ]
        .concat();
        let c = launch(&words).expect("distinct null blocks retire the same pixels");
        let (key, (_, spv)) = c.entries.first_key_value().unwrap();
        assert_ne!(key.requirements & 16384, 0);
        assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
        let mut text = String::new();
        c.emit(&mut text).unwrap();
        c.emit_indirect(&mut text).unwrap();
        capture(1600 + control, spv, &text);
        for second in [0xbf800000, 0xbf880004, 0xbf880007] {
            let mut equivalent = words.clone();
            equivalent[21] = second;
            let reference = launch(&equivalent).expect("empty exact EXEC can end without data");
            let (_, (_, module)) = reference.entries.first_key_value().unwrap();
            assert_eq!(spv, module);
        }
        for (site, value) in [
            (19, 0xbf850007),
            (19, 0xbf840006),
            (20, restore ^ 2),
            (21, 0xbf890008),
            (27, 0xf8001c0f),
            (30, 0xf8001800),
        ] {
            let mut bad = words.clone();
            bad[site] = value;
            assert!(launch(&bad).is_err(), "{control} {site} {value:x}");
        }
        let mut early = words.clone();
        early.insert(11, 0xbf840010);
        assert!(launch(&early).is_err_and(|e| e.contains("read after conditional coverage exit")));
        let mut bypass = words.clone();
        bypass.insert(18, 0xbf850001);
        assert!(launch(&bypass).is_err_and(|e| e.contains("coverage exit bypass")));
    }
}

#[test]
fn sampled_live_exit_after_uniform_join() {
    let mut words = CENTER[..15].to_vec();
    words[5] = 0xbefc0303;
    words.extend([
        0xbf068002, 0xbf840001, 0x7e080280, 0x7c020b04, 0x8a9e6a1e, 0xbf800000, 0xbf840006,
    ]);
    words.extend(&CENTER[15..]);
    words.extend([0xf8001890, 0, 0xbf810000]);
    let launch = |w: &[u32]| catalog_inputs(w, 4, [2, 2, 3, 0xc0000, 0, 1]);
    let c = launch(&words).expect("draw guard before an unconditional discard");
    let (key, _) = c.entries.first_key_value().unwrap();
    assert_ne!(key.requirements & 16384, 0);
    for (site, value) in [(16, 0xbf840003), (20, 0xbf068002), (21, 0xbf850006)] {
        let mut bad = words.clone();
        bad[site] = value;
        assert!(launch(&bad).is_err(), "{site} {value:x}");
    }
}
