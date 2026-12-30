use super::{images::CENTER, sampled_catalog as catalog_inputs};

const NOP: u32 = 0xbf80_0000;

fn project(code: &[u32], wide: bool) -> Result<Vec<u32>, &'static str> {
    use relift_gpu_amdgpu::{Decode, Isa, lower::project_pixel_lanes};
    let program = Isa::Ps5.decode_all(code).unwrap();
    let result = project_pixel_lanes(&program, 2, wide)?.unwrap();
    Ok(result
        .into_iter()
        .flat_map(|i| i.raw.into_iter().take(i.words()))
        .collect())
}

#[test]
fn sampled_lane_spill_path_definitions() {
    let write = [0xd761_0018, 0x10000];
    let read = [0xd760_0014, 0x10118];
    let end = [0xbf81_0000];
    for wide in [false, true] {
        let inside = [&[0xbf84_0004][..], &write, &read, &end].concat();
        assert_eq!(
            project(&inside, wide).expect("matched spill inside arm"),
            [0xbf84_0004, 0xbee9_0300, NOP, 0xbe94_0369, NOP, end[0]]
        );
        let one_arm = [&[0xbf84_0002][..], &write, &read, &end].concat();
        assert_eq!(project(&one_arm, wide), Err("lane spill undefined slot"));
        let back = [&read[..], &write, &[0xbf84_fffb], &end].concat();
        assert_eq!(project(&back, wide), Err("lane spill undefined slot"));
        let both = [
            &[0xbf84_0003][..],
            &write,
            &[0xbf82_0002],
            &[write[0], 0x10001],
            &read,
            &end,
        ]
        .concat();
        let joined = project(&both, wide).unwrap();
        assert_eq!(
            [joined[1], joined[4], joined[6]],
            [0xbee9_0300, 0xbee9_0301, 0xbe94_0369]
        );
        let save = if wide { 0xbe98_246a } else { 0xbe98_3c6a };
        let restore = if wide { 0xbefe_0418 } else { 0xbefe_0318 };
        let narrowed = [&[save][..], &write, &[restore], &read, &end].concat();
        let moved = project(&narrowed, wide).unwrap();
        assert_eq!(
            moved,
            [save, 0xbee9_0300, NOP, restore, 0xbe94_0369, NOP, end[0]]
        );
    }
}

fn lane_catalog(extra: &[u32], wide: bool) -> Result<super::Catalog, String> {
    let mut code = CENTER.to_vec();
    if !wide {
        code[6] = 0xbe9f037e;
        code[7] = 0xbefe097e;
        code[15] = 0xbefe031f;
    }
    code.splice(15..15, extra.iter().copied());
    let control = if wide { 1 } else { 0x8001 };
    let c = catalog_inputs(&code, 4, [2, 2, 2, 0xc0000, 0, control])?;
    let (key, _) = c.entries.first_key_value().unwrap();
    assert_eq!(key.code, code);
    assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
    Ok(c)
}

fn sampled(extra: &[u32], wide: bool) -> Result<Vec<u32>, String> {
    let c = lane_catalog(extra, wide)?;
    Ok(super::sampled_words(&c).to_vec())
}

#[test]
fn sampled_lane_spill_restores_the_saved_word() {
    for wide in [false, true] {
        let lane = if wide { 191 } else { 159 } << 9;
        let code = [
            0xd761_0018,
            lane,
            0xd761_0018,
            0x10001,
            0xd760_0000,
            0x10118,
            0xd760_0014,
            lane | 0x118,
            0x7e08_0214,
        ];
        let spv = sampled(&code, wide).expect("constant lane scalar spill");
        let direct = [
            0xbee9_0300,
            NOP,
            0xbee8_0301,
            NOP,
            0xbe80_0368,
            NOP,
            0xbe94_0369,
            NOP,
            0x7e08_0214,
        ];
        assert_eq!(spv, sampled(&direct, wide).unwrap());
    }
}

#[test]
fn sampled_lane_spill_guarded_scalar_restore() {
    let arm = [
        0xbf06_8000,
        0xbf84_0005,
        0xd761_0018,
        0x10001,
        0xd760_0014,
        0x10118,
        0x7e08_0214,
    ];
    let restored = sampled(&arm, true).expect("guarded lane spill scalar restore");
    let moved = [
        0xbf06_8000,
        0xbf84_0005,
        0xbee9_0301,
        NOP,
        0xbe94_0369,
        NOP,
        0x7e08_0214,
    ];
    assert_eq!(restored, sampled(&moved, true).unwrap());
    super::sampled_mutations::check("arm", lane_catalog(&arm, true));
    super::sampled_mutations::check("moved", lane_catalog(&moved, true));
    let mut arm = arm;
    arm[4] = 0xd760_0008;
    arm[6] = 0x7e08_0208;
    let later = [&arm[..], &CENTER[12..15]].concat();
    let error = lane_catalog(&later, true)
        .err()
        .expect("partially restored image");
    let old = error
        .strip_suffix("; image: branch; image: pixel snapshot unavailable computed image")
        .unwrap_or_else(|| panic!("{error}"));
    super::sampled_mutations::check("later", Err(old.to_owned()));
    for word in [0xbefc_0302, 0xbefe_0300, 0xbe9e_0300, 0xbe82_0300] {
        let mut bad = moved;
        bad[4] = word;
        bad[6] = NOP;
        super::sampled_mutations::check(&format!("lane-{word:08x}"), lane_catalog(&bad, true));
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
            assert!(
                project(&bad, wide).is_err_and(|e| e.contains(reason)),
                "{reason}"
            );
            assert!(sampled(&bad, wide).is_err_and(|e| !e.contains("lane spill")));
        }
    }
}
