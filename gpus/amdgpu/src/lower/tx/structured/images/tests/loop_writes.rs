use super::{LOADS, PREFIX, SAMPLE, TAIL, lower_pixel_images};
use crate::lower::{Options, Stage};

fn options(users: u32) -> Options {
    let mut options = Options::graphics(Stage::Pixel, users, 0x20);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = true;
    options.color_format = 4;
    options.combined_sampler = true;
    options.dx10_clamp = Some(false);
    options
}

fn linear(users: u32, parts: &[&[u32]]) -> Result<Vec<u32>, String> {
    let mut loads = LOADS;
    for load in &mut loads {
        load.site += parts[0].len();
    }
    lower_pixel_images(&parts.concat(), &options(users), &loads, &[[0, 8]])
        .map_err(|e| e.to_string())
}

#[test]
fn sampled_launch_word_expires_independently_of_m0() {
    let copy = [0xbefc_0308];
    let reference =
        linear(8, &[&[], &PREFIX, &SAMPLE, &TAIL]).expect("frozen read reuses dead primitive word");
    assert_eq!(
        linear(8, &[&copy, &PREFIX, &SAMPLE, &TAIL]).unwrap(),
        reference
    );
    let pair = [0xc808_0000, 0xc809_0001];
    linear(8, &[&copy, &PREFIX, &pair, &SAMPLE, &TAIL]).expect("M0 survives load");
    for before in [&[][..], &copy] {
        let error = linear(8, &[before, &PREFIX, &copy, &pair, &SAMPLE, &TAIL]).unwrap_err();
        assert!(error.contains("primitive scalar overwrite"), "{error}");
    }
    assert!(linear(8, &[&[], &PREFIX, &pair, &SAMPLE, &TAIL]).is_err());
    let arm = [0xbf06_8000, 0xbf85_0001, 0xbe82_0380];
    let error = linear(
        2,
        &[&[], &PREFIX, &arm, &[0xbefc_0302], &pair, &SAMPLE, &TAIL],
    )
    .unwrap_err();
    assert!(error.contains("primitive scalar overwrite"), "{error}");
}

#[test]
fn sampled_saved_mask_replaces_dead_launch_not_m0() {
    let run = |save: u32, after: &[u32]| {
        let mut prefix = PREFIX;
        prefix[5] = 0xbe80_047e | save << 16;
        let mut tail = TAIL;
        tail[1] = 0xbefe_0400 | save;
        linear(2, &[&[0xbefc_0302], &prefix, after, &SAMPLE, &tail])
    };
    let pair = [0xc808_0000, 0xc809_0001];
    let reference = run(30, &pair).unwrap();
    assert_eq!(
        run(2, &pair).expect("saved mask reuses launch pair"),
        reference
    );
    assert!(run(2, &[0xbefc_0302]).is_err());
    assert!(run(2, &[0x7e04_0202]).is_err());
    assert!(run(2, &[0xbe83_0380]).is_err());
    assert!(run(3, &[]).is_err());
}

#[test]
fn sampled_back_edge_reuses_launch_after_copy() {
    let run = |after: &[u32]| {
        let loads = [
            LOADS[0],
            LOADS[1],
            super::FrozenLoad {
                site: 9,
                dst: 2,
                words: 1,
                offset: 12,
                guarded: false,
            },
        ];
        let body = [
            0xbefc_0302,
            0xbe86_0385,
            0xf400_0080,
            0xfa00_0030,
            0xbf8c_0000,
            0x7e04_0202,
            SAMPLE[0],
            SAMPLE[1],
            0xbf8c_0000,
            0x8086_8106,
            0xbf07_8206,
            0xbf85_fff6,
        ];
        let words = [&PREFIX[..], &body, after, &TAIL[1..]].concat();
        lower_pixel_images(&words, &options(2), &loads, &[[0, 8]]).map_err(|e| e.to_string())
    };
    let module = run(&[]).expect("loop load reuses launch word");
    assert!(module.contains(&0x400f6));
    let error = run(&[0xbefc_0302]).unwrap_err();
    assert!(error.contains("primitive scalar overwrite"), "{error}");
}

#[test]
fn sampled_last_i_read_can_write_p1() {
    let run = |pair: &[u32]| {
        linear(
            2,
            &[
                &[],
                &PREFIX,
                &[0xbefc_0302],
                pair,
                &[0x7e04_0300],
                &SAMPLE,
                &TAIL,
            ],
        )
    };
    let alias = [0xc800_0000, 0xc801_0001];
    let module = run(&alias).expect("P1 consumes I before replacing it");
    assert_eq!(
        run(&[0xd600_0000, 0x20000, 0xd601_0000, 0x20200]).unwrap(),
        module
    );
    for stale in [[0xc808_0000, 0xc809_0001], [0xc804_0000, 0xc805_0001]] {
        assert!(
            run(&[alias, stale].concat())
                .unwrap_err()
                .contains("input clobbered")
        );
    }
    assert!(
        run(&[0xc804_0000, 0xc805_0001])
            .unwrap_err()
            .contains("input clobbered")
    );
}

#[test]
fn sampled_last_i_clobber_reaches_the_join() {
    let run = |arm: [u32; 2]| {
        linear(
            2,
            &[
                &[],
                &PREFIX,
                &[0xbefc_0302, 0xbf06_8000, 0xbf85_0002],
                &arm,
                &[0xc808_0000, 0xc809_0001],
                &SAMPLE,
                &TAIL,
            ],
        )
    };
    run([0xc838_0000, 0xc839_0001]).expect("a disjoint arm preserves I at the join");
    let error = run([0xc800_0000, 0xc801_0001]).unwrap_err();
    assert!(error.contains("image center input clobbered"), "{error}");
}

#[test]
fn sampled_retirement_scalar_is_local_to_survivors() {
    let mut body = [
        0xbe86_0385,
        0xbe94_047e,
        0x8f02_8206,
        0x7e04_0202,
        0xf09c_0f08,
        0x0082_0402,
        0xbf8c_0000,
        0x7c28_0902,
        0xbf88_0004,
        0x0604_04f2,
        0x8086_8106,
        0xbf07_8206,
        0xbf85_fff5,
        0xbefe_0414,
    ];
    let run = |part: &[u32], suffix: &[u32]| {
        linear(2, &[&[], &PREFIX, &TAIL[1..2], part, suffix, &TAIL[2..]])
    };
    let module = run(&body, &[]).expect("uniform arithmetic on surviving lanes");
    assert!(module.contains(&0x400f6));
    assert!(run(&body, &[0x7e08_0202]).is_err());
    for bad in [0x8f08_8206, 0x8f02_8215, 0x8f02_8202, 0x8f14_8206] {
        body[2] = bad;
        assert!(run(&body, &[]).is_err(), "{bad:x}");
    }
}
