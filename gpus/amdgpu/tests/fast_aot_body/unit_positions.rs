use super::*;
use relift_gpu_amdgpu::lower::fast_body::{Pixel, emit_keyed};

fn controls(mask: u32, format: u32) -> Controls {
    let sh = [(0xc8, 0), (0xc9, 0), (0x8a, 0x002c0007), (0x8b, 18)].into();
    let ctx = [
        (0x1b1, 4),
        (0x1c3, format),
        (0x207, 0x400000 | mask),
        (0x1c2, 1),
        (0x2d3, 1),
        (0x2e4, 0),
    ]
    .into();
    Controls::unit_from_tables(2, WaveSize::Wave64, &sh, &ctx).unwrap()
}

fn program(mask: u32, reversed: bool) -> (Vec<u32>, usize) {
    let mut words = extended(false, Extra::Linked);
    words.splice(..10, [0xbefe0400, 0x7e0c02ff, 0.25_f32.to_bits()]);
    let at = words.iter().position(|&w| w == 0xf80000cf).unwrap();
    let src = match mask {
        1 => 0xffffff0b,
        3 => 0xffff0b0c,
        _ => 0x0c0c0c0c,
    };
    let pair = if reversed {
        [0xf80000d0 | mask, src, POS, 0x0c060b0a]
    } else {
        [0xf80000cf, 0x0c060b0a, 0xf80008d0 | mask, src]
    };
    words[at..at + 4].copy_from_slice(&pair);
    (words, at)
}

#[test]
fn position_planes() {
    let pixel = Pixel {
        channels: [0xfff, 0, 0, 0],
        flat: 4,
        controls: &[0, 1, 0x402],
        provoking_last: false,
    };
    for (mask, reversed) in [(1, true), (3, true), (15, true), (3, false)] {
        let (words, _) = program(mask, reversed);
        let c = Contract::check(graph(&words), controls(mask, 0x44)).expect("unit position pair");
        let open = &c.open().exports;
        assert_eq!(open[1].target, if reversed { 13 } else { 12 });
        assert_eq!(open[2].target, if reversed { 12 } else { 13 });
        for waves in [1, 2] {
            let module = emit_keyed(&c, waves, &USERS, false, Some(pixel), None).unwrap();
            assert_eq!(module.original, words.as_slice());
            assert!(!module.rows.iter().any(|&(reg, _)| reg == 255));
            let outputs = 16 + mask.count_ones();
            assert!(module.reader_for_device(outputs, 12).is_ok());
            assert_eq!(
                module.reader_for_device(outputs - 1, 12),
                Err("FAST maxVertexOutputComponents")
            );
            assert!(
                emit(&c, waves, &USERS, false)
                    .unwrap_err()
                    .contains("POS1 reader")
            );
            let name = format!("pair{mask}_{reversed}_{waves}");
            fixture(&name, "reader", &module.reader);
            Case {
                extra: Extra::Linked,
                clip_x: mask == 1,
                clip_xy: mask == 3,
                ..Case::default()
            }
            .check(&name, &module);
        }
    }
}

#[test]
fn refuse_partial_pairs() {
    let (words, at) = program(3, true);
    let key = controls(3, 0x44);
    for (offset, bits) in [(0, 0x800), (2, 0x800), (2, 1), (0, 0x10), (0, 1)] {
        let mut bad = words.clone();
        bad[at + offset] ^= bits;
        assert_eq!(Contract::check(graph(&bad), key).unwrap_err(), "FAST POS0");
    }
    for (out, format, why) in [
        (1, 0x44, "FAST output control"),
        (0x303, 0x44, "FAST output control"),
        (3, 4, "FAST position format"),
    ] {
        assert_eq!(
            Contract::check(graph(&words), controls(out, format)).unwrap_err(),
            why
        );
    }
    let (mut point, _) = program(15, true);
    point.splice(..3, extended(false, Extra::Linked).into_iter().take(10));
    assert_eq!(
        Contract::check(graph(&point), controls_for(true)).unwrap_err(),
        "FAST POS0"
    );
    let mut split = words;
    split[3] = 0xbf850000 | (at as u32 - 2);
    assert_eq!(
        Contract::check(graph(&split), key).unwrap_err(),
        "FAST split position pair"
    );
}
