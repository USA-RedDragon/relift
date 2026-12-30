use super::{DISCARD_SNAPSHOT, discard_snapshot_catalog};

#[test]
fn discard_snapshot_image_capacity() {
    for sites in [3, 5, 127, 128, 129] {
        let mut words = DISCARD_SNAPSHOT.to_vec();
        words.splice(8..8, DISCARD_SNAPSHOT[5..8].repeat(sites - 1));
        let result = discard_snapshot_catalog(&words);
        if sites == 129 {
            assert_eq!(
                result.err().as_deref(),
                Some("pixel discard snapshot image limit")
            );
            continue;
        }
        let rows = result.expect("discard snapshot image capacity");
        let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
        assert_eq!(rows.pixel_snapshots[key].samples.len(), sites);
        let mut bindings: Vec<_> = spv
            .windows(4)
            .filter(|w| w[0] == 0x40047 && w[2] == 33 && w[3] >= 3)
            .map(|w| w[3])
            .collect();
        bindings.sort_unstable();
        let mut expected = vec![7];
        expected.extend((3..).filter(|&b| b != 7).take(sites));
        expected.sort_unstable();
        assert_eq!(bindings, expected);
        let mut text = String::new();
        rows.emit_indirect(&mut text).unwrap();
        assert_eq!(text.contains(".version = 8"), sites > 4);
        assert_eq!(text.matches(".image_sgpr = 0,").count(), sites);
    }
}

fn padding(mut count: u32) -> Vec<u32> {
    let mut words = Vec::new();
    while count != 0 {
        let shift = count.ilog2().min(4);
        words.extend([0xf4000800 | (shift << 18), 0xfa000040, 0xbf8cc07f]);
        count -= 1 << shift;
    }
    words
}

#[test]
fn discard_snapshot_word_capacity() {
    for size in [127, 128, 129, 1023, 1024, 1025] {
        let mut words = padding(size - 8);
        words.extend(DISCARD_SNAPSHOT);
        let result = discard_snapshot_catalog(&words);
        if size == 1025 {
            assert_eq!(
                result.err().as_deref(),
                Some("pixel discard snapshot word limit")
            );
            continue;
        }
        let rows = result.expect("discard snapshot word capacity");
        let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
        let plan = &rows.pixel_snapshots[key];
        assert_eq!(plan.word_count(), size);
        assert_eq!(plan.samples, [[size - 8, u32::MAX]]);
        assert!(spv.windows(4).any(|arr| {
            arr[0] == 0x4001c
                && spv
                    .windows(4)
                    .any(|w| w[0] == 0x4002b && w[2] == arr[3] && w[3] == size.max(128))
        }));
        let mut text = String::new();
        rows.emit_indirect(&mut text).unwrap();
        assert_eq!(text.contains(".version = 8"), size > 128);
    }
}

#[test]
fn discard_snapshot_scalar_only_extent() {
    let mut words = padding(128);
    words.extend(super::DISCARD_GUARDED_LOADS);
    let rows = super::discard_guarded_catalog(&words).expect("extended scalar-only catalog");
    let mut text = String::new();
    rows.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".version = 8, .shadow_words = 130, .load_count = 0"));
    assert!(!text.contains(".extended_samples"));
}

#[test]
fn discard_snapshot_high_lod_site() {
    let mut words = vec![
        0xf40c0400, 0xfa000000, 0xf4080600, 0xfa000020, 0xbf8cc07f, 0xbe8c047e, 0xbefe0a7e,
        0x100400ff, 0x3e000000, 0x7e0602f0, 0xbefe040c, 0x7e0802f2,
    ];
    words.extend([0xf1800308, 0x00c40802, 0xbf8c3f70].repeat(9));
    words.extend([
        0x7c2200ff, 0x41840000, 0xbf880003, 0xf800180f, 0x04030908, 0xbf810000, 0xf8001890, 0,
        0xbf810000,
    ]);
    let rows = super::catalog_inputs(&words, 9, [0x100, 0x100, 2, 0xc0000, 0, 0]).unwrap();
    let mut text = String::new();
    rows.emit_indirect(&mut text).unwrap();
    assert_eq!(text.matches(".query_lod = true").count(), 9);
}

#[test]
fn discard_snapshot_extended_catalog() {
    let mut words = padding(128);
    words.extend([
        0xf40c0600, 0xfa000040, 0xf40c0400, 0xfa000000, 0xf4040200, 0xfa000020, 0xbf8cc07f,
        0x7e040208, 0x7e0a0281, 0x7e000209,
    ]);
    words.extend([0xf0000d0a, 0x00060802, 5, 0xbf8c3f70].repeat(11));
    words.extend([
        0xf0000d0a, 0x00040802, 5, 0xbf8c3f70, 0x7c2200f0, 0xbf880003, 0xf800180f, 0x0a090908,
        0xbf810000, 0xf8001890, 0, 0xbf810000,
    ]);
    let rows = discard_snapshot_catalog(&words).expect("extended discard catalog");
    let mut text = String::new();
    rows.emit(&mut text).unwrap();
    rows.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".version = 8, .shadow_words = 146, .load_count = 12"));
    assert_eq!(text.matches(".image_sgpr = 128,").count(), 11);
    assert_eq!(text.matches(".image_sgpr = 136,").count(), 1);
    if let Some(path) = std::env::var_os("RELIFT_DISCARD_EXTENDED_FIXTURE") {
        let text = text
            .replace("graphics[]", "extended_graphics[]")
            .replace("indirect[]", "extended_indirect[]")
            .replace("ps_code0", "extended_code")
            .replace("ps_spv0", "extended_spv")
            .replace("pixel_loads0", "extended_loads");
        let (before, loads) = text.split_once("extended_loads[] = {\n").unwrap();
        let (loads, after) = loads.split_once("};").unwrap();
        let loads = loads.replace(" },", ", 0, 0, 0 },");
        let text = format!("{before}extended_loads[] = {{\n{loads}}};{after}");
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes()).unwrap();
    }
}
