use super::Catalog;
use relift_gpu_amdgpu::Decode;

fn catalog(words: &[u32], users: u32) -> Catalog {
    catalog_config(words, users, 2)
}

fn catalog_config(words: &[u32], users: u32, config: u32) -> Catalog {
    catalog_positions(words, users, config, 4, 0)
}

fn catalog_positions(words: &[u32], users: u32, config: u32, format: u32, control: u32) -> Catalog {
    let mut blob = vec![0u8; 200];
    let len = words.len() as u32 * 4;
    blob[..4].copy_from_slice(&192u32.to_le_bytes());
    blob[4..8].copy_from_slice(&len.to_le_bytes());
    let h = &mut blob[8..];
    h[..8].copy_from_slice(b"1234\x18\0\0\0");
    h[24..32].copy_from_slice(&72i64.to_le_bytes());
    h[32..40].copy_from_slice(&112i64.to_le_bytes());
    h[68..72].copy_from_slice(&len.to_le_bytes());
    h[90] = 2;
    h[92] = 4;
    for (pair, (reg, value)) in h[96..].as_chunks_mut::<8>().0.iter_mut().zip([
        (0x1b1u32, config),
        (0x1c3, format),
        (0x207, control),
        (0x1c2, 0),
        (0x206, 0),
        (0x2d5, 0),
        (0x48, 0),
        (0x49, 0),
        (0x4a, 0xc0000),
        (0x4b, users * 2),
    ]) {
        pair[..4].copy_from_slice(&reg.to_le_bytes());
        pair[4..].copy_from_slice(&value.to_le_bytes());
    }
    blob.extend(words.iter().flat_map(|x| x.to_le_bytes()));
    let mut catalog = Catalog::default();
    catalog.packed(0x1000, &blob);
    catalog
}

const END: [u32; 7] = [
    0xf80008cf, 0x07030504, 0xf800020f, 0x07030307, 0xf800021f, 0x03030303, 0xbf810000,
];

#[test]
fn cdbgsys_vertex_preserves_exports() {
    let mut p = vec![0xbf970008, 0x7e080280];
    p.extend(END);
    p.extend([0xbe8e210e, 0xbf82fff6]);
    let debug = catalog(&p, 0);
    p[0] = 0xbf800000;
    let plain = catalog(&p[..9], 0);
    assert_eq!(debug.entries.len(), 2, "{:?}", debug.omitted);
    assert!(debug.entries.values().eq(plain.entries.values()));
}

#[test]
fn vertex_parameter_count_matches_config() {
    for entry in [0x7e080280, 0x7e08027e] {
        for count in [0, 1, 2, 3, 32] {
            let mut words = vec![entry, END[0], END[1]];
            for k in (0..count).rev() {
                words.extend([0xf8000203 + 16 * k, END[3]]);
            }
            words.push(END[6]);
            let config = if count == 0 { 128 } else { (count - 1) * 2 };
            let c = catalog_config(&words, 0, config);
            assert_eq!(c.entries.len(), 2, "{:?}", c.omitted);
            for key in c.entries.keys() {
                assert_eq!(key.requirements & 10, if count > 0 { 2 } else { 0 });
                assert_eq!(key.requirements >> 8, count + 1);
            }
            assert!(catalog_config(&words, 0, config ^ 2).entries.is_empty());
        }
    }
    let mut duplicate = END;
    duplicate[4] = duplicate[2];
    assert!(catalog(&duplicate, 0).entries.is_empty());
    duplicate[4] = 0xf8000210;
    assert!(catalog(&duplicate, 0).entries.is_empty());
}

#[test]
fn direct_vertex_preserves_dense_extra_parameters_only_with_full_exports() {
    let mut words = vec![0x7e080280];
    words.extend(&END[..6]);
    words.extend([0xf800022f, 0x07030504, 0xbf810000]);
    let c = catalog_config(&words, 0, 4);
    assert_eq!(c.entries.len(), 2, "{:?}", c.omitted);
    for (key, (_, shader)) in &c.entries {
        assert_ne!(key.requirements & 0x4000, 0);
        assert!(
            shader
                .windows(4)
                .any(|i| i[0] == 0x40047 && i[2..] == [30, 2])
        );
    }
    for (slot, value) in [(7, 0xf8000223), (0, 0x7e08027e)] {
        let mut limited = words.clone();
        limited[slot] = value;
        let c = catalog_config(&limited, 0, 4);
        assert_eq!(c.entries.len(), 2);
        assert!(c.entries.keys().all(|key| key.requirements & 0x4000 == 0));
    }
}

#[test]
fn point_size_export_is_dead_only_for_triangle_rasterization() {
    for entry in [0x7e080280, 0x7e08027e] {
        let mut words = vec![entry, 0xf80000cf, END[1], 0xf80008d1, 7];
        words.extend_from_slice(&END[2..]);
        let control = (1 << 16) | (1 << 21) | (1 << 24);
        let c = catalog_positions(&words, 0, 2, 0x44, control);
        let original = catalog(&[&[entry][..], &END].concat(), 0);
        assert_eq!(c.entries.len(), 2, "{:?}", c.omitted);
        for (key, (_, spv)) in c.entries {
            assert_eq!(key.requirements & 128, 128);
            let (old, (_, other)) = original
                .entries
                .iter()
                .find(|(k, _)| k.wave == key.wave)
                .unwrap();
            assert_eq!(key.requirements, old.requirements | 128);
            assert_eq!(&spv, other);
        }
        assert!(
            catalog_positions(&words, 0, 2, 4, control)
                .entries
                .is_empty()
        );
        assert!(
            catalog_positions(&words, 0, 2, 0x44, control | 1)
                .entries
                .is_empty()
        );
        for invalid in [0xf80008d2, 0xf80000d1, 0xf80008e1] {
            words[3] = invalid;
            assert!(
                catalog_positions(&words, 0, 2, 0x44, control)
                    .entries
                    .is_empty()
            );
        }
    }
}

#[test]
fn uniform_route_preserves_user_data() {
    let mut words = vec![
        0x7e080280, 0x7e100201, 0xf80000cf, END[1], 0xf80008d4, 0x08080808,
    ];
    words.extend_from_slice(&END[2..]);
    let catalog = |w: &[u32], users| catalog_positions(w, users, 2, 0x44, 0x012c0000);
    let c = catalog(&words, 2);
    assert_eq!(c.entries.len(), 2, "{:?}", c.omitted);
    for k in c.entries.keys() {
        assert_eq!(k.requirements >> 16, 0x800d);
    }
    assert!(catalog(&words, 1).entries.is_empty());
    words[0] = 0xbe810380;
    assert!(catalog(&words, 2).entries.is_empty());
}

#[test]
fn static_route_selects_layer_and_viewport() {
    for (control, kind, value) in [
        (0x01240000, 3, 1),
        (0x01280000, 4, 2 << 16),
        (0x012c0000, 5, 0x10001),
    ] {
        let mut words = vec![
            0x7e080280, 0x7e1002ff, value, 0xf80000cf, END[1], 0xf80008d4, 0x08080808,
        ];
        words.extend_from_slice(&END[2..]);
        let c = catalog_positions(&words, 0, 2, 0x44, control);
        assert_eq!(c.entries.len(), 2);
        for key in c.entries.keys() {
            assert_eq!(
                key.requirements >> 16,
                kind | ((value & 255) << 3) | ((value >> 16) << 11)
            );
        }
        for bad in [0x100, 0x100000, if kind == 3 { 0x10000 } else { 0x8000 }] {
            words[2] = bad;
            assert!(
                catalog_positions(&words, 0, 2, 0x44, control)
                    .entries
                    .is_empty()
            );
        }
    }
}

#[test]
fn dynamic_position_distances() {
    let mut words = vec![0x7e080280, 0xf80000cf, END[1], 0xf80008d1, END[1] & 255];
    words.extend_from_slice(&END[2..]);
    for (control, cap) in [(0x00400101, 32), (0x00400100, 33)] {
        let c = catalog_positions(&words, 0, 2, 0x44, control);
        assert_eq!(c.entries.len(), 2);
        for (_, (_, spv)) in c.entries {
            assert!(spv.windows(2).any(|w| w == [0x20011, cap]));
        }
    }
}

#[test]
fn constant_position_exports_require_the_exact_control_and_value() {
    let original = catalog(&[&[0x7e080280][..], &END].concat(), 0);
    let mut accepted = Vec::new();
    for (control, flag, mask, value) in [
        (0x00400101, 1, 1, 242),
        (0x00400100, 2, 1, 242),
        (0x01240000, 3, 4, 128),
        (0x01280000, 4, 4, 128),
        (0x012c0000, 5, 4, 128),
    ] {
        let mut words = vec![
            0x7e080280,
            0x7e100200 | value,
            0xf80000cf,
            END[1],
            0xf80008d0 | mask,
            0x08080808,
        ];
        words.extend_from_slice(&END[2..]);
        let c = catalog_positions(&words, 0, 2, 0x44, control);
        accepted.push(c.entries.len());
        for (key, (_, spv)) in c.entries {
            let (previous, (_, old)) = original
                .entries
                .iter()
                .find(|(k, _)| k.wave == key.wave)
                .unwrap();
            assert_eq!(key.requirements, previous.requirements | (flag << 16));
            assert_eq!(&spv, old);
        }
        for invalid in [0x7e1002c1, 0x7e1002f3, 0x7e120200 | value] {
            words[1] = invalid;
            if mask == 1 {
                let dynamic = catalog_positions(&words, 0, 2, 0x44, control);
                assert!(
                    dynamic
                        .entries
                        .values()
                        .all(|(_, spv)| spv.windows(2).any(|w| w == [0x20011, 31 + flag]))
                );
                continue;
            }
            assert!(
                catalog_positions(&words, 0, 2, 0x44, control)
                    .entries
                    .is_empty()
            );
        }
        words[1] = 0x7e100200 | value;
        words[0] = 0xbf820001;
        assert!(
            catalog_positions(&words, 0, 2, 0x44, control)
                .entries
                .is_empty()
        );
    }
    assert_eq!(accepted, [2; 5]);
}

#[test]
fn legacy_vertex_routes_mask_observers_only() {
    for (prefix, packed) in [(&[0x7e080280][..], false), (&[0x7e08027e][..], true)] {
        let c = catalog(&[prefix, &END].concat(), 0);
        assert_eq!(c.entries.len(), 2, "{:?}", c.omitted);
        for (key, (_, spv)) in c.entries {
            assert_eq!(key.stage, 3);
            assert_eq!(key.requirements, if packed { 90 } else { 74 });
            if packed {
                assert_eq!(spv[1], 0x07230203);
                assert_eq!(spv[spv[0] as usize + 1], 0x07230203);
            } else {
                assert_eq!(spv[0], 0x07230203);
            }
        }
    }
}

#[test]
fn vertex_union_keeps_all_user_descriptors() {
    for wave_read in [0x7e080280, 0x7e08027e] {
        let body = [wave_read, 0xe0301000, 0x80020503, 0xe0301000, 0x80000403];
        let words = [&body[..], &END].concat();
        let c = catalog(&words, 12);
        assert_eq!(c.entries.len(), 2, "{:?}", c.omitted);
        let mut emitted = String::new();
        c.emit(&mut emitted).unwrap();
        assert_eq!(emitted.matches(".raw_quads = 5,").count(), 2);
        for key in c.entries.keys() {
            let raw = key.raw.unwrap();
            assert_eq!((raw.pair, raw.size_word), (1, 3));
        }
        assert!(catalog(&words, 11).entries.is_empty());
    }
}

#[test]
fn vertex_branch_loads_a_bounded_descriptor() {
    let body = [0xbf06877e, 0xbf840002, 0xe0301000, 0x80000403];
    let c = catalog(&[&body[..], &END].concat(), 4);
    assert_eq!(c.entries.len(), 2, "{:?}", c.omitted);
    for key in c.entries.keys() {
        assert_eq!(key.requirements, 94);
        let raw = key.raw.unwrap();
        assert_eq!((raw.pair, raw.size_word), (1, 3));
    }
    for prefix in [&body[..], &[0xbf820002][..], &[0xdc308000, 0x04000003][..]] {
        let c = catalog(&[prefix, &END].concat(), 2);
        assert!(c.entries.is_empty());
        assert!(
            c.omitted
                .keys()
                .any(|reason| reason.contains("window") || reason.contains("export bypass")),
            "{:?}",
            c.omitted
        );
    }
}

#[test]
fn ngg_loaded_loops_require_a_snapshot_budget() {
    let mut code = [
        0xf4200402, 0xfa000010, 0xbf8c0000, 0xbe880380, 0xbf0a1008, 0xbf840002, 0x81088108,
        0xbf82fffc, 0xbe880383, 0xbf0a1008, 0xbf840002, 0x81088108, 0xbf82fffc, 0xbf810000,
    ];
    let stop = |words: &[u32]| ngg_catalog(words, 8, 128).err().unwrap();
    assert_eq!(stop(&code), "NGG loop descriptor not loaded from user root");
    code[11] = 0x81088208;
    assert_eq!(stop(&code), "NGG loop unit step unproved");
}

#[test]
fn ngg_loaded_loops_hold_partitions_for_lane_proof() {
    let code = [
        0x7e140502, 0x7d84040a, 0xbe90246a, 0xbf800000, 0x8afe6a10, 0xbf89fffa, 0xbf810000,
    ];
    assert_eq!(
        ngg_catalog(&code, 8, 128).err().unwrap(),
        "NGG loop saved EXEC partitions require lane and repeated read proof"
    );
}

#[test]
fn ngg_loaded_loops_bind_frozen_limits_before_lowering() {
    let mut code = [
        0xf4080104, 0xfa000020, 0xbf8c0000, 0xf4200402, 0xfa000010, 0xbf8c0000, 0xbe880380,
        0xbf0a1008, 0xbf840002, 0x81088108, 0xbf82fffc, 0xbe880383, 0xbf0a1008, 0xbf840002,
        0x81088108, 0xbf82fffc, 0xbf810000,
    ];
    let stop = |words: &[u32]| ngg_catalog(words, 8, 128).err().unwrap();
    assert_eq!(
        stop(&code),
        "NGG loaded loops=2 slots=1 require structured lowering and repeated read proof"
    );
    for (i, word, reason) in [
        (0, 0xf4080106, "descriptor not loaded from user root"),
        (1, 0xfa000021, "snapshot offset or controls"),
        (2, 0xbf800000, "descriptor wait unproved"),
        (4, 0x30000000, "snapshot offset or controls"),
    ] {
        let old = std::mem::replace(&mut code[i], word);
        assert_eq!(stop(&code), format!("NGG loop {reason}"));
        code[i] = old;
    }
    let mut header = code;
    header.swap(5, 6);
    header[10] = 0xbf82fffb;
    assert_eq!(stop(&header), stop(&code));
    header.swap(6, 7);
    assert_eq!(
        stop(&header),
        "NGG loop waited invariant bound load unproved"
    );
    let mut pending = code.to_vec();
    pending.splice(3..3, [0xf4200402, 0xfa000030]);
    assert_eq!(
        stop(&pending),
        "NGG loop pending snapshot destination overlap"
    );
    for (at, word) in [(0, 0xbe880380), (3, 0xbe870380), (2, 0xbf850001)] {
        let mut bad = code.to_vec();
        bad.insert(at, word);
        assert!(stop(&bad).contains("descriptor"));
    }
}

#[test]
fn ngg_loop_mixed_roots() {
    use relift_gpu_amdgpu::{Isa, cfg::Graph};
    let mut code = [
        0xf4080104, 0xfa000020, 0xf4080305, 0xfa000020, 0xbf8c0000, 0xf4200402, 0xfa000010,
        0xf4200446, 0xfa000010, 0xbf8c0000, 0xbe880380, 0xbf0a1108, 0xbf840002, 0x81088108,
        0xbf82fffc, 0xbe880383, 0xbf0a1008, 0xbf840002, 0x81088108, 0xbf82fffc, 0xbf810000,
    ];
    let bind = |words: &[u32], users| {
        let graph = Graph::decode(Isa::Ps5, words).unwrap();
        super::loop_work::bind(&graph, users)
    };
    let mixed = bind(&code, 6).unwrap();
    assert_eq!(mixed.appendix_word(3), Ok(0));
    assert_eq!(mixed.appendix_word(4), Ok(16));
    assert!(mixed.to_string().contains(".constant_pair = { 0, 2, }"));
    assert_eq!(mixed.terms, [(1, 0, 4), (0, 3, 4)]);
    for users in [3, 5, 33] {
        assert!(bind(&code, users).is_err());
    }
    code[0] = 0xf4080105;
    let shared = bind(&code, 6).unwrap();
    assert_eq!(shared.slots.len(), 1);
    assert!(shared.to_string().contains(".constant_pair = { 2, }"));
}

#[test]
fn ngg_loop_descriptor_origin() {
    use relift_gpu_amdgpu::{Isa, cfg::Graph};
    let code = [
        0xf40c0004, 0xfa000010, 0xbf8c0000, 0xf4200402, 0xfa000010, 0xbf8c0000, 0xbe880380,
        0xbf0a1008, 0xbf840002, 0x81088108, 0xbf82fffc, 0xf4200442, 0xfa000050, 0xbf8c0000,
        0xbe880383, 0xbf0a1108, 0xbf840002, 0x81088108, 0xbf82fffc, 0xbf810000,
    ];
    let stop = |words: &[u32]| ngg_catalog(words, 8, 128).err().unwrap();
    assert_eq!(
        stop(&code),
        "NGG loaded loops=2 slots=2 require structured lowering and repeated read proof"
    );
    let graph = Graph::decode(Isa::Ps5, &code).unwrap();
    let work = super::loop_work::bind(&graph, 8).unwrap();
    assert!(work.to_string().contains("{ 2, 32, 16 }, { 2, 32, 80 }"));
    assert_eq!(work.terms, [(0, 0, 4), (1, 3, 4)]);
    for (n, replacement) in [
        (0, 0xf40c0006),
        (0, 0xf4080004),
        (1, 0xfa0ffff0),
        (2, 0xbf800000),
    ] {
        let mut bad = code;
        bad[n] = replacement;
        assert!(stop(&bad).starts_with("NGG loop "));
    }
}

#[test]
fn ngg_loaded_loops_record_uses_the_shader_appendix_words() {
    use relift_gpu_amdgpu::{Isa, cfg::Graph};
    let mut code = [
        0xf4080104, 0xfa000020, 0xbf8c0000, 0xf4200402, 0xfa000010, 0xf4200442, 0xfa000050,
        0xbf8c0000, 0xbe880380, 0xbf0a1108, 0xbf840002, 0x81088108, 0xbf82fffc, 0xbe880383,
        0xbf0a1008, 0xbf840002, 0x81088108, 0xbf82fffc, 0xbf810000,
    ];
    let bind = |words: &[u32]| {
        let graph = Graph::decode(Isa::Ps5, words).unwrap();
        super::loop_work::bind(&graph, 8).unwrap()
    };
    let work = bind(&code);
    assert_eq!(work.appendix_word(2), Ok(0));
    assert_eq!(work.appendix_word(3), Ok(16));
    assert_eq!(work.appendix_word(4), Err("unbound limit"));
    assert_eq!(
        work.to_string(),
        concat!(
            ".constant_count = 2, .constant = { { 2, 32, 16 }, { 2, 32, 80 }, }, ",
            ".loop_nodes = 16, .loop_count = 2, .loops = { { 1, 0, 4 }, { 0, 3, 4 }, }"
        )
    );
    code[6] = code[4];
    let shared = bind(&code);
    assert_eq!(shared.slots.len(), 1);
    assert_eq!(shared.appendix_word(2), shared.appendix_word(3));
    assert_eq!(shared.terms, [(0, 0, 4), (0, 3, 4)]);
}

fn ngg_catalog(words: &[u32], users: u32, config: u32) -> Result<Catalog, String> {
    ngg_catalog_mode(words, users, config, 0)
}

fn ngg_catalog_mode(words: &[u32], users: u32, config: u32, mode: u8) -> Result<Catalog, String> {
    ngg_registers(words, users, config, mode, [0x8a, 0x8b])
}

fn ngg_registers(
    words: &[u32],
    users: u32,
    config: u32,
    mode: u8,
    registers: [u32; 2],
) -> Result<Catalog, String> {
    let (position, control) = match (config, users) {
        (128, 0) => (0x44, 0x01240000),
        (128, _) => (0x44, 0x012c0000),
        _ => (4, 0),
    };
    ngg_catalog_headers(
        words,
        users,
        config,
        mode,
        position,
        control,
        (registers, [0; 2]),
    )
}

fn ngg_catalog_outputs(
    words: &[u32],
    users: u32,
    config: u32,
    mode: u8,
    position: u32,
    control: u32,
) -> Result<Catalog, String> {
    ngg_catalog_headers(
        words,
        users,
        config,
        mode,
        position,
        control,
        ([0x8a, 0x8b], [0; 2]),
    )
}

fn ngg_catalog_headers(
    words: &[u32],
    users: u32,
    config: u32,
    mode: u8,
    position: u32,
    control: u32,
    (registers, flags): ([u32; 2], [u32; 2]),
) -> Result<Catalog, String> {
    let mut h = [0u8; 176];
    h[24..32].copy_from_slice(&72i64.to_le_bytes());
    h[32..40].copy_from_slice(&112i64.to_le_bytes());
    h[90] = 2;
    h[92] = 4;
    for (pair, (reg, value)) in h[96..].as_chunks_mut::<8>().0.iter_mut().zip([
        (0x1b1u32, config),
        (0x1c3, position),
        (0x207, control),
        (0x1c2, 1),
        (0x2d3, 1),
        (0x2e4, 0),
        (0xc8, 0),
        (0xc9, 0),
        (
            registers[0],
            (u32::from(if users == 6 && mode == 0 { 0xc0 } else { mode }) << 12) | flags[0],
        ),
        (
            registers[1],
            ((users & 31) << 1) | ((users & 32) << 22) | flags[1],
        ),
    ]) {
        pair[..4].copy_from_slice(&reg.to_le_bytes());
        pair[4..].copy_from_slice(&value.to_le_bytes());
    }
    let data: Vec<_> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
    let mut c = Catalog::default();
    c.lower(&[(0, &h)], 0, 256, &h[..96], &data)?;
    Ok(c)
}

const NGG: [u32; 14] = [
    0x9390ff03, 0x80008, 0x8713ff03, 255, 0x8f118c10, 0x887c1311, 0xbf800000, 0xbf900009,
    0x819210c0, 0x90fe12c1, 0xf8000941, 0, 0x819513c0, 0x90fe15c1,
];

#[test]
fn ngg_key_partition_projects_waited_relative_inputs() {
    let mut code = NGG.to_vec();
    code.extend([
        0xf4040504, 0xfa000008, 0xbf8cc07f, 0xf40c060a, 0xfa000020, 0xbf8cc07f, 0x7e140218,
        0x7e160219, 0x7e18021a, 0x7e1a021b, 0xbe8e047e, 0xbe8c047e, 0x7e140505, 0x7da40a0a,
        0xbefc030a, 0x7e20870a, 0x8a8c7e0c, 0xbefe040c, 0xbf85fff9, 0xbefe040e, 0xf80008cf,
        0x0d0c0b10, 0xf8000203, 0xffff100a, 0xbf810000,
    ]);
    let lower = |p: &[u32]| ngg_catalog_mode(p, 2, 0, 0xc0);
    let mut keyed = code.clone();
    keyed[NGG.len() + 12] = 0x7e140506;
    keyed[NGG.len() + 13] = 0x7da40c0a;
    keyed.insert(NGG.len() + 10, 0x360c0a81);
    lower(&keyed).expect("repeated key 0,1,0");
    keyed[NGG.len() + 10] = 0x340c0a82;
    assert!(lower(&keyed).is_err(), "out of range key accepted");
    let c = lower(&code).expect("ordered NGG key projection");
    assert_eq!(c.entries.len(), 1);
    let (k, (_, module)) = c.entries.iter().next().unwrap();
    assert_eq!((k.wave, k.requirements), (64, 3));
    assert_eq!(module.first(), Some(&0x07230203));
    let mut output = String::new();
    c.emit(&mut output).unwrap();
    assert!(output.contains(".ngg_wide = { 4294967295, 1, 8, 32,"));
    for (offset, replacement) in [
        (2, 0xbf800000),
        (4, 0xfa000021),
        (5, 0xbf800000),
        (11, 0xbe8c0480),
        (13, 0x7da40c0a),
        (14, 0xbefc030c),
        (15, 0x7e20870c),
        (16, 0x8a8c7e0e),
        (19, 0xbefe040c),
        (21, 0x0d0c0b11),
    ] {
        let mut bad = code.clone();
        bad[NGG.len() + offset] = replacement;
        assert!(lower(&bad).is_err(), "accepted mutation at {offset}");
    }
}

fn partition_pair(key: u32) -> Vec<u32> {
    let mut code = NGG.to_vec();
    code.extend([
        0xf4041a84, 0xfa000008, 0xbf8cc07f, 0xf40c0635, 0xfa000020, 0xbf8cc07f,
    ]);
    for n in 0..8u32 {
        code.push(0x7e000200 | ((10 + n) << 17) | (24 + n));
    }
    code.extend([
        0x36240a82, 0x34242481, 0x4a2424c1, 0x7e240b12, 0x7e2602f2, key, 0xbe8e047e, 0xbe8c047e,
        0x7e140506, 0x7da40c0a, 0xbefc030a, 0x7e28870a, 0x7e2e870b, 0x8a8c7e0c, 0xbefe040c,
        0xbf85fff8, 0xbefe040e, 0xbe90040e, 0xf80008cf, 0x130f1214, 0x7e14021e, 0x7e16021f,
        0xbe8c0410, 0x7e140506, 0xbf8cff70, 0x7da40c0a, 0xbefc030a, 0x7e2a870a, 0x7e2c870b,
        0x8a8c7e0c, 0xbefe040c, 0xbf85fff7, 0xbefe0410, 0xf800020f, 0x13151615, 0xbf810000,
    ]);
    code
}

#[test]
fn ngg_partition_vcc_liveness() {
    let code = partition_pair(0x340c0a81);
    let lower = |words: &[u32]| ngg_catalog_mode(words, 2, 0, 0xc0);
    let good = lower(&code).expect("waited VCC pointer");
    let mut plain = code.clone();
    plain[NGG.len()] = 0xf4040504;
    plain[NGG.len() + 3] = 0xf40c060a;
    let other = lower(&plain).expect("waited ordinary pointer");
    assert_eq!(
        good.entries.values().next().unwrap().1,
        other.entries.values().next().unwrap().1
    );
    for (label, at, value) in [
        ("odd X2", 0, 0xf4041a44),
        ("high X2", 0, 0xf4041b04),
        ("X4 into VCC", 3, 0xf4081a35),
        ("X8 into VCC", 3, 0xf40c1935),
        ("pointer wait", 2, 0xbf800000),
        ("data wait", 5, 0xbf800000),
        ("tag overwritten", 6, 0xbe98047e),
        ("saved mask aliases rank", 20, 0xbe8c047e),
        ("rank aliases first key", 21, 0xbe8a047e),
        ("relative clobbers key", 25, 0x7e0c870a),
        ("second use of remainder", 31, 0xbe90040c),
        ("second mask aliases rank", 46, 0xbefe040c),
        ("second back edge", 45, 0xbf85ffef),
        ("wrong new EXEC", 44, 0xbefe040e),
        ("uninitialized relative source", 42, 0x7e2c8720),
    ] {
        let mut bad = code.clone();
        bad[NGG.len() + at] = value;
        assert!(lower(&bad).is_err(), "accepted {label}");
    }
    for (at, mask) in [(6, 0xbe98047e), (34, 0xbe9e047e)] {
        let mut bad = code.clone();
        bad.insert(NGG.len() + at, mask);
        assert!(lower(&bad).is_err(), "clobbered X8 word at {at}");
    }
    for scalar in [12u32, 14] {
        let mut bad = code.clone();
        let first = NGG.len() + 22;
        bad[first] = 0x7e000506 | (scalar << 17);
        bad[first + 1] = 0x7da40c00 | scalar;
        bad[first + 2] = 0xbefc0300 | scalar;
        assert!(lower(&bad).is_err(), "first key overlaps mask {scalar}");
    }
    for at in [2, 3] {
        for word in [0x7e30026a, 0x7e30026b, 0xbeea047e, 0xbe90046a] {
            let mut bad = code.clone();
            bad.insert(NGG.len() + at, word);
            assert!(lower(&bad).is_err(), "VCC access at {at}");
        }
    }
    let mut bad = code.clone();
    bad[NGG.len() + 29] = 0xbf85fff6;
    bad.splice(NGG.len() + 25..NGG.len() + 25, [0xf4040504, 0xfa000008]);
    assert!(lower(&bad).is_err(), "accepted load inside a round");
}

#[test]
fn ngg_partition_pixel_fixtures() {
    for (name, key) in [("shift", 0x340c0a81u32), ("repeat", 0x360c0a81)] {
        let code = partition_pair(key);
        let c = ngg_catalog_mode(&code, 2, 0, 0xc0).expect("bounded partition keys");
        assert_eq!(c.entries.len(), 1);
        let (k, (_, module)) = c.entries.iter().next().unwrap();
        assert_eq!(k.requirements, 11);
        let mut out = String::new();
        c.emit(&mut out).unwrap();
        if let Some(dir) = std::env::var_os("RELIFT_NGG_PARTITION_DIR") {
            let dir = std::path::PathBuf::from(dir);
            relift_cache::write_if_changed(&dir.join(format!("{name}.inc")), out.as_bytes())
                .unwrap();
            let bytes: Vec<u8> = module.iter().flat_map(|n| n.to_le_bytes()).collect();
            relift_cache::write_if_changed(&dir.join(format!("{name}.spv")), &bytes).unwrap();
        }
    }
}

#[test]
fn ngg_entry_exec_preserves_key() {
    let mut code = vec![0xbefe04c1, 0x7e0e027e];
    code.extend(NGG);
    code.extend([
        0x7e140b07, 0x7e1802f2, 0xf80008cf, 0x0c0a0c0a, 0xf800020f, 0x0a0c0a0c, 0xbf810000,
    ]);
    let catalog = ngg_catalog(&code, 0, 0).expect("full NGG entry mask");
    assert!(!catalog.entries.is_empty());
    assert!(catalog.entries.keys().all(|key| key.code == code));
    for word in [0xbefe0481, 0xbefe0480, 0xbefe0418] {
        code[0] = word;
        assert!(ngg_catalog(&code, 0, 0).is_err());
    }
}

#[test]
fn ngg_wave_allocation_preserves_key() {
    let mut code = vec![0xbefe04c1, 0x7e0e027e];
    code.extend(NGG);
    code.extend([
        0x7e140b07, 0x7e1802f2, 0xf80008cf, 0x0c0a0c0a, 0xf800020f, 0x0a0c0a0c, 0xbf810000,
    ]);
    let control = ngg_catalog(&code, 0, 0).unwrap();
    for start in 4..=7 {
        let mut guarded = code.clone();
        guarded.splice(
            2 + start..2 + start,
            [0x93ebff03, 0x40018, 0xbf850008 - start as u32],
        );
        let catalog = ngg_catalog(&guarded, 0, 0).expect("wave zero allocates");
        assert!(!catalog.entries.is_empty());
        for (key, (_, spv)) in catalog.entries {
            assert_eq!(key.code, guarded);
            assert_eq!(spv, control.entries.values().next().unwrap().1);
        }
    }
}

#[test]
fn ngg_wave_index_preserves_key() {
    let mut code = vec![0xbefe04c1, 0x93eaff03, 0x40018, 0x7e0e027e];
    code.extend(NGG);
    code.extend([
        0x7e140b07, 0x7e1802f2, 0xf80008cf, 0x0c0a0c0a, 0xf800020f, 0x0a0c0a0c, 0xbf810000,
    ]);
    let catalog = ngg_catalog(&code, 0, 0).expect("dead NGG wave index");
    assert!(!catalog.entries.is_empty());
    assert!(catalog.entries.keys().all(|key| key.code == code));
    code[3] = 0x7e0e026a;
    assert!(ngg_catalog(&code, 0, 0).is_err());
}

fn debug_ngg() -> Vec<u32> {
    let mut p = NGG.to_vec();
    p.extend([
        0x7e140b05, 0x7e1802f2, 0xf80000d4, 0x00080000, 0xf80008cf, 0x0c0a0c0a, 0xbf810000,
        0xbe8e210e, 0xbf82fff0,
    ]);
    p[6] = 0xbf97000e;
    p
}

#[test]
fn cdbgsys_skips_only_the_debug_edge() {
    let mut p = debug_ngg();
    let mut plain = p[..21].to_vec();
    plain[6] = 0xbf800000;
    let reference = ngg_catalog(&plain, 0, 128).unwrap();
    for target in [21, 16] {
        p[6] = 0xbf970000 | (target - 7);
        let c = ngg_catalog(&p, 0, 128).unwrap();
        assert_eq!(c.entries.len(), reference.entries.len());
        for (key, (_, spv)) in c.entries {
            assert_eq!(key.code, p[..21]);
            assert_eq!(spv, reference.entries.values().next().unwrap().1);
        }
    }
}

#[test]
fn cdbgsys_requires_both_launch_registers() {
    for (regs, field) in [([0, 0x8b], "PGM_RSRC1"), ([0x8a, 0], "PGM_RSRC2")] {
        let reason = ngg_registers(&debug_ngg(), 0, 128, 0, regs).err().unwrap();
        assert!(reason.contains(field), "{reason}");
    }
}

#[test]
fn cdbgsys_preserves_other_call_paths() {
    let mut p = debug_ngg();
    p[7] = 0xbf84000d;
    let reason = ngg_catalog(&p, 0, 128).err().unwrap();
    assert!(reason.contains("S_SWAPPC_B64"), "{reason}");
    for op in [0xbf98000e, 0xbf99000e, 0xbf9a000e] {
        let mut p = debug_ngg();
        p[6] = op;
        assert!(ngg_catalog(&p, 0, 128).is_err());
    }
}

fn ngg_position_words() -> Vec<u32> {
    let mut words = NGG.to_vec();
    words.extend([0x7e140b05, 0x7e1802f2, 0xf80008cf, 0x0c0a0c0a]);
    words
}

#[test]
fn graphics_duplicate_payloads() {
    let mut vertex = ngg_position_words();
    vertex.push(0xbf810000);
    let pixel = vec![
        0xbe90_047e,
        0xbefe_0a7e,
        0x7e0a_020e,
        0x100c_040c,
        0x100e_060d,
        0x1016_040e,
        0xf094_0709,
        0x0040_0805,
        0xbf8c_3f70,
        0xbefe_0410,
        0x5e00_1308,
        0x5e02_170a,
        0xf800_1c0f,
        0xffff_0100,
        0xbf81_0000,
    ];
    for (stage, code, regs) in [
        (
            1,
            pixel,
            [
                0x1c4, 0, 0x1c5, 4, 0x1b3, 0x302, 0x1b4, 0x302, 0x1b6, 1, 0x1b8, 0, 8, 0, 9, 0, 10,
                0xc0000, 11, 30,
            ],
        ),
        (
            2,
            vertex,
            [
                0x1b1u32, 0x80, 0x1c3, 4, 0x207, 0, 0x1c2, 1, 0x2d3, 1, 0x2e4, 0, 0xc8, 0, 0xc9, 0,
                0x8a, 0, 0x8b, 0,
            ],
        ),
    ] {
        let mut h = vec![0u8; 96];
        h[24..32].copy_from_slice(&72i64.to_le_bytes());
        h[32..40].copy_from_slice(&112i64.to_le_bytes());
        h[90] = stage;
        h[92] = 4;
        h.extend(regs.into_iter().flat_map(u32::to_le_bytes));
        let data: Vec<_> = code.into_iter().flat_map(u32::to_le_bytes).collect();
        let mut c = Catalog::default();
        let lower = |c: &mut Catalog, pc| c.lower(&[(0, &h)], 0, pc, &h[..96], &data);
        lower(&mut c, 256).unwrap();
        let mut before = String::new();
        assert_eq!(c.emit(&mut before).unwrap().1, usize::from(stage));
        lower(&mut c, 512).unwrap();
        let mut after = String::new();
        c.emit(&mut after).unwrap();
        assert_eq!(before, after);
        c.entries.first_entry().unwrap().get_mut().1[3] ^= 1;
        lower(&mut c, 768).unwrap();
        let error = c.emit(&mut String::new()).unwrap_err();
        assert!(error.to_string().contains("conflicting AOT shader spv"));
    }
}

#[test]
fn ngg_pos0_without_parameters_matches_registers() {
    let mut words = ngg_position_words();
    words.push(0xbf810000);
    let catalog = ngg_catalog_outputs(&words, 0, 0x80, 0, 4, 0).unwrap();
    assert_eq!(catalog.entries.len(), 2);
    assert!(catalog.ngg_channels.is_empty());
    for (config, pos, control) in [(0, 4, 0), (0x80, 0x44, 0), (0x80, 4, 1)] {
        assert!(ngg_catalog_outputs(&words, 0, config, 0, pos, control).is_err());
    }
    let mut param1 = words.clone();
    param1.splice(18..18, [0xf8000213, 0x0c0a]);
    assert_eq!(
        ngg_catalog_outputs(&param1, 0, 0x80, 0, 4, 0)
            .err()
            .as_deref(),
        Some("NGG parameter count")
    );
    words[16] ^= 1;
    assert!(ngg_catalog_outputs(&words, 0, 0x80, 0, 4, 0).is_err());
}

#[test]
fn ngg_pos1_exports_enabled_clip_channels() {
    for mask in [1, 3, 15] {
        let mut words = ngg_position_words();
        words[16] ^= 0x800;
        words.extend([
            0xf80008d0 | mask,
            0x0c0a0c0a,
            0xf8000203,
            0x0c0a,
            0xbf810000,
        ]);
        let control = 0x400000 | mask;
        let catalog = ngg_catalog_outputs(&words, 0, 0, 0, 0x44, control).unwrap();
        assert_eq!(catalog.entries.len(), 2);
        for (_, spv) in catalog.entries.values() {
            assert!(spv.windows(2).any(|w| w == [0x20011, 32]));
            assert!(spv.windows(4).any(|w| w[0] == 0x40047 && w[2..] == [11, 3]));
        }
        assert!(ngg_catalog_outputs(&words, 0, 0, 0, 4, control).is_err());
        assert!(ngg_catalog_outputs(&words, 0, 0, 0, 0x44, control | 0x100).is_err());
        words[18] ^= 1;
        assert!(ngg_catalog_outputs(&words, 0, 0, 0, 0x44, control).is_err());
        words[18] ^= 1;
        words[19] |= 255;
        assert!(ngg_catalog_outputs(&words, 0, 0, 0, 0x44, control).is_err());
        words[19] = 0x0c0a0c0a;
        words.insert(18, 0xbefe0080);
        assert!(ngg_catalog_outputs(&words, 0, 0, 0, 0x44, control).is_err());
    }
}

#[test]
fn existing_vs_distance_modules_are_byte_identical() {
    fn array(source: &str, name: &str) -> Vec<u32> {
        let (_, after) = source
            .split_once(&format!("uint32_t {name}[] = {{"))
            .unwrap();
        after
            .split_once("};")
            .unwrap()
            .0
            .split(',')
            .map(str::trim)
            .filter(|w| !w.is_empty())
            .map(|hex| u32::from_str_radix(hex.strip_prefix("0x").unwrap(), 16).unwrap())
            .collect()
    }
    let base = array(
        include_str!("../../../../../../runtime/guests/orbis/tests/vertex_waves.inc"),
        "projected_code",
    );
    let expected = include_str!("../../../../../../runtime/guests/orbis/tests/distances.inc");
    for (name, control, reg) in [
        ("ClipX", 0x00400101, 4),
        ("CullX", 0x00400100, 4),
        ("CullNegative", 0x00400100, 8),
    ] {
        let pos = base.len() - 7;
        let mut words = base.clone();
        words[pos] = 0xf80000cf;
        words.splice(pos + 2..pos + 2, [0xf80008d1, reg]);
        if reg == 8 {
            words.insert(pos, 0x7e1002f3);
        }
        let catalog = catalog_positions(&words, 0, 2, 0x44, control);
        assert_eq!(catalog.entries.len(), 2, "{:?}", catalog.omitted);
        let expected = array(expected, name);
        for (_, spv) in catalog.entries.values() {
            assert_eq!(spv, &expected, "{name}");
        }
    }
}

#[test]
fn ngg_inline_position_mad() {
    let mut words = NGG.to_vec();
    words.extend([
        0x361a0a81, 0x361c0a82, 0x341a1a82, 0x341c1c81, 0x7e140b0d, 0x7e160b0e,
    ]);
    let at = words.len();
    words.extend(global_position_mad(10, 242, 266, 243));
    words.extend(global_position_mad(11, 242, 267, 243));
    words.extend([0x7e1802f2, 0x7e1a02f0, 0xf80008cf, 0x0c0d0b0a, 0xbf810000]);
    let lower = |code: &[u32], mode| ngg_catalog_outputs(code, 0, 128, mode, 4, 0);
    let mut catalog = lower(&words, 0xc0).expect("inline MAD with defined vertex input");
    assert_eq!(catalog.entries.len(), 2);
    assert!(lower(&words, 0x30).is_err());
    let ieee = ([0x8a, 0x8b], [1 << 23, 0]);
    assert!(ngg_catalog_headers(&words, 0, 128, 0xc0, 4, 0, ieee).is_err());
    let declared = ngg_catalog_outputs(&words, 1, 128, 0xc0, 4, 0).expect("unused user bank");
    assert_eq!(declared.entries.len(), 2);
    for (key, (_, spv)) in &declared.entries {
        assert_eq!(key.users, 1);
        assert!(key.raw.is_none());
        assert!(catalog.entries.values().any(|(_, old)| old == spv));
    }
    let mut late = words.clone();
    let end = late.len() - 1;
    late.splice(end..end, global_position_mad(10, 242, 266, 243));
    assert!(lower(&late, 0xc0).is_err());
    for (index, change) in [(at, 0x8000), (at, 2), (at + 1, 1 << 29), (at + 1, 32 << 9)] {
        let mut bad = words.clone();
        bad[index] ^= change;
        assert!(lower(&bad, 0xc0).is_err());
    }
    if let Some(path) = std::env::var_os("RELIFT_NGG_INLINE_FIXTURE") {
        catalog.entries.retain(|key, _| key.wave == 32);
        let mut output = String::new();
        catalog.emit(&mut output).unwrap();
        relift_cache::write_if_changed(std::path::Path::new(&path), output.as_bytes()).unwrap();
    }
}

#[test]
fn ngg_position_mad_with_clip_distance() {
    let mut words = NGG.to_vec();
    words.extend([
        0x361a0a81, 0x361c0a82, 0x341a1a82, 0x341c1c81, 0x7e140b0d, 0x7e160b0e,
    ]);
    words.extend(global_position_mad(10, 242, 266, 243));
    words.extend(global_position_mad(11, 242, 267, 243));
    words.extend([0x7e1802f2, 0x7e1a02f0]);
    let end = words.len();
    let lower = |code: &[u32], mode| ngg_catalog_outputs(code, 0, 128, mode, 0x44, 0x400001);
    for reversed in [false, true] {
        words.truncate(end);
        if reversed {
            words.extend([0xf80000d1, 10, 0xf80008cf, 0x0c0d0b0a]);
        } else {
            words.extend([0xf80000cf, 0x0c0d0b0a, 0xf80008d1, 10]);
        }
        words.push(0xbf810000);
        let catalog = lower(&words, 0xc0).expect("clip with inline MAD");
        assert_eq!(catalog.entries.len(), 2);
        for (key, (_, spv)) in &catalog.entries {
            assert_eq!(key.requirements >> 13 & 7, 1);
            assert!(spv.windows(2).any(|w| w == [0x20011, 32]));
            assert!(spv.windows(4).any(|w| w[0] == 0x40047 && w[2..] == [11, 3]));
        }
        assert!(lower(&words, 0x30).is_err());
        words[end + if reversed { 1 } else { 3 }] = 255;
        assert!(lower(&words, 0xc0).is_err());
    }
}

#[test]
fn ngg_position_pixel_shader_fixture() {
    let mut source = String::new();
    for (name, mask) in [("Pos0", 0u32), ("Clip1", 1), ("Clip2", 3), ("Clip4", 15)] {
        let mut words = NGG.to_vec();
        words.extend([
            0x361a0a81,
            0x361c0a82,
            0x341a1a82,
            0x341c1c81,
            0x4a1a1ac1,
            0x4a1c1cc1,
            0x7e140b0d,
            0x7e160b0e,
            0x7e1802f2,
            0x7e1a02f0,
            if mask == 0 { 0xf80008cf } else { 0xf80000cf },
            0x0c0d0b0a,
        ]);
        let (position, control) = if mask == 0 {
            (4, 0)
        } else {
            let mut regs = [12; 4];
            regs[mask.count_ones() as usize - 1] = 10;
            if mask > 1 {
                regs[0] = 11;
            }
            words.extend([0xf80008d0 | mask, u32::from_le_bytes(regs)]);
            (0x44, 0x400000 | mask)
        };
        words.push(0xbf810000);
        let mut catalog = ngg_catalog_outputs(&words, 0, 0x80, 0, position, control).unwrap();
        catalog.entries.retain(|key, _| key.wave == 32);
        let mut c = String::new();
        catalog.emit(&mut c).unwrap();
        source.push_str(
            &c.replace("ps_code0", &format!("{name}Code"))
                .replace("ps_spv0", &format!("{name}Spv"))
                .replace(
                    "rl_orbis_graphics graphics[]",
                    &format!("rl_orbis_graphics {name}[]"),
                ),
        );
    }
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("../../../runtime/guests/orbis/tests/ngg_position.inc");
    if std::env::var_os("RELIFT_NGG_POSITION_FIXTURE").is_some() {
        relift_cache::write_if_changed(&path, source.as_bytes()).unwrap();
    } else {
        assert_eq!(source, std::fs::read_to_string(path).unwrap());
    }
}

#[test]
fn ngg_user_route_reuses_single_instance_projection() {
    let mut p = NGG.to_vec();
    p.extend([
        0x7e140b05, 0x7e1802f2, 0xf80000d4, 0x00080000, 0xf80008cf, 0x0c0a0c0a, 0xbf810000,
    ]);
    let reference = ngg_catalog(&p, 0, 128).unwrap();
    p.insert(16, 0x7e100209);
    let routed = ngg_catalog(&p, 2, 128).unwrap();
    assert_eq!(routed.entries.len(), 2);
    for (k, (_, spv)) in routed.entries {
        assert_eq!(k.requirements, 0x800d0001);
        assert_eq!(spv, reference.entries.values().next().unwrap().1);
    }
    assert!(ngg_catalog(&p, 1, 128).is_err());
    p[16] = 0x7e100210;
    assert!(ngg_catalog(&p, 9, 128).is_err());
}

#[test]
fn new_ngg_parameter_count_matches_registers() {
    let mut single = None;
    for count in [1, 2, 3, 32] {
        let mut p = NGG.to_vec();
        p.extend([0x7e140b05, 0x7e1802f2, 0xf80008cf, 0x0c0a0c0a]);
        for k in (0..count).rev() {
            p.extend([0xf8000203 + 16 * k, 0xffff0c0a]);
        }
        p.push(0xbf810000);
        let config = (count - 1) * 2;
        let c = ngg_catalog(&p, 0, config).unwrap();
        assert_eq!(c.entries.len(), 2);
        for (key, (_, spv)) in c.entries {
            assert_eq!(key.requirements, 3 | ((count - 1) << 8));
            assert_eq!(&spv, single.get_or_insert_with(|| spv.clone()));
        }
        assert!(ngg_catalog(&p, 0, config ^ 2).is_err());
        if count > 1 {
            for bad in [0xf8000203, 0xf8000210, 0xf8000613, 0xf8000813] {
                p[18] = bad;
                assert!(ngg_catalog(&p, 0, config).is_err());
            }
        }
    }
}

#[test]
fn ngg_guarded_raw_bypasses_table_analysis() {
    let mut words = NGG.to_vec();
    words.extend([
        0x7e1c02f2, 0x90028c09, 0xbe830380, 0x8f808408, 0x876a01ff, 65535, 0x8f828202, 0xbe8303ff,
        0x30021000, 0x8801ff6a, 65536, 0xf4201ac0, 0xfa000034, 0xbf8cc07f, 0x7e140280, 0x7e160280,
        0x7e180280, 0x7e1a02f2, 0x876a816b, 0xbf076a80, 0xbf850007, 0x876a8f6b, 0x906b846b,
        0xd5690007, 0x02020a6b, 0x4a0e0e6a, 0xe0381000, 0x80000a07, 0xbf8c3f70, 0xf80008cf,
        0x0d0c0b0a, 0xf800020f, 0x0e0e0c0e, 0xbf810000,
    ]);
    let data: Vec<_> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
    let (_, program) = super::super::reachable(&data).unwrap();
    let options = super::Options::graphics(super::Stage::Geometry, 2, 0);
    let (spv, window) = relift_gpu_amdgpu::lower::lower_ngg_window(&program, &options).unwrap();
    let catalog = ngg_catalog(&words, 2, 0).unwrap();
    assert_eq!(catalog.entries.len(), 2);
    for (key, (_, module)) in catalog.entries {
        assert!(key.tables.is_none());
        assert_eq!(key.raw, window);
        assert_eq!(module, spv);
    }
}

#[test]
fn ngg_rawfetch() {
    let mut words = NGG.to_vec();
    words.extend([
        0x7e1202f4, 0xf40c0604, 0xfa000020, 0xf4040805, 0xfa000008, 0x8f308181, 0xbf8cc07f,
        0xf4280a0e, 0xfa000010, 0xf4000b10, 0xfa000004, 0xbf8cc07f, 0x81b12c80, 0x93322031,
        0x9ab32132, 0x4a0e0a81, 0x7e280229, 0x7e285714, 0x102828ff, 0x4f7fffff, 0x7e280f14,
        0xd56a0007, 0x00022907, 0x4a0e0e81, 0xe0302004, 0x80061307, 0x36140a81, 0x36160a82,
        0x7e140d0a, 0x7e160d0b, 0x101414f9, 0x06064609, 0x101616f4, 0x061414f3, 0x061616f3,
        0x7e1802f0, 0x7e1a02f2, 0x7e200228, 0x7e220229, 0x7e225711, 0x7e225511, 0x7e5a0511,
        0x7e22022d, 0x7e24022c, 0xbf8c3f70, 0xf80008cf, 0x0d0c0b0a, 0xf800020f, 0x12101113,
        0xbf810000,
    ]);
    let lower = |words: &[u32]| ngg_catalog_mode(words, 4, 0, 0xc0);
    let mut catalog = lower(&words).expect("NGG X8 scalar and vector descriptors");
    assert_eq!(catalog.entries.len(), 2);
    catalog.entries.retain(|k, _| k.wave == 32);
    let mut emitted = String::new();
    catalog.emit(&mut emitted).unwrap();
    assert!(emitted.contains(".ngg_wide = { 1, 32, 3, 8, 16, 4, 4 }"));
    if let Some(path) = std::env::var_os("RELIFT_NGG_RAWFETCH") {
        relift_cache::write_if_changed(std::path::Path::new(&path), emitted.as_bytes()).unwrap();
    }
    for (at, bad) in [
        (1, 0xf40c0606),
        (2, 0xfa000021),
        (3, 0xf4040605),
        (6, 0xbf800000),
        (6, 0xbf8cc17f),
        (7, 0xf4280a0c),
        (8, 0x2a000010),
        (9, 0xf4000b11),
        (11, 0xbf800000),
        (11, 0xbf8cc17f),
        (24, 0xe0303004),
        (25, 0x80071305),
        (25, 0x8006130f),
        (31, 0x06064509),
        (31, 0x0606460f),
        (39, 0x7e2256f2),
        (40, 0x7e2254f2),
        (41, 0x7e5a0505),
        (41, 0x7e5a0513),
        (44, 0xbf800000),
        (44, 0xbf8c3f71),
    ] {
        let mut changed = words.clone();
        changed[NGG.len() + at] = bad;
        assert!(lower(&changed).is_err(), "at {at}");
    }
    assert!(ngg_catalog_mode(&words, 4, 0, 0x30).is_err());
    for flags in [[1 << 23, 0], [0, 1 << 6], [0, 1 << 7]] {
        assert!(ngg_catalog_headers(&words, 4, 0, 0xc0, 4, 0, ([0x8a, 0x8b], flags)).is_err());
    }
    let insert = |at: usize, instructions: &[u32]| {
        let mut modified = words.clone();
        let start = NGG.len() + at;
        modified.splice(start..start, instructions.iter().copied());
        lower(&modified)
    };
    for (at, clobber) in [
        (7, 0x8f1c8181),
        (9, 0x8f218181),
        (16, 0x8f188181),
        (47, 0x7e120280),
    ] {
        assert!(insert(at, &[clobber]).is_err(), "clobber at {at}");
    }
    assert!(insert(7, &[0xf40c0604, 0xfa000020]).is_err());
    assert!(insert(44, &[0x7d820a80, 0x02121309]).is_ok());
    assert!(insert(44, &[0x7d820a80, 0x8f6b8181, 0x02121309]).is_err());
    let mut clip = words.clone();
    clip[NGG.len() + 45] = 0xf80000cf;
    clip.splice(NGG.len() + 47..NGG.len() + 47, [0xf80008d1, 10]);
    assert!(ngg_catalog_outputs(&clip, 4, 0, 0xc0, 0x44, 0x400001).is_err());
}

#[test]
fn ngg_relocated_raw_descriptor() {
    let program = |base: u32| {
        let mut words = NGG.to_vec();
        words.extend([
            0x340e0a84,
            0x8f808408 | base << 16,
            0x90028c09 | base << 16,
            0x8f028202 | base << 16 | base,
            0x8701ff01 | base << 16 | base,
            65535,
            0x8801ff01 | base << 16 | base,
            65536,
            0xbe8303ff | base << 16,
            0x30000000,
            0x7e1a02f2,
            0xe03c1000,
            0x80000a07 | base << 14,
            0xbf8c3f70,
            0x7e1c0280,
            0xf80008cf,
            0x0d0c0b0a,
            0xf800020f,
            0x0d0d0e0d,
            0xbf810000,
        ]);
        words
    };
    for base in [20, 4, 0, 100] {
        let words = program(base);
        let c = ngg_catalog(&words, 2, 0).expect("relocated bounded raw V# supplies DWORDX3");
        assert_eq!(c.entries.len(), 2);
        for key in c.entries.keys() {
            let w = key.raw.unwrap();
            assert_eq!(
                (
                    w.pair,
                    w.base_lshift,
                    w.size_word,
                    w.size_rshift,
                    w.size_lshift,
                    w.user_quads
                ),
                (1, 4, 2, 12, 2, 0)
            );
        }
    }
    for (at, bit) in [
        (0, 512),
        (1, 1),
        (3, 4),
        (5, 1),
        (7, 1),
        (9, 1 << 23),
        (12, 1 << 16),
        (13, 1),
    ] {
        let mut bad = program(20);
        bad[NGG.len() + at] ^= bit;
        assert!(ngg_catalog(&bad, 2, 0).is_err(), "at {at}");
    }
    let mut clobbered = program(20);
    clobbered.insert(NGG.len() + 10, 0xbe960380);
    assert!(ngg_catalog(&clobbered, 2, 0).is_err());
    for q in [0, 2, 6] {
        let mut mixed = program(20);
        mixed.splice(
            NGG.len() + 13..NGG.len() + 13,
            [0xe03c1000, 0x80001007 | q << 16],
        );
        assert!(ngg_catalog(&mixed, 4, 0).is_err());
    }
    for base in [8, 104, 108] {
        assert!(ngg_catalog(&program(base), 2, 0).is_err());
    }
}

#[test]
fn ngg_partial_user_quad() {
    let mut words = NGG.to_vec();
    words.extend([
        0x340e0a84, 0x8f948408, 0x90168c09, 0x8f168216, 0x8715ff15, 65535, 0x8815ff15, 65536,
        0xbe9703ff, 0x30000000, 0xe03c1000, 0x80050a07, 0x900e8c0d, 0x8f8c840c, 0x8f0e820e,
        0x870dff0d, 65535, 0x880dff0d, 65536, 0xbe8f03ff, 0x30000000, 0xe03c1000, 0x80031007,
        0xbf8c3f70, 0x7e1a02f2, 0xf80008cf, 0x0d0c0b0a, 0xf800020f, 0x0d111210, 0xbf810000,
    ]);
    let c = ngg_catalog(&words, 6, 0).expect("construct V# over its consumed user pair");
    for key in c.entries.keys() {
        let w = key.raw.unwrap();
        assert_eq!((w.pair, w.size_word, w.user_quads), (5, 6, 0));
        assert_eq!(w.extra[0], [1, 4, 2, 12, 2]);
    }
    let mut stale = words.clone();
    stale.swap(NGG.len() + 12, NGG.len() + 13);
    assert!(ngg_catalog(&stale, 6, 0).is_err());
    assert!(ngg_catalog(&words, 5, 0).is_err());
    for (at, bad) in [
        (12, 0x900e8c0e),
        (18, 131072),
        (20, 0x10000000),
        (22, 0x8003fe07),
        (23, 0xbf8c3f71),
    ] {
        let mut changed = words.clone();
        changed[NGG.len() + at] = bad;
        assert!(ngg_catalog(&changed, 6, 0).is_err(), "at {at}");
    }
}

#[test]
fn ngg_shifted_count_pair() {
    let mut words = NGG.to_vec();
    words.extend([
        0x340e0a84, 0x8f948408, 0x90028c09, 0xbe830380, 0x876a15ff, 65535, 0x8f968402, 0x8815ff6a,
        65536, 0xbe9703ff, 0x30000000, 0xe03c1000, 0x80050a07, 0x8f98840a, 0x90008c0b, 0xbe810380,
        0x8f9a8200, 0x8719ff19, 65535, 0x8819ff19, 65536, 0xbe9b03ff, 0x30000000, 0xe0381000,
        0x80061007, 0xbf8c3f70, 0x7e1a02f2, 0xf80008cf, 0x0d0c0b0a, 0xf800020f, 0x0d101110,
        0xbf810000,
    ]);
    let c = ngg_catalog(&words, 4, 0).expect("shifted user count through scratch pair");
    assert_eq!(c.entries.len(), 2);
    for key in c.entries.keys() {
        let w = key.raw.unwrap();
        assert_eq!(
            (
                w.pair,
                w.base_lshift,
                w.size_word,
                w.size_rshift,
                w.size_lshift
            ),
            (1, 4, 2, 12, 4)
        );
        assert_eq!(w.extra[0], [3, 4, 4, 12, 2]);
    }
    for (at, bad) in [
        (2, 0x90028109),
        (2, 0x90028c0c),
        (3, 0xbe830381),
        (6, 0x8f968d02),
        (6, 0x8f968400),
        (8, 131072),
        (20, 131072),
    ] {
        let mut altered = words.clone();
        altered[NGG.len() + at] = bad;
        assert!(ngg_catalog(&altered, 4, 0).is_err(), "at {at}");
    }
}

#[test]
fn ngg_multiple_constructed_windows() {
    let mut words = NGG.to_vec();
    words.extend([
        0x340e0a84, 0x8f948408, 0x90168c09, 0x8f98840a, 0x901a8c0b, 0xbe970380, 0x8f968216,
        0x8715ff15, 65535, 0x8815ff15, 65536, 0xbe9703ff, 0x30000000, 0x8f1a821a, 0x8719ff19,
        65535, 0x8819ff19, 65536, 0xbe9b03ff, 0x30000000, 0xe03c1000, 0x80050a07, 0xe0381000,
        0x80061007, 0xbf8c3f70, 0x7e1a02f2, 0xf80008cf, 0x0d0c0b0a, 0xf800020f, 0x0d101110,
        0xbf810000,
    ]);
    let c = ngg_catalog(&words, 4, 0).expect("two independently bounded constructed V#s");
    assert_eq!(c.entries.len(), 2);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    assert!(text.contains(".raw_pair = 1"));
    assert!(text.contains(".raw_extra = { { 3, 4, 4, 12, 2 }"));
    for (at, bit) in [
        (3, 1),
        (4, 16),
        (5, 1),
        (13, 4),
        (15, 1),
        (17, 1),
        (19, 1 << 23),
        (23, 1 << 16),
        (24, 1),
    ] {
        let mut bad = words.clone();
        bad[NGG.len() + at] ^= bit;
        assert!(ngg_catalog(&bad, 4, 0).is_err(), "at {at}");
    }
    let mut scheduled = words.clone();
    scheduled[NGG.len() + 13..NGG.len() + 22].rotate_right(2);
    assert!(ngg_catalog(&scheduled, 4, 0).is_ok());
    let mut early = words.clone();
    early[NGG.len() + 11..NGG.len() + 22].rotate_right(2);
    assert!(ngg_catalog(&early, 4, 0).is_err());
    let mut scalar = words.clone();
    scalar.splice(
        NGG.len() + 20..NGG.len() + 20,
        [0xf4201aca, 0xfa000000, 0xbf8cc07f],
    );
    assert!(ngg_catalog(&scalar, 4, 0).is_ok());
    for bad in [0xf4201ace, 0xf420058a] {
        scalar[NGG.len() + 20] = bad;
        assert!(ngg_catalog(&scalar, 4, 0).is_err());
    }
    for at in [13, 20, 22] {
        let mut clobbered = words.clone();
        clobbered.insert(NGG.len() + at, 0xbe960380);
        assert!(ngg_catalog(&clobbered, 4, 0).is_err());
    }
}

fn launch_stop(reg: u32, value: u32, first: u32, data: u32, table: bool) -> String {
    let mut h = [0u8; 176];
    h[24..32].copy_from_slice(&72i64.to_le_bytes());
    h[32..40].copy_from_slice(&112i64.to_le_bytes());
    h[90] = 2;
    h[92] = 4;
    for (pair, (key, initial)) in h[96..].as_chunks_mut::<8>().0.iter_mut().zip([
        (0x1b1u32, 0),
        (0x1c3, 4),
        (0x207, 0),
        (0x1c2, 1),
        (0x2d3, 1),
        (0x2e4, 0),
        (0xc8, 0),
        (0xc9, 0),
        (0x8a, 3 << 29),
        (0x8b, (1 << 19) | (3 << 16) | 8),
    ]) {
        pair[..4].copy_from_slice(&key.to_le_bytes());
        let bits = if key == reg { value } else { initial };
        pair[4..].copy_from_slice(&bits.to_le_bytes());
    }
    let mut words = vec![
        first, 0x9394ff03, 0x00040018, 0xbf850005, 0xbefe0481, 0x7e020280, 0xd8340000, data,
        0xbefe04c1, 0xbf8c0000, 0xbf8a0000, 0x7e060280, 0xf4080402, 0xfa000010, 0x87158103,
        0xd8d80000, 0x02000003, 0xbf8c0000, 0xe0002000, 0x80040a05, 0xbf8c3f70, 0xbf900009,
        0xf8000941, 0, 0xf80008cf, 0x0a0a0a0a, 0xf8000201, 10, 0xbf810000,
    ];
    if !table {
        words.drain(18..20);
    }
    let bytes: Vec<_> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
    let mut c = Catalog::default();
    let stop = c.lower(&[(0, &h)], 0, 256, &h[..96], &bytes).unwrap_err();
    assert!(c.entries.is_empty());
    stop
}

#[test]
fn ngg_cull_launch_catalog() {
    let stop = |r, v| launch_stop(r, v, 0xbefe04c1, 0x101, true);
    for amp in [128, 0, 2, 257, 511] {
        for table in [true, false] {
            assert_eq!(
                launch_stop(0x2d3, (32 << 9) | amp, 0xbefe04c1, 0x101, table),
                format!("NGG LDS GE_NGG_SUBGRP_CNTL.PRIM_AMP_FACTOR={amp}")
            );
        }
    }
    assert_eq!(
        stop(0, 0),
        "NGG LDS draw witness required; cull predicate unproved"
    );
    for count in 0..=3 {
        assert_eq!(stop(0x8a, count << 29), stop(0, 0));
        assert_eq!(stop(0x8b, (1 << 19) | (count << 16) | 8), stop(0, 0));
    }
    assert_eq!(stop(0x2d3, (32 << 9) | 1), stop(0, 0));
    for (reg, value, reason) in [
        (0x1c2, 2, "SPI_SHADER_IDX_FORMAT"),
        (0x2d3, 0x40001, "GE_NGG_SUBGRP_CNTL reserved bits"),
        (0x2e4, 1, "VGT_GS_INSTANCE_CNT"),
        (0x8b, 3 << 16, "LDS_SIZE"),
        (0x8b, 0x130000, "LDS_SIZE"),
        (0x8b, 0xb0001, "SCRATCH_EN"),
        (0x8b, 0xf0000, "OC_LDS_EN"),
        (0x8b, 0x100b0000, "SHARED_VGPR_CNT"),
        (0x8b, 0xb0080, "EXCP_EN"),
    ] {
        assert_eq!(stop(reg, value), format!("NGG LDS {reason}"));
    }
}

#[test]
fn ngg_cull_launch_broadcast() {
    for table in [false, true] {
        assert_eq!(
            launch_stop(0, 0, 0xbefe04c1, 0x501, table),
            "NGG LDS launch unproved; wave-zero v5 broadcast"
        );
        assert_eq!(
            launch_stop(0x2d3, 128, 0xbefe04c1, 0x501, table),
            "NGG LDS GE_NGG_SUBGRP_CNTL.PRIM_AMP_FACTOR=128"
        );
    }
}

#[test]
fn ngg_cull_launch_does_not_assume_vertex_order_or_exec() {
    assert_eq!(
        launch_stop(0, 0, 0xbefe0481, 0x501, false),
        "NGG LDS v5 lane order unproved"
    );
    assert_eq!(
        launch_stop(0, 0, 0x7e060280, 0x101, true),
        "NGG LDS entry EXEC unproved"
    );
}

fn path_stop(body: &[u32]) -> String {
    let mut words = vec![0xbf068008];
    words.extend(body);
    words.extend([0xf8000201, 10, 0xbf810000]);
    ngg_catalog(&words, 4, 0).err().expect("analysis only")
}

#[test]
fn ngg_trig_catalog() {
    let mut code = NGG.to_vec();
    code.extend([
        0x7e146b05, 0x7e146d0a, 0x7e146b0a, 0x7e1802f2, 0xf80000d4, 0x00080000, 0xf80008cf,
        0x0c0a0c0a, 0xbf810000,
    ]);
    let catalog = ngg_catalog_mode(&code, 0, 128, 0xc0).expect("exact NGG trigonometry");
    assert_eq!(catalog.entries.len(), 2);
    for (_, spv) in catalog.entries.values() {
        let mut ops = &spv[5..];
        let mut counts = [0; 2];
        while let Some(&header) = ops.first() {
            match header & 65535 {
                54 => counts[0] += 1,
                57 => counts[1] += 1,
                _ => {}
            }
            ops = &ops[(header >> 16) as usize..];
        }
        assert_eq!(counts, [3, 3]);
    }
    let mut text = String::new();
    catalog.emit(&mut text).unwrap();
    assert_eq!(text.matches(".logexp_abi = 3").count(), 2);
    for mode in [0, 0xc1, 0xf0] {
        assert!(ngg_catalog_mode(&code, 0, 128, mode).is_err());
    }
}

#[test]
fn ngg_rsq_catalog() {
    let mut code = NGG.to_vec();
    code.extend([
        0x7e145d05, 0x7e1802f2, 0xf80000d4, 0x00080000, 0xf80008cf, 0x0c0a0c0a, 0xbf810000,
    ]);
    let catalog = ngg_catalog_mode(&code, 0, 128, 0xc0).expect("NGG measured RSQ");
    assert_eq!(catalog.entries.len(), 1);
    let key = catalog.entries.keys().next().unwrap();
    assert_eq!(key.wave, 64);
    assert_eq!(key.mode, 0xc0000);
    assert_eq!(key.code, code);
    for mode in [0, 0xc1, 0xf0] {
        assert!(ngg_catalog_mode(&code, 0, 128, mode).is_err());
    }
}

#[test]
fn ngg_integer_path() {
    let stop = |op, src, wait| {
        path_stop(&[
            0xbf850001, 0xbf800000, 0xf4080404, 0xfa000000, 0xbf8cc07f, 0xe0002000, 0x80040a05,
            wait, op, src,
        ])
    };
    let waited = 0xbf8c3f70;
    let nop = 0xbf800000;
    let op = 0xd746000b;
    let src = 0x04294305;
    let ready = "NGG guarded descriptor snapshot unproved";
    assert_eq!(
        stop(op, src, waited),
        "NGG guarded descriptor snapshot unproved"
    );
    assert_eq!(stop(op, src, nop), "NGG VM wait unproved");
    for (first, second) in [
        (0xd7710006, 0x020e0b05),
        (0xd5490006, 0x021d0305),
        (0xd54a0006, 0x020e0b05),
        (0x4c0c0b05, nop),
        (0xb0280002, 0xb8280003),
        (0x7c040aff, 0x12345),
        (0x7d840aff, 0x12345),
        (0x7c0c0aff, 0x12345),
        (0x7d8c0aff, 0x12345),
        (0x7c080aff, 0x12345),
        (0x7d080aff, 0x12345),
        (0x7d880aff, 0x12345),
        (0x7c060aff, 0x12345),
        (0x7d860aff, 0x12345),
        (0x7c020aff, 0x12345),
        (0x7d820aff, 0x12345),
        (0x7c1a0aff, 0x12345),
        (0x7d8a0aff, 0x12345),
        (0x7c120aff, 0x12345),
        (0x7c160aff, 0x12345),
        (0x7c1c0aff, 0x12345),
    ] {
        assert_eq!(stop(first, second, waited), ready);
    }
    assert_eq!(stop(0xb8280003, nop, waited), "NGG scalar join unproved");
    assert_eq!(
        stop(0x4e141505, nop, waited),
        "NGG guarded descriptor snapshot unproved"
    );
    assert_eq!(
        stop(0xd527800a, 0x02021505, waited),
        "NGG V_SUBREV_NC_U32 controls unproved"
    );
    assert_eq!(stop(op, 0x041d4305, waited), "NGG VGPR join unproved");
    for (word, inputs) in [(op | 0x8000, src), (op, src | 0x80000000)] {
        assert_eq!(
            stop(word, inputs, waited),
            "NGG V_LSHL_ADD_U32 controls unproved"
        );
    }
}

#[test]
fn ngg_mul_hi_path() {
    let stop = |op, src, wait| {
        path_stop(&[
            0xbf850001, 0xbf800000, 0xf4080404, 0xfa000000, 0xbf8cc07f, 0xe0002000, 0x80040a05,
            wait, op, src,
        ])
    };
    let waited = 0xbf8c3f70;
    let op = 0xd56a000a;
    let ready = "NGG guarded descriptor snapshot unproved";
    for src in [
        8 | (266 << 9),
        266 | (8 << 9),
        261 | (266 << 9),
        193 | (266 << 9),
    ] {
        assert_eq!(stop(op, src, waited), ready);
    }
    let nop = 0xbf800000;
    assert_eq!(stop(op, 8 | (261 << 9), nop), "NGG VM wait unproved");
    assert_eq!(stop(op + 1, 266 | (8 << 9), nop), "NGG VM wait unproved");
    assert_eq!(stop(op, 267 | (8 << 9), waited), "NGG VGPR join unproved");
    assert_eq!(stop(op, 7 | (261 << 9), waited), "NGG scalar join unproved");
    assert_eq!(
        stop(op | 0x8000, 8 | (261 << 9), waited),
        "NGG V_MUL_HI_U32 controls unproved"
    );
}

#[test]
fn ngg_path_effects() {
    for (effect, stop) in [
        (0xd8340000, "NGG LDS/repack unproved"),
        (0xd8360000, "NGG guest-visible store"),
        (0xe07c0000, "NGG guest-visible store"),
    ] {
        assert_eq!(
            path_stop(&[
                0xbf850002, effect, 0, 0xf4080404, 0xfa000000, 0xbf8cc07f, 0xe0002000, 0x80040a05,
                0xbf8c3f70
            ]),
            stop
        );
    }
}

#[test]
fn ngg_publication_is_not_passthrough() {
    let mut body = [
        0xbf850003, 0xd8340000, 0x50a, 0xbf8cc07f, 0xbf8a0000, 0xd8d80000, 0x0c00000a, 0xbf8cc07f,
        0xbf900009, 0xf8000941, 0, 0xf4080404, 0xfa000000, 0xbf8cc07f, 0xe0002000, 0x80040a0c,
        0xbf8c3f70, 0xf80008cf, 0x0a0a0a0a,
    ];
    assert_eq!(path_stop(&body), "NGG LDS payload unproved");
    body[0] = 0xbf850004;
    assert_eq!(path_stop(&body), "NGG LDS/repack unproved");
}

#[test]
fn ngg_path_load_or_pointer_bypass() {
    for (branch, next, reason) in [
        (0xbf850003, 0xbf800000, "NGG descriptor join unproved"),
        (0xbf850001, 0xbe890380, "NGG pointer join unproved"),
        (0xbf850001, 0xbe880380, "NGG pointer join unproved"),
    ] {
        assert_eq!(
            path_stop(&[
                branch, next, 0xf4080404, 0xfa000000, 0xbf8cc07f, 0xe0002000, 0x80040a05,
                0xbf8c3f70
            ]),
            reason
        );
    }
}

#[test]
fn ngg_path_wait_bypass() {
    for next in [0xbf800000, 0xbe910380] {
        assert_eq!(
            path_stop(&[
                0xf4080404, 0xfa000000, 0xbf850001, 0xbf8cc07f, next, 0xe0002000, 0x80040a05,
                0xbf8c3f70
            ]),
            "NGG LGKM wait unproved"
        );
    }
    for next in [0xbf800000, 0x7e140280] {
        assert_eq!(
            path_stop(&[
                0xf4080404, 0xfa000000, 0xbf8cc07f, 0xe0002000, 0x80040a05, 0xbf850001, 0xbf8c3f70,
                next
            ]),
            "NGG VM wait unproved"
        );
    }
}

#[test]
fn ngg_path_guarded_null_and_branch_into_table() {
    let mut p = vec![
        0xbf850006, 0xf4080404, 0xfa000000, 0xbf8cc07f, 0xe0002000, 0x80040a05, 0xbf8c3f70,
    ];
    p.extend([0x7e140280]);
    assert_eq!(path_stop(&p), "NGG guarded descriptor snapshot unproved");
    let mut code = table_program().to_vec();
    code[6] = 0xbf880010;
    assert_eq!(
        ngg_catalog(&code, 4, 2).err().unwrap(),
        "NGG scalar join unproved"
    );
}

#[test]
fn ngg_path_mask_and_condition_joins() {
    for (arm, consumer, stop) in [
        (0xbf068009, 0xbf850000, "NGG SCC join unproved"),
        (0xbefe0480, 0xbf880000, "NGG EXEC join unproved"),
        (0xbeea0480, 0xbf860000, "NGG VCC join unproved"),
        (0x7e0a0280, 0x7e0c0305, "NGG VGPR join unproved"),
    ] {
        assert_eq!(
            path_stop(&[
                0xbf850001, arm, consumer, 0xf4080404, 0xfa000000, 0xbf8cc07f, 0xe0002000,
                0x80040a05, 0xbf8c3f70
            ]),
            stop
        );
    }
}

#[test]
fn ngg_path_inactive_lanes_need_a_previous_value() {
    for (write, read, expected) in [
        (
            0x7e0a0280,
            0x7e0c0305,
            "NGG guarded descriptor snapshot unproved",
        ),
        (0x7e080280, 0x7e0c0304, "NGG VGPR join unproved"),
    ] {
        assert_eq!(
            path_stop(&[
                0xbf850000, 0xbefe0480, write, 0xbefe04c1, read, 0xf4080404, 0xfa000000,
                0xbf8cc07f, 0xe0002000, 0x80040a05, 0xbf8c3f70
            ]),
            expected
        );
    }
}

#[test]
fn ngg_path_common_wait_completes_both_edges() {
    for (wait, expected) in [
        (0xbf8c3f71, "NGG VM wait unproved"),
        (0xbf8c3f70, "NGG guarded descriptor snapshot unproved"),
    ] {
        assert_eq!(
            path_stop(&[
                0xf4080404, 0xfa000000, 0xbf8cc07f, 0xe0002000, 0x80040a05, 0xbf850002, 0xe0002000,
                0x80040b05, wait
            ]),
            expected
        );
    }
}

fn table_program() -> [u32; 125] {
    [
        0x9398ff03, 0x00080008, 0x871bff03, 0x000000ff, 0x8f198c18, 0x887c1b19, 0xbf800000,
        0xbf900009, 0x819a18c0, 0x90fe1ac1, 0xf8000941, 0x00000000, 0x819d1bc0, 0x90fe1dc1,
        0x7e1e02f2, 0xf4040405, 0xfa000000, 0xf4000485, 0xfa000008, 0xbe8a03ff, 0x06880fac,
        0xbe8b03ff, 0x0b210927, 0xbf8cc07f, 0x8f188410, 0x8718ff18, 0x000001f0, 0xf4080104,
        0x30000000, 0x9399ff10, 0x0001001a, 0xbf068019, 0xbf800000, 0x859a807e, 0xd5010000,
        0x006a0b08, 0x9399ff10, 0x00020005, 0x9899ff19, 0x000c0000, 0x949c190a, 0x9399ff10,
        0x00070007, 0x8f1e8c19, 0xbf8cc07f, 0x871fff07, 0xfff80000, 0x881e1f1e, 0x881e1c1e,
        0xbf068019, 0x85071e07, 0x8f188412, 0x8718ff18, 0x000001f0, 0xf4080504, 0x30000000,
        0x8f188411, 0x8718ff18, 0x000001f0, 0xf4080004, 0x30000000, 0x939aff10, 0x000c000e,
        0xe0082000, 0x1a010a00, 0x9399ff12, 0x0001001a, 0xbf068019, 0xbf800000, 0x859a807e,
        0xd5010000, 0x006a0b08, 0x9399ff12, 0x00020005, 0x9899ff19, 0x000c0000, 0x949c190a,
        0x9399ff12, 0x00070007, 0x8f1e8c19, 0xbf8cc07f, 0x871fff17, 0xfff80000, 0x881e1f1e,
        0x881e1c1e, 0xbf068019, 0x85171e17, 0x939aff12, 0x000c000e, 0xe0042000, 0x1a050d00,
        0x9399ff11, 0x0001001a, 0xbf068019, 0xbf800000, 0x859a807e, 0xd5010000, 0x006a0b08,
        0x9399ff11, 0x00020005, 0x9899ff19, 0x000c0000, 0x949c190a, 0x9399ff11, 0x00070007,
        0x8f1e8c19, 0xbf8cc07f, 0x871fff03, 0xfff80000, 0x881e1f1e, 0x881e1c1e, 0xbf068019,
        0x85031e03, 0x939aff11, 0x000c000e, 0xe00c2000, 0x1a001000, 0xbf8c3f70, 0xf80008cf,
        0x0f0c0b0a, 0xf800020f, 0x13121110, 0xf8000213, 0xffff0e0d, 0xbf810000,
    ]
}

fn sized_table(count: usize) -> Vec<u32> {
    let p = table_program();
    let mut code = p[..15].to_vec();
    code.push(0x7e1c0280);
    code.extend([0xf4000405 | (count.trailing_zeros() << 18), 0xfa000000]);
    code.extend_from_slice(&p[19..24]);
    for slot in 0..count {
        let mut fetch = p[24..51].to_vec();
        fetch.extend_from_slice(&p[61..65]);
        for n in [0, 5, 12, 17, 27] {
            fetch[n] += (count - 1 - slot) as u32;
        }
        if slot != 0 {
            fetch[29] = 0xe00c2000;
            fetch[30] = 0x1a011000 + ((count - slot - 1) as u32 * 0x400);
        }
        code.extend(fetch);
    }
    code.extend_from_slice(&p[117..122]);
    *code.last_mut().unwrap() = match count {
        1 => 0x0f0f0f0f,
        2 => 0x13121110,
        4 => 0x1b101418,
        _ => unreachable!(),
    };
    code.extend([0xf8000213, 0xffff0b0a, 0xbf810000]);
    code
}

#[test]
fn cdbgsys_table_keeps_the_original_key_and_normal_module() {
    let mut code = sized_table(1);
    assert_eq!(code.len(), 62);
    code[6] = 0xbf970037;
    code.extend([0xbe8e210e, 0xbf82ffc7]);
    let mut catalog = ngg_catalog(&code, 4, 2).unwrap();
    catalog.entries.retain(|k, _| k.wave == 32);
    let mut row = String::new();
    catalog.emit(&mut row).unwrap();
    let fixture = include_str!("../../../../../../runtime/guests/orbis/tests/ngg_tables_1.inc");
    assert_eq!(row, fixture.replacen("0xbf800000", "0xbf970037", 1));
}

#[test]
fn ngg_retained_move_survives_table_normalization() {
    for mut words in [sized_table(1), sized_table(2), table_program().to_vec()] {
        let (_, reference) = super::tables::normalize(&words, 4).unwrap();
        let at = words.iter().position(|&w| w == 0xbf8cc07f).unwrap();
        let mov = words.remove(14);
        words.insert(at - 1, mov);
        let (_, body) = super::tables::normalize(&words, 4).expect("live table move");
        let moves = |body: &[super::Inst]| {
            body.iter()
                .filter(|i| i.name() == "V_MOV_B32")
                .map(|i| i.raw[0])
                .collect::<Vec<_>>()
        };
        assert!(moves(&body).contains(&mov));
        assert_eq!(moves(&body).len(), moves(&reference).len());
        assert_eq!(ngg_catalog(&words, 4, 2).unwrap().entries.len(), 2);
        words[at - 1] = (mov & !511) | 256;
        assert!(
            ngg_catalog(&words, 4, 2)
                .err()
                .expect("removed source")
                .contains("MoveSource")
        );
    }
    let mut words = table_program().to_vec();
    words.insert(117, 0x7e1402f2);
    let error = ngg_catalog(&words, 4, 2)
        .err()
        .expect("pending fetch destination");
    assert!(error.contains("pending destination"), "{error}");
}

#[test]
fn ngg_table_counts() {
    for (count, order, fixture) in [
        (
            1,
            "0",
            include_str!("../../../../../../runtime/guests/orbis/tests/ngg_tables_1.inc"),
        ),
        (
            2,
            "1, 0",
            include_str!("../../../../../../runtime/guests/orbis/tests/ngg_tables_2.inc"),
        ),
        (
            4,
            "3, 2, 1, 0",
            include_str!("../../../../../../runtime/guests/orbis/tests/ngg_tables_4.inc"),
        ),
    ] {
        let mut code = sized_table(count);
        let mut catalog = ngg_catalog(&code, 4, 2).unwrap();
        assert_eq!(catalog.entries.len(), 2);
        assert!(
            catalog
                .entries
                .keys()
                .all(|k| k.raw_quads == (1 << count) - 1)
        );
        catalog.entries.retain(|k, _| k.wave == 32);
        let mut row = String::new();
        catalog.emit(&mut row).unwrap();
        assert!(row.contains(&format!(".count = {count}, .attr_word = {{ {order} }}")));
        assert!(row.contains(".formatted_fetch = 2, .tables = &ps_tables0,"));
        assert_eq!(row, fixture);
        code[16] ^= 0x40000;
        assert!(ngg_catalog(&code, 4, 2).is_err());
    }
}

#[test]
fn ngg_packed_parameters_preserve_legacy_module_with_partial_exports() {
    for count in [1, 2, 4] {
        let mut code = sized_table(count);
        let partial = ngg_catalog(&code, 4, 2).unwrap();
        let dense = partial
            .ngg_parameters
            .values()
            .next()
            .unwrap()
            .as_ref()
            .unwrap();
        let index = code.len() - 3;
        code[index] = 0xf800021f;
        code[index + 1] = 0x0b0a0b0a;
        let full = ngg_catalog(&code, 4, 2).unwrap();
        let (_, (_, old)) = partial.entries.first_key_value().unwrap();
        let (_, (_, legacy)) = full.entries.first_key_value().unwrap();
        assert_eq!(old, legacy);
        let has_location_one = |words: &[u32]| {
            words
                .windows(4)
                .any(|w| w[0] == 0x40047 && w[2..] == [30, 1])
        };
        assert!(!has_location_one(legacy));
        assert!(has_location_one(dense));
    }
}

#[test]
fn ngg_rectangle_export_uses_vec2_only_for_param1() {
    let mut code = sized_table(2);
    let catalog = ngg_catalog(&code, 4, 2).unwrap();
    assert_eq!(catalog.ngg_channels[&code], [0x3f, 0, 0, 0]);
    let spv = catalog
        .ngg_rectangle_parameters
        .values()
        .next()
        .unwrap()
        .as_ref()
        .unwrap();
    let mut insts = Vec::new();
    let mut rest = &spv[5..];
    while !rest.is_empty() {
        let count = (rest[0] >> 16) as usize;
        assert_ne!(count, 0);
        let (inst, tail) = rest.split_at(count);
        insts.push(inst);
        rest = tail;
    }
    for (location, expected_size) in [(0, 4), (1, 2)] {
        let var = insts
            .iter()
            .find(|i| i[0] == 0x40047 && i[2..] == [30, location])
            .unwrap()[1];
        let ptr = insts
            .iter()
            .find(|i| i[0] & 0xffff == 59 && i[2] == var)
            .unwrap()[1];
        let ty = insts
            .iter()
            .find(|i| i[0] == 0x40020 && i[1] == ptr)
            .unwrap()[3];
        let width = insts
            .iter()
            .find(|i| i[0] == 0x40017 && i[1] == ty)
            .unwrap()[3];
        assert_eq!(width, expected_size);
    }
    let partial = code.len() - 3;
    code[partial] = 0xf8000211;
    let unsupported = ngg_catalog(&code, 4, 2).unwrap();
    assert_eq!(unsupported.ngg_channels[&code], [0x1f, 0, 0, 0]);
    assert!(unsupported.ngg_rectangle_parameters.is_empty());
}

#[test]
fn ngg_rejects_missing_repeated_or_out_of_range_attribute_words() {
    let refuse = |code: &[u32], reason: &str| {
        let error = ngg_catalog(code, 4, 2).err().expect("refusal");
        assert!(error.contains(reason), "expected {reason}; got {error}");
    };
    let code = sized_table(4);
    let fetch = |slot: usize| 23 + 31 * slot;
    let mut missing = code.clone();
    missing.drain(fetch(3)..fetch(4));
    refuse(&missing, "attribute read width does not match fetch count");
    for word in [3, 4] {
        let mut bad = code.clone();
        for i in [0, 5, 12, 17, 27] {
            let at = fetch(1) + i;
            bad[at] = (bad[at] & !255) | (16 + word);
        }
        let error = ngg_catalog(&bad, 4, 2).err().expect("refusal");
        assert!(error.contains("Order"), "attribute word {word}: {error}");
    }
    let mut five = code.clone();
    five.splice(fetch(4)..fetch(4), code[fetch(0)..fetch(1)].iter().copied());
    refuse(&five, "requires one to four fetches");
    let mut zero = sized_table(1);
    zero.drain(fetch(0)..fetch(1));
    let error = super::tables::normalize(&zero, 4).err().expect("refusal");
    assert!(error.contains("requires one to four fetches"), "{error}");
}

fn table_with_partial_wait() -> Vec<u32> {
    let mut code = table_program();
    code[64] = (code[64] & !0xff00) | 0x0900;
    code[90] = (code[90] & !0xff00) | 0x0600;
    code[116] &= !0xff00;
    let mut code = code[..117].to_vec();
    code.extend([
        0xbf8c3f72, 0xf80008cf, 0x0f0b0a09, 0xbf8c3f70, 0xf800020f, 0x03020100, 0xf8000213,
        0xffff0706, 0xbf810000,
    ]);
    code
}

#[test]
fn ngg_partial_parameter_zero_declares_only_enabled_channels() {
    for mask in 1..=15u32 {
        let mut code = table_with_partial_wait();
        let at = code.iter().position(|&w| w == 0xf800020f).unwrap();
        code[at] = 0xf8000200 | mask;
        for c in 0..4u32 {
            if mask & (1 << c) == 0 {
                code[at + 1] |= 255 << (8 * c);
            }
        }
        let catalog = ngg_catalog(&code, 4, 2).expect("partial table PARAM0");
        assert_eq!(catalog.entries.len(), 2);
        let original = ngg_catalog(&table_with_partial_wait(), 4, 2).unwrap();
        let reference = original.entries.keys().next().unwrap().requirements;
        assert_eq!(reference & 10, 10);
        let expected = if mask & 12 == 0 {
            reference & !8
        } else {
            reference
        };
        assert!(
            catalog
                .entries
                .keys()
                .all(|key| key.requirements == expected)
        );
        if matches!(mask, 3 | 15) {
            continue;
        }
        let mut output = String::new();
        catalog.emit(&mut output).unwrap();
        assert!(output.contains(&format!(
            ", .param_channels = {{ {}u, 0u, 0u, 0u }}",
            0x30 | mask
        )));
        code[at + 1] = u32::MAX;
        let err = ngg_catalog(&code, 4, 2).err().unwrap();
        assert!(err.contains("undefined VGPR"), "{err}");
        code[at] = 0xf8000200;
        assert!(ngg_catalog(&code, 4, 2).is_err());
    }
}

#[test]
fn ngg_table_partial_vector_wait() {
    let mut code = table_with_partial_wait();
    let partial = ngg_catalog(&code, 4, 2).unwrap();
    let mut fixture = ngg_catalog(&code, 4, 2).unwrap();
    fixture.entries.retain(|k, _| k.wave == 32);
    let mut row = String::new();
    fixture.emit(&mut row).unwrap();
    assert_eq!(
        row,
        include_str!("../../../../../../runtime/guests/orbis/tests/ngg_wait.inc")
    );
    let mut no_load_wait = code.clone();
    no_load_wait.insert(14, 0xbf8cff0f);
    let exp_only = ngg_catalog(&no_load_wait, 4, 2).unwrap();
    assert!(partial.entries.values().eq(exp_only.entries.values()));
    code[117] = 0xbf8c3f71;
    let earlier = ngg_catalog(&code, 4, 2).unwrap();
    code[117] = 0xbf8c3f70;
    let full = ngg_catalog(&code, 4, 2).unwrap();
    assert!(partial.entries.values().eq(earlier.entries.values()));
    assert!(partial.entries.values().eq(full.entries.values()));
    for (at, value) in [
        (117, 0xbf8c3f73),
        (117, 0xbf8cff0f),
        (119, 0x0f0b0a06),
        (120, 0xbf800000),
    ] {
        let mut early = table_with_partial_wait();
        early[at] = value;
        let error = ngg_catalog(&early, 4, 2)
            .err()
            .expect("pending vector load");
        assert!(
            error.contains("NGG missing memory wait"),
            "word {at}: {error}"
        );
    }
}

#[test]
fn ngg_indexed_matrix_remap_requires_exclusive_registers() {
    use relift_gpu_amdgpu::cfg::Graph;

    let load = [0xf40c0600, 0xfa000000];
    let tail = [0xbf8cc07f, 0x7e000218, 0xbf810000];
    let prove = |prefix: &[u32], after_load: &[u32]| {
        let code: Vec<_> = prefix
            .iter()
            .chain(&load)
            .chain(after_load)
            .chain(&tail)
            .copied()
            .collect();
        let graph = Graph::decode(super::Isa::Ps5, &code).unwrap();
        let at = graph
            .nodes
            .iter()
            .position(|node| node.inst.name() == "S_LOAD_DWORDX8")
            .unwrap();
        super::tables::indexed_matrix_rewrites(&graph, at, &vec![false; graph.nodes.len()], &[])
    };
    let rewritten = prove(&[0x7e000218], &[]).unwrap();
    assert!(rewritten[0].is_none());
    assert_eq!(rewritten[3].unwrap().field("SRC0"), Some(32));
    for (prefix, suffix, reason) in [
        (&[0x7e000220][..], &[][..], "target register in use"),
        (&[0xbea00380][..], &[][..], "target register in use"),
        (&[][..], &[0xbe980380][..], "source overwritten"),
        (&[][..], &[0xbe810318][..], "other source reader"),
    ] {
        assert!(prove(prefix, suffix).unwrap_err().ends_with(reason));
    }
    for reg in [24, 32] {
        let s0 = [0x08140ef9, 0x06b60600 | reg];
        let s1 = [(0x08140ef9 & !(255 << 9)) | (reg << 9), 0x86360601];
        for input in [s0, s1] {
            let err = if reg == 24 {
                prove(&[], &input)
            } else {
                prove(&input, &[])
            };
            assert!(err.unwrap_err().ends_with("SDWA scalar reader"));
        }
    }
}

fn indexed_early_table() -> (Vec<u32>, usize, usize) {
    let mut code = table_program().to_vec();
    for word in &mut code {
        match *word {
            0xf4040405 | 0xf4000485 | 0xf4080104 | 0xf4080504 | 0xf4080004 => *word += 2,
            0xbe8a03ff | 0xbe8b03ff => *word -= 2 << 16,
            0x949c190a => *word -= 2,
            _ => (),
        }
    }
    let select = code.iter().rposition(|&word| word == 0xd5010000).unwrap();
    code[select] |= 4;
    let fetch = code.iter().position(|&word| word == 0xe00c2000).unwrap();
    code[fetch + 1] = 0x1a000404;
    let param = code.iter().position(|&word| word == 0xf800020f).unwrap();
    code[param + 1] = 0x07060504;
    let load = [
        0xf4040105, 0xfa000000, 0xbf8cc07f, 0xf4100902, 0xfa000000, 0xbf8cc07f,
    ];
    code.splice(select..select, load);
    (code, select + load.len(), fetch + load.len())
}

#[test]
fn ngg_table_index_preserves_intervening_launch_register_writes() {
    use relift_gpu_amdgpu::cfg::{Graph, vertex_tables::trace_fetches};

    let (base, select, fetch) = indexed_early_table();
    let prove = |code: &[u32]| {
        let graph = Graph::decode(super::Isa::Ps5, code).unwrap();
        trace_fetches(&graph, 8, 8)
    };
    for (at, inserted, expected) in [
        (select, 0x7e0a0226, "Index"),
        (select, 0x7e100226, "Index"),
        (fetch, 0x7e080280, "Index"),
        (fetch, 0x90fe1dc1, "Exec"),
    ] {
        let mut invalid = base.clone();
        invalid.insert(at, inserted);
        assert_eq!(prove(&invalid).unwrap_err().to_string(), expected);
    }
    let mut invalid = base.clone();
    let mask = invalid[..select]
        .iter()
        .rposition(|&w| w == 0x859a807e)
        .unwrap();
    invalid[mask] ^= 1;
    assert_eq!(prove(&invalid).unwrap_err().to_string(), "Mask");

    let mut code = base;
    code.splice(fetch..fetch, [0x7e0a0226, 0x7e100305]);
    assert_eq!(prove(&code).unwrap().unwrap().fetches.len(), 3);
    let (_, body) = super::tables::normalize(&code, 8).unwrap();
    let events: Vec<_> = body
        .iter()
        .filter(|i| matches!(i.raw[0], 0x02081105 | 0x7e0a0226 | 0x7e100305 | 0xe00c2000))
        .map(|i| i.raw[0])
        .collect();
    assert_eq!(events, [0x02081105, 0x7e0a0226, 0x7e100305, 0xe00c2000]);
    assert_eq!(
        ngg_catalog_mode(&code, 8, 2, 0xc0).unwrap().entries.len(),
        2
    );
}

#[test]
fn ngg_packed_rewrite_rejects_an_unproved_index_and_literal_move() {
    let (_, body) = super::tables::normalize(&sized_table(2), 4).unwrap();
    let options = super::Options::graphics(super::Stage::Geometry, 4, 0);
    let lower =
        |body: &[super::Inst]| relift_gpu_amdgpu::lower::lower_ngg_packed(body, &options, 2);
    assert!(lower(&body).is_ok());
    let fetch = body
        .iter()
        .position(|i| i.name().starts_with("BUFFER_LOAD_FORMAT_"))
        .unwrap();
    for (words, expected) in [
        (&[0x7e0a0281][..], "NGG packed fetch index definition"),
        (&[0x7e2c02ff, 0x3f800000][..], "NGG packed table residual"),
    ] {
        let mut altered = body.clone();
        altered.insert(fetch, super::Isa::Ps5.decode(words).unwrap());
        let error = lower(&altered).unwrap_err().to_string();
        assert!(error.contains(expected), "{error}");
    }
}

#[test]
fn ngg_indexed_rewrite_rejects_pending_copy_and_early_index_overwrite() {
    let (mut code, _, fetch) = indexed_early_table();
    code.insert(fetch, 0x7e100226);
    let (_, body) = super::tables::normalize(&code, 8).unwrap();
    let mut options = super::Options::graphics(super::Stage::Geometry, 8, 0);
    options.float_mode = 0xc0;
    let lower = |body: &[super::Inst]| {
        relift_gpu_amdgpu::lower::lower_ngg_indexed_matrix(
            body,
            &options,
            3,
            relift_gpu_amdgpu::lower::NggParameters::Dense,
        )
    };
    assert!(lower(&body).is_ok());
    let first = body
        .iter()
        .position(|i| i.name() == "BUFFER_LOAD_FORMAT_XYZ")
        .unwrap();
    let last = body
        .iter()
        .position(|i| i.name() == "BUFFER_LOAD_FORMAT_XYZW")
        .unwrap();
    let copy = super::Isa::Ps5.decode(&[0x7e2c030a]).unwrap();
    let overwrite = super::Isa::Ps5.decode(&[0x7e080280]).unwrap();
    let mut ready = body.clone();
    ready.insert(
        body.iter().position(|i| i.raw[0] == 0xf80008cf).unwrap(),
        copy,
    );
    assert!(lower(&ready).is_ok());
    for (at, instruction, expected) in [
        (first + 1, copy, "NGG constant ALU operand or pending fetch"),
        (last, overwrite, "NGG packed early index overwritten"),
    ] {
        let mut altered = body.clone();
        altered.insert(at, instruction);
        let error = lower(&altered).unwrap_err().to_string();
        assert!(error.contains(expected), "{error}");
    }
}

#[test]
fn ngg_table_index_keeps_multiple_early_selects_in_guest_order() {
    let (mut code, select, _) = indexed_early_table();
    let constant_load: Vec<_> = code.drain(select - 6..select).collect();
    let selects: Vec<_> = code
        .iter()
        .enumerate()
        .filter_map(|(at, w)| matches!(w, 0xd5010000 | 0xd5010004).then_some(at))
        .collect();
    let fetches: Vec<_> = code
        .iter()
        .enumerate()
        .filter_map(|(at, w)| matches!(w, 0xe0042000 | 0xe0082000 | 0xe00c2000).then_some(at))
        .collect();
    for ((&select, &fetch), reg) in selects.iter().zip(&fetches).zip([20, 21, 4]) {
        code[select] = 0xd5010000 | reg;
        code[fetch + 1] = code[fetch + 1] & !255 | reg;
    }
    let last_fetch = fetches[2] + 1;
    code[last_fetch] = code[last_fetch] & !0xff00 | 0x1000;
    let last: Vec<_> = code.drain(selects[2] - 5..selects[2] + 2).collect();
    let middle: Vec<_> = code.drain(selects[1] - 5..selects[1] + 2).collect();
    let moves = [0x7e0a0228, 0x7e100281, 0x7e100305];
    code.splice(
        selects[0] + 2..selects[0] + 2,
        last.into_iter()
            .chain(middle)
            .chain(moves[..2].iter().copied()),
    );
    let descriptor = code.iter().position(|&w| w == 0xf4080106).unwrap();
    code.splice(descriptor..descriptor, constant_load);
    let param = code.iter().position(|&w| w == 0xf800020f).unwrap();
    code[param + 1] = 0x13120810;
    let pos = code.iter().position(|&w| w == 0xf80008cf).unwrap();
    let mad = |dst: u32, scale: u32, add: u32| {
        [0xd5410000 | dst, scale | ((256 + dst) << 9) | (add << 18)]
    };
    code.splice(
        pos..pos,
        [moves[2]]
            .into_iter()
            .chain(mad(10, 36, 38))
            .chain(mad(11, 37, 39)),
    );
    let (_, body) = super::tables::normalize(&code, 8).unwrap();
    let events: Vec<_> = body
        .iter()
        .filter_map(|i| match i.name() {
            "V_CNDMASK_B32" => Some(i.raw[0]),
            "BUFFER_LOAD_FORMAT_XY" | "BUFFER_LOAD_FORMAT_XYZ" | "BUFFER_LOAD_FORMAT_XYZW" => {
                Some(i.raw[1] & 255)
            }
            "V_MOV_B32" if moves.contains(&i.raw[0]) => Some(i.raw[0]),
            _ => None,
        })
        .collect();
    assert_eq!(
        events,
        [
            0x02281105, 0x02081105, 0x022a1105, moves[0], moves[1], 20, 21, 4, moves[2]
        ]
    );
    let mut fixture = ngg_catalog_mode(&code, 8, 2, 0xc0).unwrap();
    assert_eq!(fixture.entries.len(), 2);
    fixture.entries.retain(|key, _| key.wave == 32);
    let mut output = String::new();
    fixture.emit(&mut output).unwrap();
    if let Some(path) = std::env::var_os("RELIFT_NGG_INDEX_LIVE_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), output.as_bytes()).unwrap();
    } else {
        assert_eq!(
            output,
            include_str!("../../../../../../runtime/guests/orbis/tests/ngg_index_live.inc")
        );
    }
}

#[test]
fn ngg_table_index_uses_the_selected_value_after_an_input_is_overwritten() {
    use relift_gpu_amdgpu::cfg::{Graph, vertex_tables::trace_fetches};

    let (mut code, select, fetch) = indexed_early_table();
    let clobber = 0x7e100226;
    let mut before = code.clone();
    before.insert(select, clobber);
    let mut index_replaced = code.clone();
    index_replaced.insert(fetch, 0x7e080280);
    let mut exec_replaced = code.clone();
    exec_replaced.insert(fetch, 0x90fe1dc1);
    code.insert(fetch, clobber);
    let prove = |code: &[u32]| {
        let graph = Graph::decode(super::Isa::Ps5, code).unwrap();
        trace_fetches(&graph, 8, 8)
    };
    assert_eq!(prove(&code).unwrap().unwrap().fetches.len(), 3);
    let catalog = ngg_catalog_mode(&code, 8, 2, 0xc0).unwrap();
    assert_eq!(catalog.entries.len(), 2);
    let (table, body) = super::tables::normalize(&code, 8).unwrap();
    assert!(table.to_string().contains(".indexed_constant_words = 16"));
    let select = body.iter().position(|i| i.raw[0] == 0x02081105).unwrap();
    let overwrite = body.iter().position(|i| i.raw[0] == clobber).unwrap();
    let fetch = body
        .iter()
        .position(|i| i.name() == "BUFFER_LOAD_FORMAT_XYZW")
        .unwrap();
    assert!(select < overwrite && overwrite < fetch);
    assert_eq!(prove(&before).unwrap_err().to_string(), "Index");
    assert_eq!(prove(&index_replaced).unwrap_err().to_string(), "Index");
    assert_eq!(prove(&exec_replaced).unwrap_err().to_string(), "Exec");

    let pos = code.iter().position(|&w| w == 0xf80008cf).unwrap();
    let mad = |dst: u32, scale: u32, add: u32| {
        [0xd5410000 | dst, scale | ((256 + dst) << 9) | (add << 18)]
    };
    code.splice(pos..pos, mad(10, 36, 38).into_iter().chain(mad(11, 37, 39)));
    let mut fixture = ngg_catalog_mode(&code, 8, 2, 0xc0).unwrap();
    fixture.entries.retain(|key, _| key.wave == 32);
    assert_eq!(fixture.entries.len(), 1);
    let mut output = String::new();
    fixture.emit(&mut output).unwrap();
    assert_eq!(
        output,
        include_str!("../../../../../../runtime/guests/orbis/tests/ngg_indexed_early.inc")
    );
}

fn indexed_matrix_two_attributes() -> Vec<u32> {
    let mut code = sized_table(2);
    for word in &mut code {
        match *word {
            0xf4040405 | 0xf4080104 => *word += 2,
            0xbe8a03ff | 0xbe8b03ff => *word -= 2 << 16,
            0x949c190a => *word -= 2,
            0xe0082000 => *word = 0xe0042000,
            0x0f0c0b0a => *word = 0x0f0e0b0a,
            _ => (),
        }
    }
    let pos = code.iter().position(|&word| word == 0xf80008cf).unwrap();
    let mad = |dst: u32, scale: u32, add: u32| {
        [0xd5410000 | dst, scale | ((256 + dst) << 9) | (add << 18)]
    };
    code.splice(
        pos..pos,
        [
            0xf4040205, 0xfa000000, 0xbf8cc07f, 0xf4100804, 0xfa000000, 0xbf8cc07f,
        ]
        .into_iter()
        .chain(mad(10, 32, 35))
        .chain(mad(11, 36, 39)),
    );
    code
}

#[test]
fn ngg_table_attribute_reads_follow_byte_offsets() {
    let mut p = sized_table(2);
    let original = ngg_catalog(&p, 4, 2).unwrap();
    p.splice(16..18, [0xf4000445, 0xfa000004, 0xf4000405, 0xfa000000]);
    let reordered = ngg_catalog(&p, 4, 2).unwrap();
    for (key, (_, spv)) in &reordered.entries {
        assert_eq!(
            key.tables.unwrap().to_string(),
            original
                .entries
                .keys()
                .next()
                .unwrap()
                .tables
                .unwrap()
                .to_string()
        );
        assert_eq!(spv, &original.entries.values().next().unwrap().1);
    }
    for offset in [0, 2, 8, 0x100000] {
        p[17] = 0xfa000000 | offset;
        assert!(ngg_catalog(&p, 4, 2).is_err());
    }
}

#[test]
fn ngg_indexed_single_attribute() {
    let mut code = sized_table(1);
    for word in &mut code {
        match *word {
            0xf4000405 | 0xf4080104 => *word += 2,
            0xbe8a03ff | 0xbe8b03ff => *word -= 2 << 16,
            0x949c190a => *word -= 2,
            0xe0082000 => *word = 0xe0042000,
            0x0f0c0b0a => *word = 0x0f0e0b0a,
            0x0f0f0f0f => *word = 0x0f0f0e0f,
            _ => (),
        }
    }
    let pos = code.iter().position(|&word| word == 0xf80008cf).unwrap();
    code.splice(
        pos..pos,
        [
            0xf4040205,
            0xfa000000,
            0xbf8cc07f,
            0xf4100804,
            0xfa000000,
            0xbf8cc07f,
            0xd541000a,
            32 | (266 << 9) | (35 << 18),
            0xd541000b,
            33 | (267 << 9) | (39 << 18),
        ],
    );
    let mut catalog = ngg_catalog_mode(&code, 8, 2, 0xc0).unwrap();
    catalog.entries.retain(|key, _| key.wave == 32);
    assert_eq!(catalog.entries.len(), 1);
    let mut output = String::new();
    catalog.emit(&mut output).unwrap();
    assert_eq!(
        output,
        include_str!("../../../../../../runtime/guests/orbis/tests/ngg_indexed_one.inc")
    );
    assert!(output.contains(".count = 1, .attr_word = { 0 }"));
    assert!(output.contains(".indexed_constant_words = 16"));
}

#[test]
fn ngg_indexed_matrix_normalizes_waited_parameter_vectors() {
    for late in [false, true] {
        let mut code = indexed_matrix_two_attributes();
        let pos = code.iter().position(|&word| word == 0xf80008cf).unwrap();
        let at = pos + if late { 2 } else { 0 };
        code.splice(
            at..at,
            [
                0x7e205d10, 0x202020ff, 0x3f000000, 0x102020ff, 0x3f800000, 0x0a202080, 0x10202110,
            ],
        );
        let catalog = ngg_catalog_mode(&code, 8, 2, 0xc0).expect("matrix parameter RSQ");
        assert_eq!(catalog.entries.len(), 1);
        assert!(catalog.entries.keys().all(|key| key.wave == 64));
        assert!(ngg_catalog_mode(&code, 8, 2, 0x30).is_err());
        for (offset, words, scalar) in [(1, 2, 0x2020200a), (3, 2, 0x1020200a), (5, 1, 0x0a20200a)]
        {
            let mut bad = code.clone();
            bad.splice(at + offset..at + offset + words, [scalar]);
            assert!(ngg_catalog_mode(&bad, 8, 2, 0xc0).is_err());
        }
        for invalid in [0x7e205dff, 0x7e205c20] {
            code[at] = invalid;
            assert!(ngg_catalog_mode(&code, 8, 2, 0xc0).is_err());
        }
    }
}

#[test]
fn ngg_indexed_matrix_two_attribute_x16() {
    let code = indexed_matrix_two_attributes();
    let mut catalog = ngg_catalog_mode(&code, 8, 2, 0xc0).unwrap();
    assert_eq!(catalog.entries.len(), 2);
    let (table, body) = super::tables::normalize(&code, 8).unwrap();
    assert_eq!(table.count, 2);
    catalog.entries.retain(|key, _| key.wave == 32);
    let mut output = String::new();
    catalog.emit(&mut output).unwrap();
    assert_eq!(
        output,
        include_str!("../../../../../../runtime/guests/orbis/tests/ngg_indexed_two.inc")
    );
    assert!(
        body.iter()
            .any(|i| i.name() == "S_LOAD_DWORDX16" && i.field("SDATA") == Some(32))
    );
}

#[test]
fn ngg_indexed_matrix_single_offsets() {
    let mut code = indexed_matrix_two_attributes();
    let pointer = code.iter().position(|&w| w == 0xf4040205).unwrap() + 1;
    let block = code.iter().position(|&w| w == 0xf4100804).unwrap() + 1;
    let original = ngg_catalog_mode(&code, 8, 2, 0xc0).unwrap();
    code[pointer] = 0xfa000008;
    code[block] = 0xfa000010;
    let mut catalog = ngg_catalog_mode(&code, 8, 2, 0xc0).expect("single displaced matrix");
    assert_eq!(catalog.entries.len(), 2);
    for (key, (_, spv)) in &catalog.entries {
        assert_eq!(key.code, code);
        assert_eq!(spv, &original.entries.values().next().unwrap().1);
        let table = key.tables.unwrap().to_string();
        assert!(table.contains(".version = 4,"));
        assert!(table.contains(".constant = { { 1, 8, 16 },"));
    }
    for at in [pointer, block] {
        for value in [0xfa000002, 0xfa100000, 0x02000004] {
            let mut bad = code.clone();
            bad[at] = value;
            assert!(ngg_catalog_mode(&bad, 8, 2, 0xc0).is_err());
        }
    }
    catalog.entries.retain(|key, _| key.wave == 32);
    let mut output = String::new();
    catalog.emit(&mut output).unwrap();
    let fixture = include_str!("../../../../../../runtime/guests/orbis/tests/ngg_indexed_two.inc")
        .replace("0xf4040205,0xfa000000", "0xf4040205,0xfa000008")
        .replace("0xf4100804,0xfa000000", "0xf4100804,0xfa000010")
        .replace("{ 1, 0, 0 },", "{ 1, 8, 16 },");
    assert_eq!(output, fixture);
}

#[test]
fn ngg_indexed_matrix_two_attribute_x8() {
    let mut code = indexed_matrix_two_attributes();
    let load = code.iter().position(|&w| w == 0xf4100804).unwrap();
    code[load] = 0xf40c0804;
    let mut catalog = ngg_catalog_mode(&code, 8, 2, 0xc0).unwrap();
    assert_eq!(catalog.entries.len(), 2);
    let (table, body) = super::tables::normalize(&code, 8).unwrap();
    assert_eq!(table.count, 2);
    assert!(table.to_string().contains(".indexed_constant_words = 8,"));
    assert!(
        body.iter()
            .any(|i| i.name() == "S_LOAD_DWORDX8" && i.field("SDATA") == Some(32))
    );
    if let Some(path) = std::env::var_os("RELIFT_NGG_TWO_X8_FIXTURE") {
        catalog.entries.retain(|key, _| key.wave == 32);
        let mut output = String::new();
        catalog.emit(&mut output).unwrap();
        relift_cache::write_if_changed(std::path::Path::new(&path), output.as_bytes()).unwrap();
    }
    let mut bad = code.clone();
    bad[load + 1] = 0xfa000002;
    assert!(ngg_catalog_mode(&bad, 8, 2, 0xc0).is_err());
    bad = code.clone();
    bad[load + 2] = 0xbf800000;
    assert!(ngg_catalog_mode(&bad, 8, 2, 0xc0).is_err());
    let mad = code.iter().rposition(|&w| w == 0xd541000b).unwrap();
    code[mad + 1] += 1 << 18;
    assert!(ngg_catalog_mode(&code, 8, 2, 0xc0).is_err());
}

fn indexed_matrix_two_constant_blocks() -> Vec<u32> {
    let mut code = indexed_matrix_two_attributes();
    let wait = code.iter().position(|&w| w == 0xf4100804).unwrap() + 2;
    code.splice(wait..wait, [0xf40c0d04, 0xfa000040]);
    let pos = code.iter().position(|&w| w == 0xf80008cf).unwrap();
    code.splice(pos..pos, [0xd541000a, 52 | (266 << 9) | (53 << 18)]);
    code
}

#[test]
fn ngg_indexed_matrix_four_word_pointer() {
    let mut code = indexed_matrix_two_constant_blocks();
    let narrow = code.iter().position(|&w| w == 0xf40c0d04).unwrap();
    code.splice(
        narrow..narrow,
        [0xf4101004, 0xfa000080, 0xf4081504, 0xfa0000c0],
    );
    let pos = code.iter().position(|&w| w == 0xf80008cf).unwrap();
    code.splice(pos..pos, [0xd541000a, 64 | (266 << 9) | (87 << 18)]);
    let (table, _) = super::tables::normalize(&code, 8).expect("four-word indexed pointer");
    let metadata = table.to_string();
    assert!(metadata.contains(".version = 4,"));
    assert!(metadata.contains("{ 3, 0, 192 }, { 1, 0, 64 }"));
    assert!(metadata.contains(".indexed_narrow_mask = 8"));
    assert_eq!(
        ngg_catalog_mode(&code, 8, 2, 0xc0).unwrap().entries.len(),
        2
    );
    code[pos + 1] += 1 << 18;
    assert!(ngg_catalog_mode(&code, 8, 2, 0xc0).is_err());
}

#[test]
fn ngg_indexed_matrix_descriptor_and_pointer() {
    let mut code = indexed_matrix_two_constant_blocks();
    let pointer = code.iter().position(|&w| w == 0xf4040205).unwrap();
    code.splice(pointer..pointer, [0xf4081405, 0xfa000010]);
    let wide = code.iter().position(|&w| w == 0xf4100804).unwrap();
    code[wide] = 0xf4300828;
    let narrow = code.iter().position(|&w| w == 0xf40c0d04).unwrap();
    code[narrow] = 0xf4100d04;
    let (table, _) = super::tables::normalize(&code, 8).expect("indexed buffer constant");
    assert!(table.to_string().contains("{ 2, 16, 0 }, { 1, 0, 64 }"));
    assert_eq!(
        ngg_catalog_mode(&code, 8, 2, 0xc0).unwrap().entries.len(),
        2
    );
    code.insert(wide, 0xbed20380);
    let err = super::tables::normalize(&code, 8).err().unwrap();
    assert!(err.contains("ConstantRoot"), "{err}");
}

#[test]
fn ngg_indexed_matrix_uses_wide_and_narrow_constant_blocks() {
    let code = indexed_matrix_two_constant_blocks();
    let mut catalog = ngg_catalog_mode(&code, 8, 2, 0xc0).unwrap();
    assert_eq!(catalog.entries.len(), 2);
    catalog.entries.retain(|key, _| key.wave == 32);
    let mut output = String::new();
    catalog.emit(&mut output).unwrap();
    if let Some(path) = std::env::var_os("RELIFT_NGG_MIXED_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), output.as_bytes()).unwrap();
    }
    assert_eq!(
        output,
        include_str!("../../../../../../runtime/guests/orbis/tests/ngg_indexed_mixed.inc")
    );
    let (tables, body) = super::tables::normalize(&code, 8).unwrap();
    let metadata = tables.to_string();
    assert!(metadata.contains(".constant_count = 2, .constant = { { 1, 0, 0 }, { 1, 0, 64 }, }"));
    assert!(metadata.contains(".indexed_narrow_mask = 2"));
    let blocks: Vec<_> = body
        .iter()
        .filter(|i| matches!(i.name(), "S_LOAD_DWORDX8" | "S_LOAD_DWORDX16"))
        .map(|i| (i.name(), i.field("SDATA").unwrap(), i.raw[1] & 0x1ff_ffff))
        .collect();
    assert_eq!(
        blocks,
        [("S_LOAD_DWORDX16", 32, 0), ("S_LOAD_DWORDX8", 52, 64)]
    );
}

fn indexed_matrix_low_constant_block() -> Vec<u32> {
    let mut code = indexed_matrix_two_constant_blocks();
    let wide = code.iter().position(|&word| word == 0xf4100804).unwrap();
    code[wide] = 0xf4100404;
    let pos = code.iter().position(|&word| word == 0xf80008cf).unwrap();
    assert_eq!(code[pos - 6], 0xd541000a);
    assert_eq!(code[pos - 4], 0xd541000b);
    code[pos - 5] = 16 | (266 << 9) | (19 << 18);
    code[pos - 3] = 20 | (267 << 9) | (23 << 18);
    code
}

#[test]
fn ngg_indexed_matrix_uses_constant_block_below_packed_range() {
    let code = indexed_matrix_low_constant_block();
    let mut catalog = ngg_catalog_mode(&code, 8, 2, 0xc0).unwrap();
    assert_eq!(catalog.entries.len(), 2);
    catalog.entries.retain(|key, _| key.wave == 32);
    let mut output = String::new();
    catalog.emit(&mut output).unwrap();
    if let Some(path) = std::env::var_os("RELIFT_NGG_RANGE_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), output.as_bytes()).unwrap();
    }
    assert_eq!(
        output,
        include_str!("../../../../../../runtime/guests/orbis/tests/ngg_indexed_range.inc")
    );
    assert!(output.contains(".indexed_narrow_mask = 2, .indexed_constant_dst = 0x00003420"));
    let (_, normalized) = super::tables::normalize(&code, 8).unwrap();
    let (_, old_normalized) =
        super::tables::normalize(&indexed_matrix_two_constant_blocks(), 8).unwrap();
    assert_eq!(
        normalized.iter().map(|i| i.raw).collect::<Vec<_>>(),
        old_normalized.iter().map(|i| i.raw).collect::<Vec<_>>()
    );
}

#[test]
fn ngg_indexed_matrix_relocates_waited_multiply_sources() {
    for (mut code, src, relocated) in [
        (indexed_matrix_low_constant_block(), 31, 47),
        (indexed_matrix_three_attributes().0, 31, 39),
    ] {
        let pos = code.iter().position(|&w| w == 0xf80008cf).unwrap();
        code.insert(pos, 0x1014_1400 | src);
        let (_, body) = super::tables::normalize(&code, 8).expect("relocated matrix product");
        let mul = body.iter().find(|i| i.name() == "V_MUL_F32").unwrap();
        assert_eq!(mul.raw[0], 0x1014_1400 | relocated);
        let catalog = ngg_catalog_mode(&code, 8, 2, 0xc0).unwrap();
        assert_eq!(catalog.entries.len(), 2);
        assert!(catalog.ngg_parameters.values().all(Result::is_ok));
        code[pos] = 0x1014_1400 | 32;
        let err = ngg_catalog_mode(&code, 8, 2, 0xc0).err().unwrap();
        assert!(err.contains("ConstantOperand"), "{err}");
    }
}

#[test]
fn ngg_indexed_matrix_refuses_unsafe_constant_relocations() {
    let code = indexed_matrix_low_constant_block();
    let narrow = code.iter().position(|&w| w == 0xf40c0d04).unwrap();
    let wide = narrow - 2;
    let pos = code.iter().position(|&w| w == 0xf80008cf).unwrap();
    let refuse = |bad: &[u32], cause: &str| {
        let err = ngg_catalog_mode(bad, 8, 2, 0xc0).err().unwrap();
        assert!(err.contains(cause), "expected {cause}, got {err}");
    };

    let mut bad = code.clone();
    bad[narrow] = 0xf40c0604;
    bad[pos - 1] = 24 | (266 << 9) | (25 << 18);
    bad.insert(narrow, 0xbf8cc07f);
    refuse(&bad, "overlapping constant destinations");

    let mut bad = code.clone();
    bad.insert(pos - 6, 0xbe900380);
    refuse(&bad, "NGG table proof: Escape");

    let mut bad = code.clone();
    bad.insert(wide, 0xbe890380);
    refuse(&bad, "ConstantRoot");

    let mut bad = code.clone();
    bad[narrow] = 0xf40c1904;
    refuse(&bad, "ConstantRange");

    let mut bad = code;
    bad[pos - 1] = 36 | (266 << 9) | (37 << 18);
    bad.splice(
        narrow..narrow + 2,
        [
            0xf4100904, 0xfa000040, 0xf4100e04, 0xfa000080, 0xf4101304, 0xfa0000c0,
        ],
    );
    refuse(&bad, "no free constant block range");
}

#[test]
fn ngg_indexed_matrix_rejects_unproved_constant_blocks() {
    let code = indexed_matrix_two_constant_blocks();
    let narrow = code.iter().position(|&w| w == 0xf40c0d04).unwrap();
    let wide = narrow - 2;
    let mad = code.iter().rposition(|&w| w == 0xd541000a).unwrap();
    let must_refuse = |code: &[u32], cause: &str| {
        let err = ngg_catalog_mode(code, 8, 2, 0xc0).err().unwrap();
        assert!(err.contains(cause), "expected {cause}, got {err}");
    };

    for offset in [0x02000040, 0xfa000042, 0xfa100000] {
        let mut bad = code.clone();
        bad[narrow + 1] = offset;
        must_refuse(&bad, "ConstantRange");
    }

    let mut bad = code.clone();
    bad.insert(wide, 0xbe890380);
    must_refuse(&bad, "ConstantRoot");

    let mut bad = code.clone();
    let use_narrow: Vec<_> = bad.drain(mad..mad + 2).collect();
    bad.splice(narrow + 2..narrow + 2, use_narrow);
    must_refuse(&bad, "ConstantWait");
}

fn indexed_matrix_three_attributes() -> (Vec<u32>, usize) {
    let mut code = table_program().to_vec();
    for word in &mut code {
        match *word {
            0xf4040405 | 0xf4000485 | 0xf4080104 | 0xf4080504 | 0xf4080004 => *word += 2,
            0xbe8a03ff | 0xbe8b03ff => *word -= 2 << 16,
            0x949c190a => *word -= 2,
            _ => (),
        }
    }
    let attrs = code.iter().position(|&w| w == 0xf4040407).unwrap();
    code[attrs..attrs + 4].rotate_left(2);
    let partial = code.iter().position(|&w| w == 0xbf8c3f70).unwrap();
    let mad = |dst: u32, scale: u32, add: u32| {
        [0xd5410000 | dst, scale | ((256 + dst) << 9) | (add << 18)]
    };
    code.splice(
        partial..partial + 1,
        [
            0xf4040005, 0xfa000000, 0xbf8cc07f, 0xf40c0600, 0xfa000000, 0xbf8cc07f, 0xbf8c3f72,
        ]
        .into_iter()
        .chain(mad(10, 24, 26))
        .chain(mad(11, 25, 27)),
    );
    let pos = code.iter().position(|&w| w == 0xf80008cf).unwrap();
    code.insert(pos + 2, 0xbf8c3f70);
    (code, partial)
}

#[test]
fn ngg_indexed_matrix_relocates_two_narrow_blocks_for_three_attributes() {
    let (mut code, partial) = indexed_matrix_three_attributes();
    let load = partial + 3;
    assert_eq!(code[load], 0xf40c0600);
    code[load] = 0xf40c0400;
    code[load + 5] = 16 | (266 << 9) | (18 << 18);
    code[load + 7] = 17 | (267 << 9) | (27 << 18);
    code.splice(load + 2..load + 2, [0xf40c0600, 0xfa000040]);
    let catalog = ngg_catalog_mode(&code, 8, 2, 0xc0).unwrap();
    assert_eq!(catalog.entries.len(), 2);
    let (table, normalized) = super::tables::normalize(&code, 8).unwrap();
    assert_eq!(table.count, 3);
    assert!(
        table
            .to_string()
            .contains(".indexed_narrow_mask = 3, .indexed_constant_dst = 0x00002820")
    );
    assert!(normalized.iter().any(|i| i.name() == "V_MAD_F32"
        && i.field("SRC0") == Some(33)
        && i.field("SRC2") == Some(43)));
}

#[test]
fn ngg_indexed_matrix_uses_eight_word_constant_block() {
    let (mut code, partial) = indexed_matrix_three_attributes();
    let mut catalog = ngg_catalog_mode(&code, 8, 2, 0xc0).unwrap();
    assert_eq!(catalog.entries.len(), 2);
    catalog.entries.retain(|key, _| key.wave == 32);
    let mut c = String::new();
    catalog.emit(&mut c).unwrap();
    assert_eq!(
        c,
        include_str!("../../../../../../runtime/guests/orbis/tests/ngg_indexed_matrix.inc")
    );
    let (table, normalized) = super::tables::normalize(&code, 8).unwrap();
    assert!(
        normalized
            .iter()
            .any(|i| i.name() == "S_LOAD_DWORDX8" && i.field("SDATA") == Some(32))
    );
    let mut options = super::Options::graphics(super::Stage::Geometry, 6, 0);
    options.float_mode = 0xc0;
    let error = relift_gpu_amdgpu::lower::lower_ngg_indexed_matrix(
        &normalized,
        &options,
        3,
        relift_gpu_amdgpu::lower::NggParameters::Legacy,
    )
    .unwrap_err()
    .to_string();
    assert!(error.contains("NGG indexed matrix launch"), "{error}");
    let metadata = table.to_string();
    assert!(metadata.contains(".version = 4, .attr_pair = 6, .desc_pair = 4"));
    assert!(metadata.contains(".indexed = 1"));
    assert!(!metadata.contains(".global_rows"));
    let mut early = code.clone();
    early[partial + 6] = 0xbf8c3f73;
    assert!(
        ngg_catalog_mode(&early, 8, 2, 0xc0)
            .err()
            .unwrap()
            .contains("pending fetch")
    );
    code[partial + 1] = 0xfa000002;
    assert!(ngg_catalog_mode(&code, 8, 2, 0xc0).is_err());
}

#[test]
fn ngg_matrix_uses_checked_scalar_roots() {
    let mut code = table_program().to_vec();
    for word in &mut code {
        match *word {
            0xf4040405 | 0xf4000485 | 0xf4080104 | 0xf4080504 | 0xf4080004 => *word += 1,
            0xbe8a03ff | 0xbe8b03ff => *word -= 2 << 16,
            0x949c190a => *word -= 2,
            _ => (),
        }
    }
    let first = code.iter().position(|&w| w == 0xbe8803ff).unwrap();
    code.splice(
        first..first,
        [0xf4100804, 0xfa000020, 0xf4080c04, 0xfa000000],
    );
    let pos = code.iter().position(|&w| w == 0xf80008cf).unwrap();
    code.splice(
        pos..pos,
        [
            0xf4300a18,
            0xfa000010,
            0xbf8cc07f,
            0xd541000a,
            (52 << 18) | (266 << 9) | 32,
            0x3e141428,
        ],
    );
    let catalog = ngg_catalog(&code, 6, 2).unwrap();
    assert_eq!(catalog.entries.len(), 2);
    assert!(catalog.entries.keys().all(|key| key.users == 6));
    for (word, value) in [
        (first, 0xf4100807),
        (first + 2, 0xf4080804),
        (pos + 2, 0xbf800000),
    ] {
        let mut bad = code.clone();
        bad[word] = value;
        let error = ngg_catalog(&bad, 6, 2).err().unwrap();
        assert!(error.contains("NGG constant"), "{error}");
    }
    let (table, mut normalized) = super::tables::normalize(&code, 6).unwrap();
    let load = normalized
        .iter_mut()
        .find(|i| i.name() == "S_LOAD_DWORDX16")
        .unwrap();
    load.raw[0] = (load.raw[0] & !0x1fc0) | (20 << 6);
    let mut options = super::Options::graphics(super::Stage::Geometry, 6, 0);
    options.float_mode = 0xc0;
    let error = relift_gpu_amdgpu::lower::lower_ngg_constants(
        &normalized,
        &options,
        table.count,
        table.constants,
        relift_gpu_amdgpu::lower::NggParameters::Legacy,
    )
    .unwrap_err()
    .to_string();
    assert!(error.contains("NGG normalized constant range"), "{error}");
}

#[test]
fn ngg_strip_pointer_width_follows_scalar_load() {
    for (root, offset) in [(20, 12), (72, 124)] {
        let mut code = table_program().to_vec();
        for word in &mut code {
            match *word {
                0xf4040405 | 0xf4000485 | 0xf4080104 | 0xf4080504 | 0xf4080004 => *word += 1,
                0xbe8a03ff | 0xbe8b03ff => *word -= 2 << 16,
                0x949c190a => *word -= 2,
                _ => (),
            }
        }
        code.splice(
            19..19,
            [
                0xf4100804,
                0xfa000080,
                0xf4100c04,
                0xfa0000c0,
                0xf4041004,
                0xfa000000 | root,
            ],
        );
        let pos = code.iter().position(|&w| w == 0xf80008cf).unwrap();
        code.splice(
            pos..pos,
            [
                0xf4081420,
                0xfa000000 | offset,
                0xbf8cc07f,
                0xd541000a,
                (83 << 18) | (266 << 9) | 80,
            ],
        );
        let (table, body) = super::tables::normalize(&code, 6).expect("waited strip vector");
        let metadata = table.to_string();
        assert!(metadata.contains(".version = 5,"));
        assert!(metadata.contains(&format!("{{ 3, {root}, {offset} }}")));
        assert!(metadata.contains(".constant_words = { 16, 16, 4, 0 }"));
        assert!(body.iter().any(|i| i.name() == "S_LOAD_DWORDX4"
            && i.raw[0] == 0xf4081434
            && i.raw[1] == 0xfa000080));
        let mut catalog = ngg_catalog(&code, 6, 2).unwrap();
        catalog.entries.retain(|key, _| key.wave == 32);
        let mut emitted = String::new();
        catalog.emit(&mut emitted).unwrap();
        assert!(emitted.contains(&metadata));
        let mut multiply = code.clone();
        multiply.insert(pos + 5, 0x1014_1451);
        let mut scaled = ngg_catalog(&multiply, 6, 2).expect("waited strip multiply");
        scaled.entries.retain(|key, _| key.wave == 32);
        let mut output = String::new();
        scaled.emit(&mut output).unwrap();
        assert!(output.contains(&metadata));
        assert_ne!(
            scaled.entries.values().next().unwrap().1,
            catalog.entries.values().next().unwrap().1
        );
        for bad in [
            &[0x1014_1410][..],
            &[0x1014_0051],
            &[0x1014_144d],
            &[0x1015_ce51],
            &[0x1014_14ff, 0x4080_0001],
            &[0x1014_14f9, 0x0606_160b],
            &[0x1014_14fa, 0xff01_010b],
            &[0xd508_000a, 0x0202_1451],
        ] {
            let mut rejected = code.clone();
            rejected.splice(pos + 5..pos + 5, bad.iter().copied());
            assert!(ngg_catalog(&rejected, 6, 2).is_err(), "{bad:x?}");
        }
        let mut low = multiply.clone();
        low[pos] = 0xf408_0620;
        low[pos + 4] = (27 << 18) | (266 << 9) | 24;
        low[pos + 5] = 0x1014_1419;
        let (layout, lowered) = super::tables::normalize(&low, 6).unwrap();
        assert_eq!(layout.to_string(), metadata);
        let load = lowered
            .iter()
            .find(|i| i.name() == "S_LOAD_DWORDX4")
            .unwrap();
        let dst = load.field("SDATA").unwrap();
        assert_eq!(dst, 64);
        let mul = lowered.iter().find(|i| i.name() == "V_MUL_F32").unwrap();
        assert_eq!(mul.raw[0], 0x1014_1400 | (dst + 1));
        let mut moved = ngg_catalog(&low, 6, 2).expect("relocated strip multiply");
        moved.entries.retain(|key, _| key.wave == 32);
        let mut relocated = String::new();
        moved.emit(&mut relocated).unwrap();
        assert!(relocated.contains(&metadata));
        for (wide, narrow) in [(32, 24), (24, 16)] {
            let mut bad = low.clone();
            bad[19] = 0xf410_0004 | (wide << 6);
            bad[pos] = 0xf408_0020 | (narrow << 6);
            bad[pos + 4] = ((narrow + 3) << 18) | (266 << 9) | narrow;
            bad[pos + 5] = 0x1014_1400 | (narrow + 1);
            if wide == 32 {
                bad[21] = 0xf410_0804;
                bad.insert(21, 0xbf8c_c07f);
            }
            let err = super::tables::normalize(&bad, 6).err().unwrap();
            assert_eq!(err, "NGG strip overlapping constant destinations");
        }
        multiply.swap(pos + 2, pos + 5);
        assert!(ngg_catalog(&multiply, 6, 2).is_err());
        for (at, raw) in [
            (24, 0xfa000002),
            (pos + 1, 0xfa100000),
            (pos, 0xf4081a20),
            (pos + 2, 0xbf800000),
        ] {
            let mut bad = code.clone();
            bad[at] = raw;
            let error = super::tables::normalize(&bad, 6).err().unwrap();
            assert!(error.contains("NGG constant"), "{error}");
        }
        code[pos] = 0xf4101420;
        let wide = super::tables::normalize(&code, 6).unwrap().0.to_string();
        assert!(wide.contains(".version = 2,"));
        assert!(!wide.contains(".constant_words"));
    }
}

fn matrix_rectangle_program() -> Vec<u32> {
    let mut code = table_with_partial_wait();
    for word in &mut code {
        match *word {
            0xf4040405 | 0xf4000485 | 0xf4080104 | 0xf4080504 | 0xf4080004 => *word += 1,
            0xbe8a03ff | 0xbe8b03ff => *word -= 2 << 16,
            0x949c190a => *word -= 2,
            _ => (),
        }
    }
    let root = code.iter().position(|&w| w == 0xbe8803ff).unwrap();
    code.splice(root..root, [0xf4041004, 0xfa000030, 0xf4080c04, 0xfa000000]);
    let xyz = code.iter().position(|&w| w == 0xe0082000).unwrap();
    code.splice(xyz..xyz, [0xf4300c18, 0xfa000000]);
    let xy = code.iter().position(|&w| w == 0xe0042000).unwrap();
    code.splice(xy..xy, [0xf4101020, 0xfa000160, 0xbf8cc07f]);
    let pos = code.iter().position(|&w| w == 0xf80008cf).unwrap();
    let mad = |dst: u32, a: u32, b: u32, c: u32| [0xd5410000 | dst, a | b << 9 | c << 18];
    let mac = |dst: u32, a: u32, b: u32| 0x3e000000 | dst << 17 | b << 9 | a;
    let mut alu = Vec::new();
    for i in 0..3 {
        alu.extend(mad(12 + i, 48 + i, 256 + 9, 60 + i));
        alu.push(mac(12 + i, 52 + i, 10));
        alu.push(mac(12 + i, 56 + i, 11));
    }
    for i in 0..4 {
        alu.extend(mad(16 + i, 72 + i, 256 + 14, 76 + i));
        alu.push(mac(16 + i, 68 + i, 13));
        alu.push(mac(16 + i, 64 + i, 12));
    }
    code[pos + 1] = 0x13121110;
    code.splice(pos..pos, alu);
    code
}

#[test]
fn ngg_nonindexed_matrix_relocates_overlapping_packed_inputs() {
    let matrix = |dst: u32| {
        let mut code = matrix_rectangle_program();
        let load = code.iter().position(|&w| w == 0xf4101020).unwrap();
        let pos = code.iter().position(|&w| w == 0xf80008cf).unwrap();
        let buffer = code.iter().position(|&w| w == 0xf4300c18).unwrap();
        let mut tail = vec![
            0xf4300018 | (dst << 6),
            0xfa000000,
            0xf4101020,
            0xfa000160,
            0xbf8cc07f,
        ];
        tail.extend([0xd541000a, dst | (265 << 9) | (64 << 18), 0xbf8c3f70]);
        let start = code.iter().position(|&w| w == 0xd541000c).unwrap();
        code[pos + 1] = 0x0f0b_0a09;
        code.splice(start..pos, tail);
        code.drain(load..load + 2);
        code.drain(buffer..buffer + 2);
        code
    };
    let low = matrix(16);
    let high = matrix(32);
    let low_catalog = ngg_catalog_mode(&low, 6, 2, 0xc0).expect("relocated plain matrix");
    let mut overlap = low.clone();
    let second = overlap.iter().position(|&w| w == 0xf4101020).unwrap();
    overlap[second] = 0xf4100720;
    overlap[second + 4] = 16 | (265 << 9) | (40 << 18);
    overlap.insert(second, 0xbf8cc07f);
    assert_eq!(
        super::tables::normalize(&overlap, 6).err().unwrap(),
        "NGG overlapping constant destinations"
    );
    let (_, actual) = super::tables::normalize(&low, 6).unwrap();
    let (_, expected) = super::tables::normalize(&high, 6).unwrap();

    assert_eq!(
        actual.iter().map(|i| i.raw).collect::<Vec<_>>(),
        expected.iter().map(|i| i.raw).collect::<Vec<_>>()
    );
    let high_catalog = ngg_catalog_mode(&high, 6, 2, 0xc0).unwrap();
    assert_eq!(
        low_catalog.entries.values().next().unwrap().1,
        high_catalog.entries.values().next().unwrap().1
    );
}

#[test]
fn ngg_plain_matrix_eight_word_pointer() {
    let mut code = matrix_rectangle_program();
    let pos = code.iter().position(|&w| w == 0xf80008cf).unwrap();
    let start = code.iter().position(|&w| w == 0xd541000c).unwrap();
    code[pos + 1] = 0x0f0b0a09;
    code.splice(start..pos, [0xd541000a, 64 | (265 << 9) | (71 << 18)]);
    let wide = code.iter().position(|&w| w == 0xf4101020).unwrap();
    code[wide] = 0xf40c1020;
    for op in [0xf4300c18, 0xf4080c04] {
        let at = code.iter().position(|&w| w == op).unwrap();
        code.drain(at..at + 2);
    }
    let (table, _) = super::tables::normalize(&code, 6).expect("eight-word ordinary pointer");
    assert!(table.to_string().contains("{ 4, 48, 352 }"));
    assert_eq!(
        ngg_catalog_mode(&code, 6, 2, 0xc0).unwrap().entries.len(),
        2
    );
    let mad = code.iter().position(|&w| w == 0xd541000a).unwrap();
    code[mad + 1] += 1 << 18;
    assert!(ngg_catalog_mode(&code, 6, 2, 0xc0).is_err());
}

#[test]
fn ngg_matrix_rectangle_partial_wait() {
    let code = matrix_rectangle_program();
    let catalog = ngg_catalog(&code, 6, 2).unwrap();
    assert_eq!(catalog.entries.len(), 2);
    let wait = code.iter().position(|&w| w == 0xbf8c3f72).unwrap();
    let mut early = code.clone();
    early[wait] = 0xbf8c3f73;
    let error = ngg_catalog(&early, 6, 2).err().unwrap();
    assert!(error.contains("pending fetch"), "{error}");
    assert!(catalog.ngg_rectangle_parameters.values().all(Result::is_ok));
    assert!(!catalog.ngg_rectangle_parameters.is_empty());
}

#[test]
fn ngg_table_rows_emit_valid_parameter_metadata() {
    for (dense, parameter) in [(false, ".rect_param_spv ="), (true, ".param_spv =")] {
        let mut code = sized_table(2);
        if dense {
            let at = code.len() - 3;
            code[at] = 0xf800021f;
            code[at + 1] = 0x0b0a0b0a;
        }
        let mut catalog = ngg_catalog(&code, 4, 2).unwrap();
        let pixel = super::Variant {
            stage: 1,
            code: Vec::new(),
            users: 0,
            mode: 0,
            inputs: 0,
            colour: 0,
            depth_format: 0,
            wave: 32,
            requirements: if dense {
                (1 << 30) | (1 << 17)
            } else {
                1 << 31
            },
            raw_quads: 0,
            raw: None,
            indirect: None,
            multiplier: None,
            tables: None,
        };
        catalog.entries.insert(pixel, (0, Vec::new()));
        let mut c = String::new();
        catalog.emit(&mut c).unwrap();
        let row = c.lines().find(|row| row.contains(parameter)).unwrap();
        assert!(row.contains(".param_spv ="), "{row}");
        assert!(row.contains(".tables = &ps_tables"), "{row}");
        assert!(!row.contains(",,"), "{row}");
    }
}

fn indexed_global_program() -> Vec<u32> {
    let mut words = table_program().to_vec();
    for (at, pair) in [(15, 7), (17, 7), (27, 6), (54, 6), (59, 6)] {
        words[at] = (words[at] & !63) | pair;
    }
    words.splice(15..15, [0xf404_0205, 0xfa00_0000]);
    words.splice(
        120..120,
        [
            0xbe90_03ff,
            0x4000_0000,
            0x4230_1810,
            0x3f00_0000,
            0x7e30_1118,
            0x3430_3084,
            0xdc38_8000,
            0x1408_0018,
            0xbf8c_3f70,
        ],
    );
    words[132] = 0x1716_1514;
    words[133] = 0xf800_021f;
    words[134] = 0x1716_1514;
    words.splice(129..129, [0xd541_0014, 0x03ca_2b14, 0x7e2a_0280]);
    assert_eq!(words[119], 0xbf8c_3f70);
    words[119] |= 2;
    words
}

#[test]
fn ngg_table_accepts_each_proved_global_row_without_count_cap() {
    use relift_gpu_amdgpu::Decode;

    let mut words = indexed_global_program();
    let output = std::env::var_os("RELIFT_NGG_GLOBAL_SIX_FIXTURE");
    if output.is_some() {
        words[133] = 0x1312_1110;
    }
    let row = words[122..129].to_vec();
    let mut extra = Vec::new();
    for bias in 1..=5 {
        let mut block = row.clone();
        block[1] = (bias as f32).to_bits();
        extra.extend(block);
    }
    let last_load = 129 + extra.len() - 3;
    words.splice(129..129, extra);
    let mut catalog = ngg_catalog_mode(&words, 8, 2, 0xc0).unwrap();
    assert_eq!(catalog.entries.len(), 2);
    assert!(
        catalog
            .entries
            .keys()
            .all(|k| k.tables.unwrap().global == Some((0, 2, 8))),
        "all six loads must contribute to the row bound"
    );
    if let Some(path) = output {
        catalog.entries.retain(|key, _| key.wave == 32);
        let mut c = String::new();
        catalog.emit(&mut c).unwrap();
        relift_cache::write_if_changed(std::path::Path::new(&path), c.as_bytes()).unwrap();
    }
    let load = super::Isa::Ps5.decode(&words[last_load..]).unwrap();
    assert_eq!(load.name(), "GLOBAL_LOAD_DWORDX4");
    assert_eq!(load.field("OFFSET"), Some(0));
    words[last_load] |= 4;
    let load = super::Isa::Ps5.decode(&words[last_load..]).unwrap();
    assert_eq!(load.field("OFFSET"), Some(4));
    let error = ngg_catalog_mode(&words, 8, 2, 0xc0)
        .err()
        .expect("sixth GLOBAL load offset must be rejected");
    assert!(error.contains("NGG GLOBAL load form"), "{error}");
}

#[test]
fn ngg_global_rows_after_position_feed_waited_parameters() {
    let mut words = indexed_global_program();
    words[119] = 0xbf8c_3f70;
    words[133] = 0x1312_1110;
    for at in [126, 125, 124, 122, 120] {
        let mut late = words.clone();
        late[at..134].rotate_right(2);
        let catalog = ngg_catalog_mode(&late, 8, 2, 0xc0).expect("late GLOBAL projection");
        assert_eq!(catalog.entries.len(), 2);
        assert_eq!(catalog.ngg_parameters.len(), 1);
        assert!(catalog.ngg_parameters.values().all(Result::is_ok));
        assert!(
            catalog
                .entries
                .keys()
                .all(|k| k.tables.unwrap().global == Some((0, 2, 3)))
        );
        let mut pending = late.clone();
        pending[130] = 0xbf8c_3f71;
        assert!(ngg_catalog_mode(&pending, 8, 2, 0xc0).is_err());
        late[128] |= 4;
        let err = ngg_catalog_mode(&late, 8, 2, 0xc0).err().unwrap();
        assert!(err.contains("NGG GLOBAL load form"), "{err}");
    }
}

#[test]
fn ngg_global_late_attribute_keeps_the_fetch_and_wait() {
    let mut words = indexed_global_program();
    words[119] = 0xbf8c_3f70;
    words[135] = 0x1312_1110;
    assert_eq!(words[117], 0xe00c_2000);
    words[117..134].rotate_left(2);
    words.insert(134, 0xbf8c_3f70);
    let catalog = ngg_catalog_mode(&words, 8, 2, 0xc0).expect("late GLOBAL attribute");
    assert_eq!(catalog.entries.len(), 2);
    assert_eq!(catalog.ngg_parameters.len(), 1);
    assert!(catalog.ngg_parameters.values().all(Result::is_ok));
    words.remove(134);
    let err = ngg_catalog_mode(&words, 8, 2, 0xc0).err().unwrap();
    assert!(
        err.contains("missing memory wait for export source"),
        "{err}"
    );
}

#[test]
fn ngg_global_high_scale_is_a_literal_scalar() {
    for reg in [32u32, 96, 103] {
        let mut words = indexed_global_program();
        words[120] = 0xbe80_03ff | (reg << 16);
        words[122] = 0x4230_1800 | reg;
        let catalog = ngg_catalog_mode(&words, 8, 2, 0xc0).expect("ordinary high scale");
        assert_eq!(catalog.entries.len(), 2);
        words.insert(122, 0xbe80_0380 | (reg << 16));
        assert!(ngg_catalog_mode(&words, 8, 2, 0xc0).is_err());
    }
    let mut special = indexed_global_program();
    special[120] = 0xbeea_03ff;
    special[122] = 0x4230_186a;
    assert!(ngg_catalog_mode(&special, 8, 2, 0xc0).is_err());
}

#[test]
fn ngg_late_row_and_relocated_product_draw_inputs() {
    let emit = |words: &[u32], file: &str| {
        let mut catalog = ngg_catalog_mode(words, 8, 2, 0xc0).unwrap();
        assert_eq!(catalog.entries.len(), 2);
        assert_eq!(catalog.ngg_parameters.len(), 1);
        assert!(catalog.ngg_parameters.values().all(Result::is_ok));
        catalog.entries.retain(|key, _| key.wave == 32);
        let mut output = String::new();
        catalog.emit(&mut output).unwrap();
        if let Some(dir) = std::env::var_os("RELIFT_NGG_LATE_FIXTURES") {
            relift_cache::write_if_changed(
                &std::path::Path::new(&dir).join(file),
                output.as_bytes(),
            )
            .unwrap();
        }
    };
    let mut rows = indexed_global_program();
    rows[119] = 0xbf8c_3f70;
    rows[120] = 0xbea0_03ff;
    rows[122] = 0x4230_1820;
    rows[133] = 0x1312_1110;
    rows[120..134].rotate_right(2);
    let row = rows[124..131].to_vec();
    for bias in (1..=5).rev() {
        let mut block = row.clone();
        block[1] = (bias as f32).to_bits();
        rows.splice(131..131, block);
    }
    emit(&rows, "ngg_global_six.inc");
    rows.splice(120..120, [0xf800_00d4, 0x0008_0000]);
    let err = ngg_catalog_mode(&rows, 8, 2, 0xc0).err().unwrap();
    assert!(err.contains("EXP"), "{err}");

    let mut product = indexed_matrix_low_constant_block();
    let pos = product.iter().position(|&w| w == 0xf800_08cf).unwrap();
    product.splice(pos - 6..pos - 4, [0x1014_1410]);
    emit(&product, "ngg_indexed_range.inc");
    let mut descriptor = product.clone();
    let pointer = descriptor.iter().position(|&w| w == 0xf4040205).unwrap();
    descriptor.splice(pointer..pointer, [0xf4081405, 0xfa000010]);
    let block = descriptor.iter().position(|&w| w == 0xf4100404).unwrap();
    descriptor[block] = 0xf4300428;
    emit(&descriptor, "ngg_descriptor_range.inc");
    product.insert(pos - 6, 0xbe90_0380);
    let err = ngg_catalog_mode(&product, 8, 2, 0xc0).err().unwrap();
    assert!(
        err.contains("Escape") || err.contains("ConstantOperand"),
        "{err}"
    );
}

#[test]
fn ngg_global_pointer_pair() {
    let mut words = indexed_global_program();
    words[133] = 0x1312_1110;
    words[15] = 0xf404_0805;
    words[127] = 0x1420_0018;
    let row = words[122..129].to_vec();
    for bias in (1..=5).rev() {
        let mut next = row.clone();
        next[1] = (bias as f32).to_bits();
        words.splice(129..129, next);
    }
    let mut catalog = ngg_catalog_mode(&words, 8, 2, 0xc0).expect("waited GLOBAL pointer pair");
    assert_eq!(catalog.entries.len(), 2);
    assert!(catalog.ngg_parameters.values().all(Result::is_ok));
    for (load, addr) in [
        (0xf404_0805, 0x1421_0018),
        (0xf404_0805, 0x1422_0018),
        (0xf404_0804, 0x1420_0018),
        (0xf404_0105, 0x1404_0018),
        (0xf404_0405, 0x1410_0018),
    ] {
        let mut bad = words.clone();
        bad[15] = load;
        for i in (127..).step_by(7).take(6) {
            bad[i] = addr;
        }
        assert!(super::tables::normalize(&bad, 8).is_err());
    }
    for clobber in [0xbea0_0380, 0xbea1_0380] {
        let mut bad = words.clone();
        bad.insert(126, clobber);
        assert!(super::tables::normalize(&bad, 8).is_err());
    }
    let mut late = words.clone();
    let load: Vec<_> = late.drain(15..17).collect();
    late.splice(124..124, load);
    let err = super::tables::normalize(&late, 8).err().unwrap();
    assert!(err.contains("root or root wait"), "{err}");
    if let Some(path) = std::env::var_os("RELIFT_NGG_PAIR_FIXTURE") {
        catalog.entries.retain(|key, _| key.wave == 32);
        let mut output = String::new();
        catalog.emit(&mut output).unwrap();
        relift_cache::write_if_changed(std::path::Path::new(&path), output.as_bytes()).unwrap();
    }
}

#[test]
fn ngg_global_early_fetch_index() {
    use relift_gpu_amdgpu::Decode;

    let mut words = indexed_global_program();
    words[133] = 0x1312_1110;
    let row = words[122..129].to_vec();
    for bias in (1..=5).rev() {
        let mut next = row.clone();
        next[1] = (bias as f32).to_bits();
        words.splice(129..129, next);
    }
    let last = words.iter().position(|&w| w == 0xe00c_2000).unwrap();
    words.insert(last, 0x7e0a_02c0);
    let mut catalog = ngg_catalog_mode(&words, 8, 2, 0xc0).expect("early GLOBAL attribute index");
    assert_eq!(catalog.entries.len(), 2);
    let (table, body) = super::tables::normalize(&words, 8).unwrap();
    let mut options = super::Options::graphics(super::Stage::Geometry, 8, 0);
    options.float_mode = 0xc0;
    let lower = |body: &[super::Inst]| {
        relift_gpu_amdgpu::lower::lower_ngg_global_rows(body, &options, table.count, true)
    };
    lower(&body).unwrap();
    let fetch = body.iter().position(|i| i.raw[0] == 0xe00c_2000).unwrap();
    assert_eq!(body[fetch - 1].raw[0], 0x7e0a_02c0);
    let mut bad = body.clone();
    bad.insert(fetch, super::Isa::Ps5.decode(&[0x7e00_0280]).unwrap());
    let err = lower(&bad).unwrap_err().to_string();
    assert!(err.contains("NGG packed early index overwritten"), "{err}");
    let mut late = body;
    let select = late.iter().position(|i| i.raw[0] == 0x0200_1105).unwrap();
    late.drain(select - 1..=select);
    let err = lower(&late).unwrap_err().to_string();
    assert!(err.contains("NGG packed fetch index definition"), "{err}");
    if let Some(path) = std::env::var_os("RELIFT_NGG_EARLY_GLOBAL_FIXTURE") {
        catalog.entries.retain(|key, _| key.wave == 32);
        let mut output = String::new();
        catalog.emit(&mut output).unwrap();
        relift_cache::write_if_changed(std::path::Path::new(&path), output.as_bytes()).unwrap();
    }
}

#[test]
fn ngg_global_pointer_offset() {
    let mut words = indexed_global_program();
    words[133] = 0x1312_1110;
    words[16] = 0xfa00_0010;
    let mut catalog = ngg_catalog_mode(&words, 8, 2, 0xc0).expect("GLOBAL pointer at byte offset");
    assert_eq!(catalog.entries.len(), 2);
    assert!(catalog.entries.keys().all(|k| {
        k.tables
            .unwrap()
            .to_string()
            .contains(".global_pointer_offset = 16")
    }));
    for bad in [0xfa00_0002, 0xfa10_0000, 0x0400_0010] {
        words[16] = bad;
        let err = super::tables::normalize(&words, 8).err().unwrap();
        assert!(err.contains("root or root wait"), "{err}");
    }
    words[16] = 0xfa00_0010;
    words.insert(126, 0xbe89_0380);
    let err = super::tables::normalize(&words, 8).err().unwrap();
    assert!(err.contains("root or root wait"), "{err}");
    if let Some(path) = std::env::var_os("RELIFT_NGG_OFFSET_FIXTURE") {
        catalog.entries.retain(|key, _| key.wave == 32);
        let mut output = String::new();
        catalog.emit(&mut output).unwrap();
        relift_cache::write_if_changed(std::path::Path::new(&path), output.as_bytes()).unwrap();
    }
}

#[test]
fn ngg_global_launch_rows() {
    let mut words = indexed_global_program();
    words[133] = 0x1312_1110;
    words.splice(120..124, [0x3430_0a81, 0x7e30_0d18, 0x0630_30f0]);
    let mut catalog = ngg_catalog_mode(&words, 8, 2, 0xc0).expect("vertex-indexed GLOBAL rows");
    assert_eq!(catalog.entries.len(), 2);
    assert!(catalog.entries.keys().all(|k| {
        let t = k.tables.unwrap();
        t.global == Some((0, 0, 1))
            && t.to_string()
                .contains(".global_stride = 2, .global_index = 1")
    }));
    words[120] = 0x3430_1081;
    let (table, _) = super::tables::normalize(&words, 8).unwrap();
    assert!(table.to_string().contains(".global_index = 2"));
    words[120] = 0x3430_0c81;
    let err = super::tables::normalize(&words, 8).err().unwrap();
    assert!(err.contains("unknown row stride"), "{err}");
    words[120] = 0x3430_0a81;
    words.insert(120, 0x7e0a_0280);
    let err = super::tables::normalize(&words, 8).err().unwrap();
    assert!(err.contains("unproved row stride"), "{err}");
    if let Some(path) = std::env::var_os("RELIFT_NGG_LAUNCH_FIXTURE") {
        catalog.entries.retain(|key, _| key.wave == 32);
        let mut output = String::new();
        catalog.emit(&mut output).unwrap();
        relift_cache::write_if_changed(std::path::Path::new(&path), output.as_bytes()).unwrap();
    }
}

#[test]
fn ngg_global_bounded_shift_address() {
    use relift_gpu_amdgpu::Decode;

    let mut words = indexed_global_program();
    words[133] = 0x1312_1110;
    let fetch = words.iter().position(|&w| w == 0xe008_2000).unwrap();
    words[fetch] = 0xe000_2000;
    words.splice(
        120..124,
        [
            0x3430_1481,
            0xd746_0018,
            280 | (129 << 9) | (280 << 18),
            0x4a30_3081,
            0x7e30_0d18,
            0x0630_30f2,
        ],
    );
    let shift = super::Isa::Ps5.decode(&words[121..]).unwrap();
    assert_eq!(shift.name(), "V_LSHL_ADD_U32");
    let mut catalog = ngg_catalog_mode(&words, 8, 2, 0xc0).unwrap();
    assert_eq!(catalog.entries.len(), 2);
    assert!(catalog.ngg_parameters.values().all(Result::is_ok));
    assert!(
        catalog
            .entries
            .keys()
            .all(|k| k.tables.unwrap().global == Some((0, 0, 3))
                && k.tables.unwrap().to_string().contains(".global_stride = 6"))
    );
    for (word, mask, reason) in [
        (119, 1, "attribute source or wait"),
        (121, 1 << 15, "row stride"),
        (122, 1 << 9, "row stride"),
        (122, 1 << 18, "row stride"),
        (125, 1, "unproved row bias"),
        (127, 1, "unproved row shift"),
    ] {
        let mut bad = words.clone();
        bad[word] ^= mask;
        let err = ngg_catalog_mode(&bad, 8, 2, 0xc0).err().unwrap();
        assert!(err.contains(reason), "{word}: {err}");
    }
    let mut rounded = words.clone();
    rounded.splice(125..126, [0x0630_30ff, 0x3f7f_fffe]);
    let err = super::tables::normalize(&rounded, 8).err().unwrap();
    assert!(err.contains("non-affine"), "{err}");
    let mut mixed = words.clone();
    let mut second = words[120..131].to_vec();
    second[0] = 0x3430_1482;
    mixed.splice(131..131, second);
    let err = super::tables::normalize(&mixed, 8).err().unwrap();
    assert!(err.contains("inconsistent row stride"), "{err}");
    for amount in [2, 3] {
        let mut inline = words.clone();
        inline.splice(
            120..124,
            [0xd746_0018, 266 | ((128 + amount) << 9) | (129 << 18)],
        );
        let (table, _) = super::tables::normalize(&inline, 8).unwrap();
        assert!(
            table
                .to_string()
                .contains(&format!(".global_stride = {}", 1_u32 << amount))
        );
        assert_eq!(table.global, Some((0, 0, 3)));
    }
    if let Some(path) = std::env::var_os("RELIFT_NGG_GLOBAL_PROVENANCE_FIXTURE") {
        catalog.entries.retain(|key, _| key.wave == 32);
        let mut output = String::new();
        catalog.emit(&mut output).unwrap();
        relift_cache::write_if_changed(std::path::Path::new(&path), output.as_bytes()).unwrap();
    }
}

fn global_position_mad(dst: u32, a: u32, b: u32, c: u32) -> [u32; 2] {
    [0xd541_0000 | dst, a | (b << 9) | (c << 18)]
}

fn global_position_mac(dst: u32, a: u32, b: u32) -> u32 {
    0x3e00_0000 | (dst << 17) | (b << 9) | a
}

fn indexed_arithmetic_without_global() -> Vec<u32> {
    let mut code = indexed_matrix_low_constant_block();
    let pos = code.iter().position(|&w| w == 0xf80008cf).unwrap();
    code.splice(pos + 2..pos + 2, [global_position_mac(16, 55, 19)]);
    code.splice(pos..pos, global_position_mad(10, 266, 244, 54));
    code
}

#[test]
fn ngg_indexed_arithmetic_without_global_feeds_position_and_parameter() {
    let words = indexed_arithmetic_without_global();
    let mut catalog = ngg_catalog_mode(&words, 8, 2, 0xc0).unwrap();
    assert_eq!(catalog.entries.len(), 2);
    assert!(catalog.ngg_parameters.values().all(Result::is_ok));
    assert!(
        catalog
            .entries
            .keys()
            .all(|k| k.tables.unwrap().global.is_none())
    );
    if let Some(path) = std::env::var_os("RELIFT_NGG_INDEXED_ARITHMETIC_FIXTURE") {
        catalog.entries.retain(|key, _| key.wave == 32);
        let mut output = String::new();
        catalog.emit(&mut output).unwrap();
        relift_cache::write_if_changed(std::path::Path::new(&path), output.as_bytes()).unwrap();
    }
}

fn packed_arithmetic_without_global() -> Vec<u32> {
    let mut words = sized_table(2);
    let param = words.iter().position(|&w| w == 0xf800020f).unwrap();
    words[param + 1] = (words[param + 1] & !255) | 22;
    words.splice(
        param..param,
        global_position_mad(22, 272, 242, 128)
            .into_iter()
            .chain([global_position_mac(22, 240, 17)]),
    );
    words
}

#[test]
fn ngg_packed_arithmetic_without_global_feeds_parameter() {
    let words = packed_arithmetic_without_global();
    let catalog = ngg_catalog_mode(&words, 4, 2, 0xc0).unwrap();
    assert_eq!(catalog.entries.len(), 2);
    assert!(catalog.ngg_parameters.values().all(Result::is_ok));
    assert!(
        catalog
            .entries
            .keys()
            .all(|k| k.tables.unwrap().global.is_none())
    );
}

#[test]
fn ngg_packed_arithmetic_without_global_uses_only_proved_float_modes() {
    let words = packed_arithmetic_without_global();
    for (mode, preserve) in [(0xc0, false), (0xf0, true)] {
        let catalog = ngg_catalog_mode(&words, 4, 2, mode).unwrap();
        assert_eq!(catalog.entries.len(), 2);
        for (_, spv) in catalog.entries.values() {
            assert_eq!(spv.windows(2).any(|w| w == [0x20011, 4464]), preserve);
        }
    }
    let (_, arithmetic) = super::tables::normalize(&words, 4).unwrap();
    let (_, plain) = super::tables::normalize(&sized_table(2), 4).unwrap();
    let mut options = super::Options::graphics(super::Stage::Geometry, 4, 0);
    let mut refusal = |body: &[super::Inst], mode, expected: &str| {
        options.float_mode = mode;
        let Err(error) = relift_gpu_amdgpu::lower::lower_ngg_packed(body, &options, 2) else {
            panic!("unsupported packed float mode {mode:#x}");
        };
        let error = error.to_string();
        assert!(error.contains(expected), "{mode:#x}: {error}");
    };
    refusal(&plain, 0xc1, "NGG launch or rounding mode");
    refusal(&arithmetic, 0xc1, "NGG launch or rounding mode");
    for mode in [0xd0, 0xe0] {
        refusal(&arithmetic, mode, "single-precision denormals kept");
    }
}

#[test]
fn ngg_packed_arithmetic_without_global_reads_only_waited_fetch_registers() {
    let mut words = table_with_partial_wait();
    let pos = words.iter().position(|&w| w == 0xf80008cf).unwrap();
    assert_eq!(words[pos - 1], 0xbf8c3f72);
    words[pos + 1] = (words[pos + 1] & !255) | 22;
    words.splice(
        pos..pos,
        global_position_mad(22, 265, 242, 128)
            .into_iter()
            .chain([global_position_mac(22, 128, 10)]),
    );
    let catalog = ngg_catalog_mode(&words, 4, 2, 0xc0).unwrap();
    assert_eq!(catalog.entries.len(), 2);
    assert!(catalog.ngg_parameters.values().all(Result::is_ok));

    let (table, program) = super::tables::normalize(&words, 4).unwrap();
    let at = program
        .iter()
        .position(|i| i.name() == "V_MAD_F32")
        .unwrap();
    let mut options = super::Options::graphics(super::Stage::Geometry, 4, 0);
    options.float_mode = 0xc0;
    let decode = |words: &[u32]| super::Isa::Ps5.decode(words).unwrap();
    for (where_, inst) in [
        (at, decode(&global_position_mad(22, 262, 242, 128))),
        (at, decode(&global_position_mad(6, 265, 242, 128))),
        (at - 1, decode(&[0xbf8c3f73])),
        (at + 1, decode(&[global_position_mac(6, 128, 10)])),
    ] {
        let mut edited = program.clone();
        edited[where_] = inst;
        let error = relift_gpu_amdgpu::lower::lower_ngg_packed(&edited, &options, table.count)
            .expect_err("arithmetic cannot read a pending fetch or compete with its destination");
        assert!(
            error.to_string().contains(if where_ > at {
                "V_MAC_F32"
            } else {
                "V_MAD_F32"
            }),
            "{error}"
        );
    }
}

#[test]
fn ngg_packed_arithmetic_without_global_rejects_unsafe_operands_and_timing() {
    let (_, body) = super::tables::normalize(&sized_table(2), 4).unwrap();
    let find = |word| body.iter().position(|i| i.raw[0] == word).unwrap();
    let pos = find(0xf80008cf);
    let primitive = find(0xf8000941);
    let first_fetch = body
        .iter()
        .position(|i| i.name().starts_with("BUFFER_LOAD_FORMAT_"))
        .unwrap();
    let wait = body[..pos]
        .iter()
        .rposition(|i| i.name() == "S_WAITCNT")
        .unwrap();
    let cases: [(usize, &[u32], &str); 7] = [
        (
            pos + 1,
            &global_position_mad(22, 511, 242, 128),
            "V_MAD_F32",
        ),
        (pos + 1, &[global_position_mac(22, 240, 17)], "V_MAC_F32"),
        (pos + 1, &global_position_mad(22, 26, 242, 128), "V_MAD_F32"),
        (
            first_fetch,
            &global_position_mad(5, 242, 242, 128),
            "V_MAD_F32",
        ),
        (
            primitive,
            &global_position_mad(0, 242, 242, 128),
            "V_MAD_F32",
        ),
        (wait, &global_position_mad(22, 272, 242, 128), "V_MAD_F32"),
        (pos + 1, &[0xd70f_6a10, 0x0002_2d10], "V_ADD_CO_U32"),
    ];
    let mut options = super::Options::graphics(super::Stage::Geometry, 4, 0);
    options.float_mode = 0xc0;
    for (at, words, name) in cases {
        let mut edited = body.clone();
        let i = super::Isa::Ps5.decode(words).unwrap();
        assert_eq!(i.name(), name);
        edited.insert(at, i);
        let error = relift_gpu_amdgpu::lower::lower_ngg_packed(&edited, &options, 2)
            .expect_err("unsafe packed arithmetic must be refused");
        assert!(error.to_string().contains(name), "{at}: {error}");
    }
}

#[test]
fn ngg_global_multiply_keeps_pointer_provenance() {
    let mut words = indexed_global_program();
    words[119] = 0xbf8c_3f70;
    words[133] = 0x1312_1110;
    words.insert(132, 0x102c_2cf2);
    words.insert(126, 0x1020_20f2);
    let mul = super::Isa::Ps5.decode(&words[126..]).unwrap();
    assert_eq!(mul.name(), "V_MUL_F32");
    let mut catalog =
        ngg_catalog_mode(&words, 8, 2, 0xc0).expect("GLOBAL pointer through multiply");
    assert_eq!(catalog.entries.len(), 2);
    assert!(catalog.ngg_parameters.values().all(Result::is_ok));
    for bad in [0x1020_2008, 0x1020_21ff, 0x1020_fef2] {
        words[126] = bad;
        let err = ngg_catalog_mode(&words, 8, 2, 0xc0).err().unwrap();
        assert!(err.contains("V_MUL_F32"), "{err}");
    }
    if let Some(path) = std::env::var_os("RELIFT_NGG_MUL_FIXTURE") {
        catalog.entries.retain(|key, _| key.wave == 32);
        let mut output = String::new();
        catalog.emit(&mut output).unwrap();
        relift_cache::write_if_changed(std::path::Path::new(&path), output.as_bytes()).unwrap();
    }
}

#[test]
fn ngg_global_vector_arithmetic_feeds_position_and_parameter_exports() {
    use relift_gpu_amdgpu::Decode;

    let mut words = indexed_global_program();
    let mad = global_position_mad(16, 272, 278, 128);
    let mac = global_position_mac(16, 128, 23);
    assert_eq!(super::Isa::Ps5.decode(&mad).unwrap().name(), "V_MAD_F32");
    assert_eq!(super::Isa::Ps5.decode(&[mac]).unwrap().name(), "V_MAC_F32");
    assert_eq!(words[132], 0xf800_08cf);
    words[133] = 0x1312_1110;
    words.splice(
        134..134,
        global_position_mad(22, 278, 279, 128)
            .into_iter()
            .chain([global_position_mac(22, 128, 23)]),
    );
    words.splice(132..132, mad.into_iter().chain([mac]));
    let catalog = ngg_catalog_mode(&words, 8, 2, 0xc0).unwrap();
    assert_eq!(catalog.entries.len(), 2);
    assert!(catalog.ngg_parameters.values().all(Result::is_ok));
}

#[test]
fn ngg_global_lower_reuses_ordinary_vector_addition() {
    use relift_gpu_amdgpu::Decode;

    let words = indexed_global_program();
    let (table, mut program) = super::tables::normalize(&words, 8).unwrap();
    let pos = program
        .iter()
        .position(|i| i.raw[0] == 0xf800_08cf)
        .unwrap();
    let add = super::Isa::Ps5.decode(&[0x0628_2f16]).unwrap();
    assert_eq!(add.name(), "V_ADD_F32");
    program.insert(pos + 1, add);
    let mut options = super::Options::graphics(super::Stage::Geometry, 8, 0);
    options.float_mode = 0xc0;
    relift_gpu_amdgpu::lower::lower_ngg_global_rows(&program, &options, table.count, true).unwrap();
}

#[test]
fn ngg_global_arithmetic_rejects_unavailable_operands_and_nonvector_effects() {
    use relift_gpu_amdgpu::Decode;

    let words = indexed_global_program();
    let (table, program) = super::tables::normalize(&words, 8).unwrap();
    let at = |word| program.iter().position(|i| i.raw[0] == word).unwrap();
    let pos = at(0xf800_08cf);
    let load = at(0xdc38_8000);
    let exec = at(words[13]);
    let cases: [(usize, &[u32], &str); 6] = [
        (pos, &global_position_mad(16, 511, 278, 128), "V_MAD_F32"),
        (
            load + 1,
            &global_position_mad(16, 272, 278, 128),
            "V_MAD_F32",
        ),
        (
            load + 1,
            &global_position_mad(22, 272, 273, 128),
            "V_MAD_F32",
        ),
        (pos, &[global_position_mac(255, 128, 23)], "V_MAC_F32"),
        (exec, &global_position_mad(16, 128, 128, 128), "V_MAD_F32"),
        (pos + 1, &[0xd70f_6a10, 0x0002_2d10], "V_ADD_CO_U32"),
    ];
    let mut options = super::Options::graphics(super::Stage::Geometry, 8, 0);
    options.float_mode = 0xc0;
    for (at, op, name) in cases {
        let i = super::Isa::Ps5.decode(op).unwrap();
        assert_eq!(i.name(), name);
        let mut edited = program.clone();
        edited.insert(at, i);
        let fail =
            relift_gpu_amdgpu::lower::lower_ngg_global_rows(&edited, &options, table.count, true)
                .expect_err("unsafe GLOBAL arithmetic must be refused");
        assert!(fail.to_string().contains(name), "{at}: {fail}");
    }
}

#[test]
fn ngg_table_parameter_from_indexed_global() {
    use relift_gpu_amdgpu::Decode;

    let mut words = indexed_global_program();
    if std::env::var_os("RELIFT_NGG_GLOBAL_FIXTURE").is_some() {
        words[133] = 0x1312_1110;
    }
    let root = super::Isa::Ps5.decode(&words[15..]).unwrap();
    assert_eq!(root.name(), "S_LOAD_DWORDX2");
    assert_eq!(root.field("SBASE"), Some(5));
    let load = super::Isa::Ps5.decode(&words[126..]).unwrap();
    assert_eq!(load.name(), "GLOBAL_LOAD_DWORDX4");
    assert_eq!(load.field("SADDR"), Some(8));
    assert_eq!(load.field("OFFSET"), Some(0));
    assert!(ngg_catalog(&table_program(), 4, 2).is_ok());
    let catalog = ngg_catalog_mode(&words, 8, 2, 0xc0).unwrap();
    if let Some(path) = std::env::var_os("RELIFT_NGG_GLOBAL_FIXTURE") {
        let mut catalog = catalog;
        catalog.entries.retain(|key, _| key.wave == 32);
        let mut c = String::new();
        catalog.emit(&mut c).unwrap();
        relift_cache::write_if_changed(std::path::Path::new(&path), c.as_bytes()).unwrap();
        return;
    }
    assert_eq!(catalog.entries.len(), 2);
    let no_denorm_capability = |spv: &[u32]| {
        !spv.windows(2)
            .any(|w| w[0] == 0x0002_0011 && matches!(w[1], 4464 | 4465))
    };
    assert!(
        catalog
            .entries
            .values()
            .all(|(_, spv)| no_denorm_capability(spv)),
        "GLOBAL declares a hardware denormal capability"
    );
    for parameters in catalog.ngg_parameters.values() {
        assert!(no_denorm_capability(parameters.as_ref().unwrap()));
    }
    let subnormal = f32::from_bits(0x0040_0000);
    let scale = f32::from_bits(0xfe80_0000);
    assert_eq!(subnormal * scale + 1.0, 0.5);
    assert_eq!(0.0 * scale + 1.0, 1.0);
    for mode in [0xf0, 0xd0, 0xe0] {
        assert!(
            ngg_catalog_mode(&words, 8, 2, mode)
                .err()
                .expect("preserve refusal")
                .contains("NGG GLOBAL requires FP32 flush mode")
        );
    }
    assert!(
        catalog
            .entries
            .keys()
            .all(|k| k.tables.unwrap().global == Some((0, 2, 3)))
    );
    assert_eq!(catalog.ngg_parameters.len(), 1);
    assert!(catalog.ngg_parameters.values().all(Result::is_ok));
    words[119] |= 1;
    assert!(
        ngg_catalog_mode(&words, 8, 2, 0xc0)
            .err()
            .unwrap()
            .contains("unproved attribute source or wait")
    );
    words[119] ^= 1;
    words[125] ^= 1;
    assert!(
        ngg_catalog_mode(&words, 8, 2, 0xc0)
            .err()
            .unwrap()
            .contains("unproved row shift")
    );
}

#[test]
fn ngg_table_preserves_nonzero_index_register() {
    let mut code = table_program();
    code[70] |= 4;
    code[90] |= 4;
    assert!(ngg_catalog(&code, 4, 2).is_ok());
    for reg in [5, 8, 10] {
        code[70] = 0xd501_0000 | reg;
        code[90] = (code[90] & !255) | reg;
        let error = ngg_catalog(&code, 4, 2)
            .err()
            .expect("index collision refusal");
        assert!(
            [
                "NGG table proof: Index",
                "NGG table proof: Escape",
                "packed fetch overwrites index"
            ]
            .iter()
            .any(|why| error.contains(why)),
            "v{reg}: {error}"
        );
    }
    code[70] = 0xd501_0004;
    code[90] = (code[90] & !255) | 4;
    code[64] = (code[64] & !0xff00) | (4 << 8);
    let error = ngg_catalog(&code, 4, 2)
        .err()
        .expect("future selector clobber");
    assert!(error.contains("NGG table proof: Index"), "{error}");
}

fn ngg_rotated_parameter_matrix() -> Vec<u32> {
    let mut code = table_program().to_vec();
    code[51..61].rotate_left(5);
    for word in &mut code {
        match *word {
            0xf4040405 | 0xf4000485 | 0xf4080104 | 0xf4080504 | 0xf4080004 => *word += 2,
            0xbe8a03ff | 0xbe8b03ff => *word -= 2 << 16,
            0x949c190a => *word -= 2,
            _ => (),
        }
    }
    let attrs = code.iter().position(|&w| w == 0xf4040407).unwrap();
    code[attrs..attrs + 4].rotate_left(2);
    let partial = code.iter().position(|&w| w == 0xbf8c3f70).unwrap();
    let mad = |dst: u32, scale: u32, add: u32| {
        [0xd5410000 | dst, scale | ((256 + dst) << 9) | (add << 18)]
    };
    code.splice(
        partial..partial + 1,
        [
            0xf4040005, 0xfa000000, 0xbf8cc07f, 0xf4100900, 0xfa000000, 0xbf8cc07f, 0xbf8c3f72,
        ]
        .into_iter()
        .chain(mad(10, 44, 47))
        .chain(mad(11, 48, 51)),
    );
    let pos = code.iter().position(|&w| w == 0xf80008cf).unwrap();
    code.insert(pos + 2, 0xbf8c3f70);
    let start = pos + 3;
    code.splice(start..start, mad(16, 40, 36));
    for i in 1..=3 {
        let dst = 16 + i;
        let args = (256 + dst) | ((40 + i) << 9) | ((36 + i) << 18);
        code.splice(start + 2..start + 2, [0xd5410000 | dst, args]);
    }
    code
}

#[test]
fn ngg_indexed_parameter_mad_after_position() {
    let code = ngg_rotated_parameter_matrix();
    let catalog = ngg_catalog_mode(&code, 8, 2, 0xc0).unwrap();
    assert_eq!(catalog.entries.len(), 2);
    let param = code.iter().position(|&w| w == 0xf800020f).unwrap();
    for (word, mask) in [
        (0, 1 << 8),
        (0, 1 << 11),
        (0, 1 << 15),
        (1, 1 << 27),
        (1, 1 << 29),
    ] {
        let mut bad = code.clone();
        bad[param - 8 + word] |= mask;
        let error = ngg_catalog_mode(&bad, 8, 2, 0xc0).err().unwrap();
        assert!(error.contains("ConstantOperand"), "{error}");
    }
    let mut undefined = code.clone();
    undefined[param - 7] |= 511 << 9;
    let error = ngg_catalog_mode(&undefined, 8, 2, 0xc0).err().unwrap();
    assert!(
        error.contains("NGG passthrough, allocation or export"),
        "{error}"
    );
    let mut pending = code.clone();
    pending[param - 9] = 0xbf8c3f71;
    let error = ngg_catalog_mode(&pending, 8, 2, 0xc0).err().unwrap();
    assert!(error.contains("pending fetch"), "{error}");
}

#[test]
fn ngg_table_descriptors_follow_their_reaching_loads() {
    use relift_gpu_amdgpu::cfg::{Graph, vertex_tables::trace_fetches};

    let mut code = table_program().to_vec();
    code[51..61].rotate_left(5);
    let prove = |code: &[u32]| {
        let graph = Graph::decode(super::Isa::Ps5, code).unwrap();
        trace_fetches(&graph, 8, 4).unwrap().unwrap()
    };
    let plan = prove(&code);
    assert_eq!(plan.fetches[1].descriptor_read, 4);
    assert_eq!(plan.fetches[2].descriptor_read, 3);
    let reference = ngg_catalog(&table_program(), 4, 2).unwrap();
    let reordered = ngg_catalog(&code, 4, 2).unwrap();
    assert!(reordered.entries.values().eq(reference.entries.values()));
    for word in 0..4 {
        let mut split = code.clone();
        split.insert(115, 0xbe800380 | (word << 16));
        let graph = Graph::decode(super::Isa::Ps5, &split).unwrap();
        assert_eq!(
            trace_fetches(&graph, 8, 4).unwrap_err().to_string(),
            "Descriptor"
        );
    }
    code[113] = (code[113] & !255) | 18;
    let graph = Graph::decode(super::Isa::Ps5, &code).unwrap();
    assert_eq!(
        trace_fetches(&graph, 8, 4).unwrap_err().to_string(),
        "Order"
    );
}

#[test]
fn ngg_table_permutations() {
    let fields = [
        [24, 29, 36, 41, 61],
        [51, 65, 72, 77, 87],
        [56, 91, 98, 103, 113],
    ];
    let reference = ngg_catalog(&table_program(), 4, 2).unwrap();
    for order in [
        [0, 1, 2],
        [0, 2, 1],
        [1, 0, 2],
        [1, 2, 0],
        [2, 0, 1],
        [2, 1, 0],
        [0, 0, 2],
    ] {
        let mut code = table_program();
        for (word, indices) in order.into_iter().zip(fields) {
            for i in indices {
                code[i] = (code[i] & !255) | (16 + word);
            }
        }
        let result = ngg_catalog(&code, 4, 2);
        if order == [0, 0, 2] {
            assert!(result.err().unwrap().contains("NGG table proof: Order"));
            continue;
        }
        let mut catalog = result.unwrap();
        assert!(catalog.entries.values().eq(reference.entries.values()));
        catalog.entries.retain(|k, _| k.wave == 32);
        let mut emitted = String::new();
        catalog.emit(&mut emitted).unwrap();
        let [a, b, c] = order;
        assert!(emitted.contains(&format!(".attr_word = {{ {a}, {b}, {c} }}")));
    }
}

#[test]
fn ngg_table_roots_follow_live_user_pairs() {
    let mut p = table_program();
    let expected = ngg_catalog(&p, 4, 2).unwrap();
    for at in [15, 17] {
        p[at] += 1;
    }
    for at in [27, 54, 59] {
        p[at] += 3;
    }
    for users in 8..=32 {
        let c = ngg_catalog(&p, users, 2).unwrap();
        assert_eq!(c.entries.len(), 2);
        for (key, (_, spv)) in &c.entries {
            assert_eq!(key.users, users);
            assert!(
                key.tables
                    .unwrap()
                    .to_string()
                    .contains(".attr_pair = 4, .desc_pair = 6,")
            );
            assert_eq!(spv, &expected.entries.values().next().unwrap().1);
        }
    }
    assert!(ngg_catalog(&p, 7, 2).is_err());
}

#[test]
fn ngg_vertex_tables() {
    let p = table_program();
    let mut c = ngg_catalog(&p, 4, 2).unwrap();
    assert_eq!(c.entries.len(), 2);
    for (key, (_, spv)) in &c.entries {
        assert_eq!(key.users, 4);
        assert_eq!(key.raw_quads, 7);
        assert_eq!(spv[0], 0x07230203);
    }
    c.entries.retain(|k, _| k.wave == 32);
    let mut emitted = String::new();
    c.emit(&mut emitted).unwrap();
    assert_eq!(
        emitted,
        include_str!("../../../../../../runtime/guests/orbis/tests/ngg_tables.inc")
    );
    assert!(emitted.contains("static const rl_orbis_vertex_tables ps_tables0 = "));
    assert!(emitted.contains(".formatted_fetch = 2, .tables = &ps_tables0,"));
    assert!(emitted.contains(".version = 1, .attr_pair = 2, .desc_pair = 0, .count = 3,"));
    assert!(emitted.contains(".attr_word = { 0, 2, 1 }"));
    assert!(emitted.contains(".dst_sel = { 4012, 1672, 2343, 2849 }"));
    for (at, value, reason) in [
        (18, 0xfa00000c, "NGG table proof: Offset"),
        (5, 0x887c1b18, "NGG scalar data flow"),
        (13, 0x90fe1ac1, "NGG EXEC mask"),
        (117, 0xbf800000, "NGG missing memory wait"),
    ] {
        let mut bad = p;
        bad[at] = value;
        let error = ngg_catalog(&bad, 4, 2).err().expect("refusal");
        assert!(error.contains(reason), "word {at}: {error}");
    }
    assert!(ngg_catalog(&p, 3, 2).is_err());
    for (at, wrong) in [
        (18, 0xfa00000c),
        (23, 0xbf800000),
        (26, 0x3f0),
        (30, 0x10019),
        (42, 0x70008),
        (46, 0xfffc0000),
        (62, 0xc000d),
        (63, 0xe0082004),
        (119, 0x0f0c0b00),
    ] {
        let mut bad = p;
        bad[at] = wrong;
        assert!(ngg_catalog(&bad, 4, 2).is_err(), "word {at}");
    }
}

#[test]
fn ngg_formatted_instance_fetch() {
    let mut p = vec![
        0x9398ff03, 0x80008, 0x871bff03, 255, 0x8f198c18, 0x887c1b19, 0xbf800000, 0xbf900009,
        0x819a18c0, 0x90fe1ac1, 0xf8000941, 0, 0x819d1bc0, 0x90fe1dc1, 0x4a0c0a10, 0x4a0e1011,
        0xe00c2000, 0x80020a06, 0xe00c2000, 0x80030e07, 0xbf8c0070, 0xf80008cf, 0x0d0c0b0a,
        0xf800020f, 0x11100f0e, 0xbf810000,
    ];
    let mut c = ngg_catalog(&p, 10, 0).unwrap();
    assert_eq!(c.entries.len(), 2);
    c.entries.retain(|k, _| k.wave == 32);
    let mut emitted = String::new();
    c.emit(&mut emitted).unwrap();
    assert_eq!(
        emitted,
        include_str!("../../../../../../runtime/guests/orbis/tests/ngg_instance.inc")
    );
    assert!(ngg_catalog(&p, 9, 0).is_err());
    p[15] = 0xbf800000;
    p[19] = 0x80030e08;
    assert!(ngg_catalog(&p, 9, 0).is_ok());
    p[19] = 0x80030e06;
    p[14] = 0x4a0c0c10;
    assert!(ngg_catalog(&p, 10, 0).is_err());
}

#[test]
fn ngg_typed_read_path() {
    let stop = |op, args, wait| {
        path_stop(&[
            0xbf850001, 0xbf800000, 0xf4080404, 0xfa000000, 0xbf8cc07f, 0xe0002000, 0x80040a05,
            0xbf8c3f70, op, args, wait,
        ])
    };
    for op in [0xe8b02000, 0xea012000, 0xea522000, 0xe9c32000] {
        assert_eq!(
            stop(op, 0x80040a05, 0xbf8c3f70),
            "NGG guarded descriptor snapshot unproved"
        );
        assert_eq!(stop(op, 0x80040a05, 0xbf800000), "NGG VM wait unproved");
    }
    for (op, args) in [(0xea012000, 0x80840a05), (0xebf92000, 0x80040a05)] {
        assert!(stop(op, args, 0xbf8c3f70).contains("TBUFFER_LOAD_FORMAT_XY"));
    }
}

#[test]
fn ngg_typed_catalog() {
    let code = [
        0x9398ff03, 0x80008, 0x871bff03, 255, 0x8f198c18, 0x887c1b19, 0xbf800000, 0xbf900009,
        0x819a18c0, 0x90fe1ac1, 0xf8000941, 0, 0x819d1bc0, 0x90fe1dc1, 0xea012000, 0x80020a05,
        0xea522000, 0x80030c05, 0xe9c32000, 0x80041005, 0xbf8c0070, 0xf80008cf, 0x0e0d0b0a,
        0xf800020f, 0x13121110, 0xbf810000,
    ];
    let mut c = ngg_catalog(&code, 12, 0).expect("NGG typed window");
    assert!(ngg_catalog(&code, 11, 0).is_err());
    c.entries.retain(|k, _| k.wave == 32);
    let mut emitted = String::new();
    c.emit(&mut emitted).unwrap();
    assert!(emitted.contains(".typed_end = { 8, 12, 4, 0, 0, 0, 0, 0 }"));
    if let Some(path) = std::env::var_os("RELIFT_NGG_TYPED_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), emitted.as_bytes()).unwrap();
    }
}

#[test]
fn ngg_indexed_format_fetch() {
    let mut p = vec![
        0x9398ff03, 0x80008, 0x871bff03, 255, 0x8f198c18, 0x887c1b19, 0xbf800000, 0xbf900009,
        0x819a18c0, 0x90fe1ac1, 0xf8000941, 0, 0x819d1bc0, 0x90fe1dc1,
    ];
    p.extend([
        0xe0042000, 0x80020a05, 0xe0082000, 0x80030c05, 0xe00c2000, 0x80041005, 0xbf8c0070,
        0xf80008cf, 0x0e0d0b0a, 0xf800020f, 0x13121110, 0xbf810000,
    ]);
    let mut c = ngg_catalog(&p, 12, 0).unwrap();
    assert_eq!(c.entries.len(), 2);
    for key in c.entries.keys() {
        assert_eq!(key.raw_quads, 7);
        assert!(key.raw.unwrap().formatted);
    }
    c.entries.retain(|k, _| k.wave == 32);
    let mut emitted = String::new();
    c.emit(&mut emitted).unwrap();
    assert_eq!(
        emitted,
        include_str!("../../../../../../runtime/guests/orbis/tests/ngg_fetch.inc")
    );
    assert!(ngg_catalog(&p, 11, 0).is_err());
    for (k, word) in [
        (14, 0xe0041000),
        (14, 0xe0042004),
        (15, 0x80020a00),
        (16, 0xe0381000),
        (15, 0x10020a05),
        (17, 0x80010c05),
        (20, 0xbf800000),
    ] {
        let mut bad = p.clone();
        bad[k] = word;
        assert!(ngg_catalog(&bad, 12, 0).is_err());
    }
}

#[test]
fn new_ngg_direct_descriptors_must_be_complete_and_immutable() {
    let mut p = NGG.to_vec();
    p.extend([
        0x340e0a84, 0xe0381000, 0x80020a07, 0xe0381000, 0x80030e07, 0xbf8c0070, 0xf80008cf,
        0x0d0c0b0a, 0xf800020f, 0x11100f0e, 0xbf810000,
    ]);
    let c = ngg_catalog(&p, 8, 0).unwrap();
    assert_eq!(c.entries.len(), 2);
    for key in c.entries.keys() {
        assert_eq!(key.raw_quads, 3);
        let w = key.raw.unwrap();
        assert_eq!((w.pair, w.size_word), (1, 3));
    }
    assert!(ngg_catalog(&p, 7, 0).is_err());
    for (k, word) in [(16, 0x80010a07), (18, 0x80040e07), (19, 0xbf800000)] {
        let mut bad = p.clone();
        bad[k] = word;
        assert!(ngg_catalog(&bad, 8, 0).is_err());
    }
    p.insert(15, 0xbe880380);
    assert!(ngg_catalog(&p, 8, 0).is_err());
}
#[test]
fn new_image_vertex_direct_load() {
    let mut p = vec![0x7e020281, 0xf0000f08, 0x00000400, 0xbf8c0070, 0x7e060280];
    p.extend([
        0xf80008cf, 0x07060504, 0xf800020f, 0x07030307, 0xf800021f, 0x03030303, 0xbf810000,
    ]);
    let c = catalog(&p, 8);
    assert_eq!(c.entries.len(), 2, "{:?}", c.omitted);
    assert!(c.entries.keys().all(|k| k.requirements == 122));
    assert!(catalog(&p, 7).entries.is_empty());
    for (k, word) in [
        (0, 0xbe800380),
        (2, 0x00010400),
        (1, 0xf0000f00),
        (1, 0xf0800f08),
    ] {
        let mut bad = p.clone();
        bad[k] = word;
        assert!(catalog(&bad, 8).entries.is_empty());
    }
    p.insert(4, 0xbf82fffc);
    assert!(catalog(&p, 8).entries.is_empty());
}
