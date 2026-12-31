use super::super::tests::{USERS, input};
use super::super::{Key, Pixel, emit_keyed};
use super::*;

fn compile(h: &[u8], code: &[u8]) -> Result<PlainPin, String> {
    PlainPin::compile(h, code, &USERS, true, None)
}

#[test]
fn position_round_trip() {
    for roots in [&[10][..], &[10, 8, 0][..]] {
        let (h, code) = input(0, roots);
        let row = compile(&h, &code).unwrap().record();
        let g = &row.body.geometry;
        let bytes = |words: &[u32]| {
            words
                .iter()
                .flat_map(|w| w.to_le_bytes())
                .collect::<Vec<_>>()
        };
        assert_eq!(bytes(&g.header), h);
        assert_eq!(bytes(&g.payload), code);
        let other = compile(&bytes(&g.header), &bytes(&g.payload)).unwrap();
        other.verify(std::slice::from_ref(&row)).unwrap();
        assert!(row.requires_same_draw_no_input_ps);
        assert_eq!(g.publication_abi, 1);
        assert_eq!(g.link_key, None);
        assert_eq!(g.link_extension, None);
        assert_eq!(g.scratch_words, 7696);
        assert_eq!(g.publication_words, 901);
        assert_eq!(row.body.guards.len(), roots.len());
        assert_eq!(row.body.reads[0].pair, [10, 11]);
        assert!(!row.body.waits.is_empty());
        let key = Key::read(&h, &code, &USERS, true).unwrap();
        let c = key.contract().unwrap();
        for (variant, waves) in g.variants.iter().zip([1, 2]) {
            let m = emit_keyed(&c, waves, &USERS, true, None, None).unwrap();
            assert_eq!(variant.waves, waves);
            assert_eq!(variant.entry, m.entry_layout);
            assert_eq!(variant.compute.as_ref(), m.compute.as_slice());
            assert_eq!(g.reader.as_ref(), m.reader_for_device(4, 0).unwrap());
            assert_eq!(
                m.reader_for_device(3, 0),
                Err("FAST maxVertexOutputComponents")
            );
        }
        assert_eq!(key.check().unwrap_err(), "FAST v1 loop guard");
        assert_eq!(
            super::super::super::with_point_pair(&h, &code, &USERS, true, None, None, |_| ()),
            Err("FAST point loop guard".into())
        );
    }
}

#[test]
fn reject_plain_mutations() {
    let (h, code) = input(0, &[10, 8, 0]);
    let pin = compile(&h, &code).unwrap();
    let reject = |reason: &'static str, edit: fn(&mut PlainRecord)| {
        let mut candidate = pin.record();
        edit(&mut candidate);
        assert_eq!(
            pin.verify(&[candidate]),
            Err(reason),
            "wrong plain mismatch: {reason}"
        );
    };
    reject("FAST plain PARAM key", |r| {
        r.body.geometry.link_key = Some([0; 9])
    });
    reject("FAST plain PARAM key", |r| {
        r.body.geometry.link_extension = Some([0; 4])
    });
    reject("FAST plain requires same-draw no-input PS", |r| {
        r.requires_same_draw_no_input_ps = false
    });
    reject("FAST loop root", |r| r.body.reads[0].pair.swap(0, 1));
    reject("FAST loop guard", |r| r.body.guards[2].read = 0);
    reject("FAST loop limit", |r| r.body.guards[0].worker.turns += 1);
    reject("FAST loop wait", |r| r.body.waits[0].1 ^= 1);
    reject("FAST loop variant", |r| r.body.geometry.variants.swap(0, 1));
    reject("FAST loop reader", |r| r.body.geometry.reader[1] ^= 1);
    reject("FAST loop publication", |r| {
        r.body.geometry.publication_words += 1
    });
    reject("FAST loop publication", |r| {
        r.body.geometry.scratch_words -= 1
    });
    reject("FAST loop fault", |r| r.body.fault.success ^= 1);
    assert!(pin.verify(&[]).is_err());
    assert!(pin.verify(&[pin.record(), pin.record()]).is_err());
}

#[test]
fn disjoint_param_profile() {
    let pixel = Pixel {
        channels: [1, 0, 0, 0],
        flat: 1,
        controls: &[1 << 10],
        provoking_last: false,
    };
    let param = |h: &[u8], code: &[u8]| LoopPin::compile(h, code, &USERS, true, pixel, None);
    let (h, code) = input(0, &[10]);
    assert_eq!(
        param(&h, &code).err().as_deref(),
        Some("FAST loop requires PARAM first")
    );
    assert_eq!(
        LoopPin::compile_profile(&h, &code, &USERS, true, (Profile::Plain, Some(pixel)), None)
            .err()
            .as_deref(),
        Some("FAST plain PARAM key")
    );
    for params in [1, 10] {
        let (h, code) = input(params, &[10]);
        assert_eq!(
            compile(&h, &code).err().as_deref(),
            Some("FAST plain requires PRIM.X and POS0 only")
        );
        let pin = param(&h, &code).unwrap();
        let row = pin.record();
        pin.verify(std::slice::from_ref(row)).unwrap();
        assert!(row.geometry.link_key.is_some());
        assert_eq!(row.geometry.link_extension.is_some(), params > 9);
    }
}

#[test]
fn retain_opaque_duty() {
    use relift_gpu_amdgpu::lower::fast_aot::Obligation;

    let (mut h, code) = input(0, &[10]);
    let original = compile(&h, &code).unwrap().record();
    assert_eq!(original.body.geometry.required.len(), 18);
    assert!(
        original
            .body
            .geometry
            .required
            .contains(&Obligation::LinkedOutputs)
    );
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
    let mut candidate = pin.record();
    pin.verify(std::slice::from_ref(&candidate)).unwrap();
    assert_eq!(
        candidate.body.geometry.required.pop(),
        Some(Obligation::UnknownContextEffect)
    );
    assert_eq!(
        candidate.body.geometry.required,
        original.body.geometry.required
    );
    assert_eq!(pin.verify(&[candidate]), Err("FAST loop obligations"));
}

#[test]
fn clip_without_params_is_not_plain() {
    let (mut h, mut code) = input(1, &[10]);
    let clip = code.len() - 16;
    code[clip - 8..clip - 4].copy_from_slice(&0xf80000cfu32.to_le_bytes());
    code[clip..clip + 4].copy_from_slice(&0xf80008dfu32.to_le_bytes());
    h[100..104].copy_from_slice(&128u32.to_le_bytes());
    h[108..112].copy_from_slice(&0x44u32.to_le_bytes());
    h[116..120].copy_from_slice(&0x40000fu32.to_le_bytes());
    assert_eq!(
        compile(&h, &code).err().as_deref(),
        Some("FAST plain requires PRIM.X and POS0 only")
    );
}
