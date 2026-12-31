use super::*;

pub(super) mod wire;

pub(super) const USERS: [u8; 11] = [0, 1, 2, 4, 5, 6, 7, 8, 9, 10, 11];
const PIXEL: Pixel<'static> = Pixel {
    channels: [1, 0, 0, 0],
    flat: 1,
    controls: &[1 << 10],
    provoking_last: false,
};

/// Two waited descriptors at the same byte offset under different roots.
/// The last two pretests deliberately share one loaded register, not a counter.
pub(super) fn input(params: u32, roots: &[u32]) -> (Vec<u8>, Vec<u8>) {
    let mut words = vec![
        0xbefe0481, 0xbf850003, 0xd8340000, 0x00000500, 0xbf8cc07f, 0xbf8a0000, 0xbefe0400,
        0xd8d80000, 0x06000000, 0xbf8cc07f, 0xbf850000, 0xbf860000,
    ];
    for &root in roots {
        if root != 0 {
            words.extend([
                0xf4080600 | (root / 2),
                0xfa000020,
                0xbf8cc07f,
                0xf420070c,
                0xfa000000,
                0xbf8cc07f,
            ]);
        }
        words.extend([0xbe9d0380, 0xbf0a1c1d, 0xbf840002, 0x811d811d, 0xbf82fffc]);
    }
    words[11] = 0xbf860000 | (words.len() as u32 - 12);
    words.extend([
        0x887c0802, 0xbe820380, 0xbf900009, 0xbefe0309, 0xf8000941, 7, 0xbf8cff0f, 0xbefe0400,
        0xf80008cf, 0x0c060b0a,
    ]);
    for n in 0..params {
        words.extend([0xf800020f | (n << 4), 0x0c060b0a]);
    }
    words[10] = 0xbf850000 | (words.len() as u32 - 11);
    words.extend([0xbf810000, 0x12345678]);
    let code: Vec<_> = words.into_iter().flat_map(u32::to_le_bytes).collect();
    let mut h = vec![0; 96];
    h[..8].copy_from_slice(b"1234\x18\0\0\0");
    h[8] = 168;
    h[24] = 72;
    h[32] = 112;
    h[40] = 192;
    h[65] = 1;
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
        (0x8b, 0x80016),
    ] {
        h.extend(reg.to_le_bytes());
        h.extend(value.to_le_bytes());
    }
    h.resize(256, 0);
    (h, code)
}

fn compile(h: &[u8], code: &[u8]) -> Result<LoopPin, String> {
    LoopPin::compile(h, code, &USERS, false, PIXEL, Some(3))
}

#[test]
fn detached_round_trip() {
    for (params, roots) in [(1, &[10][..]), (10, &[10, 8, 0][..])] {
        let (h, code) = input(params, roots);
        let pin = compile(&h, &code).unwrap();
        let row = pin.record().clone();
        let bytes = |words: &[u32]| {
            words
                .iter()
                .flat_map(|w| w.to_le_bytes())
                .collect::<Vec<_>>()
        };
        let g = &row.geometry;
        assert_eq!(bytes(&g.payload), code);
        assert_eq!(bytes(&g.reachable), code[..code.len() - 4]);
        assert_eq!(bytes(&g.header), h);
        let other = compile(&bytes(&g.header), &bytes(&g.payload)).unwrap();
        other.verify(std::slice::from_ref(&row)).unwrap();
        assert_eq!(row.guards.len(), roots.len());
        assert_eq!(row.reads[0].pair, [10, 11]);
        assert_eq!(row.reads[0].descriptor, 32);
        assert_eq!(row.reads[0].offset, 0);
        assert_eq!(row.guards[0].worker.turns, 64);
        assert_eq!(row.guards[0].worker.bound, 28);
        assert_eq!(row.guards[0].read, 0);
        assert!(!row.waits.is_empty());
        if params == 10 {
            assert_eq!(row.reads.len(), 2);
            assert_eq!(row.reads[1].pair, [8, 9]);
            assert_eq!(row.guards[1].read, 1);
            assert_eq!(row.guards[2].read, 1);
            assert_eq!(g.link_extension, Some([0; 4]));
            assert_eq!(g.publication_words, 914 + 10 * 512);
        } else {
            assert_eq!(g.link_extension, None);
            assert_eq!(g.publication_words, 910 + 512);
        }
        let key = Key::read(&h, &code, &USERS, false).unwrap();
        let c = key.contract().unwrap();
        for (variant, waves) in g.variants.iter().zip([1, 2]) {
            let module = emit_keyed(&c, waves, &USERS, false, Some(PIXEL), Some(3)).unwrap();
            assert_eq!(variant.waves, waves);
            assert_eq!(variant.entry, module.entry_layout);
            assert!(variant.compute.as_ref() == module.compute);
            assert!(g.reader.as_ref() == module.reader);
        }
        assert_eq!(key.check().unwrap_err(), "FAST v1 loop guard");
        assert_eq!(
            super::super::with_point_pair(&h, &code, &USERS, false, Some(PIXEL), Some(3), |_| ()),
            Err("FAST point loop guard".into())
        );
    }
}

#[test]
fn independent_mismatches() {
    let (h, code) = input(10, &[10, 8, 0]);
    let pin = compile(&h, &code).unwrap();
    let reject = |name: &'static str, edit: fn(&mut LoopRecord)| {
        let mut row = pin.record().clone();
        edit(&mut row);
        assert_eq!(pin.verify(&[row]), Err(name), "wrong loop mismatch: {name}");
    };
    reject("FAST loop root", |r| r.reads[0].pair[1] ^= 1);
    reject("FAST loop root", |r| r.guards[0].worker.root ^= 2);
    reject("FAST loop guard", |r| r.guards[1].worker.exit += 1);
    reject("FAST loop guard", |r| r.guards[2].read = 0);
    reject("FAST loop limit", |r| r.guards[0].worker.turns += 1);
    reject("FAST loop limit", |r| r.guards[0].worker.start += 1);
    reject("FAST loop read", |r| r.reads[0].offset += 4);
    reject("FAST loop read", |r| r.reads.swap(0, 1));
    reject("FAST loop wait", |r| r.waits[0].1 ^= 1);
    reject("FAST loop fault", |r| r.fault.success ^= 1);
    reject("FAST loop variant", |r| r.geometry.variants.swap(0, 1));
    reject("FAST loop variant", |r| {
        r.geometry.variants[1].compute[1] ^= 1
    });
    reject("FAST loop reader", |r| r.geometry.reader[1] ^= 1);
    reject("FAST loop publication", |r| {
        r.geometry.link_extension = None
    });
    reject("FAST loop publication", |r| {
        r.geometry.publication_words += 1
    });
    reject("FAST loop obligations", |r| r.geometry.required.clear());
    reject("FAST loop identity", |r| r.geometry.payload[0] ^= 1);
    reject("FAST loop identity", |r| r.geometry.entry_users.swap(0, 1));
    reject("FAST loop identity", |r| r.geometry.ranges = None);
    assert!(pin.verify(&[]).is_err());
    assert!(
        pin.verify(&[pin.record().clone(), pin.record().clone()])
            .is_err()
    );
}

#[test]
fn excluded_domains() {
    let (h, code) = input(0, &[10]);
    assert_eq!(
        compile(&h, &code).err().as_deref(),
        Some("FAST loop requires PARAM first")
    );
    let (mut h, mut code) = input(1, &[10]);
    let last = Pixel {
        provoking_last: true,
        ..PIXEL
    };
    assert!(
        LoopPin::compile(&h, &code, &USERS, false, last, None)
            .is_err_and(|e| e.ends_with("FAST links last provoking vertex"))
    );
    h[132..136].copy_from_slice(&1u32.to_le_bytes());
    assert_eq!(
        compile(&h, &code).err().as_deref(),
        Some("FAST amplification")
    );
    h[132..136].copy_from_slice(&128u32.to_le_bytes());
    let mut store = code.clone();
    let param = store.len() - 16;
    store[param..param + 4].copy_from_slice(&0xe07c2000u32.to_le_bytes());
    store[param + 4..param + 8].copy_from_slice(&0x80041110u32.to_le_bytes());
    assert_eq!(compile(&h, &store).err().as_deref(), Some("FAST store"));
    let mut clip = code.clone();
    clip[param - 8..param - 4].copy_from_slice(&0xf80000cfu32.to_le_bytes());
    clip[param..param + 4].copy_from_slice(&0xf80008dfu32.to_le_bytes());
    let mut pos1 = h.clone();
    pos1[100..104].copy_from_slice(&128u32.to_le_bytes());
    pos1[108..112].copy_from_slice(&0x44u32.to_le_bytes());
    pos1[116..120].copy_from_slice(&0x40000fu32.to_le_bytes());
    assert_eq!(
        compile(&pos1, &clip).err().as_deref(),
        Some("FAST loop requires PARAM first")
    );
    code[14 * 4..15 * 4].copy_from_slice(&0xbf800000u32.to_le_bytes());
    assert!(compile(&h, &code).is_err());
}
#[test]
fn ordered_header_retains_unknown_context() {
    let (mut h, code) = input(1, &[10]);
    let plain = compile(&h, &code).unwrap();
    let cx = h.len() as u64 - 24;
    h[24..32].copy_from_slice(&cx.to_le_bytes());
    h.extend_from_within(96..144);
    for (reg, value) in [
        (0x291u32, 0x400801u32),
        (0x1ff, 128),
        (0x2ab, 17),
        (0x2ce, 128),
    ] {
        h.extend(reg.to_le_bytes());
        h.extend(value.to_le_bytes());
    }
    let sh = h.len() as u64 - 32;
    h[32..40].copy_from_slice(&sh.to_le_bytes());
    h.extend_from_within(144..160);
    for value in [17u32, 23] {
        h.extend(0x80u32.to_le_bytes());
        h.extend(value.to_le_bytes());
    }
    h.extend_from_within(160..176);
    h[96..176].fill(0);
    h[91..93].copy_from_slice(&[10, 6]);
    let size = h.len() as u32;
    h[64..68].copy_from_slice(&size.to_le_bytes());
    let pin = compile(&h, &code).unwrap();
    let mut candidate = pin.record().clone();
    for row in [plain.record(), pin.record()] {
        let g = &row.geometry;
        assert_eq!(
            g.required.contains(&Obligation::UnknownContextEffect),
            g.context.contains_key(&0x2ab)
        );
        assert_eq!(
            g.required.len(),
            18 + usize::from(g.context.contains_key(&0x2ab))
        );
    }
    let bytes = pin.encode_wire().unwrap();
    assert!(pin.decode_wire(&bytes).unwrap() == candidate);
    wire::exercise(&bytes, |b| pin.decode_wire(b).is_ok());
    wire::oracle::save("opaque", &bytes, pin.record(), None, |b| {
        pin.decode_wire(b).err()
    });
    pin.verify(std::slice::from_ref(&candidate)).unwrap();
    assert_eq!(
        candidate.geometry.required.pop(),
        Some(Obligation::UnknownContextEffect)
    );
    assert_eq!(
        candidate.geometry.required,
        plain.record().geometry.required
    );
    assert_eq!(pin.verify(&[candidate]), Err("FAST loop obligations"));
}
