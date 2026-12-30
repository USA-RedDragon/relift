use super::{catalog_inputs, images::CENTER};

const NOP: u32 = 0xbf80_0000;

fn sampled(extra: &[u32], wide: bool) -> Result<Vec<u32>, String> {
    let mut code = CENTER.to_vec();
    if !wide {
        code[6] = 0xbe9f037e;
        code[7] = 0xbefe097e;
        code[15] = 0xbefe031f;
    }
    code.splice(15..15, extra.iter().copied());
    let control = if wide { 1 } else { 0x8001 };
    let c = catalog_inputs(&code, 4, [2, 2, 2, 0xc0000, 0, control])?;
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(key.code, code);
    assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
    Ok(spv.clone())
}

#[test]
fn sampled_lane_spill_restores_the_saved_word() {
    for wide in [false, true] {
        let lane = if wide { 191 } else { 159 } << 9;
        let code = [
            0xd761_0018, lane, 0xd761_0018, 0x10001, 0xd760_0000, 0x10118, 0xd760_0014,
            lane | 0x118, 0x7e08_0214,
        ];
        let spv = sampled(&code, wide).expect("constant lane scalar spill");
        let direct = [
            0xbee9_0300, NOP, 0xbee8_0301, NOP, 0xbe80_0368, NOP, 0xbe94_0369, NOP, 0x7e08_0214,
        ];
        assert_eq!(spv, sampled(&direct, wide).unwrap());
    }
}

#[test]
fn sampled_lane_spill_rejects_peer_observations() {
    for wide in [false, true] {
        let code = [0xd761_0018, 0x10000, 0xd760_0014, 0x10118, 0x7e08_0214];
        for (k, word, reason) in [
            (1, 0x1006a, "lane spill scalar"),
            (1, 0x1007e, "lane spill scalar"),
            (3, 0x10318, "lane spill undefined"),
            (3, 0x118, "lane spill dynamic"),
            (0, 0xd761_0118, "lane spill encoding"),
            (4, 0x7e08_0318, "lane spill vector alias"),
        ] {
            let mut bad = code;
            bad[k] = word;
            assert!(sampled(&bad, wide).is_err_and(|e| e.contains(reason)), "{reason}");
        }
    }
}
