use super::{Catalog, sampled_catalog as catalog_inputs};

const CHAIN: [u32; 13] = [
    0xf4040100, 0xfa000000, 0xbf8cc07f, 0xf4080002, 0xfa000000, 0xbf8cc07f, 0xd52f0000, 0x00000200,
    0xd52f0001, 0x00000602, 0xf8001c0f, 0x00000100, 0xbf810000,
];

fn launch(words: &[u32]) -> Result<Catalog, String> {
    catalog_inputs(words, 4, [0, 0, 2, 0xc0000, 0, 0])
}

fn module(name: &str, words: &[u32], count: u32) {
    let rows = launch(words).expect("waited scalar chain");
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, 8192 | 4);
    assert_eq!(rows.pixel_snapshots[key].word_count(), count);
    let mut text = String::new();
    rows.emit(&mut text).unwrap();
    assert!(text.contains("{ 33, 4, 0, 0, 0, 0, 0, 0, false }"));
    if let Some(dir) = std::env::var_os("FROZEN_DRAW_DIR") {
        let bytes: Vec<_> = spv.iter().flat_map(|w| w.to_le_bytes()).collect();
        relift_cache::write_if_changed(&std::path::Path::new(&dir).join(name), &bytes).unwrap();
    }
}

#[test]
fn frozen_scalar_chain() {
    module("chain.spv", &CHAIN, 6);
    for (site, word) in [
        (2, 0xbf800000),
        (5, 0xbf8cc17f),
        (6, 0xd52f8000),
        (7, 0x00000e00),
        (9, 0x20000602),
        (10, 0xf8001c03),
    ] {
        let mut bad = CHAIN;
        bad[site] = word;
        assert!(launch(&bad).is_err(), "word {site}");
    }
    let mut early = CHAIN.to_vec();
    early.insert(5, 0x7e040200);
    assert!(launch(&early).is_err());
    let mut overlap = CHAIN.to_vec();
    overlap.splice(5..5, [0xf4080002, 0xfa000000]);
    assert!(launch(&overlap).is_err());
    assert!(catalog_inputs(&CHAIN, 4, [0, 0, 2, 0xc0000, 0, 0x8000]).is_err());
}

#[test]
fn frozen_scalar_cannot_reuse_clobbered_pointer() {
    let mut words = CHAIN.to_vec();
    words.splice(3..3, [0xf4000002, 0xfa000000, 0xbf8cc07f]);
    words[6] = 0xf4080000;
    assert!(launch(&words).is_err_and(|e| e.contains("split source")));
    words[6] = 0xf4080002;
    launch(&words).unwrap();
}

#[test]
fn frozen_scalar_dead_center() {
    let fields = [2, 2, 2, 0xc0000, 1 << 24, 0];
    let rows = catalog_inputs(&CHAIN, 4, fields).expect("dead center snapshot");
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!((key.inputs, key.wave, key.requirements), (2, 64, 8192 | 4));
    let empty = launch(&CHAIN).unwrap();
    assert_eq!(spv, &empty.entries.first_key_value().unwrap().1.1);
    let mut live = CHAIN;
    live[7] = 0x00000300;
    assert!(catalog_inputs(&live, 4, fields).is_err());
    for (index, value) in [(0, 0), (1, 0), (4, 0), (4, 1), (5, 1), (5, 0x8000)] {
        let mut bad = fields;
        bad[index] = value;
        assert!(catalog_inputs(&CHAIN, 4, bad).is_err());
    }
    let mut other = fields;
    other[..2].fill(0x302);
    assert!(catalog_inputs(&CHAIN, 4, other).is_err());
}

#[test]
fn frozen_scalar_join() {
    let mut words = CHAIN.to_vec();
    words.splice(
        6..6,
        [0xbf068000, 0xbf840003, 0xf4080002, 0xfa000010, 0xbf8cc07f],
    );
    module("join.spv", &words, 10);
    words[8] = 0xf4080202;
    words[12] = 0x00001208;
    assert!(launch(&words).is_err_and(|e| e.contains("undefined")));
}
