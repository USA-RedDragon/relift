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
        let mut pair = vcc.to_vec();
        pair.insert(2, 0xbe88046a);
        assert!(catalog(&pair, 4, 2, 2, users).is_err());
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
    let mut nop = words.clone();
    nop[0] = 0xbf800000;
    let without_hint = build(&nop).expect("NOP does not issue a descriptor read");
    let (key, (_, module)) = without_hint.entries.first_key_value().unwrap();
    let plan = &without_hint.pixel_snapshots[key];
    assert_eq!(plan.word_count(), 16);
    assert_eq!(plan.samples, [[0, 12]]);
    let mut reference = nop.clone();
    reference[0] = 0xbf800001;
    let delayed = build(&reference).expect("NOP delay changes no value");
    let (other, (_, expected)) = delayed.entries.first_key_value().unwrap();
    assert_eq!(module, expected);
    assert!(plan == &delayed.pixel_snapshots[other]);
    for (k, value) in [(2, 0x8f6a8506), (3, 0xf40c0603)] {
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
        let result = super::catalog_inputs(&words, 4, fields);
        if fields == [0x302, 0x302, 6, 0xc0000, 0, 2] {
            let c = result.expect("XY keeps both center parameters");
            let key = c.entries.keys().next().unwrap();
            assert_eq!(c.arithmetic_channels[&key.code], [19, 0, 0, 0]);
            assert_eq!(c.pixel_snapshots[key].samples, [[0, 12]]);
        } else {
            assert!(result.is_err(), "{fields:x?}");
        }
    }
}

pub(in super::super) fn shifted_buffer_mrt(targets: u32) -> Vec<u32> {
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

pub(super) fn sdwa_program(xy: bool) -> Vec<u32> {
    let mut words = shifted_buffer_mrt(if xy { 5 } else { 2 });
    let cmp = if xy { 0x7c0c4af9 } else { 0x7c0c48f9 };
    words.splice(
        22..22,
        [
            0xbea403f2, 0xbea503f0, 0x08144af9, 0x86860624, cmp, 0x86860025, 0x021614ff, 0x3e800000,
        ],
    );
    words
}

#[test]
fn shifted_sdwa_snapshot() {
    let build =
        |w: &[u32]| super::catalog_inputs(w, 0x44444, [0x302, 0x302, 6, 0x2c0000, 1 << 24, 1]);
    let words = sdwa_program(true);
    use relift_gpu_amdgpu::{Decode, Isa};
    let select = Isa::Ps5.decode(&words[28..]).unwrap();
    assert_eq!(select.words(), 2);
    assert_eq!(select.field("LITERAL"), Some(0x3e800000));
    assert!(Isa::Ps5.decode(&words[28..29]).is_err());
    let next = Isa::Ps5.decode(&words[28 + select.words()..]).unwrap();
    assert_eq!(next.name(), "V_CVT_PKRTZ_F16_F32");
    let rows = build(&words).expect("shifted SDWA subtraction and comparison");
    let mut raw = words.clone();
    raw[29] = 0xff812345;
    let literal = build(&raw).expect("raw CNDMASK literal");
    let (_, (_, module)) = literal.entries.first_key_value().unwrap();
    assert!(module.contains(&raw[29]));
    raw[28] = 0x0216feff;
    assert!(build(&raw).is_err());
    let (_, (_, spv)) = rows.entries.first_key_value().unwrap();
    let mut ops = Vec::new();
    let mut k = 5;
    while k < spv.len() {
        ops.push(spv[k] as u16);
        k += (spv[k] >> 16) as usize;
    }
    assert!(ops.contains(&131) && ops.contains(&190));
    let mut inline = words.clone();
    inline[25] = 0x868606f2;
    build(&inline).expect("inline minus SGPR");
    let mut vector = words.clone();
    vector[24] = 0x081412f9;
    vector[25] = 0x068606f0;
    vector[26] = 0x7c0de0f9;
    vector[27] = 0x8606000a;
    build(&vector).expect("independent SDWA source banks");
    for (k, src) in [
        (25, 0x868606ff),
        (27, 0x8686006a),
        (27, 0x8686006b),
        (27, 0x8606000c),
        (27, 0x8686000e),
        (27, 0x86869025),
    ] {
        let mut bad = words.clone();
        bad[k] = src;
        assert!(build(&bad).is_err(), "operand {k} {src:x}");
    }
    let mut pending = words.clone();
    let wait = pending.remove(20);
    pending.insert(25, wait);
    assert!(build(&pending).is_err());
    let mut missing = words.clone();
    missing.drain(26..28);
    assert!(build(&missing).is_err());
    let mut alias = words.clone();
    alias[5] = 0xbeea047e;
    alias[21] = 0xbefe046a;
    let restore = alias.remove(21);
    alias.insert(27, restore);
    let check = |w: &[u32]| {
        let program = Isa::Ps5.decode_all(w).unwrap();
        super::super::pixel::buffered::prove(&program, 6, 1, 0x302, 0x44444, false, None)
    };
    let conflict = "buffered compare aliases saved EXEC or pending VCC";
    assert_eq!(check(&alias).unwrap_err(), conflict);
    let mut scalar = words.clone();
    scalar.splice(26..26, [0xf4001a80, 0xfa000000]);
    assert_eq!(check(&scalar).unwrap_err(), conflict);
    for k in [25, 27] {
        for bit in 8..32 {
            let mut bad = words.clone();
            bad[k] ^= 1 << bit;
            let result = build(&bad);
            match (k, bit) {
                (25, 13..=15) => {
                    let c = result.unwrap_or_else(|e| panic!("SDWA modifier bit {bit}: {e}"));
                    let key = c.entries.keys().next().unwrap();
                    assert_eq!(c.sampled_masks[key], 0xfffff);
                    assert!(super::sampled_opcode(&c, 131) && super::sampled_opcode(&c, 190));
                    assert_ne!(super::sampled_words(&c), spv.as_slice());
                    if bit == 13 {
                        let launch = |w: &[u32], mode| {
                            super::sampled_catalog(w, 0x44444, [0x302, 0x302, 6, mode, 1 << 24, 1])
                        };
                        let off = launch(&bad, 0xc0000).expect("SDWA CLAMP without DX10");
                        for (rows, clamp) in [(&off, 1), (&c, 2)] {
                            let mut text = String::new();
                            rows.emit(&mut text).unwrap();
                            assert!(text.contains(&format!(".dx10_clamp_key = {clamp}")));
                        }
                        assert_ne!(super::sampled_words(&off), super::sampled_words(&c));
                        bad[25] = 0x86862626;
                        let why = launch(&bad, 0x2c0000).err().expect("undefined s38");
                        assert!(why.contains("undefined or wave-dependent operand"), "{why}");
                    } else {
                        assert!(super::sampled_words(&c).contains(&0x7eff_ffff));
                    }
                }
                (25 | 27, 20 | 21 | 28 | 29) | (27, 17 | 18 | 25 | 26) => {
                    let c = result.unwrap_or_else(|e| panic!("control {k} bit {bit}: {e}"));
                    assert!(super::sampled_opcode(&c, 131) && super::sampled_opcode(&c, 190));
                    assert_ne!(
                        super::sampled_words(&c),
                        spv.as_slice(),
                        "control {k} bit {bit}"
                    );
                }
                (27, 8..=14) => {
                    let c = result.expect("SD=0 still writes VCC irrespective of SDST");
                    assert!(super::sampled_opcode(&c, 190));
                    let mut fixed = words.clone();
                    fixed[27] ^= 1 << 8;
                    assert_eq!(
                        super::sampled_words(&c),
                        super::sampled_words(&build(&fixed).unwrap())
                    );
                }
                _ => assert!(result.is_err(), "control {k} bit {bit}"),
            }
        }
    }
}

pub(super) fn sdwa_class_program(xy: bool) -> Vec<u32> {
    let mut words = sdwa_program(xy);
    words[24] = 0x081448f9;
    words[25] = 0x86860625;
    words.splice(28..30, [0x7e1a02ff, 0x3e800000, 0x021614f9, 0x2606060d]);
    let mask = if xy { 0x10 } else { 0x20 };
    words.splice(
        26..28,
        [0x7e1802ff, 1, 0xbea603ff, mask, 0x7d104cf9, 0x8636000c],
    );
    words
}

#[test]
fn shifted_sdwa_class() {
    let build =
        |w: &[u32]| super::catalog_inputs(w, 0x44444, [0x302, 0x302, 6, 0x2c0000, 1 << 24, 1]);
    let words = sdwa_class_program(true);
    let mut neq = words.clone();
    neq[30] = 0x7c1a4af9;
    neq[31] = 0x86860024;
    for (name, at, program) in [
        ("cnd", 35, &words),
        ("class", 31, &words),
        ("neq", 31, &neq),
    ] {
        super::sampled_mutations::check(name, build(program));
        for bit in 8..32 {
            let mut bad = program.clone();
            bad[at] ^= 1 << bit;
            super::sampled_mutations::check(&format!("{name}-{bit}"), build(&bad));
        }
    }
    for op in [0x7d10d4f9, 0x7d104ef9] {
        let mut bad = words.clone();
        bad[30] = op;
        super::sampled_mutations::check(&format!("class-{op:08x}"), build(&bad));
    }
}

#[test]
fn shifted_mac_vcc_high() {
    let build =
        |w: &[u32]| super::catalog_inputs(w, 0x44444, [0x302, 0x302, 6, 0x2c0000, 1 << 24, 1]);
    let mut words = shifted_buffer_mrt(5);
    words.splice(22..22, [0xf4041a81, 0xfa000000, 0xbf8cc07f, 0x3e14106b]);
    build(&words).expect("waited MAC high word");
    let refuse = |w: &[u32], reason: &str| {
        assert_eq!(build(w).err().as_deref(), Some(reason));
    };
    let unavailable = "buffered scalar not ready";
    let mut low = words.clone();
    low[22] = 0xf4001a81;
    refuse(&low, unavailable);
    let mut stale = words.clone();
    stale.splice(25..25, [0x7c0c12f9, 0x06060008]);
    refuse(&stale, unavailable);
    stale[26] = 0x0686006b;
    refuse(&stale, "pixel SDWA compare aliases VCC");
    let mut pending = words.clone();
    pending.splice(25..25, [0xf4001ac1, 0xfa000004, 0xbf8cc17f]);
    pending.insert(29, 0xbf8cc07f);
    refuse(&pending, unavailable);
    pending[27] = 0xbf8cc07f;
    build(&pending).expect("waited replacement before MAC");
    words[25] = 0x7c02126b;
    refuse(&words, "pixel vector unavailable scalar");
    for src in [108, 109] {
        words[25] = 0x3e141000 | src;
        refuse(&words, unavailable);
    }
}

#[test]
fn shifted_waited_vcc_high() {
    let build =
        |w: &[u32]| super::catalog_inputs(w, 0x44444, [0x302, 0x302, 6, 0x2c0000, 1 << 24, 1]);
    let mut words = shifted_buffer_mrt(5);
    words.splice(
        22..22,
        [0xf4041a81, 0xfa000000, 0xbf8cc07f, 0xd541000a, 0x0426106b],
    );
    build(&words).expect("waited VCC high word");
    let refuse = |w: &[u32]| {
        assert_eq!(
            build(w).err().as_deref(),
            Some("pixel vector unavailable scalar")
        );
    };
    let mut low = words.clone();
    low[22] = 0xf4001a81;
    refuse(&low);
    let mut clobber = words.clone();
    clobber.splice(25..25, [0x7c0c12f9, 0x06060008]);
    refuse(&clobber);
    let mut pending = words.clone();
    pending.splice(25..25, [0xf4001ac1, 0xfa000004, 0xbf8cc17f]);
    pending.insert(30, 0xbf8cc07f);
    refuse(&pending);
    pending[27] = 0xbf8cc07f;
    build(&pending).expect("waited one-word replacement");
    words[26] = 0x0426106c;
    refuse(&words);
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
    let fixed = build(&words).expect("inline one shifted by five supplies a constant byte offset");
    let key = fixed.entries.first_key_value().unwrap().0;
    let plan = &fixed.pixel_snapshots[key];
    assert_eq!(plan.word_count(), 20);
    assert_eq!(plan.samples, [[12, 8]]);
    let mut text = String::new();
    fixed.emit(&mut text).unwrap();
    assert!(text.contains(".pixel_eval = pixel_eval0"));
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
fn packed_parameter_center() {
    let mut words = image_table(1);
    let insert = [
        0xd742000d, 0x00020002, 0xd75a400c, 0x04360202, 0xd742000d, 0x00020102, 0xd75a000c,
        0x04360302,
    ];
    words.splice(15..15, insert);
    let build = |w: &[u32], mode| super::catalog_inputs(w, 4, [2, 2, 6, mode, 0, 3]);
    let rows = build(&words, 0x2c0000).expect("packed center pair");
    let mut out = String::new();
    rows.emit(&mut out).unwrap();
    assert!(out.contains(".packed_inputs = 48u"));
    assert!(out.contains(".param_channels = { 275u,"));
    for mode in [0xc0000, 0x2c1000, 0xac0000] {
        assert!(build(&words, mode).is_err());
    }
    for (k, bit) in [
        (15, 1 << 14),
        (15, 1 << 8),
        (16, 1 << 9),
        (17, 1 << 15),
        (18, 1 << 8),
        (18, 1 << 6),
        (18, 1 << 18),
        (18, 1 << 27),
        (18, 1 << 29),
    ] {
        let mut bad = words.clone();
        bad[k] ^= bit;
        assert!(build(&bad, 0x2c0000).is_err(), "{k} {bit}");
    }
    let mut alias = words.clone();
    alias[17] = 0xd75a400d;
    build(&alias, 0x2c0000).unwrap();
    let mut partial = words.clone();
    partial.insert(19, 0x7e1c030c);
    assert_eq!(
        build(&partial, 0x2c0000).err().as_deref(),
        Some("pixel partial VGPR")
    );
    words.insert(23, 0x7e1c030c);
    build(&words, 0x2c0000).unwrap();
}

pub(super) fn shifted_vcc_program(xy: bool) -> Vec<u32> {
    let mut words = sdwa_program(xy);
    let shift = words.remove(2);
    words.splice(14..14, [0x7c020702, 0x02180702, shift]);
    words
}

#[test]
fn shifted_vcc_reuse() {
    let build =
        |w: &[u32]| super::catalog_inputs(w, 0x44444, [0x302, 0x302, 6, 0x2c0000, 1 << 24, 1]);
    let words = shifted_vcc_program(true);
    let rows = build(&words).expect("buffered scalar reuse of VCC_LO");
    let mut c = String::new();
    rows.emit(&mut c).unwrap();
    assert!(c.contains("{ 37, 8, 0, 5, 5, 0, 0, 0, true }"));
    let mut stale = words.clone();
    stale.insert(17, words[15]);
    assert_eq!(
        build(&stale).err().as_deref(),
        Some("pixel V_CNDMASK_B32 requires VOP2 or DWORD SDWA and defined VCC")
    );
    let mut fresh = words.clone();
    fresh.splice(19..19, [words[14], words[15]]);
    build(&fresh).unwrap();
    for bad in [0x8f6b8504, 0x8f6a856b, 0x8f6a850e, 0x8f6aa004, 0x8f0e8504] {
        let mut w = words.clone();
        w[16] = bad;
        if bad == 0x8f6aa004 {
            let shifted = build(&w).expect("inline shift 32 wraps to zero");
            let mut text = String::new();
            shifted.emit(&mut text).unwrap();
            assert!(text.contains("read_word(data, 5u"));
            assert!(text.contains("v2147483648 = 32ULL"));
            assert!(text.contains("v5 << (v2147483648 & 31)"));
        } else {
            assert!(build(&w).is_err(), "{bad:x}");
        }
    }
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

#[test]
fn center_constant_sampler() {
    let mut words = super::CENTER_INLINE;
    words[1] = 0xbefc0306;
    let build = |p: &[u32]| super::catalog_inputs(p, 4, [2, 2, 6, 0x2c0000, 1 << 24, 1]);
    let rows = build(&words).expect("center implicit constant sampler");
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(spv.iter().filter(|&&w| w == 0x50057).count(), 1);
    assert_eq!(rows.arithmetic_channels[&key.code], [3, 0, 0, 0]);
    let mut data = String::new();
    rows.emit(&mut data).unwrap();
    rows.emit_indirect(&mut data).unwrap();
    assert!(data.contains(".version = 7, .load_count = 1"));
    assert!(data.contains(".constant_sampler = true"));
    assert!(data.contains(".inline_sampler = { 18u, 16773120u, 72351744u, 0u }"));
    println!("CENTER_BEGIN\n{data}CENTER_END");
    for width in [0, 32] {
        let mut boundary = words;
        boundary[3] = 0x7fff1234;
        boundary[4] = 0xb0088001;
        boundary[5] = 0x92098c80 | width;
        let rows = build(&boundary).unwrap();
        let plan = rows.pixel_snapshots.values().next().unwrap();
        assert_eq!(plan.inline, [[0xffff8001, 0, 0x7fff1234, 0]]);
    }
    let reject = |p: &[u32], why: &str| assert_eq!(build(p).err().as_deref(), Some(why));
    let mut unknown = words;
    unknown[4] = 0xbf800000;
    reject(&unknown, "center constant sampler unknown word");
    let mut no_wqm = words;
    no_wqm[9] = 0xbf800000;
    reject(&no_wqm, "center constant sampler requires WQM");
    let mut inline = words.to_vec();
    inline.splice(2..4, [0xbe8a0481]);
    let pair = [2147483651, 2147483655, 2147483649, 2147483650];
    let out = super::computed_words(&build(&inline).unwrap(), pair);
    assert!(out.contains("v2147483648 = 1ULL"));
    assert!(out.contains("v2147483650 = v2147483648 >> 32"));
    let mut high = words;
    high[3] |= 1 << 31;
    let out = super::computed_words(&build(&high).unwrap(), pair);
    assert!(out.contains("v2147483648 = 2219835392ULL"));
    assert!(out.contains("v2147483650 = v2147483648 >> 32"));
    for (op, slot, id, expr) in [
        (0xbe880300, 0, 1, ".pixel_eval = pixel_eval"),
        (0xb0080013, 0, 2147483656, "v2147483656 = 19ULL"),
        (
            0x92098c80,
            1,
            2147483659,
            "((1ULL << (v2147483656 & 31)) - 1) << (v2147483657 & 31)",
        ),
        (0x8f0a8100, 2, 2147483658, "v1 << (v2147483656 & 31)"),
    ] {
        let mut overwrite = words.to_vec();
        overwrite.insert(6, op);
        let mut ids = pair;
        ids[slot] = id;
        let out = super::computed_words(&build(&overwrite).unwrap(), ids);
        assert!(out.contains(expr), "{op:x}");
    }
    let mut load = words.to_vec();
    load.splice(6..6, [0xf40002c0, 0xfa000000]);
    let mut ids = pair;
    ids[3] = 33;
    let c = build(&load).expect("word three comes from first waited load");
    super::computed_words(&c, ids);
    assert_eq!(c.pixel_snapshots.values().next().unwrap().loads.len(), 2);
}
