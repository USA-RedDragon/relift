use super::super::{FrozenLoad, lower_pixel_images};
use crate::lower::{Options, Stage};

fn run(code: u32, dim: u32, flags: u32, nsa: bool, mask: u32, count: u32) -> Vec<u32> {
    let mut words = vec![
        0xf40c0200, 0xfa000000, 0xf4080400, 0xfa000020, 0xbf8cc07f, 0xbe9e047e, 0xbefe0a7e,
    ];
    let regs: Vec<_> = (0..count)
        .map(|k| 12 + k * if nsa { 2 } else { 1 })
        .collect();
    for r in (4..8).chain(regs.iter().copied().skip(1)) {
        words.push(0x7e000280 | r << 17);
    }
    words.extend([0x7e1802ff, 0x0000023f]);
    if matches!(code, 1 | 14) {
        words.push(0x7e000280 | regs.last().unwrap() << 17);
    }
    let mut extra = [0u32; 3];
    let ext = if nsa { (count - 1).div_ceil(4) } else { 0 };
    for (k, r) in regs.iter().skip(1).enumerate() {
        extra[k / 4] |= r << (8 * (k % 4));
    }
    words.push(0xf0000000 | code << 18 | mask << 8 | dim << 3 | ext << 1);
    words.push(
        if matches!(code, 0 | 1 | 14) {
            0x0002040c
        } else {
            0x0082040c
        } | flags,
    );
    words.extend(&extra[..ext as usize]);
    words.extend([
        0xbf8c0000, 0xbefe041e, 0x5e100b04, 0x5e120f06, 0xf8001c0f, 0x00000908, 0xbf810000,
    ]);
    let loads = [
        FrozenLoad {
            site: 0,
            dst: 8,
            words: 8,
            offset: 0,
            guarded: false,
        },
        FrozenLoad {
            site: 1,
            dst: 16,
            words: 4,
            offset: 8,
            guarded: false,
        },
    ];
    let mut options = Options::graphics(Stage::Pixel, 2, 2);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = true;
    options.color_format = 4;
    options.combined_sampler = true;
    let spv = lower_pixel_images(
        &words,
        &options,
        &loads,
        &[[
            0,
            if matches!(code, 0 | 1 | 14) {
                u32::MAX
            } else {
                8
            },
        ]],
    )
    .unwrap_or_else(|e| panic!("structured family {code} DIM{dim} {flags:x} NSA{ext}: {e}"));
    if let Some(dir) = std::env::var_os("RELIFT_GENIMAGE_DIR") {
        let name = format!("op{code}-{dim}-{flags}-{ext}-{mask}.spv");
        let bytes: Vec<_> = spv.iter().flat_map(|word| word.to_le_bytes()).collect();
        relift_cache::write_if_changed(&std::path::Path::new(&dir).join(name), &bytes).unwrap();
    }
    spv
}

#[test]
fn structured_sample_family() {
    for code in 32..64 {
        let shadow = code & 8 != 0;
        let offset = code & 16 != 0;
        let kind = code & 7;
        let grad = matches!(kind, 2 | 3);
        let bias = matches!(kind, 5 | 6);
        let tail = matches!(kind, 1 | 3 | 4 | 6);
        for dim in [1, 2, 5] {
            if shadow && dim != 1 {
                continue;
            }
            let axes = if dim == 2 { 3 } else { 2 };
            let count = u32::from(offset)
                + u32::from(bias)
                + u32::from(shadow)
                + if grad { 2 * axes } else { 0 }
                + if dim == 1 { 2 } else { 3 }
                + u32::from(tail);
            for nsa in [false, true] {
                let spv = run(code, dim, 0, nsa, if shadow { 1 } else { 10 }, count);
                let explicit = grad || matches!(kind, 4 | 7);
                let expected = 87 + u16::from(explicit) + 2 * u16::from(shadow);
                let mut body = &spv[5..];
                let mut found = 0;
                while !body.is_empty() {
                    let (inst, rest) = body.split_at((body[0] >> 16) as usize);
                    if inst[0] as u16 == expected {
                        found += 1;
                        let flags = u32::from(bias)
                            | (u32::from(explicit && !grad) << 1)
                            | (u32::from(grad) << 2)
                            | (u32::from(offset) << 3);
                        assert_eq!(
                            inst.get(5 + usize::from(shadow)).copied().unwrap_or(0),
                            flags
                        );
                    }
                    body = rest;
                }
                assert_eq!(found, 1);
            }
        }
    }
}

#[test]
fn structured_sample_packed() {
    for mask in 1u32..=15 {
        run(32, 1, 1 << 30, false, mask, 1);
        if mask.count_ones().is_multiple_of(2) {
            run(39, 1, 1 << 31, true, mask, 2);
        }
    }
    for code in [36, 39, 40, 44, 47] {
        let n = 1 + u32::from(matches!(code, 36 | 44)) + u32::from(code >= 40);
        run(code, 1, 1 << 30, n > 1, 1, n);
    }
}

#[test]
fn structured_gather_family() {
    for code in 64..96 {
        if matches!(code & 7, 2 | 3) {
            continue;
        }
        let shadow = code & 8 != 0;
        let count = 2
            + u32::from(code & 16 != 0)
            + u32::from(shadow)
            + u32::from(matches!(code & 7, 5 | 6))
            + u32::from(matches!(code & 7, 1 | 4 | 6));
        for nsa in [false, true] {
            let spv = run(code, 1, 0, nsa, if shadow { 1 } else { 8 }, count);
            let mut body = &spv[5..];
            let mut gathers = 0;
            while !body.is_empty() {
                let (inst, rest) = body.split_at((body[0] >> 16) as usize);
                if inst[0] as u16 == 96 + u16::from(shadow) {
                    gathers += 1;
                    assert_eq!(inst.len(), if code & 16 != 0 { 8 } else { 6 });
                }
                body = rest;
            }
            assert_eq!(gathers, 1);
        }
    }
    for mask in [1, 2, 4, 8] {
        run(71, 5, 3 << 30, true, mask, 2);
    }
}

#[test]
fn structured_load_family() {
    for op in [0, 1] {
        for dim in [1, 2, 5] {
            let body: u32 = if dim == 1 { 2 } else { 3 };
            for bits in 0..4 {
                let words = if bits & 1 != 0 {
                    (body + op).div_ceil(2)
                } else {
                    body + op
                };
                for nsa in [false, true] {
                    let spv = run(op, dim, bits << 30, nsa, 9, words);
                    let mut body = &spv[5..];
                    let mut size = false;
                    let mut guard = false;
                    let mut fetched = false;
                    while !body.is_empty() {
                        let (inst, rest) = body.split_at((body[0] >> 16) as usize);
                        match inst[0] as u16 {
                            103 => size = true,
                            250 if size => guard = true,
                            95 => {
                                assert!(guard);
                                fetched = true;
                            }
                            _ => (),
                        }
                        body = rest;
                    }
                    assert!(fetched);
                }
            }
        }
    }
}

#[test]
fn structured_query_family() {
    for mask in 1..=3 {
        for nsa in [false, true] {
            let lod = run(96, 1, 0, nsa, mask, 2);
            assert!(lod.contains(&0x50069));
        }
    }
    for dim in [1, 2, 5] {
        let info = run(14, dim, 0, false, if dim == 1 { 11 } else { 15 }, 1);
        assert!(info.contains(&0x50067));
        assert!(info.contains(&0x4006a));
    }
}

#[test]
fn dim_zero_routes() {
    use crate::{Decode, Isa};

    for code in [0u32, 36, 39] {
        for mask in [0u32, 1] {
            let words = [0xf0000000 | code << 18 | mask << 8, 0x0002040c];
            let i = Isa::Ps5.decode(&words).unwrap();
            let valid = mask != 0;
            assert!(super::decode(&i).is_err());
            assert_eq!(super::decode_form(&i, true).is_ok(), valid && code == 0);
            assert_eq!(super::decode_pixel_view(&i).is_ok(), valid);
            assert_eq!(super::decode_geometry(&i).is_ok(), valid && code != 36);
        }
    }
}
