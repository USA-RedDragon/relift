use super::{CENTER_INLINE, catalog_inputs};

fn level_zero() -> Vec<u32> {
    let mut p = CENTER_INLINE.to_vec();
    p[6] = 0xf4100400;
    p[15] = 0xf09c0f08;
    p.splice(17..17, [0xf09c0f08, 0x00461002]);
    p[22] = 0x5e022710;
    p[20] = 0x7e104f08;
    p[21] = 0x5e001b08;
    p.insert(21, 0x7e104b08);
    p.drain(8..10);
    p.splice(
        2..2,
        [
            0xf4040100, 0xfa000000, 0xbf8cc07f, 0xf4080302, 0xfa000000, 0xbf8cc07f, 0x7e10540c,
        ],
    );
    p
}

#[test]
fn level_zero_image_pair() {
    let words = level_zero();
    let rows = catalog_inputs(&words, 4, [2, 2, 2, 0xc0000, 0, 1]).expect("level-zero pair");
    let mut data = String::new();
    rows.emit(&mut data).unwrap();
    rows.emit_indirect(&mut data).unwrap();
    assert!(data.contains(".version = 7, .load_count = 2"));
    assert!(data.contains(".image_sgpr = 6,"));
    assert!(data.contains(".image_sgpr = 14,"));
    assert_eq!(data.matches(".constant_sampler = true").count(), 2);
    println!("CENTER_BEGIN_0\n{data}CENTER_END_0");
}

#[test]
fn level_zero_controls_and_dependencies() {
    let build = |p: &[u32]| catalog_inputs(p, 4, [2, 2, 2, 0xc0000, 0, 1]);
    let words = level_zero();
    for (at, op) in [
        (7, 0xbf800000),
        (12, 0x92098c04),
        (19, 0xbf800000),
        (20, 0xf09c0f10),
        (20, 0xf09c0008),
        (20, 0xf09c0108),
        (23, 0x00661002),
        (24, 0xbf8c3f71),
    ] {
        let mut bad = words.clone();
        bad[at] = op;
        assert!(build(&bad).is_err(), "accepted mutation {at}");
    }
    let mut split = words.clone();
    split.insert(20, 0xb0100001);
    assert!(build(&split).is_err());
    let mut negative = words.clone();
    negative[10] |= 1 << 31;
    assert_eq!(
        build(&negative).err().as_deref(),
        Some("level-zero sampler literal high bit")
    );
    for s in 8..12 {
        let mut read = words.clone();
        read.insert(13, 0x7e125400 | s);
        assert!(build(&read).is_err(), "consumed sampler s{s}");
    }
    let mut root = words.clone();
    root[13] |= 5;
    assert!(build(&root).is_err_and(|e| e.contains("S_LOAD_DWORDX16 root")));
    let mut overwritten = words.clone();
    overwritten.splice(20..20, [0xf4040200, 0xfa000000, 0xbf8cc07f]);
    assert!(build(&overwritten).is_err_and(|e| e.contains("sampler provenance")));
    let mut partial = words.clone();
    partial.drain(9..11);
    assert!(build(&partial).is_err_and(|e| e.contains("sampler provenance")));
    let mut shared = words.clone();
    shared[23] = 0x00441002;
    shared.insert(22, 0xb0080092);
    let mut slots = String::new();
    build(&shared).unwrap().emit_indirect(&mut slots).unwrap();
    let mut rows = slots.lines().filter(|s| s.contains(".image_sgpr"));
    for first in [18, 146] {
        let row = rows.next().unwrap();
        assert!(row.contains(".image_sgpr = 6,"));
        assert!(row.contains(&format!(
            ".inline_sampler = {{ {first}u, 16773120u, 72351744u, 0u }}"
        )));
    }
    assert!(rows.next().is_none());
    let mut changed = words;
    changed[11] = 0xb0080092;
    let mut data = String::new();
    build(&changed).unwrap().emit_indirect(&mut data).unwrap();
    assert_eq!(data.matches(".inline_sampler = { 146u,").count(), 2);
}
