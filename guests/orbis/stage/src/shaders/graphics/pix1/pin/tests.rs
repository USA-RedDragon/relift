use super::*;
use crate::pix1::{Hint, ImageUse, Limits, Site};

const PROGRAM: [u32; 5] = [0xbfa0_0001, 0x5e08_0502, 0xf800_1c0f, 0x0404, 0xbf81_0000];

fn fixture() -> ([u8; 176], Vec<u8>, Request) {
    let mut header = [0; 176];
    header[..8].copy_from_slice(b"1234\x18\0\0\0");
    header[24..32].copy_from_slice(&72i64.to_le_bytes());
    header[32..40].copy_from_slice(&112i64.to_le_bytes());
    header[90] = 1;
    header[92] = 4;
    let regs = [
        0x1c4u32,
        0,
        0x1c5,
        4,
        0x1b3,
        0x402,
        0x1b4,
        0x402,
        0x1b6,
        0,
        0x1b8,
        1 << 24,
        8,
        0,
        9,
        0,
        10,
        0x2c0000,
        11,
        20,
    ];
    for (bytes, value) in header[96..].as_chunks_mut::<4>().0.iter_mut().zip(regs) {
        *bytes = value.to_le_bytes();
    }
    let code: Vec<_> = PROGRAM.into_iter().flat_map(u32::to_le_bytes).collect();
    header[68..72].copy_from_slice(&(code.len() as u32).to_le_bytes());
    let request = Request {
        layout_version: 1,
        limits: Limits {
            ranges: 0,
            slots: 0,
            fuel: 256,
        },
        link: vec![],
        math_bank: false,
    };
    (header, code, request)
}

fn candidate() -> Module {
    let (header, code, request) = fixture();
    let (key, options) = Key::parse(&header, &code, request).unwrap();
    Joined.emit(&key, &options).unwrap()
}

#[test]
fn independent_context() {
    let (header, code, request) = fixture();
    let mut other = candidate();
    verify_pin(&header, &code, request.clone(), &other).expect("unchanged PIX1 candidate");
    other.key.context.insert(0x1b8, 0);
    assert_eq!(
        verify_pin(&header, &code, request, &other),
        Err("PIX1 pin key".into()),
        "PIX1 must compare unused launch controls"
    );
}

fn check_z(fragment: &[u32]) {
    let mut words = &fragment[5..];
    let mut coord = None;
    let mut two = std::collections::BTreeSet::new();
    let mut component = None;
    let mut loaded = false;
    while !words.is_empty() {
        let (op, rest) = words.split_at((words[0] >> 16) as usize);
        words = rest;
        match (op[0] as u16, &op[1..]) {
            (71, [id, 11, 15]) => coord = Some(*id),
            (43, [_, id, 2]) => {
                two.insert(*id);
            }
            (65, [_, id, base, index]) if Some(*base) == coord && two.contains(index) => {
                component = Some(*id);
            }
            (61, [_, _, ptr]) if Some(*ptr) == component => loaded = true,
            _ => (),
        }
    }
    assert!(loaded, "missing FragCoord.z load");
}

#[test]
fn complete_position_pin() {
    let (header, code, request) = fixture();
    let expected = candidate();
    with_pin(&header, &code, request.clone(), |pin| {
        let key = &pin.key;
        assert_eq!(key.stage, 1);
        assert_eq!(key.original, PROGRAM);
        assert_eq!(key.layout_version, 1);
        assert_eq!(key.user_mask, 1023);
        assert_eq!(key.sh.len(), 4);
        assert_eq!(key.context.len(), 6);
        for pair in header[96..].as_chunks::<8>().0 {
            let reg = u32::from_le_bytes(pair[..4].try_into().unwrap());
            let value = u32::from_le_bytes(pair[4..].try_into().unwrap());
            let table = if reg < 12 { &key.sh } else { &key.context };
            assert_eq!(table.get(&reg), Some(&value));
        }
        assert!(key.link.is_empty() && !key.math_bank);
        assert!(key.limits == request.limits);
        let c = key.controls;
        assert_eq!((c.users, c.inputs, c.declared), (10, 0x402, 0));
        assert_eq!(
            (c.wave, c.mode, c.colour, c.shader_mask),
            (64, 0x2c0000, 4, 15)
        );
        let r = &pin.requirements;
        assert_eq!(r.shader_mask, 15);
        assert_eq!(r.channels, [0; 4]);
        assert!(!r.barycentric && r.sites.is_empty() && r.uses.is_empty() && r.hints.is_empty());
        assert!(key == &expected.key && r == &expected.requirements);
        assert_eq!(pin.fragment, expected.fragment);
        check_z(&pin.fragment);
        if let Some(output) = std::env::var_os("PIX1_PIN_SPV") {
            let bytes: Vec<_> = pin.fragment.iter().flat_map(|w| w.to_le_bytes()).collect();
            relift_cache::write_if_changed(std::path::Path::new(&output), &bytes).unwrap();
        }
    })
    .unwrap();
}

#[test]
fn every_pin_field_matters() {
    let (header, code, request) = fixture();
    let reject = |change: fn(&mut Module), reason: &str| {
        let mut row = candidate();
        change(&mut row);
        assert_eq!(
            verify_pin(&header, &code, request.clone(), &row),
            Err(reason.into())
        );
    };
    let key = "PIX1 pin key";
    reject(|m| m.key.stage = 3, key);
    reject(|m| m.key.original[0] ^= 1, key);
    for field in [8, 9, 10, 11] {
        let mut row = candidate();
        *row.key.sh.get_mut(&field).unwrap() ^= 1;
        assert_eq!(
            verify_pin(&header, &code, request.clone(), &row),
            Err(key.into())
        );
    }
    for field in [0x1b3, 0x1b4, 0x1b6, 0x1b8, 0x1c4, 0x1c5] {
        let mut row = candidate();
        *row.key.context.get_mut(&field).unwrap() ^= 1;
        assert_eq!(
            verify_pin(&header, &code, request.clone(), &row),
            Err(key.into())
        );
    }
    reject(|m| m.key.link.push(0), key);
    reject(|m| m.key.user_mask ^= 1, key);
    reject(|m| m.key.controls.users += 1, key);
    reject(|m| m.key.controls.inputs ^= 2, key);
    reject(|m| m.key.controls.declared = 1, key);
    reject(|m| m.key.controls.colour = 1, key);
    reject(|m| m.key.controls.shader_mask = 3, key);
    reject(|m| m.key.controls.wave = 32, key);
    reject(|m| m.key.controls.mode ^= 1 << 21, key);
    reject(|m| m.key.math_bank = true, key);
    reject(|m| m.key.layout_version += 1, key);
    reject(|m| m.key.limits.fuel -= 1, key);
    reject(|m| m.key.limits.ranges = 1, key);
    reject(|m| m.key.limits.slots = 1, key);
    reject(|m| m.fragment[2] ^= 1, "PIX1 pin fragment");
    reject(|m| m.fragment.truncate(5), "PIX1 pin fragment");
    let req = "PIX1 pin requirements";
    reject(|m| m.requirements.shader_mask ^= 1, req);
    reject(|m| m.requirements.channels[3] = 1, req);
    reject(|m| m.requirements.barycentric = true, req);
    reject(
        |m| {
            m.requirements.sites.push(Site {
                id: 1,
                kind: 1,
                node: 0,
                dwords: 1,
            })
        },
        req,
    );
    reject(
        |m| {
            m.requirements.uses.push(ImageUse {
                id: 1,
                site: 1,
                opcode: 0,
                dmask: 1,
                image_sgpr: 0,
                sampler_sgpr: None,
            })
        },
        req,
    );
    reject(
        |m| {
            m.requirements.hints.push(Hint {
                site: 1,
                pair: 0,
                bytes: 4,
            })
        },
        req,
    );
}

#[test]
fn duplicate_and_conflict() {
    let (header, mut code, request) = fixture();
    let mut catalog = Catalog::default();
    catalog.record_pin(&header, &code, request.clone()).unwrap();
    assert_eq!(
        catalog.record_pin(&header, &code, request.clone()),
        Err("PIX1 duplicate row".into())
    );
    assert_eq!(catalog.totals().unwrap().entries, 1);
    code[0] ^= 1;
    catalog.record_pin(&header, &code, request.clone()).unwrap();
    assert_eq!(catalog.totals().unwrap().conditionally_emitted, 2);
    let mut conflicting = candidate();
    conflicting.fragment[2] ^= 1;
    let key = conflicting.key.clone();
    assert_eq!(
        catalog.insert(&key, conflicting),
        Err(super::super::CONFLICT.into())
    );
    assert!(catalog.totals().is_err());
    assert_eq!(
        catalog.record_pin(&header, &code, request),
        Err(super::super::CONFLICT.into())
    );
}

#[test]
fn reject_unrepresented_state() {
    let (header, code, request) = fixture();
    let (key, options) = Key::parse(&header, &code, request).unwrap();
    let limits = PixelLimits {
        ranges: 0,
        slots: 0,
        fuel: 256,
    };
    let reject = |change: fn(&mut PixelAot), reason: &str| {
        let mut p = lower_pixel_aot(&key.original, &options, 0, limits).unwrap();
        change(&mut p);
        assert_eq!(project(&key, limits, p).err().as_deref(), Some(reason));
    };
    reject(|p| p.flat = 1, "PIX1 pin flat");
    reject(|p| p.packed = 1, "PIX1 pin packed");
    reject(|p| p.color_format = 0x44, "PIX1 pin output");
    reject(|p| p.shader_mask = 3, "PIX1 pin output");
    reject(|p| p.depth_format = 1, "PIX1 pin depth");
    reject(|p| p.slot_views.push(1), "PIX1 pin typed views");
    reject(|p| p.exact_slots.push(0), "PIX1 pin exact slots");
    reject(|p| p.ps_input_addr = 2, "PIX1 pin start");
    reject(|p| p.declared = 1, "PIX1 pin parameters");
    reject(|p| p.channels[0] = 1, "PIX1 pin parameters");
    reject(|p| p.barycentric = true, "PIX1 pin parameters");
    reject(|p| p.math_bank = true, "PIX1 pin math bank");
    reject(|p| p.limits.fuel = 1, "PIX1 pin limits");
    reject(|p| p.user_mask = 1, "PIX1 pin users");
    reject(
        |p| {
            p.sites.push(relift_gpu_amdgpu::lower::PixelSite {
                id: 1,
                kind: 1,
                node: 0,
                dwords: 1,
            })
        },
        "PIX1 pin memory",
    );
    reject(
        |p| {
            p.uses.push(relift_gpu_amdgpu::lower::PixelImageUse {
                id: 1,
                site: 1,
                opcode: 0,
                dmask: 1,
                dim: 1,
                image_sgpr: 0,
                sampler_sgpr: None,
            })
        },
        "PIX1 pin memory",
    );
}

#[test]
fn never_calls_consumer_on_failure() {
    let (header, code, request) = fixture();
    let reject = |h: &[u8], data: &[u8], r: Request| {
        let result = with_pin(h, data, r, |_| panic!("pin escaped"));
        assert!(result.is_err());
    };
    for change in [0, 1, 2, 3, 4] {
        let mut r = request.clone();
        match change {
            0 => r.link.push(0),
            1 => r.math_bank = true,
            2 => r.limits.ranges = 1,
            3 => r.limits.slots = 1,
            _ => r.layout_version = 2,
        }
        reject(&header, &code, r);
    }
    reject(&header, &code[4..], request.clone());
    for (at, value) in [(100, 1u32), (108, 0x44), (116, 2), (140, 1)] {
        let mut bad = header;
        bad[at..at + 4].copy_from_slice(&value.to_le_bytes());
        reject(&bad, &code, request.clone());
    }
    let mut read = code.clone();
    read.splice(
        ..4,
        [0xf400_0100u32, 0xfa00_0000, 0xbf8c_0000]
            .into_iter()
            .flat_map(u32::to_le_bytes),
    );
    let mut changed = header;
    changed[68..72].copy_from_slice(&(read.len() as u32).to_le_bytes());
    reject(&changed, &read, request);
}
