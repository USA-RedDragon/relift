use super::Catalog;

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

fn ngg_catalog(words: &[u32], users: u32, config: u32) -> Result<Catalog, String> {
    let mut h = [0u8; 176];
    h[24..32].copy_from_slice(&72i64.to_le_bytes());
    h[32..40].copy_from_slice(&112i64.to_le_bytes());
    h[90] = 2;
    h[92] = 4;
    for (pair, (reg, value)) in h[96..].as_chunks_mut::<8>().0.iter_mut().zip([
        (0x1b1u32, config),
        (0x1c3, if config == 128 { 0x44 } else { 4 }),
        (
            0x207,
            if config == 128 && users > 0 {
                0x012c0000
            } else if config == 128 {
                0x01240000
            } else {
                0
            },
        ),
        (0x1c2, 1),
        (0x2d3, 1),
        (0x2e4, 0),
        (0xc8, 0),
        (0xc9, 0),
        (0x8a, 0),
        (0x8b, users * 2),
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
