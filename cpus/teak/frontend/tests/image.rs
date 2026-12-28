use relift_cpu_teak_frontend::prepare;
use std::collections::BTreeMap;

#[test]
fn vectors_and_banked_entries_keep_distinct_addresses() {
    let words = BTreeMap::from([(0, 0x0482), (1, 0x0512), (2, 0x7dc6), (0x40000, 0x0482)]);
    let image = prepare("dsp_a", &words, &[0, 0x40000]).unwrap();
    assert!(image.stops.is_empty());
    assert_eq!(image.blocks.len(), 5);
    for ((name, block, _), pc) in image.blocks.iter().zip([0, 1, 2, 0x40000, 0x400000]) {
        assert_eq!(block.pc, pc);
        block.verify().unwrap();
        assert!(image.table.contains(name));
    }
    assert!(image.table.contains("const rl_teak_image dsp_a"));
    assert!(prepare("bad-name", &words, &[0]).is_err());
    assert!(prepare("dsp_a", &words, &[3]).is_err());
    assert!(prepare("dsp_a", &words, &[]).is_err());
}

#[test]
fn missing_extension_does_not_consume_another_page() {
    let wide = (0..=u16::MAX)
        .find(|&w| matches!(relift_cpu_teak::decode(w), Some((_, _, 2))))
        .unwrap();
    let words = BTreeMap::from([(0, 0x0482), (0x3ffff, wide), (0x40000, 0x0482)]);
    let image = prepare("dsp_b", &words, &[0]).unwrap();
    assert_eq!(image.stops[&0x3ffff], "teak.fetch.extension");
}
