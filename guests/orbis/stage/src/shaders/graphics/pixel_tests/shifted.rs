use super::catalog;

#[test]
fn shifted_perspective_fp16() {
    let mut words = [
        0xbefc0305, 0x8f088104, 0xc8080000, 0xc8090001, 0x7e060208, 0x5e080702, 0x5e0a0503,
        0xf8001c0f, 0x0504, 0xbf810000,
    ];
    for users in [5, 6] {
        words[0] = 0xbefc0300 | users;
        let c = catalog(&words, 4, 2, 2, users).unwrap();
        let mut vcc = words;
        vcc[1] = 0x8f6a8104;
        vcc[4] = 0x7e06026a;
        catalog(&vcc, 4, 2, 2, users).unwrap();
        vcc[4] = 0x7e06026b;
        assert!(catalog(&vcc, 4, 2, 2, users).is_err());
        assert_eq!(c.entries.first_key_value().unwrap().0.requirements, 256);
        for (k, w) in [
            (1, 0x8f088107),
            (1, 0x8f048104),
            (1, 0x8f008104 | users << 16),
            (4, 0x7e060209),
            (7, 0xf800180f),
            (8, 0x0304),
        ] {
            let mut bad = words;
            bad[k] = w;
            assert!(catalog(&bad, 4, 2, 2, users).is_err());
        }
    }
}

pub(super) fn image_table(count: usize) -> Vec<u32> {
    let words = [
        0xbfa00001, 0xbefc0306, 0x8f6a8504, 0xf40c0600, 0xd4000000, 0xf4080401, 0xfa000000,
        0xbe8e047e, 0xbefe0a7e, 0xc8080000, 0xc80c0100, 0xc8090001, 0xc80d0101, 0xc8100400,
        0xc8110401, 0xbf8cc07f, 0xf4280a08, 0xfa000000, 0xbf8cc07f, 0xf0800f08, 0x01460802,
        0xbf8c3f70, 0xbefe040e, 0x5e001308, 0x5e02170a, 0xf8001c0f, 0xffff0100, 0xbf810000,
    ];
    let mut program = words.to_vec();
    if count >= 2 {
        program[23] = 0x5e001b08;
        if count == 3 {
            program[24] = 0x5e022712;
            program.splice(21..21, [0xf0800f08, 0x014c1002]);
            program.splice(5..5, [0xf40c0c00, 0xd4000040]);
        }
        let sample = program.iter().position(|&w| w == 0x01460802).unwrap() + 1;
        program.splice(sample..sample, [0xf0800f08, 0x01480c02]);
        program.splice(5..5, [0xf40c0800, 0xd4000020]);
    }
    program
}

#[test]
fn prefetched_shifted_image_table() {
    let build = |w: &[u32]| super::catalog_inputs(w, 4, [2, 2, 6, 0xc0000, 0, 2]);
    for count in 1..=3 {
        let rows = build(&image_table(count)).expect("prefetched shifted descriptor table");
        let mut c = String::new();
        rows.emit_indirect(&mut c).unwrap();
        rows.emit(&mut c).unwrap();
        assert!(c.contains(&format!(".version = 7, .load_count = {count}")));
        assert!(c.contains(".param_channels = { 19u,"));
    }
    let words = image_table(1);
    let mut conditional = words.clone();
    conditional.insert(1, 0xbf840001);
    assert!(build(&conditional).is_err());
    for (k, value) in [(0, 0xbf800000), (2, 0x8f6a8506), (3, 0xf40c0603)] {
        let mut bad = words.clone();
        bad[k] = value;
        assert!(build(&bad).is_err(), "{k}");
    }
    for k in [1, 2, 7, 8, 15, 18, 21, 22] {
        let mut bad = words.clone();
        bad[k] = 0xbfa00001;
        assert!(build(&bad).is_err(), "{k}");
    }
    for fields in [
        [2, 2, 6, 0xc0000, 0, 3],
        [2, 2, 6, 0xc0000, 0, 0x8002],
        [2, 2, 6, 0xc0000, 1, 2],
        [0x302, 0x302, 6, 0xc0000, 0, 2],
    ] {
        assert!(super::catalog_inputs(&words, 4, fields).is_err());
    }
}

pub(super) fn shifted_buffer_mrt(targets: u32) -> Vec<u32> {
    let xy = targets > 2;
    let mut words = image_table(1);
    words.drain(13..15);
    words.splice(3..7, [0xf40c0401, 0xfa000000]);
    words.insert(7, if xy { 0x5e0c0702 } else { 0x5e0c0502 });
    words.splice(15..15, [0xf42c060a, 0xd4000000]);
    words.truncate(24);
    if xy {
        for target in 0..targets {
            let flags = (u32::from(target == 0) << 12) | (u32::from(target + 1 == targets) << 11);
            words.extend([0xf800040f | flags | (target << 4), 0xffff0106]);
        }
    } else {
        words.extend([0xf800140f, 0xffff0106, 0xf8000811, 8]);
    }
    words.push(0xbf810000);
    words
}

#[test]
fn shifted_buffer_position_targets() {
    for (addr, format, n) in [(0x302, 0x44444, 5), (0x302, 0x444444, 6), (0x402, 0x14, 2)] {
        let words = shifted_buffer_mrt(n);
        let build =
            |w: &[u32], ena| super::catalog_inputs(w, format, [ena, addr, 6, 0x2c0000, 1 << 24, 1]);
        let rows = build(&words, addr).expect("shifted x8 position MRT");
        let mut c = String::new();
        rows.emit(&mut c).unwrap();
        rows.emit_indirect(&mut c).unwrap();
        assert!(c.contains(".version = 7, .load_count = 1"));
        assert!(c.contains("{ 37, 8, 0, 5, 5, 0, 0, 0, true }"));
        assert!(build(&words, 2).is_err());
        for k in [7, 12, 17, 20, 24] {
            let mut bad = words.clone();
            bad[k] = 0xbf800000;
            assert!(build(&bad, addr).is_err(), "{k}");
        }
    }
}

#[test]
fn shifted_buffer_move() {
    let build =
        |w: &[u32]| super::catalog_inputs(w, 0x44444, [0x302, 0x302, 6, 0x2c0000, 1 << 24, 1]);
    let mut words = shifted_buffer_mrt(5);
    words.insert(2, 0xbea40304);
    words[3] = 0x8f6a8524;
    build(&words).expect("shifted x8 user move");
    words[2] = 0xbea40306;
    assert!(build(&words).is_err());
    words[2] = 0xbea40381;
    assert!(build(&words).is_err());
    words[3] = 0x8f6a8504;
    build(&words).expect("shifted x8 constant move");
    words[2] = 0xbea40304;
    words.insert(8, 0xbe8e0380);
    assert!(build(&words).is_err());
}

#[test]
fn shifted_buffer_image_table() {
    let build = |w: &[u32]| super::catalog_inputs(w, 4, [2, 2, 6, 0xc0000, 0, 2]);
    let mut words = image_table(2);
    words[3] = 0xf42c0600;
    let rows = build(&words).expect("shifted x8 buffer snapshot");
    let mut c = String::new();
    rows.emit_indirect(&mut c).unwrap();
    rows.emit(&mut c).unwrap();
    assert!(c.contains(".version = 7, .load_count = 2"));
    assert!(c.contains("{ 1, 8, 0, 5, 5, 0, 0, 0, true }"));
    for (k, value) in [(3, 0xf42c0601), (3, 0xf42c0602), (4, 0xd4000002)] {
        let mut bad = words.clone();
        bad[k] = value;
        assert!(build(&bad).is_err(), "{k}");
    }
}

#[test]
fn shifted_table_reciprocal() {
    let build = |w: &[u32]| super::catalog_inputs(w, 4, [2, 2, 6, 0xc0000, 0, 2]);
    let mut words = image_table(1);
    words.insert(22, 0x7e105508);
    build(&words).expect("snapshot reciprocal");
    for mode in [0xc1000, 0xfc000, 0x8c0000] {
        assert!(super::catalog_inputs(&words, 4, [2, 2, 6, mode, 0, 2]).is_err());
    }
    words.swap(21, 22);
    assert!(build(&words).is_err());
    words.swap(21, 22);
    words[22] = 0x7e10550c;
    assert!(build(&words).is_err());
}

#[test]
fn shifted_dense_buffered_sampler() {
    let words = [
        0xbefc0305, 0x8f6a8504, 0xf4100600, 0xd4000000, 0xf4080401, 0xfa000000, 0xbe8e047e,
        0xbefe0a7e, 0xc8080000, 0xc80c0100, 0xc8090001, 0xc80d0101, 0xc8100400, 0xc8110401,
        0xbf8cc07f, 0xf4280a08, 0xfa000000, 0xbf8cc07f, 0xf0800f08, 0x01460802, 0xbf8c3f70,
        0xbefe040e, 0x5e001308, 0x5e02170a, 0xf8001c0f, 0xffff0100, 0xbf810000,
    ];
    let build = |w: &[u32]| super::catalog_inputs(w, 4, [2, 2, 5, 0xc0000, 0, 2]);
    let mut compare = words.to_vec();
    compare.splice(21..21, [0x7c021308, 0x02101508]);
    build(&compare).unwrap();
    compare.swap(20, 21);
    assert!(build(&compare).is_err());
    compare.swap(20, 21);
    compare[6] = 0xbeea047e;
    compare[23] = 0xbefe046a;
    assert!(build(&compare).is_err());
    let mut mad = words.to_vec();
    mad.splice(21..21, [0xd5410008, 0x03ca10f0]);
    build(&mad).unwrap();
    mad[22] = 0x03ca30f0;
    assert!(build(&mad).is_err());
    let rows = build(&words).unwrap();
    let mut c = String::new();
    rows.emit_indirect(&mut c).unwrap();
    rows.emit(&mut c).unwrap();
    assert!(c.contains(".version = 7, .load_count = 1"));
    assert!(c.contains(".param_channels = { 19u,"));
    for k in [1, 6, 7, 12, 14, 17, 20, 21] {
        let mut bad = words;
        bad[k] = 0xbf800000;
        assert!(build(&bad).is_err(), "{k}");
    }
}
