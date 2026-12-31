use super::super::tests::{self as authored, USERS};
use super::*;
use std::collections::BTreeMap;

mod wire;

const MASK: u32 = 1;

fn pixel(params: u32) -> Pixel<'static> {
    let active = u32::from(params != 0);
    Pixel {
        channels: [active, 0, 0, 0],
        flat: active,
        controls: if params == 0 { &[] } else { &[1 << 10] },
        provoking_last: false,
    }
}

fn bytes(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|w| w.to_le_bytes()).collect()
}

/// One waited bound, followed by a clip plane before any PARAMs.
fn input(params: u32, mask: u32) -> (Vec<u8>, Vec<u8>) {
    let (mut h, mut code) = authored::input(params + 1, &[10]);
    let config = if params == 0 { 128 } else { 2 * (params - 1) };
    h[100..104].copy_from_slice(&config.to_le_bytes());
    h[108..112].copy_from_slice(&0x44u32.to_le_bytes());
    h[116..120].copy_from_slice(&(0x400000 | mask).to_le_bytes());
    let pos1 = code.len() - 16 - 8 * params as usize;
    code[pos1 - 8..pos1 - 4].copy_from_slice(&0xf80000cfu32.to_le_bytes());
    code[pos1..pos1 + 4].copy_from_slice(&(0xf80008d0 | mask).to_le_bytes());
    for n in 0..params {
        let at = pos1 + 8 * (n as usize + 1);
        code[at..at + 4].copy_from_slice(&(0xf800020f | (n << 4)).to_le_bytes());
    }
    (h, code)
}

fn compile(h: &[u8], code: &[u8], params: u32) -> Result<ClipPin, String> {
    ClipPin::compile(h, code, &USERS, false, pixel(params), Some(3))
}

#[test]
fn independent_mismatches() {
    let (h, code) = input(10, MASK);
    let pin = compile(&h, &code, 10).unwrap();
    let reject = |name: &'static str, edit: fn(&mut ClipRecord)| {
        let mut row = pin.record();
        edit(&mut row);
        assert_eq!(pin.verify(&[row]), Err(name), "wrong clip mismatch: {name}");
    };
    reject("FAST loop POS1 mask", |r| r.layout.mask ^= 1);
    reject("FAST loop POS1 target", |r| r.layout.target = 12);
    reject("FAST loop clip control", |r| r.layout.output ^= 1);
    reject("FAST loop POS1 DONE", |r| r.layout.done = false);
    reject("FAST loop clip control", |r| {
        r.body.geometry.context.insert(0x207, 0);
    });
    reject("FAST loop clip obligations", |r| {
        r.required.shader_clip_distance = false
    });
    reject("FAST loop POS1 layout", |r| r.layout.clip_word += 4);
    reject("FAST loop POS1 layout", |r| r.layout.param_word -= 512);
    reject("FAST loop clip obligations", |r| r.required.distances = 0);
    reject("FAST loop obligations", |r| {
        r.body.geometry.required.clear()
    });
    reject("FAST loop variant", |r| r.body.geometry.variants.swap(0, 1));
    reject("FAST loop reader", |r| r.body.geometry.reader[0] ^= 1);
    reject("FAST loop publication", |r| {
        r.body.geometry.link_extension = None
    });
    reject("FAST loop root", |r| r.body.reads[0].pair[1] ^= 1);
    assert!(pin.verify(&[]).is_err());
    assert!(pin.verify(&[pin.record(), pin.record()]).is_err());
}

#[test]
fn detached_round_trip() {
    for (params, mask) in [(1, 1u32), (6, 15), (9, 1), (10, 1), (11, 15), (17, 15)] {
        let (h, code) = input(params, mask);
        let row = compile(&h, &code, params).unwrap().record();
        let g = &row.body.geometry;
        assert_eq!(bytes(&g.header), h);
        assert_eq!(bytes(&g.payload), code);
        let other = compile(&bytes(&g.header), &bytes(&g.payload), params).unwrap();
        other.verify(std::slice::from_ref(&row)).unwrap();
        let base = if params > 9 { 914 } else { 910 };
        assert_eq!(row.layout.clip_word, base);
        assert_eq!(row.layout.param_word, base + 512);
        assert_eq!(row.layout.params, params);
        assert_eq!(row.required.distances, mask.count_ones());
        check_distances(&g.reader, mask.count_ones());
        assert_eq!(g.link_extension.is_some(), params > 9);
        assert_eq!(g.publication_words, base + (1 + params) * 512);
        assert_eq!(g.link_key.unwrap()[1..3], [mask, params]);
        assert_eq!(row.body.reads[0].pair, [10, 11]);
        assert_eq!(row.body.guards[0].read, 0);
        assert!(!row.body.waits.is_empty());
        let key = Key::read(&h, &code, &USERS, false).unwrap();
        let c = key.contract().unwrap();
        for (variant, waves) in g.variants.iter().zip([1, 2]) {
            let module =
                super::super::emit_keyed(&c, waves, &USERS, false, Some(pixel(params)), Some(3))
                    .unwrap();
            assert_eq!(variant.waves, waves);
            assert!(variant.compute.as_ref() == module.compute);
            assert!(g.reader.as_ref() == module.reader);
        }
        assert_eq!(
            LoopPin::compile(&h, &code, &USERS, false, pixel(params), Some(3))
                .err()
                .as_deref(),
            Some("FAST loop requires PARAM first")
        );
    }
}

#[test]
fn excluded_domains() {
    for mask in 0..=15 {
        if !matches!(mask, 1 | 15) {
            let (h, code) = input(1, mask);
            assert_eq!(
                compile(&h, &code, 1).err().as_deref(),
                Some("FAST loop POS1 mask")
            );
        }
    }
    let (mut h, mut code) = input(1, MASK);
    h[116] ^= 1;
    assert_eq!(
        compile(&h, &code, 1).err().as_deref(),
        Some("FAST loop clip control")
    );
    h[116] ^= 1;
    let pos1 = code.len() - 24;
    code[pos1] ^= 16;
    assert_eq!(
        compile(&h, &code, 1).err().as_deref(),
        Some("FAST loop POS1 target")
    );
    code[pos1] ^= 16;
    code[pos1 + 1] ^= 8;
    assert_eq!(
        compile(&h, &code, 1).err().as_deref(),
        Some("FAST loop POS1 DONE")
    );
    let (h, code) = input(0, MASK);
    assert_eq!(
        compile(&h, &code, 0).err().as_deref(),
        Some("FAST loop POS1 requires PARAM")
    );
    let (h, code) = input(1, MASK);
    assert!(compile(&h, &code, 0).is_err());
}

#[test]
fn device_limits() {
    let (h, code) = input(1, 15);
    let pin = compile(&h, &code, 1).unwrap();
    let exact = Device {
        shader_clip_distance: true,
        max_clip_distances: 4,
        max_combined_clip_and_cull_distances: 4,
        max_vertex_output_components: 12,
        max_fragment_input_components: 4,
    };
    pin.check_device(exact).unwrap();
    let reject = |name, edit: fn(&mut Device)| {
        let mut device = exact;
        edit(&mut device);
        assert_eq!(pin.check_device(device), Err(name));
    };
    reject("FAST loop shaderClipDistance", |d| {
        d.shader_clip_distance = false
    });
    reject("FAST loop maxClipDistances", |d| d.max_clip_distances -= 1);
    reject("FAST loop maxCombinedClipAndCullDistances", |d| {
        d.max_combined_clip_and_cull_distances -= 1
    });
    reject("FAST loop maxVertexOutputComponents", |d| {
        d.max_vertex_output_components -= 1
    });
    reject("FAST loop maxFragmentInputComponents", |d| {
        d.max_fragment_input_components -= 1
    });
}
/// Follow the BuiltIn ClipDistance output through its pointer, fixed array
/// and scalar element type rather than matching an unrelated length literal.
fn check_distances(reader: &[u32], distances: u32) {
    let mut rest = &reader[5..];
    let mut clips = Vec::new();
    let mut types = BTreeMap::new();
    let mut constants = BTreeMap::new();
    let mut capability = false;
    while let Some(&head) = rest.first() {
        let (inst, next) = rest.split_at((head >> 16) as usize);
        assert!(!inst.is_empty());
        rest = next;
        match (head as u16, &inst[1..]) {
            (17, [32]) => capability = true,
            (71, [id, 11, 3]) => clips.push(*id),
            (43, [_, id, value]) => {
                constants.insert(*id, *value);
            }
            (59, [ty, id, 3]) => {
                types.insert(*id, (59, *ty, 3));
            }
            (32, [id, 3, ty]) => {
                types.insert(*id, (32, *ty, 3));
            }
            (28, [id, ty, len]) => {
                types.insert(*id, (28, *ty, *len));
            }
            (22, [id, 32]) => {
                types.insert(*id, (22, 0, 32));
            }
            _ => {}
        }
    }
    assert!(capability);
    assert_eq!(clips.len(), 1);
    let (59, ptr, 3) = types[&clips[0]] else {
        panic!("clip variable")
    };
    let (32, array, 3) = types[&ptr] else {
        panic!("clip pointer")
    };
    let (28, float, len) = types[&array] else {
        panic!("clip array")
    };
    assert_eq!(types[&float], (22, 0, 32));
    assert_eq!(constants[&len], distances);
}

#[test]
fn extended_header() {
    let (mut h, code) = input(9, MASK);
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
    let pin = compile(&h, &code, 9).unwrap();
    let mut row = pin.record();
    let bytes = pin.encode_wire().unwrap();
    assert!(pin.decode_wire(&bytes).unwrap() == row);
    authored::wire::exercise(&bytes, |b| pin.decode_wire(b).is_ok());
    authored::wire::oracle::save("clipopaque", &bytes, &row.body, Some(&row), |b| {
        pin.decode_wire(b).err()
    });
    pin.verify(std::slice::from_ref(&row)).unwrap();
    assert_eq!(
        row.body.geometry.required.pop(),
        Some(super::super::Obligation::UnknownContextEffect)
    );
    assert_eq!(pin.verify(&[row]), Err("FAST loop obligations"));
}
