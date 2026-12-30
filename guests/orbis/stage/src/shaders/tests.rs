use super::*;

fn bytes(code: &[u32]) -> Vec<u8> {
    code.iter().copied().flat_map(u32::to_le_bytes).collect()
}

#[test]
fn cdbgsys_dcb_reconstructs_the_unshifted_resource_fields() {
    let code = bytes(&[
        0xbf970004, 0x7e080202, 0xdc708000, 0x00000400, 0xbf810000, 0xbe8e210e, 0xbf82fffa,
    ]);
    for (r1, r2) in [(0, 32), (1 << 20, 6), (1 << 22, 6), (0, 6 | 64)] {
        let mut entries = BTreeSet::new();
        let stream = bytes(&[
            0xc0037602, 0x207, 1, 1, 1, 0xc0027602, 0x212, r1, r2, 0xc0031502, 1, 1, 1, 0x8001,
        ]);
        dcb(&stream, &mut entries);
        if r2 & 64 != 0 {
            assert!(entries.is_empty());
            continue;
        }
        let (pc, users, mode) = entries.pop_first().unwrap();
        assert_eq!((users << 1, mode), (r2, r1));
        let mut catalog = Catalog::new();
        let result = add_dcb(&mut catalog, pc, &code, users, mode, &Widths::default());
        if r1 == 0 {
            result.unwrap();
            assert_eq!(catalog.keys().next().unwrap().rsrc2, r2);
        } else {
            assert!(result.unwrap_err().contains(if r1 == 1 << 20 {
                "PRIV"
            } else {
                "DEBUG_MODE"
            }));
        }
    }
}

#[test]
fn cdbgsys_compute_preserves_literals_and_checks_launch_fields() {
    let p = [0xbe8003ff, 0xbf970002, 0xbf970001, 0xbf810000, 0xbe8e210e];
    let (code, program) = reachable(&bytes(&p)).unwrap();
    assert_eq!(code, p[..4]);
    assert_eq!(program[0].raw[1], p[1]);
    assert_eq!(program[1].name(), "S_NOP");
    assert_eq!(program[2].name(), "S_ENDPGM");
    for (r1, r2, name) in [
        (1 << 20, 0, "PRIV"),
        (1 << 22, 0, "DEBUG_MODE"),
        (0, 1 << 6, "TRAP_PRESENT"),
    ] {
        let reason = add(&mut Catalog::new(), 0, &bytes(&p), r2, r1, [1; 3], None).unwrap_err();
        assert!(reason.contains(name), "{reason}");
    }
}

#[test]
fn native_wave64_catalog_keeps_a_bounded_raw_buffer() {
    let code = bytes(&[
        0xe030_0000,
        0x8000_0400,
        0xbf8c_0000,
        0xe070_0004,
        0x8000_0400,
        0xbf81_0000,
    ]);
    let mut catalog = Catalog::new();
    add(&mut catalog, 0x300, &code, 0x88, 0xc0000, [1, 1, 1], None)
        .expect("native singleton raw buffer");
    let mut paired = Catalog::new();
    add(
        &mut paired,
        0x300,
        &code,
        0x88,
        0xc0000,
        [1, 1, 1],
        Some(width::Extent {
            bytes: code.len(),
            wave64: Some(true),
        }),
    )
    .unwrap();
    assert_same_emitted_compute(&catalog, &paired);
    let (key, kernel) = catalog.first_key_value().unwrap();
    assert_eq!(key.rsrc2, 0x88);
    assert_eq!(
        (kernel.raw, kernel.pair, kernel.first, kernel.bytes),
        (true, 0, 0, 8)
    );
    let mut changed = code;
    changed[7] = 0x81;
    let err = add(
        &mut Catalog::new(),
        0x300,
        &changed,
        0x88,
        0xc0000,
        [1, 1, 1],
        None,
    )
    .unwrap_err();
    assert!(
        err.contains("unsupported wave64 workgroup program"),
        "{err}"
    );
}

#[test]
fn native_raw_x_grid_proves_disjoint_group_stride() {
    let code = bytes(&[
        0x3402_0082,
        0x7e04_0204,
        0x3404_0489,
        0x4a02_0302,
        0xe030_1000,
        0x8000_0401,
        0xbf8c_0000,
        0xe070_1100,
        0x8000_0401,
        0xbf81_0000,
    ]);
    let (_, program) = reachable(&code).unwrap();
    assert_eq!(program[1].name(), "V_MOV_B32");
    assert_eq!(program[1].field("SRC0"), Some(4));
    assert_eq!(program[2].field("SRC0"), Some(137));
    assert_eq!(program[3].name(), "V_ADD_NC_U32");
    assert_eq!(program[3].field("SRC0"), Some(258));
    assert_eq!(program[3].field("VSRC1"), Some(1));
    let mut catalog = Catalog::new();
    add(&mut catalog, 0x300, &code, 0x88, 0xc0000, [3, 1, 1], None)
        .expect("native raw copies with a disjoint stride per X workgroup");
    assert_eq!(catalog.len(), 2);
    assert!(
        catalog
            .values()
            .all(|kernel| kernel.raw && kernel.bytes == 268 && kernel.group_stride == 512)
    );
    let mut overlaps = code;
    overlaps[8] = 0x88;
    let err = add(
        &mut Catalog::new(),
        0x300,
        &overlaps,
        0x88,
        0xc0000,
        [3, 1, 1],
        None,
    )
    .unwrap_err();
    assert!(err.contains("X groups have overlapping windows"), "{err}");
}

const CHAIN: [u32; 12] = [
    0xf4041a80, 0xfa000010, 0xbf8c0000, 0xf4080435, 0xfa000020, 0xbf8c0000, 0xe0300000, 0x80040000,
    0xbf8c0000, 0xe0700004, 0x80040000, 0xbf810000,
];

fn prefixed_chain(pair: u32) -> Vec<u32> {
    let mut shader = vec![0xbfa00001, 0x7e060280, 0x340c0283];
    shader.extend(CHAIN);
    shader[3] = 0xf4040500 | (pair / 2);
    shader[6] = 0xf408040a;
    shader
}

fn two_reads(pair: u32) -> Vec<u32> {
    vec![
        0xbf800000,
        0xf4040500 | (pair / 2),
        0xfa000010,
        0xbf8c0000,
        0xf4080400 | ((14 - pair) / 2),
        0xfa000020,
        0xbf8c0000,
        0x7e000214,
        0xe0700004,
        0x80040000,
        0xbf810000,
    ]
}

#[test]
fn two_scalar_reads_prove_disjoint_user_sources() {
    for pair in [0, 14] {
        let code = two_reads(pair);
        let rows = referenced_catalog(&code, &[([1; 3], 0xa0, Some(true))]);
        assert_eq!(rows.len(), 1, "two independently checked scalar reads");
        let mut c = String::new();
        emit(&rows, &mut c).unwrap();
        assert!(c.contains(&format!(
            ".anchor_bytes = 8, .second_pair = {}, .second_displacement = 32, .second_bytes = 16",
            15 - pair
        )));
    }
    let code = two_reads(0);
    let refuse = |code: &[u32], users: u32, why| {
        let (_, p) = reachable(&bytes(code)).unwrap();
        assert_eq!(live_view_root(&p, users), Err(why));
        assert!(referenced_catalog(code, &[([1; 3], 0x80 | (users << 1), Some(true))]).is_empty());
    };
    refuse(&code, 15, "secondary_partial");
    for (slot, word, why) in [
        (0, 0xbe8e0380, "secondary_modified"),
        (3, 0xbe8f0380, "secondary_modified"),
        (7, 0xbe8e0480, "secondary_modified"),
        (3, 0xbf840002, "secondary_control"),
        (5, 16, "secondary_dynamic"),
        (5, 0xfa000011, "secondary_displacement"),
    ] {
        let mut bad = code.clone();
        bad[slot] = word;
        refuse(&bad, 16, why);
    }
    let mut extra = code;
    extra.splice(7..7, [0xf4040602, 0xfa000010]);
    refuse(&extra, 16, "third_root");
}

fn wide_chain(pair: u32, words: u32) -> Vec<u32> {
    let mut code = vec![
        0xbf800000,
        if words == 8 { 0xf40c0400 } else { 0xf4100400 } | (pair / 2),
        0xfa000010,
        0xbf8c0000,
    ];
    code.extend(&CHAIN[6..]);
    code[5] = 0x80000000 | (((16 + words - 4) / 4) << 16);
    code[8] = code[5];
    code
}

#[test]
fn wide_scalar_anchor_checks_every_destination_word_even_at_entry() {
    for (pair, words) in [(0, 8), (14, 16)] {
        let code = wide_chain(pair, words);
        for start in [0, 1] {
            let catalog = referenced_catalog(&code[start..], &[([1; 3], 0xa0, Some(true))]);
            assert_eq!(catalog.len(), 1, "wide scalar read");
            let (_, k) = catalog.first_key_value().unwrap();
            assert_eq!((k.pair, k.first, k.view_abi), (pair, 16, 2));
            let mut c = String::new();
            emit(&catalog, &mut c).unwrap();
            assert!(c.contains(&format!(".anchor_bytes = {}", words * 4)));
            let mut clobber = code.clone();
            clobber[1] &= !0x1fc0;
            if pair == 14 {
                clobber[1] |= 0x100;
            }
            let check = |shader: &[u32], reason| {
                let (_, p) = reachable(&bytes(shader)).unwrap();
                assert_eq!(live_view_root(&p, 16), Err(reason));
                assert!(referenced_catalog(shader, &[([1; 3], 0xa0, Some(true))]).is_empty());
            };
            check(&clobber[start..], "modified_pair");
            let mut extra = code.clone();
            extra.splice(
                4..4,
                [
                    0xf4040900 | ((14 - pair) / 2),
                    0xfa000010,
                    0xf4040982,
                    0xfa000010,
                ],
            );
            check(&extra[start..], "third_root");
            for (off, cause) in [(0xfa000011, "invalid_displacement"), (16, "dynamic_offset")] {
                let mut bad = code.clone();
                bad[2] = off;
                check(&bad[start..], cause);
            }
        }
    }
}

#[test]
fn prefixed_scalar_load_uses_its_exact_user_pair() {
    for pair in [0, 14] {
        let shader = prefixed_chain(pair);
        let catalog = referenced_catalog(&shader, &[([1; 3], 0xa0, Some(true))]);
        assert_eq!(catalog.len(), 1, "prefixed chain");
        let (key, kernel) = catalog.first_key_value().unwrap();
        assert_eq!(key.code, shader);
        assert_eq!((kernel.pair, kernel.first, kernel.view_abi), (pair, 16, 2));
    }
}

#[test]
fn prefixed_load_rejects_nontrivial_effects_and_competing_bindings() {
    let check = |code: &[u32], users, reason| {
        let (_, program) = reachable(&bytes(code)).unwrap();
        assert_eq!(live_view_root(&program, users), Err(reason), "{code:x?}");
    };
    let chain = prefixed_chain(0);
    for (op, reason) in [
        (0xbe800480, "modified_pair"),
        (0xbe800380, "modified_pair"),
        (0xbe810380, "modified_pair"),
        (0xbe810480, "modified_pair"),
        (0xbe820480, "split_user_pair"),
        (0xbeea0380, "special_register"),
        (0xbefe0480, "special_register"),
        (0xbe84036a, "special_register"),
        (0xbe84047e, "special_register"),
        (0xbefc0380, "special_register"),
        (0x80048000, "unsupported_prefix"),
        (0x7e000500, "scalar_vector_output"),
        (0x7d840100, "scalar_vector_output"),
        (0x7da40100, "scalar_vector_output"),
        (0xbf840002, "control_flow"),
    ] {
        let mut code = chain.clone();
        code.insert(3, op);
        check(&code, 3, reason);
        assert!(referenced_catalog(&code, &[([1; 3], 0x86, Some(true))]).is_empty());
    }
    for (extra, reason) in [
        (&[0xbe810380][..], "modified_pair"),
        (&[0xb9800001], "unknown_output"),
        (&[0x7e020500], "modified_pair"),
        (&[0xd4c20000, 0x20100], "modified_pair"),
        (&[0xd70f0000, 0x20100], "modified_pair"),
        (&[0xf4040000, 0xfa000020], "modified_pair"),
        (
            &[0xf4040201, 0xfa000010, 0xf4040302, 0xfa000010],
            "third_root",
        ),
        (&[0xbf840002, 0xf4040201, 0xfa000010], "secondary_control"),
        (&[0xe0300000, 0x80010000], "multiple_roots"),
        (&[0xf4200202, 0xfa000010], "multiple_roots"),
        (&[0xdc708000, 0x00020006], "multiple_roots"),
    ] {
        let code = [&chain[..6], extra, &chain[6..]].concat();
        check(&code, 8, reason);
        assert!(referenced_catalog(&code, &[([1; 3], 0x90, Some(true))]).is_empty());
    }
    for (idx, op, reason) in [
        (3, 0xf4040501, "nonuser_pair"),
        (3, 0xf4200500, "unsupported_first_access"),
        (4, 0xfa000011, "invalid_displacement"),
        (4, 0xfa100000, "invalid_displacement"),
        (4, 0x00000010, "dynamic_offset"),
    ] {
        let mut code = chain.clone();
        code[idx] = op;
        check(&code, 3, reason);
    }
    check(
        &[0xbfa00001, 0xe0300000, 0x80040000, 0xbf810000],
        2,
        "unsupported_first_access",
    );
}

#[test]
fn disjoint_register_setup_preserves_the_first_displacement() {
    let mut chain = prefixed_chain(2);
    chain.splice(
        1..1,
        [0xbe800480, 0xbe840300, 0xbf800000, 0xbf8c0000, 0xbbfd0000],
    );
    chain.splice(11..11, [0xf4040201, 0xfa000020]);
    let catalog = referenced_catalog(&chain, &[([1; 3], 0x88, Some(true))]);
    let (_, k) = catalog.first_key_value().unwrap();
    assert_eq!((k.pair, k.first, k.view_abi), (2, 16, 2));
}

fn referenced_catalog(shader: &[u32], states: &[([u32; 3], u32, Option<bool>)]) -> Catalog {
    let mut shaders = Shaders::default();
    discover_headers(&mut shaders, shader, states);
    shaders.compute
}

#[test]
fn sdwa_clamp_compute_keys_require_the_exact_dx10_mode() {
    let mut shader = CHAIN.to_vec();
    shader.splice(9..9, [0x0600_00f9, 0x0606_2600]);
    let states = [([1; 3], 0x88, Some(true)); 2];
    let mut shaders = Shaders::default();
    discover_headers_with_modes(&mut shaders, &shader, &states, &[0xc0000, 0x2c0000]);
    let mut rows = shaders.compute.iter();
    let (clear, a) = rows.next().expect("DX10_CLAMP clear row");
    let (set, b) = rows.next().expect("DX10_CLAMP set row");
    assert!(rows.next().is_none());
    assert_eq!((clear.mode, set.mode), (0xc0000, 0x2c0000));
    assert_ne!(a.spv, b.spv);
    let mut c = String::new();
    emit(&shaders.compute, &mut c).unwrap();
    assert_eq!(c.matches(".rsrc1_dx10 = true").count(), 2);

    let mut unrelated = Shaders::default();
    discover_headers_with_modes(&mut unrelated, &CHAIN, &states, &[0xc0000, 0x2c0000]);
    assert_eq!(unrelated.compute.len(), 1);
    let mut c = String::new();
    emit(&unrelated.compute, &mut c).unwrap();
    assert!(!c.contains(".rsrc1_dx10"));
}

fn discover_headers(
    shaders: &mut Shaders,
    shader: &[u32],
    states: &[([u32; 3], u32, Option<bool>)],
) {
    discover_headers_with_modes(shaders, shader, states, &vec![0xc0000; states.len()]);
}

fn discover_headers_with_modes(
    shaders: &mut Shaders,
    shader: &[u32],
    states: &[([u32; 3], u32, Option<bool>)],
    modes: &[u32],
) {
    use relift_orbis_formats::synth::{self, Spec};
    let mut code = vec![0; 512 + 256 * states.len()];
    code[0] = 0xc3;
    let shader = bytes(shader);
    code[256..256 + shader.len()].copy_from_slice(&shader);
    let mut pointers = Vec::new();
    for (i, &([x, y, z], rsrc2, wave64)) in states.iter().enumerate() {
        let start = 512 + i * 256;
        let slot = (i as u64 + 1) * 16;
        pointers.extend([(slot, start as u64), (slot + 8, 256)]);
        let h = &mut code[start..start + 256];
        h[..8].copy_from_slice(b"1234\x18\0\0\0");
        h[32..40].copy_from_slice(&64u64.to_le_bytes());
        h[64..68].copy_from_slice(&256u32.to_le_bytes());
        h[68..72].copy_from_slice(&(shader.len() as u32).to_le_bytes());
        if let Some(wide) = wave64 {
            h[40..48].copy_from_slice(&152u64.to_le_bytes());
            h[88..90].copy_from_slice(&20u16.to_le_bytes());
            h[208..212].copy_from_slice(&(u32::from(!wide) << 15).to_le_bytes());
        }
        h[92] = 8;
        h[96..160].copy_from_slice(&bytes(&[
            0x207, x, 0x208, y, 0x209, z, 0x20c, 0, 0x20d, 0, 0x212, modes[i], 0x213, rsrc2, 0x228,
            0,
        ]));
    }
    let elf = synth::build_with_pointers(
        &Spec {
            code,
            ps5_tags: true,
            ..Spec::default()
        },
        &pointers,
    );
    let p = Program::parse(&synth::ps5_self(&elf, 0, 0)).unwrap();
    shaders.discover(&p, &relift_orbis::discover(&p)).unwrap();
}

fn direct_qword_shader(opcode: u32, glc: u32) -> [u32; 19] {
    [
        0x7e04_0202,
        0x7e08_0203,
        0x7e0a_0204,
        0x7e0c_0205,
        0x7e0e_0206,
        0x7e10_02ff,
        0x0123_4567,
        0x7e12_02ff,
        0x89ab_cdef,
        0x3406_0083,
        0xdc00_8000 | (opcode << 18) | (glc << 16),
        0x0800_0402,
        0xbf8c_0000,
        0xdc70_8100,
        0x0000_0803,
        0xdc70_8104,
        0x0000_0903,
        0xbbfd_0000,
        0xbf81_0000,
    ]
}

#[test]
fn integer_qword_atomics_enter_the_direct_compute_catalog() {
    let mut refused = Vec::new();
    let mut catalog = Catalog::new();
    for opcode in (0x50..=0x5d).filter(|&opcode| opcode != 0x54) {
        for glc in [0, 1] {
            let code = direct_qword_shader(opcode, glc);
            let shapes = [
                ([3, 1, 1], 0x90, Some(false)),
                ([3, 1, 1], 0x90, Some(true)),
            ];
            let mut shaders = Shaders::default();
            discover_headers(&mut shaders, &code, &shapes);
            if shaders.compute.len() != shapes.len() {
                refused.push((opcode, glc, shaders.live_summary()));
                continue;
            }
            for k in shaders.compute.values() {
                assert_eq!((k.pair, k.first, k.anchor_bytes, k.view_abi), (0, 0, 0, 2));
                assert!(!k.raw);
                assert!(k.spv.windows(2).any(|w| w == [0x20011, 12]));
            }
            catalog.append(&mut shaders.compute);
        }
    }
    assert!(
        refused.is_empty(),
        "integer GLOBAL x2 direct compute admissions: {refused:#x?}"
    );
    assert_eq!(catalog.len(), 52);
    if let Some(path) = std::env::var_os("RELIFT_GLOBAL64_CATALOG") {
        let mut c = String::new();
        assert_eq!(emit(&catalog, &mut c).unwrap(), ("kernels", 52));
        relift_cache::write_if_changed(std::path::Path::new(&path), c.as_bytes()).unwrap();
    }
}

#[test]
fn integer_qword_atomics_refuse_non_direct_roots_and_truncated_pairs() {
    let code = direct_qword_shader(0x51, 1);
    let shape = [([4, 1, 1], 0x90, Some(false))];
    for (idx, value) in [
        (0, 0xbe80_0380),
        (10, code[10] | 8),
        (11, code[11] | 0x0002_0000),
        (11, code[11] | 0x007f_0000),
    ] {
        let mut bad = code;
        bad[idx] = value;
        let mut shaders = Shaders::default();
        discover_headers(&mut shaders, &bad, &shape);
        assert!(shaders.compute.is_empty());
        let summary = shaders.live_summary();
        assert!(
            summary.contains("no_direct_store_root=1"),
            "{idx} {value:#x}: {summary}"
        );
    }
    for bad in [0x0800_fd02, 0xff00_0402] {
        let mut code = code;
        code[11] = bad;
        let p = Isa::Ps5.decode_all(&code).unwrap();
        let options = Options::compute_wave(8, [4, 1, 1], 1, 0);
        let err = relift_gpu_amdgpu::lower::lower_ps5_live_v2(&p, &options).unwrap_err();
        assert!(
            err.to_string()
                .contains("GLOBAL_ATOMIC_CMPSWAP_X2 (atomic pair crosses VGPR range)")
        );
        let mut shaders = Shaders::default();
        discover_headers(&mut shaders, &code, &shape);
        assert!(shaders.compute.is_empty());
        assert!(shaders.live_summary().contains("refused_translation=1"));
    }
    for opcode in 0x5e..=0x60 {
        for dlc in [0, 1] {
            let mut code = direct_qword_shader(opcode, 1);
            code[10] |= dlc << 12;
            assert!(referenced_catalog(&code, &shape).is_empty());
        }
    }
}

#[test]
fn live_summary_counts_distinct_translations_before_root_proof() {
    let mut shaders = Shaders::default();
    let launch = ([8, 8, 1], 0x1390, Some(true));
    for _ in 0..2 {
        for code in [
            IDS.as_slice(),
            &[0xbf810000],
            &[0xe0300000, 0x80040000, 0xbf810000],
            &[0xe0300000, 0x80000000, 0xbf810000],
            &[0xbf8a0000, 0xbf810000],
            &[0xf4041a80],
        ] {
            discover_headers(&mut shaders, code, &[launch, launch]);
        }
    }
    assert_eq!(shaders.compute.len(), 1);
    let summary = shaders.live_summary();
    eprintln!("{summary}");
    assert_eq!(
        summary,
        "PS5 live views: translated=4 admitted=1 no_direct_store_root=1 no_live_view_root=1 bounded_raw_not_admitted=1 refused_translation=1 refused_decode=1 root_unsupported_first_access=1"
    );
}

const FULL_WAVE_FORMAT_STORE: [u32; 8] = [
    0x7e060208, 0x34060686, 0x38060700, 0x7e020281, 0x7e040282, 0xe01c2000, 0x80000003, 0xbf810000,
];

#[test]
fn guarded_full_wave_formatted_store_enters_catalog() {
    let catalog = referenced_catalog(&FULL_WAVE_FORMAT_STORE, &[([64, 1, 1], 0x90, Some(true))]);
    let (_, program) = reachable(&bytes(&FULL_WAVE_FORMAT_STORE)).unwrap();
    assert_eq!(program[5].name(), "BUFFER_STORE_FORMAT_XYZW");
    let mut options = Options::compute_wave(8, [64, 1, 1], 1, 0);
    options.wave64 = true;
    options.float_mode = 0xc0;
    let spv = relift_gpu_amdgpu::lower::lower_ps5_live_v2(&program, &options).unwrap();
    let (key, kernel) = catalog
        .first_key_value()
        .expect("direct V# must enter guarded catalog");
    assert_eq!(
        (key.threads, key.rsrc2, key.wave64),
        ([64, 1, 1], 0x90, true)
    );
    assert_eq!(
        (kernel.view_abi, kernel.raw, kernel.pair, kernel.first),
        (2, true, 0, 0)
    );
    assert!(kernel.root == RootKind::TypedBuffer);
    assert_eq!(kernel.spv, spv);
    if let Some(path) = std::env::var_os("RELIFT_FORMAT_STORE_CATALOG") {
        let mut c = String::new();
        emit(&catalog, &mut c).unwrap();
        relift_cache::write_if_changed(std::path::Path::new(&path), c.as_bytes()).unwrap();
    }
}

#[test]
fn typed_grid_requires_one_unmodified_linear_index() {
    let code = [
        0xd7460003, 0x04010c08, 0x7e020281, 0x7e040282, 0xe01c2000, 0x80000003, 0xbf810000,
    ];
    let catalog = referenced_catalog(&code, &[([64, 1, 1], 0x90, Some(true))]);
    let (_, kernel) = catalog.first_key_value().unwrap();
    assert!(kernel.typed_grid);
    let (_, program) = reachable(&bytes(&code)).unwrap();
    let mut options = Options::compute_wave(8, [64, 1, 1], 1, 0);
    options.wave64 = true;
    options.float_mode = 0xc0;
    let spv = relift_gpu_amdgpu::lower::lower_ps5_live_v2(&program, &options).unwrap();
    assert_eq!(kernel.spv, spv);
    let mut offset = code;
    offset[4] |= 1;
    assert!(referenced_catalog(&offset, &[([64, 1, 1], 0x90, Some(true))]).is_empty());
    let mut c = String::new();
    emit(&catalog, &mut c).unwrap();
    assert!(c.contains(".typed_grid = true"));
    if let Some(path) = std::env::var_os("RELIFT_TYPED_GRID_CATALOG") {
        relift_cache::write_if_changed(std::path::Path::new(&path), c.as_bytes()).unwrap();
    }
    for (at, change) in [(1, 0x600), (1, 15), (2, 0x40000), (5, 3)] {
        let mut bad = code;
        bad[at] ^= change;
        let catalog = referenced_catalog(&bad, &[([64, 1, 1], 0x90, Some(true))]);
        assert!(!catalog.first_key_value().unwrap().1.typed_grid);
    }
    for (name, access) in [
        ("BUFFER_LOAD_DWORD", [0xe0301000, 0x80000401]),
        ("BUFFER_ATOMIC_ADD", [0xe0c80010, 0x80020a14]),
    ] {
        let bad = [access.as_slice(), &code].concat();
        let (_, program) = reachable(&bytes(&bad)).unwrap();
        assert_eq!(program[0].name(), name);
        assert_eq!(
            anchor::typed_store_root(&program, 8),
            Err("typed_store_nonvector_prefix")
        );
    }
}

const GUARDED_IMAGE_READ: &[u32] = &[
    0xf40c0402, 0xfa000020, 0xbf8cc07f, 0x7e020286, 0x7e040285, 0x7e060280, 0xf0000308, 0x00040401,
    0xf0001308, 0x00040601, 0xbf8c3f70, 0xdc708000, 0x403, 0xdc708004, 0x703, 0xbbfd0000,
    0xbf810000,
];

#[test]
fn guarded_image_read_enters_catalog() {
    let mut with_indirect = vec![
        0xf4080602, 0xfa000000, 0xbf8cc07f, 0xf400070c, 0xfa000000, 0xbf8cc07f,
    ];
    with_indirect.extend_from_slice(GUARDED_IMAGE_READ);
    with_indirect[7] = 0xfa004020;
    with_indirect[9] = 0x7e02021c;
    let catalog = referenced_catalog(&with_indirect, &[([1, 1, 1], 0x10, Some(true))]);
    let (_, k) = catalog
        .first_key_value()
        .expect("read-only tiled image row");
    let image = k.image_read.expect("descriptor origin");
    assert_eq!(
        (k.view_abi, k.pair, k.first, k.anchor_bytes),
        (2, 4, 0x4020, 32)
    );
    assert_eq!(
        (
            image.user_pair,
            image.load_offset,
            image.load_words,
            image.first_word
        ),
        (4, 0x4020, 8, 0)
    );
    let mut changed = GUARDED_IMAGE_READ.to_vec();
    for (word, value) in [
        (2, 0xbf8cff7f),
        (9, 0x00040603),
        (9, 0x00040501),
        (10, 0xbf8c3f71),
    ] {
        changed[word] = value;
        assert!(referenced_catalog(&changed, &[([1, 1, 1], 0x10, Some(true))]).is_empty());
        changed[word] = GUARDED_IMAGE_READ[word];
    }
    for (at, words, reason) in [
        (2, &[0xbf070c08][..], "descriptor lgkmcnt(0)"),
        (6, &[0xdc308000, 0x01000003][..], "coordinate vmcnt(0)"),
    ] {
        let mut program = GUARDED_IMAGE_READ.to_vec();
        program.splice(at..at, words.iter().copied());
        let (_, p) = reachable(&bytes(&program)).unwrap();
        let e = relift_gpu_amdgpu::cfg::compute::program_image_bindings(&p, 8).unwrap_err();
        assert!(e.contains(reason), "{e}");
    }
    let mut two_ranges = GUARDED_IMAGE_READ[..11].to_vec();
    two_ranges.splice(2..2, [0xf4000803, 0xfa000000]);
    two_ranges.push(0xbf810000);
    let (_, p) = reachable(&bytes(&two_ranges)).unwrap();
    let options = Options::compute_wave(8, [1, 1, 1], 0, 0);
    assert!(matches!(
        translate_live(0, &p, &options),
        Err(Refusal::NoLiveViewRoot("image_with_second_scalar_range"))
    ));
    if let Some(path) = std::env::var_os("RELIFT_IMAGE_READ_CATALOG") {
        let mut c = String::new();
        emit(&catalog, &mut c).unwrap();
        relift_cache::write_if_changed(std::path::Path::new(&path), c.as_bytes()).unwrap();
    }
}

const GUARDED_IMAGE_STORE: &[u32] = &[
    0xd7460004, 0x04010604, 0xd7460005, 0x04050605, 0x7e0c0206, 0xf40c0201, 0xfa000020, 0xbf8cc07f,
    0x7e0002ff, 0x3f803000, 0x7e0202ff, 0x33800000, 0x7e0402ff, 0x7f800001, 0x7e0602ff, 0xffc3579b,
    0xf0200f10, 0x00020004, 0xbf810000,
];

#[test]
fn guarded_image_store_enters_catalog() {
    let catalog = referenced_catalog(GUARDED_IMAGE_STORE, &[([8, 8, 1], 0xb88, Some(true))]);
    let (_, k) = catalog
        .first_key_value()
        .expect("guarded affine tiled image store");
    assert!(k.image_read.is_none());
    assert_eq!(k.image_store.unwrap().user_pair, 2);
    assert_eq!(
        (k.view_abi, k.pair, k.first, k.anchor_bytes),
        (2, 2, 32, 32)
    );
    for (word, changes) in [
        (1, &[0x04010804][..]),
        (8, &[0x7e0802ff][..]),
        (16, &[0xf0200310][..]),
    ] {
        let mut changed = GUARDED_IMAGE_STORE.to_vec();
        changed[word..word + changes.len()].copy_from_slice(changes);
        assert!(referenced_catalog(&changed, &[([8, 8, 1], 0xb88, Some(true))]).is_empty());
    }
    let mut with_write = GUARDED_IMAGE_STORE.to_vec();
    with_write.splice(16..16, [0xdc708000, 0x00020004]);
    assert!(referenced_catalog(&with_write, &[([8, 8, 1], 0xb88, Some(true))]).is_empty());
    if let Some(path) = std::env::var_os("RELIFT_IMAGE_STORE_CATALOG") {
        let code = image_store_with_own_base();
        let native = referenced_catalog(&code, &[([8, 8, 1], 0xb88, Some(true))]);
        assert_eq!(native.len(), 1);
        let mut c = String::new();
        emit(&native, &mut c).unwrap();
        relift_cache::write_if_changed(std::path::Path::new(&path), c.as_bytes()).unwrap();
    }
}

#[test]
fn guarded_image_store_rejects_interfering_groups() {
    let launch = [([8, 8, 1], 0xb88, Some(true))];
    let mut overlap = GUARDED_IMAGE_STORE.to_vec();
    overlap[1] = 0x04010404;
    assert!(referenced_catalog(&overlap, &launch).is_empty());
    for (name, words) in [
        ("BUFFER_ATOMIC_ADD", [0xe0c80010, 0x80020a14]),
        ("DS_WRITE_B32", [0xd8340000, 0x00000401]),
    ] {
        let mut code = GUARDED_IMAGE_STORE.to_vec();
        code.splice(16..16, words);
        let p = Isa::Ps5.decode_all(&code).unwrap();
        assert!(p.iter().any(|i| i.name() == name));
        let options = Options {
            wave64: true,
            float_mode: 0xc0,
            ieee: false,
            ..Options::compute_wave(4, [8, 8, 1], 7, 1)
        };
        assert_eq!(
            relift_gpu_amdgpu::cfg::compute::image_store::prove(&p, &options),
            Err("image store must be the sole terminal memory write")
        );
        assert!(referenced_catalog(&code, &launch).is_empty());
    }
    let mut barrier = GUARDED_IMAGE_STORE.to_vec();
    barrier.insert(16, 0xbf8a0000);
    assert!(referenced_catalog(&barrier, &launch).is_empty());
}

fn image_store_with_own_base() -> Vec<u32> {
    let mut code = GUARDED_IMAGE_STORE.to_vec();
    code[5] = 0xf40c0001;
    code[17] = 4;
    code
}

#[test]
fn guarded_image_store_samples_user_root_before_own_base_write() {
    let mut code = image_store_with_own_base();
    let launch = [([8, 8, 1], 0xb88, Some(true))];
    let row = referenced_catalog(&code, &launch);
    let (_, kernel) = row.first_key_value().expect("own-base descriptor snapshot");
    assert_eq!(kernel.image_store.unwrap().user_pair, 2);
    for (at, load) in [
        (5, [0xf4000701, 0xfa000000]),
        (16, [0xf4000701, 0xfa000000]),
    ] {
        code.splice(at..at, load);
        let (_, p) = reachable(&bytes(&code)).unwrap();
        let err = relift_gpu_amdgpu::cfg::compute::program_image_bindings(&p, 4).unwrap_err();
        assert!(err.contains("PendingOverlap"), "{err}");
        code.drain(at..at + 2);
    }
}

#[test]
fn guarded_image_store_schedules_independent_vector_ops_before_descriptor_wait() {
    let mut code = image_store_with_own_base();
    code.splice(
        7..7,
        [
            0x42000100, 0x3f800000, 0x42020301, 0x3f800000, 0x42040502, 0x3f800000, 0x20000080,
            0x20020280, 0x20040480,
        ],
    );
    let launch = [([8, 8, 1], 0xb88, Some(true))];
    let (_, p) = reachable(&bytes(&code)).unwrap();
    relift_gpu_amdgpu::cfg::compute::program_image_bindings(&p, 4).unwrap();
    assert_eq!(referenced_catalog(&code, &launch).len(), 1);
    code[13] = 0x20000002;
    let (_, p) = reachable(&bytes(&code)).unwrap();
    let err = relift_gpu_amdgpu::cfg::compute::program_image_bindings(&p, 4).unwrap_err();
    assert_eq!(err, "V_MAX_F32 before guarded image descriptor lgkmcnt(0)");
}

#[test]
fn guarded_image_store_rejects_entry_coordinate_recomputation() {
    let mut code = image_store_with_own_base();
    code.insert(16, 0xbf850000);
    let options = Options {
        wave64: true,
        float_mode: 0xc0,
        ieee: false,
        ..Options::compute_wave(4, [8, 8, 1], 7, 1)
    };
    let proof = |words: &[u32]| {
        let p = Isa::Ps5.decode_all(words).unwrap();
        relift_gpu_amdgpu::cfg::compute::image_store::prove(&p, &options)
    };
    proof(&code).unwrap();
    code[16] = 0xbf85ffef;
    assert_eq!(
        reachable(&bytes(&code)).unwrap_err(),
        "unsupported backward S_CBRANCH_SCC1 at word 16"
    );
    for delta in [0xffef, 0xfff3] {
        code[16] = 0xbf850000 | delta;
        assert_eq!(
            proof(&code),
            Err("image store branch reenters entry coordinates")
        );
    }
    code[16] = 0xbf85fff4;
    proof(&code).unwrap();
}

#[test]
fn guarded_mixed_enters_catalog() {
    let code = [
        0xd7460004, 0x04010604, 0xd7460005, 0x04050605, 0x7e0c0206, 0xf40c0201, 0xfa000020,
        0xf40c0401, 0xfa000040, 0xbf8cc07f, 0x7e0e0280, 0x7e100280, 0x7e0002f2, 0x7e0202f0,
        0x7d840c80, 0xbe98246a, 0xf0000308, 0x00040007, 0xbf8c3f70, 0xbf88000d, 0x7d840880,
        0xbe9a246a, 0xbf880009, 0x7e145d00, 0x7e144f0a, 0x7e144b0a, 0x7e14670a, 0x7e146d0a,
        0x7e146d0a, 0x7e14670a, 0x06000ef9, 0x0606260a, 0xbefe041a, 0xbefe0418, 0x7e0402ff,
        0x7f800001, 0x7e0602ff, 0xffc3579b, 0xf0200f10, 0x00020004, 0xbf810000,
    ];
    let catalog = referenced_catalog(&code, &[([8, 8, 1], 0xb88, Some(true))]);
    let (_, k) = catalog
        .first_key_value()
        .expect("mixed guarded image shader");
    assert_eq!(k.table_abi, 2);
    assert!(k.image_read.is_some() && k.image_store.is_some());
    assert!(
        k.spv
            .windows(6)
            .any(|op| op[0] == 0x0006_0010 && op[2..] == [17, 64, 1, 1])
    );
    let mut ops = &k.spv[5..];
    let mut functions = 0;
    while let Some(&opcode) = ops.first() {
        functions += usize::from(opcode as u16 == 54);
        ops = &ops[(opcode >> 16) as usize..];
    }
    assert_eq!(functions, 7);
    let mut c = String::new();
    emit(&catalog, &mut c).unwrap();
    if let Some(path) = std::env::var_os("RELIFT_MIXED_CATALOG") {
        relift_cache::write_if_changed(std::path::Path::new(&path), c.as_bytes()).unwrap();
    }
}

#[test]
fn guarded_image_rsq_store_enters_catalog() {
    let code = [
        0xd7460004, 0x04010604, 0xd7460005, 0x04050605, 0x7e0c0206, 0xf40c0201, 0xfa000020,
        0xf40c0401, 0xfa000040, 0xbf8cc07f, 0x7e0e0280, 0x7e100280, 0xf0000308, 0x00040007,
        0xbf8c3f70, 0x7e005d00, 0x7e0402ff, 0x7f800001, 0x7e0602ff, 0xffc3579b, 0xf0200f10,
        0x00020004, 0xbf810000,
    ];
    let catalog = referenced_catalog(&code, &[([8, 8, 1], 0xb88, Some(true))]);
    let (_, k) = catalog
        .first_key_value()
        .expect("guarded 2D read, RSQ and 3D store");
    assert_eq!(k.table_abi, 1);
    assert_eq!(k.image_read.unwrap().load_offset, 64);
    assert_eq!(k.image_store.unwrap().load_offset, 32);
    assert_eq!(k.image_read.unwrap().user_pair, 2);
    assert_eq!(k.image_store.unwrap().user_pair, 2);
    let mut c = String::new();
    emit(&catalog, &mut c).unwrap();
    assert!(c.contains(".table_abi = 1"));
    if let Some(path) = std::env::var_os("RELIFT_IMAGE_RSQ_CATALOG") {
        relift_cache::write_if_changed(std::path::Path::new(&path), c.as_bytes()).unwrap();
    }
}

#[test]
fn guarded_descriptor_wait_allows_only_completed_vcc_reads() {
    let binding = |words: &[u32]| {
        let (_, p) = reachable(&bytes(words)).unwrap();
        relift_gpu_amdgpu::cfg::compute::program_image_bindings(&p, 4)
    };
    let mut complete = image_store_with_own_base();
    complete.splice(7..7, [0x4200006a, 0x3f800000, 0x4202026b, 0x3f800000]);
    complete.splice(5..5, [0xf4041a84, 0xfa000000, 0xbf8cc07f]);
    binding(&complete).unwrap();

    let mut pending = image_store_with_own_base();
    pending.splice(7..7, [0xf4041a84, 0xfa000000, 0x4200006a, 0x3f800000]);
    assert_eq!(
        binding(&pending).unwrap_err(),
        "V_MADAK_F32 reads VCC before pending scalar loads complete"
    );
}

const GUARDED_LINEAR_IMAGE_STORE: [u32; 9] = [
    0xd7460000, 0x04010e04, 0x7e020300, 0xf40c0201, 0xfa000010, 0xbf8cc07f, 0xf0200100, 0x00020100,
    0xbf810000,
];

#[test]
fn guarded_linear_math_projects_both_waves() {
    let mut code = GUARDED_LINEAR_IMAGE_STORE[..3].to_vec();
    code.extend([
        0x7e0402f0, 0x7e060280, 0x7e020cf9, 0x00060600, 0x100204f9, 0x06060601, 0x7d8406f9,
        0x06061000, 0xbe98246a, 0xbf880002, 0x7e026702, 0x7e026d01, 0xbefe0418, 0x7e026701,
        0x7e026d01,
    ]);
    code.extend_from_slice(&GUARDED_LINEAR_IMAGE_STORE[3..]);
    let catalog = referenced_catalog(&code, &[([128, 1, 1], 0x88, Some(true))]);
    let (_, k) = catalog.first_key_value().expect("linear math");
    assert_eq!(k.table_abi, 2);
    assert!(k.image_store_1d);
    if let Some(path) = std::env::var_os("RELIFT_LINEAR_MATH_CATALOG") {
        let mut c = String::new();
        emit(&catalog, &mut c).unwrap();
        relift_cache::write_if_changed(std::path::Path::new(&path), c.as_bytes()).unwrap();
    }
    let size = k
        .spv
        .windows(6)
        .find(|op| op[0] == 0x0006_0010 && op[2] == 17)
        .unwrap();
    assert_eq!(size[3..], [64, 1, 1]);
}

#[test]
fn guarded_linear_image_store_enters_catalog() {
    let (_, p) = reachable(&bytes(&GUARDED_LINEAR_IMAGE_STORE)).unwrap();
    let binding = relift_gpu_amdgpu::cfg::compute::program_image_bindings(&p, 4).unwrap();
    assert_eq!(binding.bindings.len(), 1);
    assert_eq!(binding.bindings[0].descriptor.user_pair, 2);
    assert_eq!(binding.bindings[0].descriptor.load_offset, 0x10);
    let launch = [([128, 1, 1], 0x88, Some(true))];
    let o = Options {
        wave64: true,
        float_mode: 0xc0,
        ieee: false,
        ..Options::compute_wave(4, [128, 1, 1], 1, 0)
    };
    relift_gpu_amdgpu::lower::lower_ps5_live_v2(&p, &o).unwrap();
    let catalog = referenced_catalog(&GUARDED_LINEAR_IMAGE_STORE, &launch);
    assert_eq!(catalog.len(), 1);
    assert!(catalog.values().next().unwrap().image_store_1d);
    for (at, bits, reason) in [
        (6, 0x200, "DMASK"),
        (6, 8, "live view needs one compute wave"),
        (5, 0x100, "Wait"),
        (4, 4, "descriptor root or range"),
        (1, 0x200, "not affine"),
    ] {
        let mut bad = GUARDED_LINEAR_IMAGE_STORE;
        bad[at] ^= bits;
        let (_, p) = reachable(&bytes(&bad)).unwrap();
        if at == 6 {
            let err = relift_gpu_amdgpu::cfg::compute::program_image_bindings(&p, 4).unwrap_err();
            assert!(err.contains(if bits == 8 { "DIM" } else { "DMASK" }));
        }
        let err = relift_gpu_amdgpu::lower::lower_ps5_live_v2(&p, &o).unwrap_err();
        assert!(err.to_string().contains(reason), "{at}: {err}");
        assert!(referenced_catalog(&bad, &launch).is_empty());
    }
    if let Some(path) = std::env::var_os("RELIFT_IMAGE_LINEAR_CATALOG") {
        let mut c = String::new();
        emit(&catalog, &mut c).unwrap();
        relift_cache::write_if_changed(std::path::Path::new(&path), c.as_bytes()).unwrap();
    }
}

#[test]
fn guarded_linear_image_store_preserves_the_entry_pair_across_mask_joins() {
    let code = [
        0xd7460000, 0x04010e04, 0x7e020300, 0xf4040101, 0xfa000030, 0xbf8cc07f, 0xbe80086a,
        0xbefe0400, 0xbf880001, 0xbf800000, 0xf4080101, 0xfa000000, 0xbf8cc07f, 0xf4200402,
        0xfa00000c, 0xf4240302, 0xfa000004, 0xbf8cc07f, 0x8a900c08, 0x8c900c08, 0xbe902408,
        0xd4010000, 0x00000902, 0xf4280102, 0xfa000030, 0xbf8cc07f, 0xbefe0400, 0xf40c0001,
        0xfa000010, 0xbf8cc07f, 0xf0200100, 0x00000100, 0xbf810000,
    ];
    let launch = [([128, 1, 1], 0x88, Some(true))];
    let mut control = code[..3].to_vec();
    control.extend_from_slice(&code[27..]);
    assert_eq!(referenced_catalog(&control, &launch).len(), 1);
    let (_, p) = reachable(&bytes(&code)).unwrap();
    let plan = relift_gpu_amdgpu::cfg::compute::program_image_bindings(&p, 4).unwrap();
    assert_eq!(plan.bindings[0].descriptor.user_pair, 2);
    let o = Options {
        wave64: true,
        float_mode: 0xc0,
        ieee: false,
        ..Options::compute_wave(4, [128, 1, 1], 1, 0)
    };
    relift_gpu_amdgpu::cfg::compute::image_store::prove(&p, &o).unwrap();
    relift_gpu_amdgpu::lower::lower_ps5_live_v2(&p, &o).unwrap();
    assert_eq!(referenced_catalog(&code, &launch).len(), 1);
    for (at, word) in [(9, 0xbe820380), (9, 0xbe830380), (29, 0xbf800000)] {
        let mut bad = code;
        bad[at] = word;
        assert!(referenced_catalog(&bad, &launch).is_empty());
    }
    for (at, word) in [(29, 0xbe840380), (30, 0xbefe0480)] {
        let mut bad = code.to_vec();
        bad.insert(at, word);
        assert!(referenced_catalog(&bad, &launch).is_empty());
    }
}

const COS_KERNEL: [u32; 8] = [
    0x34020082, 0xdc308000, 0x02000001, 0xbf8c0000, 0x7e086d02, 0xdc708000, 0x00000401, 0xbf810000,
];

#[test]
fn guarded_cos_catalog_links_data_only_for_cos() {
    let states = [([64, 1, 1], 0x84, Some(true))];
    let mut shaders = Shaders::default();
    let copy = [0x34020082, 0x7e080300, 0xdc708000, 0x00000401, 0xbf810000];
    shaders.compute = referenced_catalog(&copy, &states);
    assert_eq!(shaders.compute.len(), 1);
    assert!(!shaders.has_cos_table());
    let mut c = String::new();
    emit(&shaders.compute, &mut c).unwrap();
    assert!(!c.contains("rl_orbis_cos_table"));
    if let Some(path) = std::env::var_os("RELIFT_COS_CONTROL_CATALOG") {
        relift_cache::write_if_changed(std::path::Path::new(&path), c.as_bytes()).unwrap();
    }
    shaders.compute = referenced_catalog(&COS_KERNEL, &states);
    assert_eq!(shaders.compute.len(), 1);
    assert!(shaders.has_cos_table());
    c.clear();
    emit(&shaders.compute, &mut c).unwrap();
    assert!(c.contains(".table_abi = 2, .cos_table_zstd = rl_orbis_cos_table"));
    if let Some(path) = std::env::var_os("RELIFT_COS_CATALOG") {
        relift_cache::write_if_changed(std::path::Path::new(&path), c.as_bytes()).unwrap();
    }
}

const COS_RSQ_KERNEL: [u32; 13] = [
    0x34020083, 0xdc308000, 0x02000001, 0xbf8c0000, 0x7e086d02, 0x7e0602ff, 0x40800000, 0x7e0a5d03,
    0xdc708000, 0x00000401, 0xdc708004, 0x00000501, 0xbf810000,
];

#[test]
fn guarded_cos_rsq_multiwave_catalog_uses_one_table() {
    let catalog = referenced_catalog(&COS_RSQ_KERNEL, &[([128, 1, 1], 0x88, Some(true))]);
    let (key, k) = catalog
        .first_key_value()
        .expect("guarded two-wave COS and RSQ");
    assert_eq!(
        (key.threads, key.rsrc2, key.wave64),
        ([128, 1, 1], 0x88, true)
    );
    assert_eq!(k.table_abi, 2);
    assert_eq!(
        k.spv
            .windows(4)
            .filter(|w| *w == [0x0004_0047, w[1], 33, 2])
            .count(),
        1
    );
    if let Some(path) = std::env::var_os("RELIFT_COS_RSQ_CATALOG") {
        let mut c = String::new();
        emit(&catalog, &mut c).unwrap();
        relift_cache::write_if_changed(std::path::Path::new(&path), c.as_bytes()).unwrap();
    }
}

const XYZ_GRID: [u32; 16] = [
    0x7e060204, 0x7e080205, 0x7e0a0206, 0x340c0283, 0x380c0d00, 0x340e0686, 0x380c0d07, 0x340e0889,
    0x380c0d07, 0x340e0a8c, 0x380c0d07, 0x340e0c82, 0xdc708000, 0x00000607, 0xbbfd0000, 0xbf810000,
];

#[test]
fn guarded_xyz_grid_enters_catalog() {
    let catalog = referenced_catalog(&XYZ_GRID, &[([8, 8, 1], 0xb88, Some(true))]);
    let (key, kernel) = catalog
        .first_key_value()
        .expect("guarded 3-D grid must be admitted");
    assert_eq!(
        (key.threads, key.rsrc2, key.wave64),
        ([8, 8, 1], 0xb88, true)
    );
    assert_eq!(
        (kernel.view_abi, kernel.raw, kernel.pair, kernel.first),
        (2, false, 0, 0)
    );
    if let Some(path) = std::env::var_os("RELIFT_XYZ_GRID_CATALOG") {
        let mut c = String::new();
        emit(&catalog, &mut c).unwrap();
        relift_cache::write_if_changed(std::path::Path::new(&path), c.as_bytes()).unwrap();
    }
}

#[test]
fn live_views_use_each_referenced_headers_exact_wave_and_launch() {
    let states = [
        ([8, 8, 1], 0x0984, Some(true)),
        ([4, 4, 4], 0x1384, Some(true)),
        ([64, 1, 1], 0x84, Some(true)),
        ([8, 4, 1], 0x0904, Some(false)),
        ([3, 2, 2], 0x1004, Some(false)),
        ([3, 2, 2], 0x1004, Some(true)),
    ];
    let control = referenced_catalog(&CHAIN, &[([1; 3], 0x84, Some(true))]);
    assert_eq!(control.len(), 1);
    let mut mixed = states.to_vec();
    mixed.push(([7, 1, 1], 0x84, None));
    let catalog = referenced_catalog(&CHAIN, &mixed);
    let mut c = String::new();
    let (_, count) = emit(&catalog, &mut c).unwrap();
    eprintln!("live catalog: singleton={} exact={count}", control.len());
    assert_eq!(count, states.len());
    assert_eq!(c.matches(".view_abi = 2").count(), count);
    let (_, program) = reachable(&bytes(&CHAIN)).unwrap();
    for (threads, rsrc2, wave) in states {
        let wave64 = wave.unwrap();
        let (_, kernel) = catalog
            .iter()
            .find(|(k, _)| (k.threads, k.rsrc2, k.wave64) == (threads, rsrc2, wave64))
            .unwrap();
        let mut o = Options::compute_wave(2, threads, (rsrc2 >> 7) & 7, (rsrc2 >> 11) & 3);
        o.wave64 = wave64;
        o.float_mode = 0xc0;
        o.ieee = false;
        let expected = relift_gpu_amdgpu::lower::lower_ps5_live_v2(&program, &o).unwrap();
        assert_eq!(kernel.spv, expected);
    }
}

const IDS: [u32; 28] = [
    0x7e060208, 0x7e080209, 0x7e0a020a, 0x340c0283, 0x340e0486, 0x380c0d00, 0x380c0d07, 0x340e0686,
    0x380c0d07, 0x340e0887, 0x380c0d07, 0x340e0a88, 0x380c0d07, 0x340c0c85, 0xdc708000, 0x00000006,
    0xdc708004, 0x00000106, 0xdc708008, 0x00000206, 0xdc70800c, 0x00000306, 0xdc708010, 0x00000406,
    0xdc708014, 0x00000506, 0xbbfd0000, 0xbf810000,
];

const LDS: [u32; 12] = [
    0x7e020280, 0x7e0402a5, 0xd8340000, 0x00000201, 0xbf8c0000, 0xd8d80000, 0x03000001, 0xbf8c0000,
    0xdc708000, 0x00000301, 0xbbfd0000, 0xbf810000,
];

#[test]
fn live_views_preserve_direct_store_ids_and_lds_allocation() {
    let cases = [
        ("ids98", IDS.as_slice(), [8, 8, 1], 0x1390, 7, 2, 0),
        ("lds98", LDS.as_slice(), [1; 3], 0x8010, 0, 0, 1),
    ];
    let mut counts = Vec::new();
    for (name, shader, threads, rsrc2, groups, components, blocks) in cases {
        let catalog = referenced_catalog(shader, &[(threads, rsrc2, Some(true))]);
        let mut c = String::new();
        let (_, count) = emit(&catalog, &mut c).unwrap();
        eprintln!("live catalog: {name}={count}");
        counts.push(count);
        let (_, program) = reachable(&bytes(shader)).unwrap();
        let mut o = Options::compute_wave(8, threads, groups, components);
        o.wave64 = true;
        o.float_mode = 0xc0;
        o.ieee = false;
        o.workgroup.as_mut().unwrap().lds_blocks = blocks;
        let expected = relift_gpu_amdgpu::lower::lower_ps5_live_v2(&program, &o).unwrap();
        for (key, kernel) in catalog {
            assert!(key.wave64 && !key.group_store && !kernel.raw);
            assert_eq!((key.threads, key.rsrc2), (threads, rsrc2));
            assert_eq!((kernel.view_abi, kernel.pair, kernel.first), (2, 0, 0));
            assert_eq!(kernel.spv, expected);
            assert!(c.contains(".pointer_pair = 1, .raw_buffer = false, .displacement = 0"));
        }
    }
    assert_eq!(counts, [1, 1]);
}

#[test]
fn multiwave_branch_and_shared_atomic() {
    let shader = [
        0xf4080400, 0xfa000010, 0xbf8c0000, 0xf4280308, 0xfa000000, 0xbf8c0000, 0xf4240506,
        0xfa000000, 0xbf8c0000, 0xf4200586, 0x2a000000, 0xbf8c0000, 0xe0300000, 0x80030900,
        0xbf8c0000, 0x4a121216, 0x7e0a0500, 0xbf068005, 0xbf840002, 0xbe860381, 0xbf820001,
        0xbe860382, 0xbf800000, 0x7e020204, 0x34040287, 0x38040500, 0x34060484, 0x4a060709,
        0x7e080205, 0x7e0a0206, 0x4c0c0900, 0x7e0e0280, 0xdc708000, 0x00000203, 0xdc708004,
        0x00000403, 0xdc708008, 0x00000503, 0xdc70800c, 0x00000603, 0xdcc88000, 0x00000507,
        0xbf8c0000, 0xbbfd0000, 0xbf810000,
    ];
    let states = [
        ([128, 1, 1], 0x88, Some(false)),
        ([128, 1, 1], 0x88, Some(true)),
    ];
    let catalog = referenced_catalog(&shader, &states);
    let (_, program) = reachable(&bytes(&shader)).unwrap();
    let mut barrier = shader;
    barrier[22] = 0xbf8a0000;
    let (_, blocked) = reachable(&bytes(&barrier)).unwrap();
    assert!(referenced_catalog(&barrier, &states).is_empty());
    for wide in [true, false] {
        let mut o = Options::compute_wave(4, [128, 1, 1], 1, 0);
        o.wave64 = wide;
        o.float_mode = 0xc0;
        o.ieee = false;
        assert!(relift_gpu_amdgpu::lower::lower_ps5_live_v1(&program, &o).is_err());
        let refusal = relift_gpu_amdgpu::lower::lower_ps5_live_v2(&blocked, &o).unwrap_err();
        assert!(refusal.to_string().contains("S_BARRIER"));
        let spv = relift_gpu_amdgpu::lower::lower_ps5_live_v2(&program, &o).unwrap();
        let (_, kernel) = catalog.iter().find(|(k, _)| k.wave64 == wide).unwrap();
        assert_eq!(kernel.spv, spv);
        assert_eq!((kernel.view_abi, kernel.pair, kernel.first), (2, 0, 16));
    }
    if let Some(path) = std::env::var_os("RELIFT_MULTIWAVE_CATALOG") {
        let mut c = String::new();
        emit(&catalog, &mut c).unwrap();
        relift_cache::write_if_changed(std::path::Path::new(&path), c.as_bytes()).unwrap();
    }
}

#[test]
fn multiwave_preserves_subword_store_refusals() {
    for (first, second, name) in [
        (0xdc608000, 0x00000203, "GLOBAL_STORE_BYTE"),
        (0xdc688000, 0x00000203, "GLOBAL_STORE_SHORT"),
        (0xe0600000, 0x80030200, "BUFFER_STORE_BYTE"),
        (0xe0680000, 0x80030200, "BUFFER_STORE_SHORT"),
    ] {
        let (_, program) = reachable(&bytes(&[first, second, 0xbf810000])).unwrap();
        for wide in [true, false] {
            let mut o = Options::compute_wave(4, [128, 1, 1], 1, 0);
            o.wave64 = wide;
            let refusal = relift_gpu_amdgpu::lower::lower_ps5_live_v2(&program, &o).unwrap_err();
            assert!(refusal.to_string().contains(name), "{refusal}");
        }
    }
}

#[test]
fn multiwave_exact_header() {
    for wide in [true, false] {
        let catalog = referenced_catalog(&CHAIN, &[([128, 1, 1], 0x88, Some(wide))]);
        assert_eq!(catalog.len(), 1, "wide={wide}");
    }
    let invalid = [
        ([128, 1, 1], 0x88, None),
        ([128, 1, 1], 0x84, Some(true)),
        ([64, 2, 1], 0x88, Some(true)),
        ([127, 1, 1], 0x88, Some(false)),
        ([129, 1, 1], 0x88, Some(true)),
    ];
    assert!(referenced_catalog(&CHAIN, &invalid).is_empty());
}

#[test]
fn live_views_refuse_invalid_state_and_unproven_roots() {
    let invalid = [
        ([0, 1, 1], 0x84, Some(false)),
        ([33, 1, 1], 0x84, Some(false)),
        ([4, 4, 5], 0x84, Some(true)),
        ([u32::MAX, u32::MAX, 1], 0x84, Some(true)),
        ([2, 1, 1], 0x84, None),
        ([1; 3], 0x85, Some(true)),
        ([1; 3], 0x484, Some(true)),
        ([1; 3], 0x1884, Some(true)),
        ([1; 3], 0x408084, Some(true)),
        ([1; 3], 0xa2, Some(true)),
    ];
    assert!(referenced_catalog(&CHAIN, &invalid).is_empty());
    assert!(referenced_catalog(&LDS, &[([1; 3], 0x10, Some(true))]).is_empty());
    let state = [([8, 8, 1], 0x1390, Some(true))];
    for prefix in [0xbe800380, 0xbf8a0000] {
        let mut shader = vec![prefix];
        shader.extend(IDS);
        assert!(referenced_catalog(&shader, &state).is_empty());
    }
    let mut wrong_pair = IDS;
    wrong_pair[15] |= 8 << 16;
    assert!(referenced_catalog(&wrong_pair, &state).is_empty());
}

#[test]
fn native_scalar_pointer_chain_gets_a_checked_view_catalog_entry() {
    let catalog = referenced_catalog(&CHAIN, &[([1; 3], 0x84, Some(true))]);
    assert_eq!(catalog.len(), 1);
    let mut c = String::new();
    emit(&catalog, &mut c).unwrap();
    assert!(c.contains(".view_abi = 2"));
}

#[test]
fn native_single_lane_preserves_an_assembled_vsharp_recipe() {
    let code = bytes(&[
        0xbe900300, 0xbe910301, 0xbe920302, 0xbe930303, 0xbe931d98, 0xe0300000, 0x80040000,
        0xbf8c0000, 0xe0700004, 0x80040000, 0xbf810000,
    ]);
    let mut catalog = Catalog::new();
    let got = add(
        &mut catalog,
        0x300,
        &code,
        0x88,
        0xc0000,
        [1, 1, 1],
        Some(width::Extent {
            bytes: code.len(),
            wave64: Some(true),
        }),
    );
    assert!(got.is_ok(), "{got:?}");
    let mut emitted = String::new();
    emit(&catalog, &mut emitted).unwrap();
    assert!(emitted.contains(".recipe = recipe0"));
    let mut across = code.clone();
    across.splice(20..20, bytes(&[0xbf840001, 0xbf800000]));
    let (_, inst) = reachable(&across).unwrap();
    assert!(recipe::build(&inst, 4).is_some());
    across[24..28].copy_from_slice(&0xbe930380u32.to_le_bytes());
    let (_, inst) = reachable(&across).unwrap();
    assert!(recipe::build(&inst, 4).is_none());
}

#[test]
fn vcc_recipe_keeps_each_half_and_kills_written_words() {
    let prefix = [0xbeea0400, 0xbe920302, 0xbe930303, 0xbe931d98];
    let suffix = [
        0xe0300000, 0x80040000, 0xbf8c0000, 0xe0700004, 0x80040000, 0xbf810000,
    ];
    let prove = |between: &[u32], low: u32, high: u32| {
        let code = bytes(&[prefix.as_slice(), between, &[low, high], suffix.as_slice()].concat());
        let (_, inst) = reachable(&code).unwrap();
        recipe::build(&inst, 4)
    };
    let low = 0xbe90036a;
    let high = 0xbe91036b;
    assert!(
        prove(&[], low, high).is_some(),
        "VCC pair copied from user SGPRs"
    );
    assert!(
        prove(&[0x806a8100], 0xbe900300, high).is_some(),
        "S_ADD to low must preserve high"
    );
    assert!(prove(&[0x806a8100], low, high).is_none(), "S_ADD kills low");
    assert!(
        prove(&[0x806b8100], low, high).is_none(),
        "S_ADD kills high"
    );
    assert!(
        prove(&[0x7d840f02], low, high).is_none(),
        "implicit compare kills both"
    );
    assert!(
        prove(&[0x50140f02], low, high).is_none(),
        "implicit carry kills both"
    );
    assert!(
        prove(&[0xd4c2006a, 0x00000902], low, high).is_none(),
        "explicit compare kills both"
    );
    assert!(
        prove(&[0xd4c2000a, 0x00000902], low, high).is_some(),
        "compare to s10 does not kill VCC"
    );
    assert!(
        prove(&[0xd70f6a0a, 0x00000902], low, high).is_none(),
        "explicit carry kills both"
    );
    let code = bytes(&[prefix.as_slice(), &[low, high], suffix.as_slice()].concat());
    let mut catalog = Catalog::new();
    add(
        &mut catalog,
        0x300,
        &code,
        0x88,
        0xc0000,
        [1, 1, 1],
        Some(width::Extent {
            bytes: code.len(),
            wave64: Some(true),
        }),
    )
    .unwrap();
    let mut emitted = String::new();
    emit(&catalog, &mut emitted).unwrap();
    assert!(emitted.contains(".recipe = recipe0"));
}

#[test]
fn native_wave64_raw_copy_uses_multiple_low_lanes() {
    let code = bytes(&[
        0x3402_0082,
        0xe030_1000,
        0x8000_0401,
        0xbf8c_0000,
        0xe070_1100,
        0x8000_0401,
        0xbf81_0000,
    ]);
    let (_, program) = reachable(&code).unwrap();
    let mut options = Options::compute_wave(4, [3, 1, 1], 1, 0);
    options.wave64 = true;
    let spv = Isa::Ps5
        .lower(&program, &options)
        .expect("three active lanes of one native wave64 raw copy");
    assert_eq!(spv[0], 0x0723_0203);
}

fn assert_same_emitted_compute(before: &Catalog, after: &Catalog) {
    let mut old_c = String::new();
    let mut new_c = String::new();
    assert_eq!(
        emit(before, &mut old_c).unwrap(),
        emit(after, &mut new_c).unwrap()
    );
    assert_eq!(old_c.as_bytes(), new_c.as_bytes());
}

#[test]
fn verified_header_keeps_width_even_when_launch_state_is_unsupported() {
    let mut image = vec![0; 0x404];
    image[..8].copy_from_slice(b"1234\x18\0\0\0");
    image[32..40].copy_from_slice(&64u64.to_le_bytes());
    image[40..48].copy_from_slice(&0xd8u64.to_le_bytes());
    image[64..68].copy_from_slice(&0x120u32.to_le_bytes());
    image[68..72].copy_from_slice(&4u32.to_le_bytes());
    image[88..90].copy_from_slice(&20u16.to_le_bytes());
    image[92] = 9;
    for (i, (r, v)) in [
        (0x207u32, 64u32),
        (0x208, 2),
        (0x209, 1),
        (0x20c, 0),
        (0x20d, 0),
        (0x212, 0xc0000),
        (0x213, 0x188),
        (0x228, 0),
        (0x22a, 0),
    ]
    .into_iter()
    .enumerate()
    {
        let at = 96 + 8 * i;
        image[at..at + 4].copy_from_slice(&r.to_le_bytes());
        image[at + 4..at + 8].copy_from_slice(&v.to_le_bytes());
    }
    image[0x110..0x114].copy_from_slice(&0x8021u32.to_le_bytes());
    image[0x400..0x404].copy_from_slice(&0xbf810000u32.to_le_bytes());
    let mut widths = Widths::default();
    let h = header(&[(0, image.as_slice())], 0, 0x400).unwrap();
    assert_eq!((h.wave64, h.threads), (Some(false), [64, 2, 1]));
    assert!(!h.legacy());
    widths.insert(0x400, &h);
    let rows = widths.emit().unwrap();
    assert_eq!(&rows[..8], b"RLWID\x01\0\0");
    assert_eq!(
        (word(&rows[8..]), word(&rows[20..]), word(&rows[24..])),
        (1, 4, 1)
    );
    assert_eq!(&rows[32..36], &0xbf810000u32.to_le_bytes());
    assert_eq!(&rows[36..], &bytes(&[64, 2, 1, 0xc0000, 0x188, 0]));
    image[0x110..0x114].copy_from_slice(&0x21u32.to_le_bytes());
    let other = header(&[(0, image.as_slice())], 0, 0x400).unwrap();
    assert_eq!(widths.resolve(0x400, other.code), Some(false));
    widths.insert(0x400, &other);
    assert_eq!(widths.resolve(0x400, other.code), None);
    assert_eq!(word(&widths.emit().unwrap()[24..]), 3);
    image[64..68].copy_from_slice(&0x110u32.to_le_bytes());
    let invalid = header(&[(0, image.as_slice())], 0, 0x400).unwrap();
    assert_eq!(invalid.wave64, None);
    let mut known_then_unreadable = Widths::default();
    known_then_unreadable.insert(0x400, &invalid);
    assert_eq!(word(&known_then_unreadable.emit().unwrap()[24..]), 4);
    image[64..68].copy_from_slice(&0x120u32.to_le_bytes());
    let known = header(&[(0, image.as_slice())], 0, 0x400).unwrap();
    known_then_unreadable.insert(0x400, &known);
    assert_eq!(word(&known_then_unreadable.emit().unwrap()[24..]), 6);
    assert_eq!(known_then_unreadable.resolve(0x400, known.code), None);
    let mut known_width = Widths::default();
    let mut h = known;
    let code = bytes(&[
        0x7e08_0200,
        0xdc70_8ffc,
        0x20400,
        0xdc70_8008,
        0x20400,
        0xbf81_0000,
        0,
    ]);
    h.code = &code;
    known_width.insert(0x400, &h);
    let mut data = code.clone();
    data.extend([0; 64]);
    let mut catalog = Catalog::new();
    let result = add_dcb(&mut catalog, 0x400, &data, 4, 0x8f0000, &known_width);
    assert!(result.unwrap_err().contains("wave64"));
    assert!(catalog.is_empty());
    add_dcb(&mut catalog, 0x500, &data, 4, 0x8f0000, &known_width).unwrap();
    assert_eq!(catalog.len(), 1);
    h.wave64 = None;
    let mut unresolved = Widths::default();
    unresolved.insert(0x400, &h);
    let mut full = Catalog::new();
    add_dcb(&mut full, 0x400, &data, 4, 0x8f0000, &unresolved).unwrap();
    assert_eq!(full.keys().next().unwrap().code.len() * 4, code.len());
    h.code = &data[..code.len() + 4];
    unresolved.insert(0x400, &h);
    assert!(unresolved.at_entry(0x400, &data).is_err());
    data[code.len() - 1] ^= 1;
    assert_eq!(known_width.at_entry(0x400, &data).unwrap(), None);
}

#[test]
fn native_wave32_header_preserves_exact_local_shape() {
    let mut image = vec![0; 0x400];
    let shader = bytes(&[
        0x3402_0082,
        0xe030_1000,
        0x8000_0401,
        0xbf8c_0000,
        0xe070_1100,
        0x8000_0401,
        0xbf81_0000,
    ]);
    let (_, program) = reachable(&shader).unwrap();
    assert_eq!(program[0].name(), "V_LSHLREV_B32");
    assert_eq!(program[0].field("VDST"), Some(1));
    assert_eq!(program[0].field("VSRC1"), Some(0));
    assert_eq!(program[1].name(), "BUFFER_LOAD_DWORD");
    assert_eq!(program[1].field("OFFEN"), Some(1));
    assert_eq!(program[3].name(), "BUFFER_STORE_DWORD");
    assert_eq!(program[3].field("OFFSET"), Some(256));
    image[..8].copy_from_slice(b"1234\x18\0\0\0");
    image[32..40].copy_from_slice(&64u64.to_le_bytes());
    image[68..72].copy_from_slice(&(shader.len() as u32).to_le_bytes());
    image[92] = 8;
    for (i, (r, v)) in [
        (0x207, 33),
        (0x208, 1),
        (0x209, 1),
        (0x20c, 0),
        (0x20d, 0),
        (0x212, 0xc0000),
        (0x213, 0x88),
        (0x228, 0),
    ]
    .into_iter()
    .enumerate()
    {
        image[96 + 8 * i..104 + 8 * i].copy_from_slice(&bytes(&[r, v]));
    }
    image[0x200..0x200 + shader.len()].copy_from_slice(&shader);
    let h = header(&[(0x100, &image)], 0x100, 0x300)
        .expect("a paired native shader header must carry the 33-lane launch shape");
    assert!(h.legacy());
    assert_eq!((h.code, h.threads), (shader.as_slice(), [33, 1, 1]));
    let (rsrc2, mode, threads) = (h.rsrc2, h.rsrc1 & 0x8ff000, h.threads);
    let mut before = Catalog::new();
    let mut after = Catalog::new();
    add(&mut before, 0x300, &shader, 0x88, 0xc0000, [33, 1, 1], None).unwrap();
    add(&mut after, 0x300, h.code, rsrc2, mode, threads, None).unwrap();
    assert_same_emitted_compute(&before, &after);
    image[68..72].copy_from_slice(&(shader.len() as u32 + 4).to_le_bytes());
    let mut tails = Catalog::new();
    for tail in [0xdead_beefu32, 0xbeef_dead] {
        image[0x200 + shader.len()..0x204 + shader.len()].copy_from_slice(&tail.to_le_bytes());
        let h = header(&[(0x100, &image)], 0x100, 0x300).unwrap();
        add_header(&mut tails, 0x300, &h).unwrap();
        assert!(tails.keys().any(|k| k.code.last() == Some(&tail)));
    }
    assert_eq!(tails.len(), 2);
    assert!(
        tails
            .values()
            .all(|k| k.spv == after.values().next().unwrap().spv)
    );
    let mut catalog = Catalog::new();
    for n in [2, 33] {
        add(&mut catalog, 0x300, &shader, rsrc2, mode, [n, 1, 1], None).unwrap();
    }
    assert_eq!(catalog.len(), 3);
    assert!(
        catalog
            .keys()
            .any(|key| key.wave64 && key.threads == [2, 1, 1])
    );
    assert!(
        !catalog
            .keys()
            .any(|key| key.wave64 && key.threads == [33, 1, 1])
    );
    for (key, kernel) in &catalog {
        assert!(kernel.raw);
        assert_eq!(kernel.bytes as u32, 256 + 4 * key.threads[0]);
    }
    image[40..48].copy_from_slice(&216i64.to_le_bytes());
    image[64..68].copy_from_slice(&276u32.to_le_bytes());
    image[88..90].copy_from_slice(&20u16.to_le_bytes());
    for (lanes, wide) in [(2u32, true), (2, false), (33, false), (33, true)] {
        image[100..104].copy_from_slice(&lanes.to_le_bytes());
        image[272..276].copy_from_slice(&(u32::from(!wide) << 15).to_le_bytes());
        let h = header(&[(0x100, &image)], 0x100, 0x300).unwrap();
        assert_eq!(h.wave64, Some(wide));
        let mut selected = Catalog::new();
        let result = add_header(&mut selected, 0x300, &h);
        if wide && lanes == 33 {
            assert!(result.unwrap_err().contains("wave64"));
            assert!(selected.is_empty());
        } else {
            result.unwrap();
            assert_eq!(
                selected.keys().map(|k| k.wave64).collect::<Vec<_>>(),
                [wide]
            );
        }
    }
    let mut overlap = shader;
    overlap[16] = 4;
    overlap[17] = 0x10;
    let err = add(
        &mut Catalog::new(),
        0x300,
        &overlap,
        rsrc2,
        mode,
        threads,
        None,
    )
    .unwrap_err();
    assert!(err.contains("overlapping spans"), "{err}");
}

#[test]
fn ps5_group_store_discovery_keeps_the_tgid_x_abi() {
    let mut image = vec![0; 0x400];
    image[..8].copy_from_slice(b"1234\x18\0\0\0");
    image[32..40].copy_from_slice(&64u64.to_le_bytes());
    image[68..72].copy_from_slice(&24u32.to_le_bytes());
    image[92] = 8;
    for (i, (r, v)) in [
        (0x207, 1),
        (0x208, 1),
        (0x209, 1),
        (0x20c, 0),
        (0x20d, 0),
        (0x212, 0xc0000),
        (0x213, 0x84),
        (0x228, 0),
    ]
    .into_iter()
    .enumerate()
    {
        image[96 + 8 * i..104 + 8 * i].copy_from_slice(&bytes(&[r, v]));
    }
    let shader = bytes(&[
        0x7e000202, 0x34000082, 0x7e020202, 0xdc708000, 0x100, 0xbf810000,
    ]);
    image[0x200..0x200 + shader.len()].copy_from_slice(&shader);
    let h = header(&[(0x100, &image)], 0x100, 0x300).expect("one lane with TGID_X");
    assert!(h.legacy());
    assert_eq!(h.code, shader.as_slice());
    let mut catalog = Catalog::new();
    add(
        &mut catalog,
        0x300,
        h.code,
        h.rsrc2,
        h.rsrc1 & 0x8ff000,
        h.threads,
        None,
    )
    .unwrap();
    let mut before = Catalog::new();
    add(&mut before, 0x300, &shader, 0x84, 0xc0000, [1, 1, 1], None).unwrap();
    assert_same_emitted_compute(&before, &catalog);
    let mut output = String::new();
    assert_eq!(emit(&catalog, &mut output).unwrap().1, 1);
    assert!(output.contains(".group_store = true"));
    assert!(output.contains(".rsrc2 = 0x84"));
    for bit in [6, 13, 14, 24, 25, 26, 27, 28, 29, 30] {
        image[148..152].copy_from_slice(&(0x84u32 | (1 << bit)).to_le_bytes());
        assert!(!header(&[(0x100, &image)], 0x100, 0x300).unwrap().legacy());
    }
}

#[test]
fn control_flow_is_bounded_by_file_data() {
    for (code, reason) in [
        (vec![0xbf82_0001, 0xbf81_0000], "outside"),
        (vec![0xbe80_2008], "S_SETPC_B64"),
        (vec![0xbf89_0001, 0xdc70_8000, 0x400, 0xbf81_0000], "inside"),
        (vec![0xbf82_ffff], "backward"),
    ] {
        let err = reachable(&bytes(&code)).unwrap_err();
        assert!(err.contains(reason), "{err}");
    }
    let code = [0xbf82_0001, 0xffff_ffff, 0xbf81_0000];
    let (raw, program) = reachable(&bytes(&code)).unwrap();
    assert_eq!(raw, code);
    assert_eq!(program[2].name(), "S_ENDPGM");
}

#[test]
fn code_and_abi_identify_the_kernel_not_its_address() {
    let code = bytes(&[
        0x7e08_0200,
        0xdc70_8ffc,
        0x20400,
        0xdc70_8008,
        0x20400,
        0xbf81_0000,
    ]);
    let mut catalog = Catalog::new();
    for (pc, users) in [(256, 4), (512, 4), (512, 5)] {
        add(
            &mut catalog,
            pc,
            &code,
            users << 1,
            0x8f0000,
            [1, 1, 1],
            None,
        )
        .unwrap();
    }
    assert_eq!(catalog.len(), 2);
    for k in catalog.values() {
        assert_eq!((k.pair, k.first, k.bytes), (2, -4, 16));
    }
    for (code, reason) in [
        (vec![0xe070_0010, 0x1402_0a14, 0xbf81_0000], "V# in s[8:11]"),
        (vec![0x7e00_0202, 0xdc70_8000, 0x400, 0xbf81_0000], "v0"),
        (
            vec![0xdc70_8000, 0x400, 0xdc70_8000, 0x20400, 0xbf81_0000],
            "single",
        ),
    ] {
        let err = add(
            &mut catalog,
            256,
            &bytes(&code),
            8,
            0x8f0000,
            [1, 1, 1],
            None,
        )
        .unwrap_err();
        assert!(err.contains(reason), "{err}");
    }
}

const INDEXED_SHARED: &[u32] = &[
    0x7e08_0280,
    0x7e0a_0282,
    0x7e0c_0283,
    0x7e0e_0284,
    0xe030_2000,
    0x8000_0400,
    0xbf8c_0000,
    0xe078_2004,
    0x8000_0400,
    0xbf81_0000,
];

const INDEXED_SPLIT: &[u32] = &[
    0xe030_2000,
    0x8000_0400,
    0xbf8c_0000,
    0xe070_2004,
    0x8001_0400,
    0xbf81_0000,
];

#[test]
fn indexed_user_buffer_shared_tuple_catalog() {
    indexed_user_buffer_catalog(INDEXED_SHARED, 0x88, "BUFFER_STORE_DWORDX4", "shared");
}

#[test]
fn indexed_user_buffer_two_tuple_catalog() {
    indexed_user_buffer_catalog(INDEXED_SPLIT, 0x90, "BUFFER_STORE_DWORD", "split");
}

#[test]
fn indexed_user_buffer_reversed_tuple_catalog() {
    let code = [
        0xe030_2008,
        0x8001_0400,
        0xbf8c_0000,
        0xe070_2000,
        0x8000_0400,
        0xbf81_0000,
    ];
    indexed_user_buffer_catalog(&code, 0x90, "BUFFER_STORE_DWORD", "reverse");
}

#[test]
fn indexed_user_buffer_three_tuple_catalog() {
    let code = [
        0xe038_2000,
        0x8001_0400,
        0xe030_2004,
        0x8000_0800,
        0xbf8c_0000,
        0x3a08_0908,
        0xe078_2004,
        0x8002_0400,
        0xbf81_0000,
    ];
    indexed_user_buffer_catalog(&code, 0x98, "BUFFER_STORE_DWORDX4", "triple");
}

#[test]
fn indexed_user_buffer_scalar_catalog() {
    let code = [
        0xf420_0404,
        0xfa00_0004,
        0xe030_2000,
        0x8000_0400,
        0xbf8c_0000,
        0x3a08_0810,
        0xe070_2004,
        0x8001_0400,
        0xbf81_0000,
    ];
    indexed_user_buffer_catalog(&code, 0x98, "BUFFER_STORE_DWORD", "scalar");
}

#[test]
fn indexed_user_buffer_copied_catalog() {
    let code = [
        0xbe94_0408,
        0xbe96_030a,
        0xbe97_030b,
        0xf420_040a,
        0xfa00_0004,
        0xe030_2000,
        0x8000_0400,
        0xbf8c_0000,
        0x3a08_0810,
        0xe070_2004,
        0x8001_0400,
        0xbf81_0000,
    ];
    indexed_user_buffer_catalog(&code, 0x98, "BUFFER_STORE_DWORD", "copied");
}

#[test]
fn indexed_user_buffer_mixed_copy() {
    let mut code = [
        0xbe94_0408,
        0xbe96_030a,
        0xbe97_0303,
        0xf420_040a,
        0xfa00_0004,
        0xe030_2000,
        0x8000_0400,
        0xbf8c_0000,
        0xe070_2004,
        0x8001_0400,
        0xbf81_0000,
    ];
    let (_, ins) = reachable(&bytes(&code)).unwrap();
    assert!(matches!(
        indexed_buffer::prove(&ins, 12),
        Err("indexed_vsharp_mixed_tuple")
    ));
    code[2] = 0xbe97_030b;
    code[4] |= 1;
    let (_, ins) = reachable(&bytes(&code)).unwrap();
    assert!(matches!(
        indexed_buffer::prove(&ins, 12),
        Err("indexed_vsharp_scalar_offset")
    ));
}

#[test]
fn indexed_user_buffer_real_sdwa() {
    let code = [&[0x7d8a_00f9, 0x0606_1000][..], INDEXED_SPLIT].concat();
    indexed_user_buffer_catalog(&code, 0x90, "BUFFER_STORE_DWORD", "sdwa");
}

#[test]
fn indexed_user_buffer_real_cmpx() {
    let code = [
        0x7e0e_02f2,
        0x7c26_0eff,
        0x3f00_0000,
        0xf420_0404,
        0xfa00_0004,
        0xe030_2000,
        0x8000_0400,
        0xbf8c_0000,
        0x3a08_0810,
        0xe070_2004,
        0x8001_0400,
        0xbf81_0000,
    ];
    indexed_user_buffer_catalog(&code, 0x98, "BUFFER_STORE_DWORD", "cmpx");
}

#[test]
fn indexed_user_buffer_real_literal() {
    let code = [&[0xd76f_000a, 0x0401_00ff, 0x1234_5678][..], INDEXED_SHARED].concat();
    indexed_user_buffer_catalog(&code, 0x88, "BUFFER_STORE_DWORDX4", "literal");
}

#[test]
fn indexed_user_buffer_sdwa_mask_clobber() {
    let code = [&[0x7d8a_00f9, 0x0606_8000][..], INDEXED_SPLIT].concat();
    let (_, ins) = reachable(&bytes(&code)).unwrap();
    assert!(matches!(
        indexed_buffer::prove(&ins, 8),
        Err("indexed_vsharp_modified_tuple")
    ));
}

#[test]
fn indexed_user_buffer_real_shifted() {
    let code = [
        0xbe94_0309,
        0xbe95_030a,
        0xbe96_030b,
        0xbe97_030c,
        0xf420_0400,
        0xfa00_0004,
        0xe030_2000,
        0x8005_0400,
        0xbf8c_0000,
        0x3a08_0810,
        0xe070_2004,
        0x8001_0400,
        0xbf81_0000,
    ];
    indexed_user_buffer_catalog(&code, 0x9a, "BUFFER_STORE_DWORD", "shifted");
}

#[test]
fn indexed_user_buffer_overlapping_origins() {
    let mut overlap = [
        &[0xbe94_0301, 0xbe95_0302, 0xbe96_0303, 0xbe97_0304][..],
        INDEXED_SPLIT,
    ]
    .concat();
    overlap[5] = 0x8005_0400;
    let (_, ins) = reachable(&bytes(&overlap)).unwrap();
    assert!(matches!(
        indexed_buffer::prove(&ins, 8),
        Err("indexed_vsharp_overlapping_tuples")
    ));
}

#[test]
fn indexed_user_buffer_real_register_offset() {
    let mut code = [
        0xbe94_0309,
        0xbe95_030a,
        0xbe96_030b,
        0xbe97_030c,
        0xf420_0400,
        0x1000_0004,
        0xe030_2000,
        0x8005_0400,
        0xbf8c_0000,
        0x3a08_0810,
        0xe070_2004,
        0x8001_0400,
        0xbf81_0000,
    ];
    indexed_user_buffer_catalog(&code, 0x9a, "BUFFER_STORE_DWORD", "register");
    for bad in [0x101f_fffc, 0xf800_0004, 0xd800_0004] {
        code[5] = bad;
        let (_, ins) = reachable(&bytes(&code)).unwrap();
        assert!(matches!(
            indexed_buffer::prove(&ins, 13),
            Err("indexed_vsharp_scalar_offset")
        ));
    }
}

#[test]
fn indexed_user_buffer_real_saveexec() {
    for (wide, name) in [(false, "save32"), (true, "save64")] {
        let mut code = vec![
            0xe030_2000,
            0x8000_0400,
            0xbe94_0304,
            0xbe95_0305,
            0xbe96_0306,
            0xbe97_0307,
            0xbf8c_0000,
            0xbefe_03c5,
        ];
        if wide {
            code.push(0xbeff_03c5);
        }
        let at = code.len();
        code.extend([
            0xbe90_2881,
            0x8512_8081,
            0x3a08_0810,
            0x3a08_0812,
            0xe070_2000,
            0x8005_0400,
            0xbf81_0000,
        ]);
        let (_, ins) = reachable(&bytes(&code)).unwrap();
        assert!(ins.iter().any(|i| i.name() == "S_ORN2_SAVEEXEC_B64"));
        indexed_wave_catalog(
            &code,
            0x90,
            "BUFFER_STORE_DWORD",
            name,
            if wide { 64 } else { 32 },
            wide,
        );
        for bad in [0xbe94_2881, 0xbe96_2881] {
            code[at] = bad;
            let (_, ins) = reachable(&bytes(&code)).unwrap();
            assert!(matches!(
                indexed_buffer::prove(&ins, 8),
                Err("indexed_vsharp_modified_tuple")
            ));
        }
    }
}

#[test]
fn indexed_user_buffer_real_dpp() {
    for (wide, control, name) in [(false, 0x3b01_0104, "dpp32"), (true, 0xdb0d_0104, "dpp64")] {
        let mut code = vec![
            0xbe94_0309,
            0xbe95_030a,
            0xbe96_030b,
            0xbe97_030c,
            0xf420_0400,
            0x1000_0004,
            0xe030_2000,
            0x8005_0400,
            0xbf8c_0000,
            0x3a08_0810,
            0xbefe_03c5,
        ];
        if wide {
            code.push(0xbeff_03c5);
        }
        let op = code.len();
        code.extend([0x4a08_00fa, control, 0xbefe_03c1]);
        if wide {
            code.push(0xbeff_03c1);
        }
        code.extend([0xe070_2000, 0x8001_0400, 0xbf81_0000]);
        let (_, ins) = reachable(&bytes(&code)).unwrap();
        assert!(
            ins.iter()
                .any(|i| i.encoding().name == "VOP2_VOP_DPP16" && i.name() == "V_ADD_NC_U32")
        );
        indexed_wave_catalog(
            &code,
            0x9a,
            "BUFFER_STORE_DWORD",
            name,
            if wide { 64 } else { 32 },
            wide,
        );
        for (first, second) in [
            (0x4a08_00fa, control | 0x20000),
            (0x4a08_00fa, 0xff01_3004),
            (0x0608_00fa, control),
        ] {
            code[op] = first;
            code[op + 1] = second;
            let (_, ins) = reachable(&bytes(&code)).unwrap();
            assert!(matches!(
                indexed_buffer::prove(&ins, 13),
                Err("indexed_vsharp_dpp16")
            ));
        }
    }
}

fn indexed_user_buffer_catalog(code: &[u32], rsrc2: u32, store: &str, name: &str) {
    indexed_wave_catalog(code, rsrc2, store, name, 4, true);
}

fn indexed_wave_catalog(
    code: &[u32],
    rsrc2: u32,
    store: &str,
    name: &str,
    threads: u32,
    wide: bool,
) {
    let (_, ins) = reachable(&bytes(code)).unwrap();
    assert!(
        ins.iter()
            .any(|i| i.name() == store && i.field("IDXEN") == Some(1))
    );
    let mut shaders = Shaders::default();
    discover_headers(&mut shaders, code, &[([threads, 1, 1], rsrc2, Some(wide))]);
    assert_eq!(shaders.compute.len(), 1, "{}", shaders.live_summary());
    let mut emitted = String::new();
    emit(&shaders.compute, &mut emitted).unwrap();
    assert!(emitted.contains("RL_ORBIS_COMPUTE_INDEXED_USER_BUFFER"));
    if let Some(dir) = std::env::var_os("RELIFT_INDEXED_BUFFER_FIXTURES") {
        let path = std::path::Path::new(&dir).join(format!("compute_indexed_{name}.inc"));
        relift_cache::write_if_changed(&path, emitted.as_bytes()).unwrap();
    }
}

#[test]
fn indexed_user_buffer_near_misses() {
    for (code, users) in [(INDEXED_SHARED, 4), (INDEXED_SPLIT, 8)] {
        for word in 0..users {
            let mut changed = vec![0xbe80_0380 | word << 16];
            changed.extend_from_slice(code);
            let (_, ins) = reachable(&bytes(&changed)).unwrap();
            assert!(matches!(
                indexed_buffer::prove(&ins, users),
                Err("indexed_vsharp_modified_tuple" | "indexed_vsharp_mixed_tuple")
            ));
        }
        let mut unaligned = code.to_vec();
        let store = unaligned.len() - 3;
        unaligned[store] |= 1;
        let (_, ins) = reachable(&bytes(&unaligned)).unwrap();
        assert!(matches!(
            indexed_buffer::prove(&ins, users),
            Err("indexed_vsharp_address_mode")
        ));
    }
}
