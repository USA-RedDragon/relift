use super::{images::CENTER, sampled_catalog as catalog_inputs};

mod dpp;

fn sample(words: &[u32], wide: bool) -> Result<(u32, Vec<u32>), String> {
    let mut code = CENTER.to_vec();
    if !wide {
        code[6] = 0xbe9f037e;
        code[7] = 0xbefe097e;
        code[15] = 0xbefe031f;
    }
    code.splice(15..15, words.iter().copied());
    let control = if wide { 1 } else { 0x8001 };
    let c = catalog_inputs(&code, 4, [2, 2, 2, 0xc0000, 0, control])?;
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(key.code, code);
    assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
    Ok((key.requirements, spv.clone()))
}

#[test]
fn sampled_center_retries_proved_zero_quad() {
    use super::super::{Catalog, quad_sampler};
    use relift_gpu_amdgpu::{Decode, Isa};
    let run = |words: &[u32], inputs: u32| {
        let mut c = Catalog::default();
        let sh = [(8, 0), (9, 0), (10, 0xc0000), (11, 4)].into();
        let ctx = [
            (0x1b3, inputs),
            (0x1b4, inputs),
            (0x1b6, 1),
            (0x1b8, 0),
            (0x1c4, 0),
            (0x1c5, 4),
        ]
        .into();
        let data: Vec<_> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
        c.sampled_center(&sh, &ctx, 256, &data, "original".into())
            .unwrap_err()
    };
    let mut words = CENTER.to_vec();
    words.splice(8..8, super::ZERO_QUAD[10..18].iter().copied());
    words[15] = 0x880b_6a0b;
    let p = Isa::Ps5.decode_all(&words).unwrap();
    let folded = quad_sampler::fold(&p, 0x2b02, true).unwrap();
    let reference: Vec<_> = folded
        .iter()
        .flat_map(|i| i.raw[..i.words()].iter().copied())
        .collect();
    assert_ne!(reference, words);
    let expected = run(&reference, 0x2b02);
    let reason = run(&words, 0x2b02);
    assert!(
        reason.contains("; image: proved zero quad; image:"),
        "missing folded retry: {reason}"
    );
    assert!(
        reason.ends_with(expected.strip_prefix("original").unwrap()),
        "{reason} vs {expected}"
    );
    assert_eq!(
        quad_sampler::fold(&p, 2, true).err().as_deref(),
        Some("quad sampler requires single-sample wave64 launch")
    );
    assert!(!run(&words, 2).contains("quad sampler requires"));
    words[9] ^= 1;
    let bad = Isa::Ps5.decode_all(&words).unwrap();
    assert_eq!(
        quad_sampler::fold(&bad, 0x2b02, true).err().as_deref(),
        Some("quad sampler mask not proved zero")
    );
    assert!(!run(&words, 0x2b02).contains("quad sampler mask not proved zero"));
}

#[test]
fn sampled_quad_predicate_reaches_color() {
    for wide in [false, true] {
        let cmp = 0x7c02_0f04;
        let wqm = if wide { 0xbeea_0a6a } else { 0xbeea_096a };
        let invert = if wide { 0xbeea_086a } else { 0xbeea_076a };
        let select = 0x0208_0b04;
        let (flags, spv) =
            sample(&[cmp, wqm, invert, select], wide).expect("quad predicate to color");
        assert_ne!(flags & 2048, 0);
        assert_eq!(spv.iter().filter(|&&w| w == 0x60000 | 365).count(), 12);
        for mode in [5088, 5089, 6023] {
            assert!(spv.windows(3).any(|w| w[0] == 0x30010 && w[2] == mode));
        }
        let (flags, spv) = sample(&[cmp, invert, select], wide).expect("one bit per lane");
        assert_eq!(flags & 2048, 0);
        assert!(!spv.contains(&(0x60000 | 365)));
        assert!(sample(&[cmp, wqm, 0x7e08_026a], wide).is_err());
    }
}

#[test]
fn sampled_packed_quad_copy_preserves_token() {
    let cmp = 0x7c02_0f04;
    let quad = 0xbe98_2d6a;
    let copy = 0xbe9a_0418;
    let (_, dead) = sample(&[cmp, quad, copy], true).expect("packed quad copy token");
    assert_eq!(
        dead,
        sample(&[cmp, 0xbf80_0000, 0xbf80_0000], true).unwrap().1
    );
    assert!(sample(&[cmp, quad, copy, 0x7e08_021a], true).is_err());
}

#[test]
fn sampled_packed_masks_must_not_escape() {
    for wide in [false, true] {
        let cmp = 0x7c02_0f04;
        for op in if wide {
            [0xbe94_2d6a, 0xbe94_106a, 0xbe94_146a]
        } else {
            [0xbe94_2c6a, 0xbe94_0f6a, 0xbe94_136a]
        } {
            let (_, dead) = sample(&[cmp, op], wide).expect("unobserved packed value");
            assert_eq!(dead, sample(&[cmp, 0xbf80_0000], wide).unwrap().1);
            assert!(sample(&[cmp, op, 0x7e08_0214], wide).is_err());
            assert!(sample(&[cmp, op, 0xd501_0004, 0x0052_0b04], wide).is_err());
        }
    }
}
