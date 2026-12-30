use super::{CENTER_INLINE, catalog_inputs};

fn level_zero() -> Vec<u32> {
    let mut p = CENTER_INLINE.to_vec();
    p[6] = 0xf4100400;
    p[15] = 0xf09c0f08;
    p.splice(17..17, [0xf09c0f08, 0x00461002]);
    p[22] = 0x5e022710;
    p[20] = 0x7e104f08;
    p[21] = 0x5e001b08;
    p.insert(21, 0x7e104b08);
    p.drain(8..10);
    p.splice(
        2..2,
        [
            0xf4040100, 0xfa000000, 0xbf8cc07f, 0xf4080302, 0xfa000000, 0xbf8cc07f, 0x7e10540c,
        ],
    );
    p
}

fn single_descriptor() -> Vec<u32> {
    vec![
        0xbfa00001, 0xbefc0302, 0xf4040100, 0xfa000000, 0xbf8cc07f, 0xf40c0402, 0xfa000020,
        0xbe8a03ff, 0x04500000, 0xbe8b0380, 0xb0080012, 0x92098c8c, 0xc8080000, 0xc80c0100,
        0xc8090001, 0xc80d0101, 0xbf8cc07f, 0xf09c0f08, 0x00440c02, 0xbf8c3f70, 0x5e001b0c,
        0x5e021f0e, 0xf8001c0f, 0xffff0100, 0xbf810000,
    ]
}

#[test]
fn level_zero_single_descriptor() {
    let words = single_descriptor();
    let build = |p: &[u32]| catalog_inputs(p, 4, [2, 2, 2, 0xc0000, 0, 1]);
    let rows = build(&words).expect("one waited descriptor and exact sampler moves");
    let mut data = String::new();
    rows.emit(&mut data).unwrap();
    rows.emit_indirect(&mut data).unwrap();
    assert!(data.contains(".version = 7, .load_count = 1"));
    assert!(data.contains(".image_sgpr = 2,"));
    assert!(data.contains(".inline_sampler = { 18u, 16773120u, 72351744u, 0u }"));
    assert!(data.contains(".constant_sampler = true"));
    println!("SINGLE_BEGIN\n{data}SINGLE_END");
    for (k, op) in [
        (4, 0xbf800000),
        (5, 0xf4080402),
        (9, 0xbe8b0300),
        (9, 0xbe8b0310),
        (9, 0xbe900380),
        (9, 0xbeea0380),
        (16, 0xbf800000),
        (19, 0xbf800000),
    ] {
        let mut bad = words.clone();
        bad[k] = op;
        if (k, op) == (9, 0xbe8b0300) {
            let user = build(&bad).expect("sampler word three from s0");
            super::computed_words(&user, [2147483649, 2147483653, 2147483648, 1]);
        } else {
            assert!(build(&bad).is_err(), "accepted mutation {k} {op:x}");
        }
    }
    for (at, op, reason) in [
        (1, 0xbe820380, "buffered pixel S_MOV_B32"),
        (5, 0xbe840380, "unavailable scalar S_LOAD_DWORDX8 root"),
        (5, 0xbe850300, "split source S_LOAD_DWORDX8 root"),
        (17, 0xbe900380, "unavailable scalar image"),
        (17, 0xbe910300, "split source image"),
        (17, 0xbe8a0300, "level-zero sampler provenance"),
    ] {
        let mut bad = words.clone();
        bad.insert(at, op);
        if (at, op) == (17, 0xbe8a0300) {
            let user = build(&bad).expect("sampler word two replaced by s0");
            super::computed_words(&user, [2147483650, 2147483654, 1, 2147483649]);
        } else {
            let error = build(&bad).err().expect("stale scalar provenance");
            assert!(error.contains(reason), "{error}");
        }
    }
    let mut copied = words;
    copied.splice(17..17, [0xbe8c0310, 0x7e10020c]);
    build(&copied).expect("waited scalar copy used only as data");
}

#[test]
fn level_zero_literal_multiplier() {
    let build = |at, op| {
        let mut words = single_descriptor();
        words.splice(at..at, [op, 0x3f800000]);
        catalog_inputs(&words, 4, [2, 2, 2, 0xc0000, 0, 1])
    };
    let rows = build(17, 0x40040502).expect("literal MADMK on completed center arguments");
    let mut data = String::new();
    rows.emit(&mut data).unwrap();
    rows.emit_indirect(&mut data).unwrap();
    println!("MADMK_BEGIN\n{data}MADMK_END");
    for (at, op) in [
        (14, 0x40040502),
        (17, 0x40040507),
        (19, 0x4004050c),
        (19, 0x40180502),
    ] {
        assert!(build(at, op).is_err());
    }
}

#[test]
fn level_zero_image_pair() {
    let words = level_zero();
    let rows = catalog_inputs(&words, 4, [2, 2, 2, 0xc0000, 0, 1]).expect("level-zero pair");
    let mut data = String::new();
    rows.emit(&mut data).unwrap();
    rows.emit_indirect(&mut data).unwrap();
    assert!(data.contains(".version = 7, .load_count = 2"));
    assert!(data.contains(".image_sgpr = 6,"));
    assert!(data.contains(".image_sgpr = 14,"));
    assert_eq!(data.matches(".constant_sampler = true").count(), 2);
    println!("CENTER_BEGIN_0\n{data}CENTER_END_0");
}

#[test]
fn level_zero_controls_and_dependencies() {
    let build = |p: &[u32]| catalog_inputs(p, 4, [2, 2, 2, 0xc0000, 0, 1]);
    let words = level_zero();
    for (at, op) in [
        (7, 0xbf800000),
        (12, 0x92098c04),
        (19, 0xbf800000),
        (20, 0xf09c0f10),
        (20, 0xf09c0008),
        (20, 0xf09c0108),
        (23, 0x00661002),
        (24, 0xbf8c3f71),
    ] {
        let mut bad = words.clone();
        bad[at] = op;
        assert!(build(&bad).is_err(), "accepted mutation {at}");
    }
    let mut split = words.clone();
    split.insert(20, 0xb0100001);
    assert!(build(&split).is_err());
    let mut negative = words.clone();
    negative[10] |= 1 << 31;
    assert_eq!(
        build(&negative).err().as_deref(),
        Some("level-zero sampler literal high bit")
    );
    for s in 8..12 {
        let mut read = words.clone();
        read.insert(13, 0x7e125400 | s);
        assert!(build(&read).is_err(), "consumed sampler s{s}");
    }
    let mut root = words.clone();
    root[13] |= 5;
    assert!(build(&root).is_err_and(|e| e.contains("S_LOAD_DWORDX16 root")));
    let mut overwritten = words.clone();
    overwritten.splice(20..20, [0xf4040200, 0xfa000000, 0xbf8cc07f]);
    assert!(build(&overwritten).is_err_and(|e| e.contains("sampler provenance")));
    let mut partial = words.clone();
    partial.drain(9..11);
    assert!(build(&partial).is_err_and(|e| e.contains("sampler provenance")));
    let mut shared = words.clone();
    shared[23] = 0x00441002;
    shared.insert(22, 0xb0080092);
    let mut slots = String::new();
    build(&shared).unwrap().emit_indirect(&mut slots).unwrap();
    let mut rows = slots.lines().filter(|s| s.contains(".image_sgpr"));
    for first in [18, 146] {
        let row = rows.next().unwrap();
        assert!(row.contains(".image_sgpr = 6,"));
        assert!(row.contains(&format!(
            ".inline_sampler = {{ {first}u, 16773120u, 72351744u, 0u }}"
        )));
    }
    assert!(rows.next().is_none());
    let mut changed = words;
    changed[11] = 0xb0080092;
    let mut data = String::new();
    build(&changed).unwrap().emit_indirect(&mut data).unwrap();
    assert_eq!(data.matches(".inline_sampler = { 146u,").count(), 2);
}

#[test]
fn z_constant_sampler_logexp() {
    let mut words = super::shifted::shifted_buffer_mrt(2);
    words.splice(13..15, [0x92aaac8c, 0xbea804ff, 18]);
    let build = |at, ops: &[u32], mode| {
        let mut code = words.clone();
        code.splice(at..at, ops.iter().copied());
        catalog_inputs(&code, 0x14, [0x402, 0x402, 6, mode, 1 << 24, 1])
    };
    for mode in [0xc0000, 0x2c0000] {
        for ops in [&[0x7e104b08][..], &[0x7e104f08], &[0x7e104f08, 0x7e104b08]] {
            let rows = build(22, ops, mode).expect("constant Z snapshot LOG/EXP");
            let mut data = String::new();
            rows.emit(&mut data).unwrap();
            rows.emit_indirect(&mut data).unwrap();
            assert_eq!(data.matches(".logexp_abi = 1").count(), 1);
            assert!(data.contains(".constant_sampler = true"));
        }
    }
    for mode in [0x2c1000, 0x2d0000, 0x2e0000, 0x2f0000, 0xac0000] {
        assert_eq!(
            build(22, &[0x7e104b08], mode).err().as_deref(),
            Some("pixel V_EXP_F32 requires FLOAT_MODE=192 IEEE=0")
        );
    }
    for (at, ops, reason) in [
        (21, &[0x7e104b08][..], "pixel sample not ready"),
        (21, &[0x7e104b02], "pixel vector overwrites pending sample"),
        (22, &[0x7e104f2c], "pixel undefined VGPR on incoming edge"),
        (22, &[0x7e104a04], "pixel V_EXP_F32 requires VGPR"),
        (22, &[0x7e104ef2], "pixel V_LOG_F32 requires VGPR"),
        (22, &[0x7e104aff, 0], "VOP1_INST_LITERAL"),
        (22, &[0xd5a50008, 0x00000108], "ENC_VOP3"),
        (22, &[0xd5a58108, 0x20000108], "ENC_VOP3"),
        (22, &[0x7e104ae9, 0xfac68808], "VOP1_VOP_DPP8"),
        (22, &[0x7e104af9, 0x00060608], "VOP1_VOP_SDWA"),
        (22, &[0x7e104ef9, 0x00160608], "VOP1_VOP_SDWA"),
        (22, &[0x7e104af9, 0x00062608], "VOP1_VOP_SDWA"),
        (22, &[0x7e104af9, 0x00064608], "VOP1_VOP_SDWA"),
    ] {
        if at == 22 && ops == [0x7e104ae9, 0xfac68808] {
            let quad = build(at, ops, 0x2c0000).expect("identity DPP8 EXP after wait");
            assert!(super::sampled_opcode(&quad, 365));
            let out =
                super::computed_words(&quad, [2147483658, 2147483659, 2147483655, 2147483656]);
            assert!(out.contains(".logexp_abi = 1"));
            continue;
        }
        let err = build(at, ops, 0x2c0000).err().expect("unsupported LOG/EXP");
        assert!(err.contains(reason), "{ops:x?}: {err}");
    }
}

#[test]
fn z_snapshot_rsq_table() {
    let mut words = super::shifted::shifted_buffer_mrt(2);
    words.splice(13..15, [0x92aaac8c, 0xbea804ff, 18]);
    let build = |at, ops: &[u32], mode, control| {
        let mut code = words.clone();
        code.splice(at..at, ops.iter().copied());
        catalog_inputs(&code, 0x14, [0x402, 0x402, 6, mode, 1 << 24, control])
    };
    for ops in [
        &[0x7e105d08][..],
        &[0x7e104f08, 0x7e104b08, 0x7e105d08],
        &[0x7e105d08, 0x7e104b08],
    ] {
        let catalog = build(22, ops, 0x2c0000, 1).expect("Z snapshot RSQ");
        let mut data = String::new();
        catalog.emit(&mut data).unwrap();
        assert_eq!(data.matches(".logexp_abi = 2").count(), 1);
        assert!(!data.contains(".logexp_abi = 1"));
    }
    for (at, ops) in [
        (21, &[0x7e105d08][..]),
        (21, &[0x7e105d02]),
        (22, &[0x7e105d2c]),
        (22, &[0x7e105c04]),
        (22, &[0x7e105cff, 0]),
        (22, &[0xd5ae0008, 0x00000108]),
        (22, &[0x7e105cf9, 0x00060608]),
    ] {
        assert!(build(at, ops, 0x2c0000, 1).is_err(), "{ops:x?}");
    }
    for (mode, control) in [(0x2c0000, 0x8001), (0xac0000, 1), (0x2f0000, 1)] {
        assert!(build(22, &[0x7e105d08], mode, control).is_err());
    }
}

#[test]
fn z_snapshot_literal_mad() {
    let mut words = super::shifted::shifted_buffer_mrt(2);
    words.splice(13..15, [0x92aaac8c, 0xbea804ff, 18]);
    let build = |at, src: u32, mode| {
        let mut code = words.clone();
        let mad = [0xd5418008, src | 255 << 9 | 255 << 18, 0x3e801234];
        code.splice(at..at, mad);
        catalog_inputs(&code, 0x14, [0x402, 0x402, 6, mode, 1 << 24, 1])
    };
    for bit in [0, 1] {
        let rows = build(22, 264, 0xc0000 | bit << 21).expect("snapshot literal MAD");
        let mut data = String::new();
        rows.emit(&mut data).unwrap();
        assert!(data.contains(&format!(".dx10_clamp_key = {}", bit + 1)));
    }
    assert_eq!(
        build(21, 264, 0x2c0000).err().as_deref(),
        Some("pixel sample not ready")
    );
    assert_eq!(
        build(22, 300, 0x2c0000).err().as_deref(),
        Some("pixel undefined VGPR on incoming edge")
    );
}

#[test]
fn z_constant_sampler() {
    let mut words = super::shifted::shifted_buffer_mrt(2);
    words.splice(13..15, [0x92aaac8c, 0xbea804ff, 18]);
    let build = |w: &[u32]| super::catalog_inputs(w, 0x14, [0x402, 0x402, 6, 0x2c0000, 1 << 24, 1]);
    let rows = build(&words).expect("Z constant sampler");
    let mut out = String::new();
    rows.emit_indirect(&mut out).unwrap();
    assert!(out.contains(".inline_sampler = { 18u, 0u, 0u, 16773120u }, .constant_sampler = true"));
    for literal in [0x7fc12345, 0x7f812345, 1, 0x80000001] {
        let mut median = words.clone();
        median.splice(22..22, [0xd5570008, 0x03fe1308, literal]);
        build(&median).expect("Z sampler literal median");
    }
    let mut median = words.clone();
    median.splice(22..22, [0xd5570008, 0x042a1308]);
    build(&median).expect("Z sampler register median");
    for (at, op, args) in [
        (21, 0xd5570008, 0x042a1308),
        (22, 0xd5570008, 0x04b21308),
        (22, 0xd5570008, 0x00a21308),
        (22, 0xd5578008, 0x042a1308),
        (22, 0xd5570008, 0x242a1308),
    ] {
        let mut bad = words.clone();
        bad.splice(at..at, [op, args]);
        if at == 22 && op == 0xd5570008 && matches!(args, 0x00a21308 | 0x242a1308) {
            let c = build(&bad).expect("waited MED3 with s40 or negated first operand");
            super::computed_words(&c, [2147483658, 2147483659, 2147483655, 2147483656]);
            assert_ne!(super::sampled_words(&c), super::sampled_words(&rows));
        } else {
            assert!(build(&bad).is_err(), "{at} {op:x} {args:x}");
        }
    }
    for k in [6, 12, 13, 18, 21] {
        let mut bad = words.clone();
        bad[k] = 0xbf800000;
        assert!(build(&bad).is_err(), "{k}");
    }
    let mut reverse = words.clone();
    reverse.insert(22, 0x0a101109);
    build(&reverse).expect("Z sampler reverse subtract");
    reverse[22] = 0x0a10112c;
    assert!(build(&reverse).is_err());
    for (op, id, body) in [
        (0x8f288504, 2147483662, "v5 << (v2147483660 & 31)"),
        (0xbea80380, 2147483660, "v2147483660 = 0ULL"),
        (0x81288080, 2147483664, "v2147483660 + v2147483661"),
    ] {
        let mut changed = words.clone();
        changed.insert(19, op);
        let c = build(&changed).expect("sampler uses replacement s40");
        let out = super::computed_words(&c, [id, 2147483659, 2147483655, 2147483656]);
        assert!(out.contains(body));
    }
    for op in [0x92aaac04, 0x92abac8c, 0x928eac8c] {
        let mut bad = words.clone();
        bad[13] = op;
        if op == 0x92aaac04 {
            let c = build(&bad).expect("64-bit mask width from user s4");
            let out = super::computed_words(&c, [2147483657, 2147483658, 2147483654, 2147483655]);
            assert!(out.contains("((1ULL << (v5 & 63)) - 1) << (v2147483652 & 63)"));
        } else {
            assert!(build(&bad).is_err(), "{op:x}");
        }
    }
}
