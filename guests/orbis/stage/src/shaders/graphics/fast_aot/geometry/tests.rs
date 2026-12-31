use super::*;

const USERS: [u8; 12] = [10, 0, 1, 2, 4, 5, 6, 7, 11, 8, 12, 9];
const LINK: Pixel<'static> = Pixel {
    channels: [1, 0, 0, 0],
    flat: 1,
    controls: &[0x400],
    provoking_last: false,
};

/// Joined compiler load arm, plus a complete relative header and nested table.
fn input(params: u32) -> (Vec<u8>, Vec<u8>) {
    let mut words = vec![
        0xbefe0481,
        0xbf850003,
        0xd8340000,
        0x00000500,
        0xbf8cc07f,
        0xbf8a0000,
        0xbefe0400,
        0xd8d80000,
        0x06000000,
        0xbf8cc07f,
        0xbf85001b + 2 * params,
        0xbf860010,
        0xbe8c0304,
        0xbe8d0305,
        0xbe8e0306,
        0xbe8f0307,
        0xe8001000 | (22 << 19),
        0x80030e01,
        0xe0301004,
        0x80030f01,
        0xbf8c3f71,
        0x7e14030e,
        0xbf8c3f70,
        0x7e16030f,
        0xf4000502,
        0xfa000014,
        0xbf8cc07f,
        0x7e180214,
        0x887c0802,
        0xbe820380,
        0xbf900009,
        0xbefe0309,
        0xf8000941,
        7,
        0xbf8cff0f,
        0xbefe0400,
        0xf80008cf,
        0x0c060b0a,
    ];
    for i in 0..params {
        words.extend([0xf800020f | (i << 4), 0x0c060b0a]);
    }
    words.extend([0xbf810000, 0x12345678]);
    let code: Vec<_> = words.into_iter().flat_map(u32::to_le_bytes).collect();
    let mut h = vec![0; 96];
    h[..8].copy_from_slice(b"1234\x18\0\0\0");
    h[8] = 168;
    h[24] = 72;
    h[32] = 112;
    h[40] = 192;
    h[68..72].copy_from_slice(&(code.len() as u32).to_le_bytes());
    h[88] = 20;
    h[90..93].copy_from_slice(&[2, 6, 4]);
    for (reg, value) in [
        (0x1b1u32, if params == 0 { 128 } else { 2 * (params - 1) }),
        (0x1c3, 4),
        (0x207, 0),
        (0x1c2, 1),
        (0x2d3, 128),
        (0x2e4, 0),
        (0xc8, 0),
        (0xc9, 0),
        (0x8a, 0x002c0007),
        (0x8b, 0x80018),
    ] {
        h.extend(reg.to_le_bytes());
        h.extend(value.to_le_bytes());
    }
    h.resize(256, 0);
    h[65] = 1;
    h[176] = 76;
    h[220] = 1;
    (h, code)
}

fn compile(h: &[u8], code: &[u8]) -> Result<GeometryPin, String> {
    GeometryPin::compile(h, code, &USERS, true, Some(LINK), Some(3))
}

#[test]
fn original_before_suffix_coalescing() {
    let (mut h, mut code) = input(1);
    let pin = compile(&h, &code).unwrap();
    *code.last_mut().unwrap() ^= 1;
    let other = compile(&h, &code).unwrap();
    let a = pin.record();
    let b = other.record();
    assert_eq!(a.reachable, b.reachable);
    assert!(a.variants == b.variants);
    assert!(a.reader == b.reader);
    assert_ne!(a.payload, b.payload, "pin lost the original suffix");
    assert_eq!(a.reachable.len() + 1, a.payload.len());
    assert!(pin.verify(std::slice::from_ref(b)).is_err());
    h[255] ^= 1;
    let another = compile(&h, &code).unwrap();
    assert!(
        other
            .verify(std::slice::from_ref(another.record()))
            .is_err()
    );
}

#[test]
fn field_round_trip() {
    for (params, abi) in [(0, 1), (1, 2), (10, 3)] {
        let (h, code) = input(params);
        let link = (params != 0).then_some(LINK);
        let ranges = (params != 0).then_some(3);
        let bank = params == 10;
        let pin = GeometryPin::compile(&h, &code, &USERS, bank, link, ranges).unwrap();
        let r = pin.record();
        assert_eq!((r.version, r.stage, r.wave_size), (1, 2, 64));
        assert_eq!((r.groups, r.start_valid), (1, 127));
        let bytes = |words: &[u32]| {
            words
                .iter()
                .flat_map(|w| w.to_le_bytes())
                .collect::<Vec<_>>()
        };
        assert_eq!(bytes(&r.header), h);
        assert_eq!(bytes(&r.payload), code);
        assert_eq!(bytes(&r.reachable), code[..code.len() - 4]);
        assert_eq!(r.publication_abi, abi);
        assert_eq!(r.math, bank.then_some([3, 1, 2]));
        assert_eq!(r.ranges, ranges);
        assert_eq!(&*r.users, &USERS);
        assert_eq!(&*r.entry_users, &[0, 1, 2, 4, 5, 6, 7, 8, 9]);
        assert_eq!(&*r.omitted_users, &[10, 11, 12]);
        super::super::with_point_pair(&h, &code, &USERS, bank, link, ranges, |pair| {
            assert_eq!(&r.sh, pair.sh);
            assert_eq!(&r.context, pair.context);
            for (v, m) in r.variants.iter().zip(&pair.variants) {
                assert_eq!(v.waves, m.waves);
                assert_eq!(v.entry, m.entry_layout);
                assert!(v.compute.as_ref() == m.compute);
                assert!(r.reader.as_ref() == m.reader);
                assert_eq!(r.payload.as_ref(), m.original);
                assert_eq!(r.users.as_ref(), m.users);
                assert_eq!(r.entry_users.as_ref(), m.entry_users);
                assert_eq!(r.omitted_users.as_ref(), m.unsupplied_users);
                assert_eq!(r.rows.as_ref(), m.rows);
                assert_eq!(r.ranges, m.ranges);
                assert_eq!(r.images, m.images);
                assert_eq!(r.image_capacity, m.image_capacity);
                assert_eq!(r.link_key, m.link_key);
                assert_eq!(r.link_extension, m.link_extension);
                assert_eq!(r.publication_words, m.publication_words);
                assert_eq!(r.scratch_words, m.scratch_words);
                assert_eq!(r.math_required, m.open.math_table_required);
                assert_eq!(r.nan_stop, m.open.runtime_nan_stop_required);
                assert_eq!(r.required, m.open.required);
            }
        })
        .unwrap();
        let fresh = GeometryPin::compile(&h, &code, &USERS, bank, link, ranges).unwrap();
        assert_eq!(pin.verify(&[fresh.0]), Ok(()));
    }
}

#[test]
fn reject_every_changed_field() {
    let (h, code) = input(10);
    let pin = compile(&h, &code).unwrap();
    let r = pin.record();
    let reject = |edit: &dyn Fn(&mut GeometryRecord)| {
        let mut row = r.clone();
        edit(&mut row);
        assert_eq!(pin.verify(&[row]), Err("FAST geometry record mismatch"));
    };
    reject(&|x| x.version += 1);
    reject(&|x| x.stage ^= 1);
    reject(&|x| x.wave_size /= 2);
    reject(&|x| x.header[63] ^= 1);
    reject(&|x| x.payload[0] ^= 1);
    reject(&|x| x.payload = x.reachable.clone());
    reject(&|x| x.reachable[0] ^= 1);
    for reg in r.sh.keys() {
        reject(&|x| *x.sh.get_mut(reg).unwrap() ^= 1);
    }
    for reg in r.context.keys() {
        reject(&|x| *x.context.get_mut(reg).unwrap() ^= 1);
    }
    reject(&|x| x.groups += 1);
    for bit in 0..7 {
        reject(&|x| x.start_valid ^= 1 << bit);
    }
    reject(&|x| x.users.swap(0, 1));
    reject(&|x| x.entry_users.swap(0, 1));
    reject(&|x| x.omitted_users.swap(0, 1));
    reject(&|x| x.rows[0].0 ^= 1);
    reject(&|x| x.rows[0].1 ^= 1 << 63);
    reject(&|x| x.ranges = None);
    reject(&|x| x.images ^= 1);
    reject(&|x| x.image_capacity += 1);
    reject(&|x| x.publication_abi -= 1);
    for i in 0..9 {
        reject(&|x| x.link_key.as_mut().unwrap()[i] ^= 1);
    }
    for i in 0..4 {
        reject(&|x| x.link_extension.as_mut().unwrap()[i] ^= 1);
    }
    reject(&|x| x.link_extension = None);
    reject(&|x| x.scratch_words -= 1);
    reject(&|x| x.publication_words -= 1);
    for i in 0..3 {
        reject(&|x| x.math.as_mut().unwrap()[i] ^= 1);
    }
    reject(&|x| x.math_required = !x.math_required);
    reject(&|x| x.nan_stop = !x.nan_stop);
    reject(&|x| x.required.clear());
    reject(&|x| *x.reader.last_mut().unwrap() ^= 1);
    reject(&|x| x.variants.swap(0, 1));
    for i in 0..2 {
        reject(&|x| x.variants[i].waves ^= 1);
        reject(&|x| *x.variants[i].compute.last_mut().unwrap() ^= 1);
        reject(&|x| x.variants[i].entry.version ^= 1);
        reject(&|x| x.variants[i].entry.indices ^= 1);
        reject(&|x| x.variants[i].entry.values ^= 1);
        reject(&|x| x.variants[i].entry.vectors ^= 1);
        reject(&|x| x.variants[i].entry.stride ^= 1);
        reject(&|x| x.variants[i].entry.images ^= 1);
        reject(&|x| x.variants[i].entry.ranges ^= 1);
        reject(&|x| x.variants[i].entry.words ^= 1);
    }
    assert_eq!(pin.verify(&[]), Err("FAST missing geometry record"));
    assert_eq!(
        pin.verify(&[r.clone(), r.clone()]),
        Err("FAST ambiguous geometry records")
    );
}

#[test]
fn malformed_original_never_becomes_a_pin() {
    let (h, code) = input(1);
    for (at, value, reason) in [
        (0, 0, "header"),
        (4, 25, "header"),
        (8, 0, "user_table"),
        (16, 1, "relocated"),
        (24, 0, "context_table"),
        (32, 64, "sh_table"),
        (40, 193, "special_table"),
        (48, 1, "inputs"),
        (56, 1, "outputs"),
        (64, 1, "header"),
        (68, 0, "extent"),
        (80, 1, "inputs"),
        (86, 1, "outputs"),
        (88, 19, "special_size"),
        (90, 1, "header"),
        (91, 7, "sh_table"),
        (92, 5, "sh_table"),
        (144, 0xc9, "program_order"),
        (176, 56, "user_subtable"),
        (220, 3, "user_subtable"),
        (228, 1, "user_subtable"),
    ] {
        let mut bad = h.clone();
        bad[at] = value;
        assert_eq!(compile(&bad, &code).err().as_deref(), Some(reason));
    }
    for at in [100, 104, 148, 156, 168] {
        let mut bad = h.clone();
        bad[at] ^= 1;
        assert!(compile(&bad, &code).is_err());
    }
    assert!(compile(&h[..h.len() - 4], &code).is_err());
    assert!(compile(&h, &code[..code.len() - 4]).is_err());
    let mut duplicate = USERS;
    duplicate[0] = duplicate[1];
    assert!(GeometryPin::compile(&h, &code, &duplicate, true, Some(LINK), None).is_err());
    assert!(GeometryPin::compile(&h, &code, &USERS, true, None, None).is_err());
    let bad = Pixel { flat: 0, ..LINK };
    assert!(GeometryPin::compile(&h, &code, &USERS, true, Some(bad), None).is_err());
    assert!(GeometryPin::compile(&h, &code, &USERS, true, Some(LINK), Some(0)).is_err());
}

/// Move the tables to the end so even a one-entry overread is observable.
fn expanded(context: &[(u32, u32)], resources: &[(u32, u32)]) -> (Vec<u8>, Vec<u8>) {
    let (mut h, code) = input(1);
    let original = h[96..176].to_vec();
    h[96..176].fill(0);
    for (field, count, pairs, extra) in [
        (24, 91, &original[..48], context),
        (32, 92, &original[48..], resources),
    ] {
        let delta = (h.len() - field) as u64;
        h[field..field + 8].copy_from_slice(&delta.to_le_bytes());
        h[count] += extra.len() as u8;
        h.extend_from_slice(pairs);
        for &(reg, value) in extra {
            h.extend(reg.to_le_bytes());
            h.extend(value.to_le_bytes());
        }
    }
    let len = h.len() as u32;
    h[64..68].copy_from_slice(&len.to_le_bytes());
    (h, code)
}

#[test]
fn declared_register_extents() {
    let (h, code) = expanded(&[(0x1ff, 128)], &[(0x80, 7)]);
    let pin = compile(&h, &code).expect("counted register tables must pin");
    assert_eq!(pin.record().context.get(&0x1ff), Some(&128));
    assert_eq!(pin.record().sh.get(&0x80), Some(&7));
    assert_eq!(pin.record().header.last(), Some(&7));
    let mut changed = h.clone();
    *changed.last_mut().unwrap() ^= 1;
    let other = compile(&changed, &code).unwrap();
    assert!(pin.verify(std::slice::from_ref(other.record())).is_err());
    for (at, value, stop) in [
        (91, 8, "sh_table"),
        (92, 6, "sh_table"),
        (91, 5, "context_missing"),
        (92, 3, "sh_missing"),
        (92, 1, "sh_count"),
        (304, 0xb1, "context_duplicate"),
        (304, 0xfe, "context_unknown"),
        (344, 0x8b, "sh_duplicate"),
        (344, 0x81, "sh_unknown"),
        (312, 0xc9, "program_order"),
        (316, 1, "program_value"),
        (324, 1, "program_value"),
    ] {
        let mut bad = h.clone();
        bad[at] = value;
        assert_eq!(compile(&bad, &code).err().as_deref(), Some(stop), "{at}");
    }
}

/// Synthetic controls from fast_launch.h; checksum payloads are distinct metadata.
#[test]
fn ordered_checksum_metadata() {
    let controls = [(0x291, 0x400801), (0x1ff, 128), (0x2ab, 17), (0x2ce, 128)];
    let checksums = [(0x80, 17), (0x80, 23)];
    let (mut h, code) = expanded(&controls, &checksums);
    let tail = h.len() - 32;
    h[tail..].rotate_left(16);
    let pin = compile(&h, &code).expect("ordered checksum metadata must pin");
    assert_eq!(pin.record().sh.len(), 4);
    assert!(!pin.record().sh.contains_key(&0x80));
    for (reg, expected) in controls {
        assert_eq!(pin.record().context.get(&reg), Some(&expected));
    }
    assert_eq!(
        pin.record().required.last(),
        Some(&Obligation::UnknownContextEffect)
    );
    let mut dropped = pin.record().clone();
    assert_eq!(
        dropped.required.pop(),
        Some(Obligation::UnknownContextEffect)
    );
    assert!(pin.verify(&[dropped]).is_err());
    let (plain, _) = input(1);
    let old = compile(&plain, &code).unwrap();
    assert_eq!(
        old.record().required,
        &pin.record().required[..pin.record().required.len() - 1]
    );
    assert!(pin.record().variants == old.record().variants);
    assert_eq!(pin.record().reader, old.record().reader);
    for extra in [&checksums[..1], &checksums[..0]] {
        let (missing, _) = expanded(&controls, extra);
        assert_eq!(
            compile(&missing, &code).err().as_deref(),
            Some("checksum_order")
        );
    }
    for (at, replacement, reason) in [
        (92, 5, "checksum_order"),
        (tail + 8, 0x81, "sh_unknown"),
        (tail + 16, 0x80, "checksum_order"),
        (328, 0xab, "context_duplicate"),
        (320, 0xaa, "context_unknown"),
        (tail + 24, 0x8a, "sh_duplicate"),
    ] {
        let mut bad = h.clone();
        bad[at] = replacement;
        assert_eq!(compile(&bad, &code).err().as_deref(), Some(reason), "{at}");
    }
    let mut dropped = h.clone();
    dropped.copy_within(tail + 16.., tail + 8);
    dropped[92] -= 1;
    assert_eq!(
        compile(&dropped, &code).err().as_deref(),
        Some("checksum_order")
    );
    let mut reversed = h.clone();
    reversed[tail + 16..].rotate_left(8);
    assert_eq!(
        compile(&reversed, &code).err().as_deref(),
        Some("checksum_order")
    );
    let mut swapped = h.clone();
    swapped[tail..tail + 16].rotate_left(8);
    let other = compile(&swapped, &code).unwrap();
    assert_eq!(pin.record().sh, other.record().sh);
    assert!(pin.verify(std::slice::from_ref(other.record())).is_err());
    let mut size = h.clone();
    size[324] = 0;
    let zero = compile(&size, &code).unwrap();
    assert_eq!(zero.record().context.get(&0x2ab), Some(&0));
    assert!(pin.verify(std::slice::from_ref(zero.record())).is_err());
    for i in [0, 1, 3] {
        let mut changed = h.clone();
        changed[308 + 8 * i] ^= 1;
        assert_eq!(
            compile(&changed, &code).err().as_deref(),
            Some("context_launch")
        );
    }
    let mut split = h.clone();
    split[tail + 8..tail + 24].rotate_left(8);
    assert_eq!(
        compile(&split, &code).err().as_deref(),
        Some("checksum_order")
    );
    let (extra, _) = expanded(&controls, &[(0x80, 1), (0x80, 2), (0x80, 3)]);
    assert_eq!(
        compile(&extra, &code).err().as_deref(),
        Some("checksum_order")
    );
    let (unknown, _) = expanded(
        &[(0x291, 0x400801), (0x1ff, 128), (0xffff, 0), (0x2ce, 128)],
        &checksums,
    );
    assert_eq!(
        compile(&unknown, &code).err().as_deref(),
        Some("context_unknown")
    );
}
