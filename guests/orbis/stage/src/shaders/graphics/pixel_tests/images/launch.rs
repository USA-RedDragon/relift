use super::{CENTER, capture, catalog_inputs};

fn shader(op: u32, args: &[u32], kill: bool) -> Vec<u32> {
    let mut code = CENTER[..5].to_vec();
    code.extend_from_slice(&CENTER[6..8]);
    if kill {
        code.extend([0x7c0804ff, 0x41700000, 0x8a9e6a1e]);
    }
    for (r, value) in args.iter().enumerate() {
        code.extend([0x7e0002ff | ((r as u32 + 10) << 17), *value]);
    }
    let source = match op {
        0xf0000f08 | 0xf0000f10 | 0xf0000f28 => 0x0002040a,
        0xf1800108 => 0x00820402,
        _ => 0x0082040a,
    };
    code.extend([op, source]);
    code.extend_from_slice(&CENTER[14..]);
    if matches!(op, 0xf0bc0108 | 0xf1800108) {
        let end = code.len() - 3;
        code[end - 2..end].copy_from_slice(&[0x5e100904, 0x5e120904]);
    }
    code
}

#[test]
fn image_launch_position() {
    let q = 0.3125f32.to_bits();
    let one = 1.0f32.to_bits();
    let launch = |p: &[u32]| catalog_inputs(p, 4, [0x302, 0x302, 2, 0xc0000, 0, 0]);
    for (id, op, args) in [
        (0, 0xf09c0f28, &[q, q, one][..]),
        (1, 0xf0900f10, &[q, q, 0.75f32.to_bits(), 0]),
        (2, 0xf0800f00, &[q]),
        (
            3,
            0xf0900f18,
            &[1.5f32.to_bits(), 1.5f32.to_bits(), one, one],
        ),
        (4, 0xf0880f08, &[q, 0, 0, q, q, q]),
        (5, 0xf0000f08, &[2, 2]),
        (6, 0xf0000f10, &[2, 2, 1]),
        (7, 0xf0000f28, &[2, 2, 1]),
        (8, 0xf0bc0108, &[q, q, q]),
        (9, 0xf1800108, &[]),
        (10, 0xf1000128, &[q, q, one]),
        (11, 0xf0840f10, &[q, q, 0.75f32.to_bits(), one]),
    ] {
        for kill in [false, true] {
            let code = shader(op, args, kill);
            let c = launch(&code).expect("position image with frozen view");
            let (key, (_, spv)) = c.entries.first_key_value().unwrap();
            assert_eq!(key.requirements & 16384 != 0, kill);
            let sampler = if (5..=7).contains(&id) { u32::MAX } else { 8 };
            assert_eq!(c.pixel_snapshots[key].samples, [[0, sampler]]);
            let mut text = String::new();
            c.emit(&mut text).unwrap();
            c.emit_indirect(&mut text).unwrap();
            assert!(text.contains(&format!(".dimension = {}", op >> 3 & 7)));
            capture(2700 + id * 2 + u32::from(kill), spv, &text);
        }
    }
    for op in [0xf09c0f20, 0xf09c0f30, 0xf0800f18, 0xf09c1f28, 0xf0bc0128] {
        assert!(launch(&shader(op, &[q, q, one, one], true)).is_err());
    }
    assert!(launch(&shader(0xf09c0f28, &[q, q], true)).is_err());
}

#[test]
fn image_launch_mixed() {
    for addr in [0x302, 0x320] {
        let run = |p: &[u32], n| catalog_inputs(p, 4, [addr, addr, 2, 0xc0000, 0, n]);
        let mut words = [
            &CENTER[..8],
            &[0x7c0804ff, 0x41700000, 0x8a9e6a1e],
            &[0xc8080000, 0xc80e0402, 0xc8090001, 0x7e0802f2],
            &[0xf09c0f28, 0x00820402],
            &CENTER[14..],
        ]
        .concat();
        let c = run(&words, 2).expect("array with mixed interpolated and flat coordinates");
        let (key, _) = c.entries.first_key_value().unwrap();
        assert_eq!(c.pixel_snapshots[key].flat_params, 2);
        assert_ne!(key.requirements & 16384, 0);
        assert!(run(&words, 1).is_err());
        assert!(run(&words, 3).is_err());
        let mut narrow = words.clone();
        narrow[6] = 0xbe9e037e;
        narrow[7] = 0xbefe097e;
        narrow[10] = 0x8a1e6a1e;
        narrow[18] = 0xbefe031e;
        assert!(run(&narrow, 0x8002).is_err_and(|e| e.contains("Wave32 extended image")));
        words[12] = 0xc80e0002;
        assert!(run(&words, 2).is_err());
    }
}

#[test]
fn image_launch_dense() {
    for count in [9, 31] {
        let mut p = CENTER[..8].to_vec();
        p.extend([0xc8080000, 0xc8090001, 0xc80c0400, 0xc80d0401]);
        for a in 2..count {
            p.extend([0xc8100000 | a << 10, 0xc8110001 | a << 10, 0x06060704]);
        }
        p.extend([0x7e0802f2, 0xf09c0f28, 0x00820402]);
        p.extend_from_slice(&CENTER[14..]);
        let run = |n| catalog_inputs(&p, 4, [2, 2, 2, 0xc0000, 0, n]);
        let c = run(count).expect("dense four-word link with array view");
        let (key, _) = c.entries.first_key_value().unwrap();
        assert_eq!(key.requirements >> 19 & 31, count);
        let channels = c.arithmetic_channels[&key.code];
        for a in 0..32 {
            let mask = channels[a / 8] >> (4 * (a % 8)) & 15;
            assert_eq!(mask, u32::from(a < count as usize));
        }
        assert!(run(count - 1).is_err());
        assert!(run(count + 1).is_err());
    }
}

#[test]
fn image_launch_extended_loop() {
    let mut words = [0xf4100800, 0xfa000040, 0xbf8cc07f].repeat(8);
    words.extend_from_slice(&CENTER[..5]);
    words.extend_from_slice(&CENTER[6..8]);
    words.extend([0x7e1402f0, 0x7e1602f0, 0x7e1802f2, 0xbe86_0385]);
    words.extend([0xf09c0f28, 0x0082040a, 0xbf8c0000]);
    words.extend([0x0604_04f2, 0x8086_8106, 0xbf07_8206, 0xbf85_fff9]);
    words.extend_from_slice(&CENTER[15..]);
    let launch = |p: &[u32]| catalog_inputs(p, 4, [0x302, 0x302, 2, 0xc0000, 0, 0]);
    let c = launch(&words).expect("array loop with immutable extended binding");
    let mut text = String::new();
    c.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".version = 8, .shadow_words = 140, .load_count = 1"));
    assert!(text.contains(".image_sgpr = 128, .dimension = 5"));
    let step = words.iter_mut().find(|w| **w == 0x8086_8106).unwrap();
    *step = 0x8086_8006;
    assert!(launch(&words).is_err_and(|e| e.contains("progress")));
}
