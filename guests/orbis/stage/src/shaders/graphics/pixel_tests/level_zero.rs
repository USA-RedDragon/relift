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
        (16, 0xbe900380, "pixel snapshot pending overwrite"),
        (17, 0xbe91032c, "pixel snapshot unavailable scalar"),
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
    for (op, ids) in [
        (0xbe900380, "2147483655u, 36u, 37u, 38u, 39u, 40u, 41u, 42u"),
        (0xbe910300, "35u, 1u, 37u, 38u, 39u, 40u, 41u, 42u"),
    ] {
        let mut replaced = words.clone();
        replaced.insert(17, op);
        let c = build(&replaced).expect("waited image with one replaced word");
        let text = super::computed_words(&c, [2147483650, 2147483654, 2147483648, 2147483649]);
        assert!(
            text.contains(&format!(
                ".image_sgpr = UINT32_MAX, .image_ids = &(const uint32_t[8]){{ {ids} }}"
            )),
            "{text}"
        );
        if op == 0xbe900380 {
            assert!(text.contains("v2147483655 = 0ULL"));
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
    let mut width = words.clone();
    width[12] = 0x92098c04;
    let c = build(&width).expect("waited s4 supplies both sampler widths");
    let text = super::computed_words(&c, [2147483651, 2147483654, 2147483649, 2147483650]);
    assert_eq!(
        text.matches(".inline_sampler = { 2147483651u, 2147483654u, 2147483649u, 2147483650u }")
            .count(),
        2
    );
    assert!(text.contains("read_word(data, 33u, &w33)"));
    assert!(text.contains("v2147483652 = 12ULL"));
    assert!(text.contains("v2147483653 = ((1ULL << (v33 & 31)) - 1) << (v2147483652 & 31)"));
    assert!(text.contains("v2147483654 = (uint32_t)v2147483653"));
    width[12] = 0x92098c2c;
    let error = super::sampled_catalog(&width, 4, [2, 2, 2, 0xc0000, 0, 1])
        .err()
        .expect("undefined s44 width");
    assert!(error.contains("unavailable computed sampler"), "{error}");
    for (at, op) in [
        (7, 0xbf800000),
        (19, 0xbf800000),
        (20, 0xf09c0f10),
        (20, 0xf09c0008),
        (20, 0xf09c0108),
        (24, 0xbf8c3f71),
    ] {
        let mut bad = words.clone();
        bad[at] = op;
        assert!(build(&bad).is_err(), "accepted mutation {at}");
    }
    let buffered = |code: &[u32]| {
        use relift_gpu_amdgpu::{Decode, Isa};
        let program = Isa::Ps5.decode_all(code).unwrap();
        super::super::pixel::buffered::prove(&program, 2, 1, 2, 4, true, Some(&mut Vec::new()))
    };
    let sampler = [2147483651, 2147483655, 2147483649, 2147483650];
    let mut mixed = words.clone();
    mixed[23] = 0x00661002;
    assert_eq!(
        buffered(&mixed).unwrap_err(),
        "level-zero sampler provenance"
    );
    let c = build(&mixed).expect("second sample uses the waited s12:15 descriptor");
    let text = super::computed_words(&c, sampler);
    assert!(text.contains(".image_sgpr = 14, .dimension = 1, .inline_sampler = { 2u }"));
    let mut split = words.clone();
    split.insert(20, 0xb0100001);
    let c = build(&split).expect("first image word replaced after LGKM completion");
    let text = super::computed_words(&c, sampler);
    assert!(text.contains("v2147483656 = 1ULL"));
    assert!(text.contains(
        ".image_ids = &(const uint32_t[8]){ 2147483656u, 40u, 41u, 42u, 43u, 44u, 45u, 46u }"
    ));
    split[19] = 0xbf8cc17f;
    assert!(build(&split).is_err_and(|e| e.contains("pending overwrite")));
    let mut negative = words.clone();
    negative[10] |= 1 << 31;
    assert_eq!(
        buffered(&negative).unwrap_err(),
        "level-zero sampler literal high bit"
    );
    let c = build(&negative).expect("computed sampler keeps both halves of literal pair");
    let text = super::computed_words(&c, sampler);
    assert!(text.contains("v2147483649 = (uint32_t)v2147483648"));
    assert!(text.contains("v2147483650 = v2147483648 >> 32"));
    for s in 8..12 {
        let mut read = words.clone();
        read.insert(13, 0x7e125400 | s);
        assert_eq!(
            buffered(&read).unwrap_err(),
            "pixel vector unavailable scalar"
        );
        let c = build(&read).expect("scalar reciprocal preserves the computed sampler");
        super::computed_words(&c, sampler);
    }
    let mut root = words.clone();
    root[13] |= 5;
    assert!(build(&root).is_err_and(|e| e.contains("S_LOAD_DWORDX16 root")));
    let mut overwritten = words.clone();
    overwritten.splice(20..20, [0xf4040200, 0xfa000000, 0xbf8cc07f]);
    assert_eq!(
        buffered(&overwritten).unwrap_err(),
        "level-zero sampler provenance"
    );
    let c = build(&overwritten).expect("waited sampler prefix replaces two expressions");
    super::computed_words(&c, [55, 56, 2147483649, 2147483650]);
    overwritten[22] = 0xbf8cc17f;
    let error = super::sampled_catalog(&overwritten, 4, [2, 2, 2, 0xc0000, 0, 1])
        .err()
        .expect("unwaited sampler prefix");
    assert!(error.contains("unavailable computed sampler"), "{error}");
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
    let quad =
        build(22, &[0x7e104ae9, 0xfac68808], 0x2c0000).expect("identity DPP8 EXP after wait");
    assert!(super::sampled_opcode(&quad, 365));
    let out = super::computed_words(&quad, [2147483658, 2147483659, 2147483655, 2147483656]);
    assert!(out.contains(".logexp_abi = 1"));
    for (at, ops, reason) in [
        (21, &[0x7e104b08][..], "pixel sample not ready"),
        (21, &[0x7e104b02], "pixel vector overwrites pending sample"),
        (22, &[0x7e104f2c], "pixel undefined VGPR on incoming edge"),
        (22, &[0x7e104a04], "pixel V_EXP_F32 requires VGPR"),
        (22, &[0x7e104ef2], "pixel V_LOG_F32 requires VGPR"),
        (22, &[0x7e104aff, 0], "VOP1_INST_LITERAL"),
        (22, &[0xd5a50008, 0x00000108], "ENC_VOP3"),
        (22, &[0xd5a58108, 0x20000108], "ENC_VOP3"),
    ] {
        let err = build(at, ops, 0x2c0000).err().expect("unsupported LOG/EXP");
        assert!(err.contains(reason), "{ops:x?}: {err}");
    }
}

#[test]
fn z_snapshot_sdwa_tables() {
    let mut words = super::shifted::shifted_buffer_mrt(2);
    words.splice(13..15, [0x92aaac8c, 0xbea804ff, 18]);
    for (op, name, abi, marker, opcode, operand) in [
        (0x7e104af9, "V_EXP_F32", 1, 0x42ffffff, 169, 5),
        (0x7e104ef9, "V_LOG_F32", 1, 0x3f7c0001, 130, 4),
        (0x7e105cf9, "V_RSQ_F32", 2, 190, 130, 3),
    ] {
        let build = |at, src| {
            let mut code = words.clone();
            code.splice(at..at, [op, src]);
            super::sampled_catalog(&code, 0x14, [0x402, 0x402, 6, 0x2c0000, 1 << 24, 1])
        };
        for src in [0x00060608, 0x00160608, 0x00260608, 0x00360608] {
            let rows = build(22, src).expect("SDWA after VM completion");
            let ids = [2147483658, 2147483659, 2147483655, 2147483656];
            let data = super::computed_words(&rows, ids);
            assert_eq!(data.matches(".logexp_abi").count(), 1);
            assert!(data.contains(&format!(".logexp_abi = {abi}")));
            let spv = super::sampled_words(&rows);
            assert!(spv.windows(4).any(|w| w[0] == 0x40047 && w[2..] == [33, 2]));
            let mut constants = vec![None; spv[3] as usize];
            let mut body = &spv[5..];
            let mut found = false;
            while let Some(&header) = body.first() {
                assert!(header >> 16 > 0);
                let (inst, rest) = body.split_at((header >> 16) as usize);
                if header == 0x4002b {
                    constants[inst[2] as usize] = Some(inst[3]);
                }
                if header as u16 == opcode && constants[inst[operand] as usize] == Some(marker) {
                    found = true;
                }
                body = rest;
            }
            assert!(found, "missing {name} calculation for {src:x}");
        }
        for (src, why) in [
            (0x00062608, "SDWA unary CLAMP"),
            (0x00064608, "SDWA unary OMOD"),
            (0x00060408, "SDWA partial destination or DST_U"),
            (0x00000608, "SDWA float byte select"),
            (0x000e0608, "SDWA float SEXT"),
        ] {
            let err = build(22, src).err().expect("unsupported SDWA");
            assert!(err.contains(&format!("{name} ({why})")), "{src:x}: {err}");
        }
        for src in [0x00060608, 0x00060602] {
            let err = build(21, src).err().expect("pending sample");
            let reason = "image needs VM completion before read or overwrite";
            assert!(err.contains(reason), "{err}");
        }
        let err = build(22, 0x0006062c).err().expect("undefined source");
        assert!(err.contains("image undefined helper input"), "{err}");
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

fn assert_median_clamp(spv: &[u32]) {
    let mut constants = vec![None; spv[3] as usize];
    let mut ops = Vec::new();
    let mut words = &spv[5..];
    while !words.is_empty() {
        let (op, rest) = words.split_at((words[0] >> 16) as usize);
        if op[0] as u16 == 43 && op.len() == 4 {
            constants[op[2] as usize] = Some(op[3]);
        }
        ops.push(op);
        words = rest;
    }
    let value = |id: u32| constants[id as usize];
    let mut clamps = 0;
    for window in ops.windows(9) {
        let &[
            median,
            magnitude,
            nan,
            above,
            upper,
            negative,
            lower,
            result,
            store,
        ] = window
        else {
            unreachable!();
        };
        if window
            .iter()
            .map(|op| op[0] as u16)
            .ne([169, 199, 172, 172, 169, 172, 169, 169, 62])
        {
            continue;
        }
        let x = median[2];
        assert_eq!(magnitude[3], x);
        assert_eq!(value(magnitude[4]), Some(0x7fff_ffff));
        assert_eq!(nan[3], magnitude[2]);
        assert_eq!(value(nan[4]), Some(0x7f80_0000));
        assert_eq!(above[3], x);
        assert_eq!(value(above[4]), Some(1.0f32.to_bits()));
        assert_eq!(upper[3..], [above[2], above[4], x]);
        assert_eq!(negative[3..], [x, magnitude[4]]);
        assert_eq!(value(lower[4]), Some(0));
        assert_eq!(lower[3], negative[2]);
        assert_eq!(lower[5], upper[2]);
        assert_eq!(result[3..], [nan[2], lower[4], lower[2]]);
        assert_eq!(store[2], result[2]);
        clamps += 1;
    }
    assert_eq!(clamps, 1);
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
    let mut drawable = words.clone();
    drawable[13] = 0x92aaac80;
    drawable[15] = 0x08000012;
    let mut clamped = drawable.clone();
    clamped.splice(22..22, [0xd5578008, 0x042a1308]);
    let c = build(&clamped).expect("waited clamped MED3 with normalized point sampler");
    let text = super::computed_words(&c, [2147483658, 2147483659, 2147483655, 2147483656]);
    assert!(text.contains(".dx10_clamp_key = 2"));
    for assignment in [
        "v2147483652 = 0ULL;",
        "v2147483653 = 44ULL;",
        "v2147483654 = ((1ULL << (v2147483652 & 63)) - 1) << (v2147483653 & 63);",
        "v2147483655 = (uint32_t)v2147483654;",
        "v2147483656 = v2147483654 >> 32;",
        "v2147483657 = 134217746ULL;",
        "v2147483658 = (uint32_t)v2147483657;",
        "v2147483659 = v2147483657 >> 32;",
    ] {
        assert!(text.contains(assignment), "missing {assignment} in {text}");
    }
    assert_median_clamp(super::sampled_words(&c));
    for (at, args, reason) in [
        (21, 0x042a1308, "pixel sample not ready"),
        (22, 0x04b21308, "pixel undefined VGPR on incoming edge"),
    ] {
        let mut bad = drawable.clone();
        bad.splice(at..at, [0xd5570008, args]);
        let error = build(&bad).err().expect("MED3 input unavailable");
        assert_eq!(error, reason);
    }
    for args in [0x00a21308, 0x242a1308] {
        let mut changed = words.clone();
        changed.splice(22..22, [0xd5570008, args]);
        let c = build(&changed).expect("waited MED3 with s40 or negated first operand");
        super::computed_words(&c, [2147483658, 2147483659, 2147483655, 2147483656]);
        assert_ne!(super::sampled_words(&c), super::sampled_words(&rows));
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
